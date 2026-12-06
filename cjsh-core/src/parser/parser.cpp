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

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "builtin.h"
#include "delimiter_state.h"
#include "error_out.h"
#include "flags.h"
#include "history_expansion.h"
#include "interpreter.h"
#include "interpreter_utils.h"
#include "job_control.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "redirection_utils.h"
#include "runtime_commands.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"
#include "syntax_tree.h"
#include "tokenizer.h"
#include "variable_expander.h"
#include "word_scanner.h"

// turn shell text into logical lines, expanded words, and command/redirection
// records. parsing and expansion are interleaved here: execution-facing entry
// points can evaluate expansions, while input-completeness callers use the line
// splitter and retain syntax rather than caching expanded command results.
Command::Command() {
    args.reserve(8);
    process_substitutions.reserve(2);
    redirection_order.reserve(4);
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
        case CommandRedirectionType::StderrAppend:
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

namespace {
bool is_ampersand_inside_arithmetic_or_brackets(const std::string& text, size_t amp_index,
                                                bool respect_quote_escapes) {
    bool in_quotes = false;
    char quote_char = '\0';
    int arith_depth = 0;
    int bracket_depth = 0;
    bool inside = false;

    for (size_t i = 0; i < text.length(); ++i) {
        if ((text[i] == '"' || text[i] == '\'') &&
            (!respect_quote_escapes || !is_char_escaped(text, i))) {
            if (!in_quotes) {
                in_quotes = true;
                quote_char = text[i];
            } else if (quote_char == text[i]) {
                in_quotes = false;
            }
        } else if (!in_quotes) {
            if (i >= 2 && text[i - 2] == '$' && text[i - 1] == '(' && text[i] == '(') {
                arith_depth++;
            } else if (i + 1 < text.length() && text[i] == ')' && text[i + 1] == ')' &&
                       arith_depth > 0) {
                arith_depth--;
                i++;
            } else if (i + 1 < text.length() && text[i] == '[' && text[i + 1] == '[') {
                bracket_depth++;
                i++;
            } else if (i + 1 < text.length() && text[i] == ']' && text[i + 1] == ']' &&
                       bracket_depth > 0) {
                bracket_depth--;
                i++;
            } else if (i == amp_index && text[i] == '&' && (arith_depth > 0 || bracket_depth > 0)) {
                inside = true;
            }
        }
    }

    return inside;
}

using RedirectionToken = redirection_utils::RedirectionOperator;

std::optional<RedirectionToken> parse_redirection_token(std::string_view token) {
    auto parsed = redirection_utils::parse_operator_token(token);
    if (!parsed.has_value()) {
        return std::nullopt;
    }

    if (*parsed == RedirectionToken::DupInput || *parsed == RedirectionToken::DupOutput) {
        return std::nullopt;
    }

    return parsed;
}

bool redirection_requires_value(RedirectionToken token) {
    return redirection_utils::requires_operand(token);
}

// whitespace splitting is valid only when no shell syntax needs tokenization.
// POSIX tilde handling belongs to the full path because its value can change.
bool is_simple_command_candidate(std::string_view cmdline) {
    bool seen_non_space = false;
    constexpr std::string_view kSpecialChars = "\\\"'|&;<>(){}[]$`#*?=!";

    for (char c : cmdline) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isspace(uc) == 0) {
            seen_non_space = true;
        }
        if (kSpecialChars.find(c) != std::string_view::npos ||
            (config::is_posix_mode() && c == '~')) {
            return false;
        }
    }

    return seen_non_space;
}

bool requires_glob_expansion_or_unescape(std::string_view token) {
    if (token.find_first_of("*?[") != std::string_view::npos ||
        token.find('\x1F') != std::string_view::npos) {
        return true;
    }
    if (!config::extglob_enabled) {
        return false;
    }
    for (size_t i = 0; i + 1 < token.size(); ++i) {
        if ((token[i] == '+' || token[i] == '@' || token[i] == '!') && token[i + 1] == '(') {
            return true;
        }
    }
    return false;
}

bool parse_simple_dollar_parameter(std::string_view token, std::string& parameter_name_out) {
    parameter_name_out.clear();

    if (token.size() < 2 || token.front() != '$') {
        return false;
    }

    if (token[1] == '{' || token[1] == '(') {
        return false;
    }

    unsigned char first = static_cast<unsigned char>(token[1]);
    if (std::isdigit(first) != 0) {
        if (token.size() == 2) {
            (void)parameter_name_out.assign(1, token[1]);
            return true;
        }
        return false;
    }

    if (!is_valid_identifier_start(token[1])) {
        return false;
    }

    for (size_t i = 2; i < token.size(); ++i) {
        if (!is_valid_identifier_char(token[i])) {
            return false;
        }
    }

    (void)parameter_name_out.assign(token.substr(1));
    return true;
}

