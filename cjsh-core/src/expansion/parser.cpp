/*
  parser.cpp

  This file is part of cjsh, CJ's Shell

  MIT License

  Copyright (c) 2026 Caden Finley

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
*/

#include "parser.h"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "grammar_rules.h"
#include "history_expansion.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_env.h"
#include "syntax_tree.h"
#include "variable_expander.h"
#include "word_scanner.h"

size_t Command::collect_env_assignments(
    std::vector<std::pair<std::string, std::string>>& assignments) const {
    size_t i = 0;
    for (; i < assignment_word_count; ++i) {
        std::string name;
        std::string value;
        if (!parse_env_assignment(args[i], name, value)) {
            break;
        }
        assignments.emplace_back(std::move(name), std::move(value));
    }
    return i;
}

// Preserve every redirection in source order.
void Command::add_redirection(CommandRedirectionType type, std::string value, int fd,
                              int target_fd) {
    redirection_order.push_back(CommandRedirection{type, fd, target_fd, std::move(value)});
}

int CommandRedirection::destination_fd() const {
    switch (type) {
        case CommandRedirectionType::Input:
        case CommandRedirectionType::HereDoc:
        case CommandRedirectionType::HereString:
            return fd >= 0 ? fd : STDIN_FILENO;
        case CommandRedirectionType::Output:
        case CommandRedirectionType::BothOutput:
            return STDOUT_FILENO;
        case CommandRedirectionType::Append:
        case CommandRedirectionType::ForceOutput:
            return fd >= 0 ? fd : STDOUT_FILENO;
        case CommandRedirectionType::StderrOutput:
            return STDERR_FILENO;
        default:
            return fd;
    }
}

bool Command::redirects_fd(int fd) const {
    return std::any_of(
        redirection_order.begin(), redirection_order.end(),
        [fd](const CommandRedirection& redirection) {
            return redirection.destination_fd() == fd ||
                   (redirection.type == CommandRedirectionType::BothOutput && fd == STDERR_FILENO);
        });
}

// history substitution is an input-stage operation, not ordinary variable
// expansion. leave text unchanged when disabled or stdin is not a terminal.
Parser::HistoryExpansionResult Parser::perform_history_expansion(const std::string& command) const {
    HistoryExpansionResult result;
    result.expanded_command = command;

    if (command.empty()) {
        return result;
    }

    if (!config::history_expansion_enabled) {
        return result;
    }

    if (isatty(STDIN_FILENO) == 0) {
        return result;
    }

    if (!HistoryExpansion::contains_history_expansion(command)) {
        return result;
    }
    auto history_entries = HistoryExpansion::read_history_entries();
    // the interactive loop records commands after execution; the current input is not staged.
    auto expansion = HistoryExpansion::expand(command, history_entries);

    if (expansion.has_error) {
        result.has_error = true;
        result.error_message = expansion.error_message;
        return result;
    }

    if (expansion.was_expanded) {
        result.was_expanded = true;
        result.expanded_command = expansion.expanded_command;
        result.print_only = expansion.print_only;
    }

    result.should_echo = expansion.should_echo;
    return result;
}

void Parser::ensure_parsers_initialized() {
    if (!variableExpander) {
        variableExpander = std::make_unique<VariableExpander>(shell, cjsh_env::env_vars());
    }
}

void Parser::set_aliases(const std::unordered_map<std::string, std::string>& new_aliases) {
    aliases = new_aliases;
}

std::unordered_map<std::string, std::string>& Parser::get_aliases() {
    return aliases;
}

void Parser::set_shell(Shell* new_shell) {
    shell = new_shell;
    ensure_parsers_initialized();
}