bool is_simple_arithmetic_assignment_candidate(std::string_view command_text) {
    if (command_text.empty()) {
        return false;
    }

    if (command_text.find_first_of(" \t\r\n\"'`|&;<>[]{}#!*?") != std::string_view::npos) {
        return false;
    }

    size_t equals_pos = command_text.find('=');
    if (equals_pos == std::string_view::npos || equals_pos == 0) {
        return false;
    }

    if (!is_valid_identifier_start(command_text.front())) {
        return false;
    }

    for (size_t i = 1; i < equals_pos; ++i) {
        if (!is_valid_identifier_char(command_text[i])) {
            return false;
        }
    }

    std::string_view rhs = command_text.substr(equals_pos + 1);
    if (rhs.size() < 5) {
        return false;
    }

    if (rhs.rfind("$((", 0) != 0 || rhs.substr(rhs.size() - 2) != "))") {
        return false;
    }

    return true;
}

std::vector<std::string> fast_split_on_whitespace(std::string_view cmdline) {
    std::vector<std::string> result;
    result.reserve(8);

    size_t i = 0;
    while (i < cmdline.size()) {
        while (i < cmdline.size() && (std::isspace(static_cast<unsigned char>(cmdline[i])) != 0)) {
            ++i;
        }
        if (i >= cmdline.size()) {
            break;
        }
        size_t start = i;
        while (i < cmdline.size() && (std::isspace(static_cast<unsigned char>(cmdline[i])) == 0)) {
            ++i;
        }
        (void)result.emplace_back(cmdline.substr(start, i - start));
    }

    return result;
}

bool handle_arithmetic_expansion(std::string_view text, size_t idx, size_t pos, bool in_double,
                                 int& arith_depth) {
    if (idx + 2 >= pos || idx + 2 >= text.size()) {
        return false;
    }

    char current = text[idx];

    if (current == '$' && text[idx + 1] == '(' && text[idx + 2] == '(') {
        arith_depth++;
        return true;
    }

    if (!in_double && current == '(' && text[idx + 1] == '(' && idx + 1 < pos) {
        arith_depth++;
        return true;
    }

    if (arith_depth > 0 && current == ')' && text[idx + 1] == ')' && idx + 1 < pos) {
        arith_depth--;
        return true;
    }

    return false;
}

bool append_double_bracket(const std::string& command, size_t& i, std::string& current,
                           DelimiterState& delimiters) {
    const char bracket = command[i];
    if (bracket != '[' && bracket != ']') {
        return false;
    }
    if (delimiters.in_quotes || i + 1 >= command.size() || command[i + 1] != bracket ||
        (bracket == ']' && delimiters.bracket_depth <= 0)) {
        return false;
    }
    delimiters.bracket_depth += bracket == '[' ? 1 : -1;
    (void)current.append(command, i, 2);
    ++i;
    return true;
}

bool line_has_continuation(const std::string& line, bool ended_in_comment) {
    if (ended_in_comment) {
        return false;
    }

    return has_line_continuation_suffix(line);
}

std::vector<std::string> merge_line_continuations(const std::vector<std::string>& lines,
                                                  const std::vector<bool>& comment_flags) {
    if (lines.empty()) {
        return lines;
    }

    std::vector<std::string> merged;
    merged.reserve(lines.size());
    std::string accumulator;

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (accumulator.empty()) {
            accumulator = line;
        } else {
            accumulator += line;
        }

        if (line_has_continuation(line, comment_flags[i])) {
            while (!accumulator.empty() &&
                   (accumulator.back() == ' ' || accumulator.back() == '\t')) {
                accumulator.pop_back();
            }
            if (!accumulator.empty()) {
                accumulator.pop_back();
            }
            continue;
        }

        merged.push_back(accumulator);
        accumulator.clear();
    }

    if (!accumulator.empty()) {
        merged.push_back(accumulator);
    }

    return merged;
}

}  // namespace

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
    }

    result.should_echo = expansion.should_echo;
    return result;
}

void Parser::ensure_parsers_initialized() {
    if (!variableExpander) {
        variableExpander = std::make_unique<VariableExpander>(shell, env_vars);
    }
}

void Parser::set_aliases(const std::unordered_map<std::string, std::string>& new_aliases) {
    aliases = new_aliases;
}

void Parser::set_env_vars(const std::unordered_map<std::string, std::string>& new_env_vars) {
    env_vars = new_env_vars;
}

void Parser::set_env_var(const std::string& name, const std::string& value) {
    env_vars[name] = value;
}

void Parser::append_env_var(const std::string& name, const std::string& value, size_t old_size,
                            std::string_view suffix) {
    auto& copy = env_vars[name];
    if (copy.size() == old_size) {
        copy.append(suffix);
    } else {
        copy = value;
    }
}