std::string Parser::expand_aliases(const std::string& source) const {
    if (aliases.empty() || (shell && !shell->get_shell_option(ShellOption::ExpandAliases))) {
        return source;
    }
    std::unordered_set<std::string> active;
    bool command_start = true;
    bool next_alias = false;
    bool redirection_operand = false;
    // Track for/case header states so POSIX keyword-position aliases (in/do/esac) expand.
    // for_state: 0 = none, 1 = saw 'for' (expect var name), 2 = saw 'for var' (expect 'in'/'do').
    int for_state = 0;
    // case state stack: 0 = saw 'case' (expect word), 1 = saw 'case word' (expect 'in'),
    // 2 = expecting pattern/esac, 3 = inside case body.
    std::vector<int> cases;
    const syntax::GrammarRules rules = syntax::current_grammar_rules();
    std::function<std::string(const std::string&)> expand = [&](const std::string& input) {
        std::vector<syntax::Span> documents;
        if (input.find('<') != std::string::npos) {
            for (const auto& region : syntax::scan_words(input).regions) {
                if (region.kind == syntax::RegionKind::HereDocumentBody ||
                    region.kind == syntax::RegionKind::HereDocumentDelimiter) {
                    documents.push_back(region.span);
                }
            }
        }
        auto document = documents.begin();
        std::string output;
        for (size_t i = 0; i < input.size();) {
            while (document != documents.end() && document->end <= i) {
                ++document;
            }
            if (document != documents.end() && document->begin <= i) {
                output.append(input, i, document->end - i);
                i = document->end;
                redirection_operand = false;
                next_alias = false;
                continue;
            }
            const char c = input[i];
            if (input.compare(i, 2, "\\\n") == 0) {
                output.append(input, i, 2);
                i += 2;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(c))) {
                output += c;
                ++i;
                if (c == '\n') {
                    command_start = true;
                    if (for_state == 2) {
                        for_state = 0;
                    }
                }
                continue;
            }
            if (c == '#' && (i == 0 || std::isspace(static_cast<unsigned char>(input[i - 1])))) {
                size_t end = input.find('\n', i);
                if (end == std::string::npos) {
                    end = input.size();
                }
                output.append(input, i, end - i);
                i = end;
                continue;
            }
            if (std::string(";&|()<>{}").find(c) != std::string::npos) {
                output += c;
                ++i;
                if (c == '<' || c == '>') {
                    while (i < input.size() &&
                           std::string("<>&|-").find(input[i]) != std::string::npos) {
                        output += input[i++];
                    }
                    redirection_operand = true;
                } else if (c == ';' && i < input.size() && input[i] == ';' && !cases.empty()) {
                    cases.back() = 2;
                    output += input[i++];
                    command_start = true;
                } else if (c == ')' && !cases.empty() && cases.back() == 2) {
                    cases.back() = 3;
                    command_start = true;
                } else if ((c == '(' || c == '|') && !cases.empty() && cases.back() == 2) {
                    command_start = true;
                } else {
                    command_start = true;
                    if (for_state == 2) {
                        for_state = 0;
                    }
                }
                next_alias = false;
                continue;
            }
            const size_t begin = i;
            bool continued = false;
            bool quoted = false;
            char quote = '\0';
            for (; i < input.size(); ++i) {
                const char ch = input[i];
                if (ch == '\\' && quote != '\'') {
                    if (i + 1 < input.size() && input[i + 1] == '\n') {
                        continued = true;
                        ++i;
                        continue;
                    }
                    quoted = true;
                    if (i + 1 < input.size()) {
                        ++i;
                    }
                    continue;
                }
                if (quote != '\0') {
                    if (ch == quote) {
                        quote = '\0';
                    }
                    continue;
                }
                if (ch == '\'' || ch == '"') {
                    quoted = true;
                    quote = ch;
                    continue;
                }
                if (ch == '$' && i + 1 < input.size() && input[i + 1] == '(') {
                    size_t end;
                    if (parser_find_matching_command_substitution_end(input, i + 2, end)) {
                        i = end;
                        continue;
                    }
                }
                if (ch == '$' && i + 1 < input.size() && input[i + 1] == '{') {
                    size_t end = find_matching_brace(input, i + 1);
                    if (end != std::string::npos) {
                        i = end;
                        continue;
                    }
                }
                if (std::isspace(static_cast<unsigned char>(ch)) ||
                    std::string(";&|()<>{}").find(ch) != std::string::npos) {
                    break;
                }
            }
            const std::string_view raw(input.data() + begin, i - begin);
            std::string word(raw);
            if (continued && !quoted) {
                word.clear();
                for (size_t k = 0; k < raw.size(); ++k) {
                    if (raw[k] == '\\' && k + 1 < raw.size() && raw[k + 1] == '\n') {
                        ++k;
                    } else {
                        word += raw[k];
                    }
                }
            }
            const bool expect_case_in = !cases.empty() && cases.back() == 1;
            const bool expect_case_pattern = !cases.empty() && cases.back() == 2;
            const bool expect_for_in_or_do = (for_state == 2);
            const bool reserved = !quoted && syntax::is_reserved_word(word, rules);
            auto alias = aliases.find(word);
            const bool keyword_pos = command_start || expect_for_in_or_do || expect_case_in;
            // No shell expands an alias in a case pattern.
            const bool eligible = !quoted && !redirection_operand && !reserved &&
                                  !expect_case_pattern && (keyword_pos || next_alias) &&
                                  alias != aliases.end() && !active.count(word);
            next_alias = false;
            if (eligible) {
                active.insert(word);
                output += expand(alias->second);
                active.erase(word);
                // trailing alias whitespace permits the next word to be considered
                // for alias expansion even after the command position was consumed.
                next_alias = !alias->second.empty() &&
                             (alias->second.back() == ' ' || alias->second.back() == '\t');
                continue;
            }
            output += raw;
            if (redirection_operand) {
                redirection_operand = false;
                continue;
            }
            if (i < input.size() && (input[i] == '<' || input[i] == '>') && !word.empty() &&
                word.find_first_not_of("0123456789") == std::string::npos) {
                continue;
            }
            if (for_state == 1) {
                for_state = 2;
                command_start = false;
                continue;
            }
            if (for_state == 2) {
                for_state = 0;
                command_start = !quoted && word == "do";
                continue;
            }
            if (!cases.empty() && cases.back() == 0) {
                cases.back() = 1;
                command_start = false;
                continue;
            }
            if (!cases.empty() && cases.back() == 1 && !quoted && word == "in") {
                cases.back() = 2;
                command_start = true;
                continue;
            }
            if (!cases.empty() && !quoted && word == "esac" &&
                (command_start || expect_case_pattern)) {
                cases.pop_back();
                command_start = false;
                continue;
            }
            if (!quoted && word == "for" && command_start) {
                for_state = 1;
                command_start = false;
                continue;
            }
            if (!quoted && word == "case" && command_start) {
                cases.push_back(0);
                command_start = false;
                continue;
            }
            if (command_start && looks_like_assignment(word)) {
                continue;
            }
            command_start = command_start && !quoted &&
                            (word == "if" || word == "then" || word == "elif" || word == "else" ||
                             word == "while" || word == "until" || word == "do" || word == "!");
        }
        return output;
    };
    return expand(source);
}

void Parser::expand_env_vars(std::string& arg, const PromptLiterals* literals) {
    if (!variableExpander) {
        variableExpander = std::make_unique<VariableExpander>(shell, cjsh_env::env_vars());
    }
    variableExpander->expand_env_vars(arg, literals);
}