void Parser::unset_env_var(const std::string& name) {
    (void)env_vars.erase(name);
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
    std::vector<int> cases;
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
                    cases.back() = 1;
                    output += input[i++];
                    command_start = true;
                } else if (c == ')' && !cases.empty() && cases.back() == 1) {
                    cases.back() = 2;
                    command_start = true;
                } else {
                    command_start = true;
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
            const bool pattern = !cases.empty() && cases.back() == 1;
            const bool reserved =
                !quoted && (word == "if" || word == "then" || word == "elif" || word == "else" ||
                            word == "fi" || word == "for" || word == "while" || word == "until" ||
                            word == "do" || word == "done" || word == "case" || word == "esac" ||
                            word == "in" || word == "!");
            auto alias = aliases.find(word);
            const bool eligible = !quoted && !redirection_operand && !pattern && !reserved &&
                                  (command_start || next_alias) && alias != aliases.end() &&
                                  !active.count(word);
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
            if (!quoted && word == "case" && command_start) {
                cases.push_back(0);
            } else if (!cases.empty() && !quoted && word == "in" && cases.back() == 0) {
                cases.back() = 1;
            } else if (!cases.empty() && !quoted && word == "esac" && (command_start || pattern)) {
                cases.pop_back();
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

std::vector<std::string> Parser::tokenize_alias(const std::string& value) {
    auto words = Tokenizer::tokenize_command(value);
    if (!words.empty() && words.front() == "[[") {
        words.front() = runtime_commands::conditional_alias;
    }
    return words;
}

// produce execution words, not just lexical tokens. fast paths must preserve
// alias, quote, IFS, tilde, and glob behavior; the general path retains provenance
// until each expansion stage has decided whether a word may split or expand.

bool Parser::is_env_assignment(const std::string& command, std::string& var_name,
                               std::string& var_value) {
    if (!parse_env_assignment(command, var_name, var_value, true)) {
        return false;
    }

    if (!readonly_manager_can_assign(var_name, "parser")) {
        return false;
    }

    return true;
}

// retain text for each logical-list member without expanding it. the operator
// stored on a member determines whether its successor runs, allowing evaluation
// to defer side effects until after short-circuit selection.
void Parser::expand_env_vars(std::string& arg) {
    if (!variableExpander) {
        variableExpander = std::make_unique<VariableExpander>(shell, env_vars);
    }
    variableExpander->expand_env_vars(arg);
}

long long Parser::evaluate_arithmetic(const std::string& expr) {
    std::string trimmed = trim_whitespace(expr);
    if (trimmed.empty()) {
        return 0;
    }

    auto find_operator = [](const std::string& s, const std::string& op) -> size_t {
        int paren_depth = 0;
        for (size_t i = 0; i <= s.length() - op.length(); ++i) {
            if (s[i] == '(') {
                paren_depth++;
            } else if (s[i] == ')') {
                paren_depth--;
            } else if (paren_depth == 0 && s.substr(i, op.length()) == op) {
                if (op.length() == 1) {
                    if ((op == "+" || op == "-") && i > 0 && s[i - 1] == op[0]) {
                        continue;
                    }
                    if ((op == "+" || op == "-") && i + 1 < s.length() && s[i + 1] == op[0]) {
                        continue;
                    }
                }
                return i;
            }
        }
        return std::string::npos;
    };

    auto parse_number = [](const std::string& s) -> long long {
        std::string clean = trim_whitespace(s);
        if (clean.empty()) {
            return 0;
        }
        try {
            return std::stoll(clean);
        } catch (...) {
            return 0;
        }
    };

    size_t paren_start = trimmed.find('(');
    if (paren_start != std::string::npos) {
        int depth = 1;
        size_t paren_end = paren_start + 1;
        while (paren_end < trimmed.length() && depth > 0) {
            if (trimmed[paren_end] == '(') {
                depth++;
            } else if (trimmed[paren_end] == ')') {
                depth--;
            }
            paren_end++;
        }
        if (depth == 0) {
            std::string inner = trimmed.substr(paren_start + 1, paren_end - paren_start - 2);
            long long inner_result = evaluate_arithmetic(inner);
            std::string new_expr = trimmed.substr(0, paren_start) + std::to_string(inner_result) +
                                   trimmed.substr(paren_end);
            return evaluate_arithmetic(new_expr);
        }
    }

    std::vector<std::string> operators = {"+", "-", "*", "/", "%"};

    for (const auto& op : operators) {
        size_t pos = find_operator(trimmed, op);
        if (pos != std::string::npos) {
            std::string left = trimmed.substr(0, pos);
            std::string right = trimmed.substr(pos + op.length());

            long long left_val = evaluate_arithmetic(left);
            long long right_val = evaluate_arithmetic(right);

            switch (op[0]) {
                case '+':
                    return left_val + right_val;
                case '-':
                    return left_val - right_val;
                case '*':
                    return left_val * right_val;
                case '/':
                    if (right_val == 0) {
                        throw std::runtime_error("Division by zero");
                    }
                    return left_val / right_val;
                case '%':
                    if (right_val == 0) {
                        throw std::runtime_error("Division by zero");
                    }
                    return left_val % right_val;
            }
        }
    }

    return parse_number(trimmed);
}
