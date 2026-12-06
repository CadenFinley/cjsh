/*
  tree_executor.cpp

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

#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "command_substitution_evaluator.h"
#include "conditional_evaluator.h"
#include "control_flow.h"
#include "coproc_command.h"
#include "error_out.h"
#include "expansion_engine.h"
#include "flags.h"
#include "function_evaluator.h"
#include "function_ref.h"
#include "grammar_rules.h"
#include "interpreter.h"
#include "interpreter_utils.h"
#include "loop_evaluator.h"
#include "numeric_utils.h"
#include "parameter_utils.h"
#include "parser.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "runtime_commands.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "suggestion_utils.h"
#include "syntax_parser.h"
#include "syntax_tree.h"

// The syntax tree finds each complete command and controls its command lists.
// The tree executor runs compound commands from tree nodes. It sends pipeline text
// through the legacy bridge for word expansion and pipeline execution. Here-document
// bodies reach the legacy parser through placeholders. C4 replaces word expansion.
// C5 removes the bridge.

namespace {

bool can_expand_arguments(const syntax::Command& command, std::string_view source,
                          bool accepts_computed_name);
bool match_word_supported(const syntax::Word& word, std::string_view source);
bool redirect_target_supported(const syntax::Word& word, std::string_view source);
bool process_substitution(const syntax::Word& word);
bool scalar_operator(std::string_view text);
std::string_view tilde_prefix(const syntax::Word& word, std::string_view source);
std::optional<std::string> tilde_home(std::string_view prefix);
bool word_fields_supported(const syntax::Word& word, std::string_view source);

// A change to the source text of a pipeline before it goes to the legacy executor.
// With keep set, the text stays as written. Otherwise, it becomes replacement.
struct Edit {
    size_t begin = 0;
    size_t end = 0;
    bool keep = false;
    std::string replacement;
};

class EditCollector {
   public:
    EditCollector(std::string_view source, std::vector<Edit>& edits)
        : source_(source), edits_(edits) {
    }

    void word(const syntax::Word& value) {
        parts(value.parts, false);
    }

    void words(const std::vector<syntax::Word>& words) {
        for (const auto& word : words) {
            parts(word.parts, false);
        }
    }

    void list(const syntax::List& list) {
        for (const auto& item : list.items) {
            for (const auto& pipeline : item.and_or.pipelines) {
                for (const auto& command : pipeline.commands) {
                    this->command(command);
                }
            }
        }
    }

   private:
    void command(const syntax::Command& command) {
        for (const auto& word : command.assignments) {
            parts(word.parts, false);
        }
        for (const auto& word : command.words) {
            parts(word.parts, false);
        }
        for (const auto& redirection : command.redirections) {
            parts(redirection.target.parts, false);
            // A body inside a substitution stays as written. Its command reads it.
            if (redirection.here_document && nested_) {
                const syntax::Span body = redirection.here_document->body;
                edits_.push_back({body.begin, body.end, true, {}});
            }
        }
        for (const auto& nested : command.lists) {
            list(nested);
        }
        for (const auto& item : command.items) {
            for (const auto& pattern : item.patterns) {
                parts(pattern.parts, false);
            }
            if (item.body) {
                list(*item.body);
            }
        }
        for (const auto& child : command.children) {
            this->command(child);
        }
    }

    void parts(const std::vector<syntax::WordPart>& parts, bool in_double_quotes) {
        for (const auto& part : parts) {
            switch (part.kind) {
                case syntax::WordPartKind::SingleQuoted:
                    edits_.push_back({part.span.begin, part.span.end, true, {}});
                    break;
                case syntax::WordPartKind::DollarSingleQuoted: {
                    // The legacy line splitter wrote $'...' as a single-quoted string.
                    size_t end = 0;
                    std::string quoted;
                    const bool decoded =
                        !in_double_quotes &&
                        decode_dollar_single_quote(source_, part.span.begin, end, quoted) &&
                        end == part.span.end;
                    edits_.push_back({part.span.begin, part.span.end, !decoded,
                                      decoded ? std::move(quoted) : std::string()});
                    break;
                }
                case syntax::WordPartKind::DoubleQuoted:
                    this->parts(part.parts, true);
                    break;
                case syntax::WordPartKind::CommandSubstitution:
                case syntax::WordPartKind::ProcessSubstitution:
                    // The parser read this $(( as a command substitution, as bash does.
                    // The legacy expansion reads $( ( the same way.
                    if (source_.compare(part.span.begin, 3, "$((") == 0) {
                        edits_.push_back({part.span.begin, part.span.begin + 2, false, "$( "});
                    }
                    if (part.body) {
                        const bool nested = std::exchange(nested_, true);
                        list(*part.body);
                        nested_ = nested;
                    }
                    break;
                case syntax::WordPartKind::ArrayLiteral:
                    for (const auto& element : part.elements) {
                        this->parts(element.parts, false);
                    }
                    break;
                case syntax::WordPartKind::Backquote:
                    // The spans of a backquote body are offsets in its unescaped text,
                    // so read the raw text as the legacy line splitter did.
                    if (in_double_quotes || (part.body && has_here_document(*part.body))) {
                        // A here-document body is not shell text, so it keeps its $'...'.
                        edits_.push_back({part.span.begin, part.span.end, true, {}});
                    } else {
                        backquote(part.span);
                    }
                    break;
                default:
                    this->parts(part.parts, in_double_quotes);
                    break;
            }
        }
    }

    // Decode each $'...' outside quotes in the raw text of a backquote.
    // True when the list has a here-document anywhere, also in a substitution.
    static bool has_here_document(const syntax::List& list) {
        return std::any_of(list.items.begin(), list.items.end(), [](const syntax::ListItem& item) {
            return std::any_of(item.and_or.pipelines.begin(), item.and_or.pipelines.end(),
                               [](const syntax::Pipeline& pipeline) {
                                   return std::any_of(pipeline.commands.begin(),
                                                      pipeline.commands.end(),
                                                      command_has_here_document);
                               });
        });
    }

    static bool command_has_here_document(const syntax::Command& command) {
        const auto words_have = [](const std::vector<syntax::Word>& words) {
            return std::any_of(words.begin(), words.end(), [](const syntax::Word& word) {
                return parts_have_here_document(word.parts);
            });
        };
        return words_have(command.assignments) || words_have(command.words) ||
               std::any_of(command.redirections.begin(), command.redirections.end(),
                           [](const syntax::Redirection& redirection) {
                               return redirection.here_document != nullptr ||
                                      parts_have_here_document(redirection.target.parts);
                           }) ||
               std::any_of(command.lists.begin(), command.lists.end(), has_here_document) ||
               std::any_of(command.items.begin(), command.items.end(),
                           [&words_have](const syntax::CaseItem& item) {
                               return words_have(item.patterns) ||
                                      (item.body && has_here_document(*item.body));
                           }) ||
               std::any_of(command.children.begin(), command.children.end(),
                           command_has_here_document);
    }

    static bool parts_have_here_document(const std::vector<syntax::WordPart>& parts) {
        return std::any_of(parts.begin(), parts.end(), [](const syntax::WordPart& part) {
            return (part.body && has_here_document(*part.body)) ||
                   parts_have_here_document(part.parts) ||
                   std::any_of(part.elements.begin(), part.elements.end(),
                               [](const syntax::Word& element) {
                                   return parts_have_here_document(element.parts);
                               });
        });
    }

    void backquote(syntax::Span span) {
        char quote = '\0';
        for (size_t i = span.begin + 1; i + 1 < span.end; ++i) {
            const char ch = source_[i];
            if (ch == '\\' && quote != '\'') {
                ++i;
            } else if (quote != '\0') {
                quote = ch == quote ? '\0' : quote;
            } else if (ch == '\'' || ch == '"') {
                quote = ch;
            } else if (ch == '$' && source_[i + 1] == '\'') {
                size_t end = 0;
                std::string quoted;
                if (decode_dollar_single_quote(source_, i, end, quoted) && end < span.end) {
                    edits_.push_back({i, end, false, std::move(quoted)});
                    i = end - 1;
                }
            } else if (ch == '$' && source_[i + 1] == '$') {
                ++i;
            }
        }
    }

    std::string_view source_;
    std::vector<Edit>& edits_;
    bool nested_ = false;  // in the body of a substitution
};

// Remove leading tabs for <<- and join continued lines in unquoted bodies.
std::string here_document_body(std::string_view source, const syntax::HereDocument& document) {
    std::string body;
    std::string_view rest =
        source.substr(document.body.begin, document.body.end - document.body.begin);
    bool joined = false;  // a line continuation joined this line to the last one
    while (!rest.empty()) {
        const size_t newline = rest.find('\n');
        std::string_view line = rest.substr(0, newline);
        const bool has_newline = newline != std::string_view::npos;
        rest.remove_prefix(line.size() + (has_newline ? 1 : 0));
        if (document.strip_tabs && !joined) {
            line.remove_prefix(std::min(line.find_first_not_of('\t'), line.size()));
        }
        size_t backslashes = 0;
        while (!document.quoted && backslashes < line.size() &&
               line[line.size() - backslashes - 1] == '\\') {
            ++backslashes;
        }
        joined = has_newline && backslashes % 2 == 1;
        if (joined) {
            line.remove_suffix(1);
        }
        body.append(line);
        // Bash also terminates the last body line at EOF unless a backslash escapes the newline.
        if (backslashes % 2 == 0) {
            body.push_back('\n');
        }
    }
    return body;
}

// The text of [begin, end) for the legacy executor. It applies the edits and
// removes each line continuation outside the kept parts.
std::string render(std::string_view source, size_t begin, size_t end,
                   const std::vector<Edit>& edits) {
    std::string text;
    text.reserve(end - begin);
    auto edit = std::lower_bound(edits.begin(), edits.end(), begin,
                                 [](const Edit& e, size_t offset) { return e.begin < offset; });
    size_t pos = begin;
    while (pos < end) {
        if (edit != edits.end() && edit->begin == pos && edit->end <= end) {
            if (edit->keep) {
                text.append(source.substr(edit->begin, edit->end - edit->begin));
            } else {
                text += edit->replacement;
            }
            pos = edit->end;
            ++edit;
            continue;
        }
        const size_t next = edit != edits.end() ? std::min(edit->begin, end) : end;
        while (pos < next) {
            if (source[pos] == '\\' && pos + 1 < end) {
                if (source[pos + 1] != '\n') {
                    text.append(source.substr(pos, 2));
                }
                pos += 2;
                continue;
            }
            text += source[pos++];
        }
        if (pos > next && edit != edits.end() && edit->begin < pos) {
            ++edit;  // an escape ended after the start of this edit
        }
    }
    return text;
}

std::optional<CommandRedirectionType> tree_redirection_type(const syntax::Redirection& redirect,
                                                            std::string_view source) {
    using Type = CommandRedirectionType;
    if (!redirect.fd_variable.empty()) {
        return std::nullopt;
    }
    if (redirect.here_document) {
        return Type::HereDoc;
    }
    if (!redirect_target_supported(redirect.target, source)) {
        return std::nullopt;
    }
    const int fd = redirect.fd;
    if (redirect.op == "<") {
        return fd == -1 || fd == STDIN_FILENO ? Type::Input : Type::FdInput;
    }
    if (redirect.op == ">") {
        return fd == -1 || fd == STDOUT_FILENO ? Type::Output
               : fd == STDERR_FILENO           ? Type::StderrOutput
                                               : Type::FdOutput;
    }
    if (redirect.op == ">>") {
        return Type::Append;
    }
    if (redirect.op == ">|") {
        return Type::ForceOutput;
    }
    if (redirect.op == "<>") {
        return Type::ReadWrite;
    }
    if (redirect.op == "&>") {
        return Type::BothOutput;
    }
    // execute_expanded_pipeline adds 2>&1 after the append.
    if (redirect.op == "&>>" && fd == -1) {
        return Type::Append;
    }
    if (redirect.op == "<<<") {
        return Type::HereString;
    }
    if (redirect.op == ">&" || redirect.op == "<&") {
        return Type::Duplicate;
    }
    return std::nullopt;
}

// These commands apply errexit and ERR while executing their bodies.
bool body_checks_status(syntax::CommandKind kind) {
    return kind != syntax::CommandKind::Simple && kind != syntax::CommandKind::Subshell &&
           kind != syntax::CommandKind::Test && kind != syntax::CommandKind::Arithmetic;
}

// Return the alias of an unquoted command name.
const std::string* command_alias(const syntax::Command& command, std::string_view source) {
    const auto& aliases = shell->get_aliases();
    if (aliases.empty() || command.kind != syntax::CommandKind::Simple || command.words.empty()) {
        return nullptr;
    }
    // Line continuations split a literal word into parts. A word with a quote is
    // never an alias name.
    std::string name;
    for (const auto& part : command.words.front().parts) {
        if (part.kind != syntax::WordPartKind::Literal) {
            return nullptr;
        }
        name.append(source.substr(part.span.begin, part.span.end - part.span.begin));
    }
    const auto alias = aliases.find(name);
    return alias == aliases.end() ? nullptr : &alias->second;
}

bool list_has_alias(const syntax::List& list, std::string_view source);

bool command_has_alias(const syntax::Command& command, std::string_view source) {
    return command_alias(command, source) ||
           std::any_of(command.lists.begin(), command.lists.end(),
                       [&](const syntax::List& list) { return list_has_alias(list, source); }) ||
           std::any_of(command.items.begin(), command.items.end(),
                       [&](const syntax::CaseItem& item) {
                           return item.body && list_has_alias(*item.body, source);
                       }) ||
           std::any_of(
               command.children.begin(), command.children.end(),
               [&](const syntax::Command& child) { return command_has_alias(child, source); });
}

// True when a command of the list, at any depth, starts with an alias name.
bool list_has_alias(const syntax::List& list, std::string_view source) {
    for (const auto& item : list.items) {
        for (const auto& pipeline : item.and_or.pipelines) {
            for (const auto& command : pipeline.commands) {
                if (command_has_alias(command, source)) {
                    return true;
                }
            }
        }
    }
    return false;
}

// True when a pipeline of the list has a compound command, also [[ ]] or (( )).
bool list_has_compound(const syntax::List& list) {
    return std::any_of(list.items.begin(), list.items.end(), [](const syntax::ListItem& item) {
        return std::any_of(item.and_or.pipelines.begin(), item.and_or.pipelines.end(),
                           [](const syntax::Pipeline& pipeline) {
                               return std::any_of(
                                   pipeline.commands.begin(), pipeline.commands.end(),
                                   [](const syntax::Command& command) {
                                       return command.kind != syntax::CommandKind::Simple;
                                   });
                           });
    });
}

// The terminator of a list item that runs in the background: &, &^, or &^!.
std::string_view background_terminator(const syntax::ListItem& item, std::string_view source) {
    std::string_view rest =
        source.substr(item.and_or.span.end, item.span.end - item.and_or.span.end);
    for (const std::string_view op : {"&^!", "&^", "&"}) {
        if (rest.find(op) != std::string_view::npos) {
            return op;
        }
    }
    return {};
}

// The number of newlines in source between begin and end.
size_t count_lines(std::string_view source, size_t begin, size_t end) {
    return static_cast<size_t>(std::count(source.begin() + static_cast<std::ptrdiff_t>(begin),
                                          source.begin() + static_cast<std::ptrdiff_t>(end), '\n'));
}

// Move each span of a tree back by offset, for a copy of its source that starts
// there. A backquote body keeps its spans, which index its unescaped text.
void shift_spans(syntax::List& list, size_t offset);

void shift_span(syntax::Span& span, size_t offset) {
    span.begin -= offset;
    span.end -= offset;
}

void shift_spans(syntax::Word& word, size_t offset);

void shift_spans(syntax::WordPart& part, size_t offset) {
    shift_span(part.span, offset);
    for (auto& child : part.parts) {
        shift_spans(child, offset);
    }
    for (auto& element : part.elements) {
        shift_spans(element, offset);
    }
    if (part.body && part.kind != syntax::WordPartKind::Backquote) {
        auto body = std::make_shared<syntax::List>(*part.body);
        shift_spans(*body, offset);
        part.body = std::move(body);
    }
}

void shift_spans(syntax::Word& word, size_t offset) {
    shift_span(word.span, offset);
    for (auto& part : word.parts) {
        shift_spans(part, offset);
    }
}

void shift_spans(syntax::Command& command, size_t offset) {
    shift_span(command.span, offset);
    if (command.kind == syntax::CommandKind::ArithmeticFor) {
        shift_span(command.arithmetic, offset);
    }
    for (auto* words : {&command.assignments, &command.words}) {
        for (auto& word : *words) {
            shift_spans(word, offset);
        }
    }
    for (auto& redirection : command.redirections) {
        shift_span(redirection.span, offset);
        shift_spans(redirection.target, offset);
        if (redirection.here_document) {
            auto document = std::make_shared<syntax::HereDocument>(*redirection.here_document);
            shift_span(document->body, offset);
            redirection.here_document = std::move(document);
        }
    }
    for (auto& list : command.lists) {
        shift_spans(list, offset);
    }
    for (auto& item : command.items) {
        for (auto& pattern : item.patterns) {
            shift_spans(pattern, offset);
        }
        if (item.body) {
            auto body = std::make_shared<syntax::List>(*item.body);
            shift_spans(*body, offset);
            item.body = std::move(body);
        }
    }
    for (auto& child : command.children) {
        shift_spans(child, offset);
    }
}

void shift_spans(syntax::List& list, size_t offset) {
    shift_span(list.span, offset);
    for (auto& item : list.items) {
        shift_span(item.span, offset);
        shift_span(item.and_or.span, offset);
        for (auto& pipeline : item.and_or.pipelines) {
            shift_span(pipeline.span, offset);
            for (auto& command : pipeline.commands) {
                shift_spans(command, offset);
            }
        }
    }
}

// The end of the last here-document body in the command, or end when it has none.
size_t here_document_end(const syntax::Command& command, size_t end);

size_t here_document_end(const syntax::List& list, size_t end) {
    for (const auto& item : list.items) {
        for (const auto& pipeline : item.and_or.pipelines) {
            for (const auto& command : pipeline.commands) {
                end = here_document_end(command, end);
            }
        }
    }
    return end;
}

size_t here_document_end(const syntax::Command& command, size_t end) {
    for (const auto& redirection : command.redirections) {
        if (redirection.here_document) {
            end = std::max(end, redirection.here_document->body.end);
        }
    }
    for (const auto& list : command.lists) {
        end = here_document_end(list, end);
    }
    for (const auto& item : command.items) {
        if (item.body) {
            end = here_document_end(*item.body, end);
        }
    }
    for (const auto& child : command.children) {
        end = here_document_end(child, end);
    }
    return end;
}

// Set the variable of a for or select loop, as the legacy loop evaluator did.
void assign_loop_variable(const std::string& name, const std::string& value) {
    if (!cjsh_env::set_shell_or_local_variable_value(shell.get(), name, value)) {
        (void)cjsh_env::set_shell_variable_value(name, value);
    }
}

// Split the text inside (( )) of an arithmetic for loop at each ; outside parentheses.
bool split_arithmetic_for(std::string_view text, std::array<std::string, 3>& parts) {
    size_t part = 0;
    int depth = 0;
    for (const char ch : text) {
        if (ch == '(') {
            ++depth;
        } else if (ch == ')') {
            --depth;
        } else if (ch == ';' && depth == 0) {
            if (++part == parts.size()) {
                return false;
            }
            continue;
        }
        parts[part] += ch;
    }
    return part == 2;
}

// Append the path of one complete command to the file in CJSH_EXECUTION_PATH_LOG.
// The share of the tree path is measured from these lines.
void log_execution_path(const char* path) {
    const char* log = std::getenv("CJSH_EXECUTION_PATH_LOG");
    if (log == nullptr || *log == '\0') {
        return;
    }
    const int fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) {
        return;
    }
    const std::string line = std::string(path) + "\n";
    (void)!write(fd, line.data(), line.size());
    (void)close(fd);
}

}  // namespace

int ShellScriptInterpreter::execute_tree_list(const syntax::List& list, std::string_view source,
                                              size_t begin, size_t line,
                                              const std::string* validation) {
    std::vector<Edit> edits;
    EditCollector(source, edits).list(list);
    // Each here-document becomes "< placeholder", with its body in the legacy parser.
    std::vector<std::string> placeholders;
    struct PlaceholderScope {
        Parser* parser;
        std::vector<std::string>& names;
        ~PlaceholderScope() {
            for (const auto& name : names) {
                (void)parser->here_documents().erase(name);
            }
        }
    } placeholder_scope{parser, placeholders};
    for (const auto& item : list.items) {
        for (const auto& pipeline : item.and_or.pipelines) {
            for (const auto& command : pipeline.commands) {
                for (const auto& redirection : command.redirections) {
                    if (!redirection.here_document) {
                        continue;
                    }
                    static size_t next_id = 0;
                    std::string name = "HEREDOC_PLACEHOLDER_TREE_" + std::to_string(next_id++);
                    std::string replacement = !redirection.fd_variable.empty()
                                                  ? "{" + redirection.fd_variable + "}"
                                              : redirection.fd >= 0 ? std::to_string(redirection.fd)
                                                                    : "";
                    replacement += "< " + name;
                    parser->here_documents()[name] = {
                        here_document_body(source, *redirection.here_document),
                        !redirection.here_document->quoted};
                    placeholders.push_back(std::move(name));
                    edits.push_back({redirection.span.begin, redirection.span.end, false,
                                     std::move(replacement)});
                }
            }
        }
    }
    std::sort(edits.begin(), edits.end(),
              [](const Edit& a, const Edit& b) { return a.begin < b.begin; });
    // The line of the source offset counted, for error line numbers.
    size_t counted = begin;
    const auto line_at = [&](size_t offset) {
        line += static_cast<size_t>(
            std::count(source.begin() + static_cast<std::ptrdiff_t>(counted),
                       source.begin() + static_cast<std::ptrdiff_t>(offset), '\n'));
        counted = offset;
        return line;
    };

    // The legacy executor validated each line of input as a whole. The first
    // pipeline validates the whole complete command, and the others validate nothing.
    // A command with only simple commands is one line, as a $( ) may span lines. The
    // legacy validator reads a compound command in the lines of the legacy parser.
    if (validation == nullptr) {
        next_block_validation = BlockValidation{};
    } else if (list_has_compound(list)) {
        next_block_validation = BlockValidation{parse_into_lines(*validation), true};
    } else {
        next_block_validation =
            BlockValidation{{render(source, list.span.begin, list.span.end, edits)}};
    }
    struct ValidationScope {
        std::optional<BlockValidation>& value;
        ~ValidationScope() {
            value.reset();
        }
    } validation_scope{next_block_validation};
    int last_code = 0;
    for (const auto& item : list.items) {
        const std::string_view item_terminator = background_terminator(item, source);
        // A background and-or list runs as one job.
        std::optional<syntax::AndOr> background;
        if (!item_terminator.empty() && item.and_or.pipelines.size() > 1) {
            auto& pipeline = background.emplace().pipelines.emplace_back();
            pipeline.span = item.and_or.span;
            auto& group = pipeline.commands.emplace_back();
            group.kind = syntax::CommandKind::Group;
            group.span = pipeline.span;
            auto& body = group.lists.emplace_back();
            body.span = group.span;
            body.items.push_back(item);
            body.items.back().span = group.span;
            body.items.back().background = false;
        }
        const auto& and_or = background ? *background : item.and_or;
        for (size_t i = 0; i < and_or.pipelines.size(); ++i) {
            if (control_flow.pending()) {
                return control_flow.status();
            }
            if (i > 0) {
                const bool is_control_flow = control_flow.pending();
                if (and_or.operators[i - 1] == "&&" && last_code != 0 && !is_control_flow) {
                    continue;
                }
                if (and_or.operators[i - 1] == "||" && last_code == 0) {
                    continue;
                }
                if (is_control_flow) {
                    break;
                }
            }
            const auto& pipeline = and_or.pipelines[i];
            const std::string_view terminator =
                pipeline.auto_background == syntax::AutoBackground::Notify   ? "&^"
                : pipeline.auto_background == syntax::AutoBackground::Silent ? "&^!"
                                                                             : item_terminator;
            // A failure in a pipeline before && or || is a tested result, not an errexit.
            Shell::ErrexitScope scope(shell.get(), i + 1 < and_or.pipelines.size());
            input_stop_depth = 0;
            // set -v prints each pipeline before it runs. A compound command prints the
            // pipelines of its body instead.
            const bool compound_alone = pipeline.commands.size() == 1 && terminator.empty() &&
                                        !pipeline.negated &&
                                        body_checks_status(pipeline.commands.front().kind) &&
                                        pipeline.commands.front().redirections.empty();
            if (shell->get_shell_option(ShellOption::Verbose) && !verbose_printed &&
                !compound_alone) {
                std::cerr << source.substr(pipeline.span.begin,
                                           pipeline.span.end - pipeline.span.begin)
                          << '\n';
            }
            if (shell->get_shell_option(ShellOption::Noexec)) {
                next_block_line_base = line_at(pipeline.span.begin);
                last_code = with_validated_input({}, false, true, nullptr, [](bool) { return 0; });
                if (input_stop_depth == block_depth() + 1) {
                    return last_code;
                }
                next_block_validation = BlockValidation{};
                continue;
            }
            // A command with only assignments runs from its word parts.
            if (pipeline.commands.size() == 1 && terminator.empty() && !pipeline.negated &&
                pipeline.span.begin == pipeline.commands.front().span.begin &&
                pipeline.commands.front().kind == syntax::CommandKind::Simple &&
                pipeline.commands.front().words.empty() &&
                pipeline.commands.front().redirections.empty() &&
                !pipeline.commands.front().assignments.empty()) {
                // An empty block runs only the pending validation of this complete command.
                if (next_block_validation && !next_block_validation->lines.empty()) {
                    next_block_line_base = line_at(pipeline.span.begin);
                    last_code = execute_block({}, false, true);
                    next_block_validation = BlockValidation{};
                    if (input_stop_depth == block_depth() + 1) {
                        return last_code;
                    }
                }
                if (const auto status = try_tree_assignments(pipeline.commands.front(), source)) {
                    last_code = *status;
                    if (last_code != 0 && !control_flow.pending()) {
                        shell_script_interpreter::detail::run_err_trap(last_code);
                        if (shell->should_abort_on_nonzero_exit(last_code)) {
                            input_stop_depth = block_depth() + 1;
                            return cjsh_env::script_error_exit(last_code);
                        }
                    }
                    if (control_flow.pending() || cjsh_env::exit_requested() ||
                        shell_script_interpreter::detail::is_terminating_signal_exit_code(
                            last_code) ||
                        parameter_expansion_failed()) {
                        return last_code;
                    }
                    continue;
                }
            }
            // A compound command alone runs here. Its own commands apply errexit.
            if (pipeline.commands.size() == 1 && terminator.empty() && !pipeline.negated &&
                pipeline.span.begin == pipeline.commands.front().span.begin &&
                body_checks_status(pipeline.commands.front().kind) &&
                pipeline.commands.front().redirections.empty()) {
                const syntax::Command& command = pipeline.commands.front();
                // An empty block runs only the pending validation of this complete command.
                if (next_block_validation && !next_block_validation->lines.empty()) {
                    next_block_line_base = line_at(pipeline.span.begin);
                    last_code = execute_block({}, false, true);
                    if (input_stop_depth == block_depth() + 1) {
                        return last_code;
                    }
                }
                next_block_validation = BlockValidation{};
                last_code =
                    set_last_status(execute_compound(command, source, line_at(command.span.begin)));
                if (control_flow.pending() || cjsh_env::exit_requested() ||
                    input_stop_depth == block_depth() + 1 ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code) ||
                    parameter_expansion_failed()) {
                    return last_code;
                }
                continue;
            }
            const size_t pipeline_line = line_at(pipeline.span.begin);
            if (pipeline.timed && pipeline.commands.empty()) {
                if (next_block_validation && !next_block_validation->lines.empty()) {
                    next_block_line_base = pipeline_line;
                    last_code = execute_block({}, false, true);
                    next_block_validation = BlockValidation{};
                    if (last_code != 0 || input_stop_depth == block_depth() + 1) {
                        return last_code;
                    }
                }
                if (pipeline.time_command_negated) {
                    std::vector<std::string> args{"time"};
                    if (pipeline.time_posix) {
                        args.emplace_back("-p");
                    }
                    args.emplace_back("!");
                    last_code = dispatch_arguments(std::move(args));
                } else {
                    last_code = set_last_status(0);
                }
                continue;
            }
            if (auto status = try_alias_pipeline(pipeline, source, terminator, pipeline_line)) {
                last_code = *status;
                next_block_validation = BlockValidation{};
                if (control_flow.pending() || cjsh_env::exit_requested() ||
                    input_stop_depth == block_depth() + 1 || parameter_expansion_failed() ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code)) {
                    return last_code;
                }
                continue;
            }
            std::vector<size_t> nodes;
            struct NodeScope {
                std::unordered_map<size_t, TreeNode>& table;
                std::vector<size_t>& ids;
                ~NodeScope() {
                    for (const size_t id : ids) {
                        (void)table.erase(id);
                    }
                }
            } node_scope{tree_nodes, nodes};
            const auto register_node = [&](const syntax::Command& command) {
                const size_t id = next_tree_node++;
                const auto stage =
                    std::find_if(pipeline.commands.begin(), pipeline.commands.end(),
                                 [&](const auto& item) { return &item == &command; });
                const size_t stage_index =
                    stage == pipeline.commands.end()
                        ? 0
                        : static_cast<size_t>(stage - pipeline.commands.begin()) + 1;
                tree_nodes[id] = {&command,
                                  source,
                                  line_at(command.span.begin),
                                  stage_index,
                                  pipeline.commands.size(),
                                  {}};
                nodes.push_back(id);
                return std::to_string(id);
            };
            if (!pipeline.commands.empty() &&
                (pipeline.span.begin == pipeline.commands.front().span.begin ||
                 source[pipeline.span.begin] == '!' || pipeline.timed) &&
                std::all_of(
                    pipeline.commands.begin(), pipeline.commands.end(),
                    [&](const syntax::Command& stage) {
                        return (stage.kind != syntax::CommandKind::Simple ||
                                can_expand_arguments(stage, source, true)) &&
                               std::all_of(
                                   stage.redirections.begin(), stage.redirections.end(),
                                   [&](const auto& redirect) {
                                       return tree_redirection_type(redirect, source).has_value();
                                   });
                    })) {
                next_block_line_base = pipeline_line;
                std::vector<std::string> validation_lines;
                if (!next_block_validation) {
                    validation_lines.push_back(
                        render(source, pipeline.span.begin, pipeline.span.end, edits));
                }
                last_code = with_validated_input(validation_lines, false, true, nullptr, [&](bool) {
                    if (auto signal =
                            shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                        return set_last_status(*signal);
                    }
                    current_line_number = pipeline_line + 1;
                    if (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) {
                        return set_last_status(128 + SIGINT);
                    }
                    Shell::ErrexitScope negation(shell.get(), pipeline.negated);
                    int status;
                    try {
                        tree_status_exempt = false;
                        status =
                            execute_expanded_pipeline(pipeline, source, terminator, register_node);
                    } catch (const std::runtime_error& error) {
                        status = handle_runtime_exception(
                            std::string(source.substr(pipeline.span.begin,
                                                      pipeline.span.end - pipeline.span.begin)),
                            error, pipeline_line + 1);
                    }
                    (void)set_last_status(status);
                    if (parameter_expansion_failed() || control_flow.pending() ||
                        shell_script_interpreter::detail::is_terminating_signal_exit_code(status)) {
                        return status;
                    }
                    if (auto signal =
                            shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                        return set_last_status(*signal);
                    }
                    if (std::exchange(tree_status_exempt, false)) {
                        return status;
                    }
                    shell_script_interpreter::detail::run_err_trap(status);
                    if (status != 0 && shell->should_abort_on_nonzero_exit(status)) {
                        return stop_input(cjsh_env::script_error_exit(status));
                    }
                    return status;
                });
                next_block_validation = BlockValidation{};
                if (control_flow.pending() || cjsh_env::exit_requested() ||
                    input_stop_depth == block_depth() + 1 || parameter_expansion_failed() ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code)) {
                    return last_code;
                }
                continue;
            }
            // The status of an expansion that stopped with an error or a signal.
            std::optional<int> expansion_error;
            std::string text;
            if (pipeline.commands.empty()) {
                text = render(source, pipeline.span.begin, pipeline.span.end, edits);
            } else {
                text = render(source, pipeline.span.begin, pipeline.commands.front().span.begin,
                              edits);
                for (size_t c = 0; c < pipeline.commands.size(); ++c) {
                    if (c > 0) {
                        text += " " + pipeline.operators[c - 1] + " ";
                    }
                    const syntax::Command& command = pipeline.commands[c];
                    if (command.kind != syntax::CommandKind::Simple) {
                        text += "__CJSH_TREE_COMMAND__ " + register_node(command);
                        for (const auto& redirection : command.redirections) {
                            text += ' ';
                            text +=
                                render(source, redirection.span.begin, redirection.span.end, edits);
                        }
                        continue;
                    }
                    // The tree expands the words, and the bridge gets quoted fields.
                    std::vector<std::string> redirections;
                    redirections.reserve(command.redirections.size());
                    for (const auto& redirection : command.redirections) {
                        redirections.push_back(
                            render(source, redirection.span.begin, redirection.span.end, edits));
                    }
                    std::optional<std::string> expanded;
                    try {
                        expanded = render_expanded_command(command, source, redirections);
                    } catch (const std::runtime_error& error) {
                        expansion_error = handle_runtime_exception(
                            render(source, command.span.begin, command.span.end, edits), error,
                            pipeline_line + 1);
                        break;
                    }
                    if (expanded) {
                        text += *expanded;
                        continue;
                    }
                    text += render(source, command.span.begin, command.span.end, edits);
                    // The legacy line executor trims blanks at the end of a line, also
                    // an escaped one. A quoted blank has the same meaning.
                    if (!command.words.empty() &&
                        command.words.back().span.end == command.span.end &&
                        command.words.back().parts.back().kind == syntax::WordPartKind::Escape &&
                        (text.back() == ' ' || text.back() == '\t')) {
                        const char blank = text.back();
                        text.resize(text.size() - 2);
                        text += std::string("'") + blank + "'";
                    }
                }
            }
            if (expansion_error) {
                last_code = set_last_status(*expansion_error);
                // A failed expansion is a failed command for errexit and ERR.
                if (last_code != 0 && !control_flow.pending()) {
                    shell_script_interpreter::detail::run_err_trap(last_code);
                    if (shell->should_abort_on_nonzero_exit(last_code)) {
                        input_stop_depth = block_depth() + 1;
                        return cjsh_env::script_error_exit(last_code);
                    }
                }
                if (control_flow.pending() || cjsh_env::exit_requested() ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code) ||
                    parameter_expansion_failed()) {
                    return last_code;
                }
                continue;
            }
            const bool has_fd_allocation = std::any_of(
                pipeline.commands.begin(), pipeline.commands.end(), [](const auto& command) {
                    return std::any_of(
                        command.redirections.begin(), command.redirections.end(),
                        [](const auto& redirect) { return !redirect.fd_variable.empty(); });
                });
            if (has_fd_allocation) {
                last_code = 2;
                print_error({ErrorType::RUNTIME_ERROR,
                             "{fd}",
                             "variable file descriptor redirections are not supported",
                             {}});
                shell_script_interpreter::detail::run_err_trap(last_code);
                if (shell->should_abort_on_nonzero_exit(last_code)) {
                    return cjsh_env::script_error_exit(last_code);
                }
                continue;
            }
            if (!terminator.empty()) {
                text += ' ';
                text += terminator;
            }
            next_block_line_base = pipeline_line;
            // The legacy bridge runs this pipeline. Native aliases expand in the bridge.
            // POSIX aliases found by the scan expand before tree execution.
            next_block_single_pipeline = true;
            const bool printed = std::exchange(verbose_printed, true);
            last_code = execute_block({text}, false, !runtime_aliases);
            verbose_printed = printed;
            next_block_validation = BlockValidation{};
            if (control_flow.pending() || cjsh_env::exit_requested() ||
                input_stop_depth == block_depth() + 1 ||
                shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code) ||
                parameter_expansion_failed()) {
                return last_code;
            }
        }
    }
    // The legacy line loop stops a script after a command that is not found, also
    // when it ran before && or ||.
    if (last_code == exit_command_not_found && shell->should_abort_on_nonzero_exit(last_code)) {
        input_stop_depth = block_depth() + 1;
        return cjsh_env::script_error_exit(last_code);
    }
    return last_code;
}

std::optional<int> ShellScriptInterpreter::try_alias_pipeline(const syntax::Pipeline& pipeline,
                                                              std::string_view source,
                                                              std::string_view terminator,
                                                              size_t line) {
    if ((config::is_posix_mode() && !runtime_aliases) || source.data() == expanded_alias_source ||
        shell->get_aliases().empty() || !shell->get_shell_option(ShellOption::ExpandAliases)) {
        return std::nullopt;
    }
    std::string expanded;
    size_t start = pipeline.span.begin;
    for (const auto& stage : pipeline.commands) {
        // A compound body expands its aliases when its own commands run.
        if (const auto* alias = command_alias(stage, source)) {
            const auto name = stage.words.front().span;
            expanded.append(source.substr(start, name.begin - start));
            expanded.append(*alias);
            start = name.end;
        }
    }
    if (start == pipeline.span.begin) {
        return std::nullopt;
    }
    expanded.append(source.substr(start, pipeline.span.end - start));
    if (!terminator.empty()) {
        expanded += ' ';
        expanded += terminator;
    }
    // A pending document can follow other pipelines on the same source line.
    bool pending_document = false;
    for (const auto& stage : pipeline.commands) {
        for (const auto& redirect : stage.redirections) {
            const auto& document = redirect.here_document;
            if (!document || document->body.begin < pipeline.span.end) {
                continue;
            }
            if (!pending_document) {
                expanded += '\n';
                pending_document = true;
            }
            const auto body = document->body;
            expanded.append(source.substr(body.begin, body.end - body.begin));
            if (body.end < source.size()) {
                expanded += document->delimiter;
                expanded += '\n';
            }
        }
    }
    next_block_line_base = line;
    return with_validated_input({}, false, true, nullptr, [&](bool) {
        // set -v printed the pipeline as written.
        const bool printed = std::exchange(verbose_printed, true);
        int status;
        try {
            const auto replacement = syntax::parse_program(
                expanded, syntax::with_runtime_extensions(syntax::current_grammar_rules()));
            const auto previous = std::exchange(expanded_alias_source, expanded.data());
            status = execute_tree_list(replacement, expanded, 0, line, nullptr);
            expanded_alias_source = previous;
        } catch (const syntax::SyntaxError&) {
            status = execute_source(expanded, line, true, true);
        }
        verbose_printed = printed;
        return input_stop_depth == block_depth() + 1 ? stop_input(status) : status;
    });
}

int ShellScriptInterpreter::execute_expanded_pipeline(
    const syntax::Pipeline& pipeline, std::string_view source, std::string_view terminator,
    cjsh::FunctionRef<std::string(const syntax::Command&)> register_node) {
    if (pipeline.timed && std::any_of(pipeline.commands.begin(), pipeline.commands.end(),
                                      [](const syntax::Command& command) {
                                          return command.kind != syntax::CommandKind::Simple;
                                      })) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, "time", "timed compound commands are not supported", {}});
        return 127;
    }
    const auto arguments = [&](const syntax::Command& stage, std::vector<std::string>& args) {
        if (stage.kind != syntax::CommandKind::Simple) {
            args = {"__CJSH_TREE_COMMAND__", register_node(stage)};
            return;
        }
        if (stage.words.empty()) {
            const std::string id = register_node(stage);
            if (pipeline.commands.size() > 1 && !stage.assignments.empty()) {
                expand_arguments(stage, source, [&](size_t, std::string value, size_t) {
                    args.push_back(std::move(value));
                });
                const size_t node = static_cast<size_t>(std::strtoull(id.c_str(), nullptr, 10));
                tree_nodes[node].assignment_command = args.empty() ? std::string{} : args.front();
            }
            args = {"__CJSH_TREE_COMMAND__", id};
            return;
        }
        expand_arguments(stage, source, [&](size_t, std::string value, size_t) {
            args.push_back(std::move(value));
        });
    };
    // Each unquoted <( ) or >( ) of a word, in order. Command::process_substitutions
    // marks them, so the text of an expansion never runs as one.
    const auto substitutions = [&](const syntax::Command& stage) {
        std::vector<std::string> texts;
        for (const auto& word : stage.words) {
            for (const auto& part : word.parts) {
                if (part.kind == syntax::WordPartKind::ProcessSubstitution) {
                    texts.emplace_back(
                        source.substr(part.span.begin, part.span.end - part.span.begin));
                }
            }
        }
        return texts;
    };
    const auto prepend_timer = [&](std::vector<std::string>& args) {
        if (!pipeline.timed) {
            return;
        }
        std::vector<std::string> prefix{"time"};
        if (pipeline.time_posix) {
            prefix.emplace_back("-p");
        }
        if (pipeline.time_command_negated) {
            prefix.emplace_back("!");
        }
        args.insert(args.begin(), prefix.begin(), prefix.end());
    };
    if (pipeline.commands.size() == 1 && !pipeline.negated && terminator.empty() &&
        pipeline.commands.front().redirections.empty() &&
        substitutions(pipeline.commands.front()).empty()) {
        const auto& command = pipeline.commands.front();
        std::vector<std::string> args;
        arguments(command, args);
        prepend_timer(args);
        return dispatch_arguments(std::move(args));
    }
    std::vector<Command> stages(pipeline.commands.size());
    for (size_t i = 0; i < stages.size(); ++i) {
        arguments(pipeline.commands[i], stages[i].args);
        stages[i].process_substitutions = substitutions(pipeline.commands[i]);
        for (const auto& redirect : pipeline.commands[i].redirections) {
            auto type = *tree_redirection_type(redirect, source);
            std::string value;
            if (redirect.here_document) {
                value = here_document_body(source, *redirect.here_document);
            } else if (process_substitution(redirect.target)) {
                value = source.substr(redirect.target.span.begin,
                                      redirect.target.span.end - redirect.target.span.begin);
                stages[i].process_substitutions.push_back(value);
            } else if (const auto tilde = tilde_prefix(redirect.target, source); !tilde.empty()) {
                // The target expands as a word without its tilde prefix, after the home.
                syntax::Word rest = redirect.target;
                rest.parts.front().span.begin += tilde.size();
                const auto home = tilde_home(tilde);
                value = home ? *home + expand_match_word(rest, source, false)
                             : expand_match_word(redirect.target, source, false);
            } else {
                value = expand_match_word(redirect.target, source, false);
            }
            if (redirect.here_document && !redirect.here_document->quoted) {
                parser->expand_heredoc_content(value);
            }
            int fd = redirect.fd;
            int target = -1;
            if (type == CommandRedirectionType::Duplicate) {
                if (fd < 0) {
                    fd = redirect.op == ">&" ? STDOUT_FILENO : STDIN_FILENO;
                }
                const bool move = value.size() > 1 && value.back() == '-';
                const auto number =
                    std::string_view(value).substr(0, value.size() - (move ? 1 : 0));
                const bool digits = !number.empty() && number.find_first_not_of("0123456789") ==
                                                           std::string_view::npos;
                if (value == "-") {
                    type = CommandRedirectionType::Close;
                } else if (digits && numeric_utils::parse_int_strict(number, target)) {
                    if (move) {
                        if (target != fd) {
                            stages[i].add_redirection(type, "", fd, target);
                        }
                        stages[i].add_redirection(CommandRedirectionType::Close, "", target);
                        continue;
                    }
                } else if (!digits && redirect.op == ">&" && redirect.fd == -1 &&
                           !config::is_posix_mode()) {
                    type = CommandRedirectionType::BothOutput;
                } else {
                    throw std::runtime_error("invalid file descriptor: " + value);
                }
            } else if (type == CommandRedirectionType::ReadWrite && fd < 0) {
                fd = STDIN_FILENO;
            }
            stages[i].add_redirection(type, std::move(value), fd, target);
            if (redirect.op == "&>>") {
                stages[i].add_redirection(CommandRedirectionType::Duplicate, "", STDERR_FILENO,
                                          STDOUT_FILENO);
            }
        }
        if (i < pipeline.operators.size() && pipeline.operators[i] == "|&") {
            stages[i].add_redirection(CommandRedirectionType::Duplicate, "", STDERR_FILENO,
                                      STDOUT_FILENO);
        }
    }
    if (!stages.empty()) {
        prepend_timer(stages.front().args);
    }
    stages.front().negate_pipeline = pipeline.negated;
    stages.back().background = terminator == "&";
    stages.back().auto_background_on_stop = terminator == "&^" || terminator == "&^!";
    stages.back().auto_background_on_stop_silent = terminator == "&^!";
    return run_pipeline(stages);
}

int ShellScriptInterpreter::execute_source(const std::string& source, size_t first_line,
                                           bool aliases_expanded, bool skip_validation) {
    ValidationScope validation_scope(skip_validation_mode, skip_validation);
    syntax::GrammarRules rules = syntax::current_grammar_rules();
    size_t base = 0;  // the offset in source of the text that the parser reads
    std::optional<syntax::Parser> tree;
    tree.emplace(std::string_view(source), syntax::with_runtime_extensions(rules));
    size_t begin = 0;
    size_t line = first_line;  // the number of source lines before begin
    int status = 0;
    for (;;) {
        std::optional<syntax::List> command;
        size_t end = 0;
        try {
            command = tree->next_complete_command();
            end = base + tree->offset();
        } catch (const syntax::FatalSyntaxError& error) {
            const auto prefix = std::string_view(source).substr(0, base + error.offset());
            const size_t number = first_line + 1 + std::count(prefix.begin(), prefix.end(), '\n');
            print_error({ErrorType::SYNTAX_ERROR,
                         "",
                         "line " + std::to_string(number) + ": " + error.what(),
                         {}});
            return 2;
        } catch (const syntax::SyntaxError& error) {
            const size_t failed = base + error.offset();
            // An alias can supply a keyword or a parenthesis. The lines up to the error
            // run again with their aliases expanded, as in the legacy executor.
            if (!aliases_expanded && !shell->get_aliases().empty() &&
                (config::is_posix_mode() || shell->get_shell_option(ShellOption::ExpandAliases))) {
                const size_t stop = std::min(source.find('\n', failed), source.size());
                const std::string text = source.substr(begin, stop - begin);
                std::string expanded = parser->expand_aliases(text);
                bool parses = expanded != text;
                try {
                    syntax::Parser probe(expanded, syntax::with_runtime_extensions(rules));
                    while (parses && probe.next_complete_command()) {
                    }
                } catch (const syntax::SyntaxError&) {
                    parses = false;
                }
                if (parses) {
                    status = execute_source(expanded, line, true, skip_validation);
                    if (control_flow.pending() || cjsh_env::exit_requested() ||
                        input_stop_depth == block_depth() + 1 ||
                        shell_script_interpreter::detail::is_terminating_signal_exit_code(status) ||
                        parameter_expansion_failed() || stop == source.size()) {
                        return status;
                    }
                    line += static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
                    begin = stop;
                    base = begin;
                    tree.emplace(std::string_view(source).substr(base),
                                 syntax::with_runtime_extensions(rules));
                    continue;
                }
            }
            // An error on a later line lets the commands before it run first, as in
            // the legacy line executor. The longest such prefix that parses runs.
            size_t rest = begin;
            for (size_t cut = std::min(failed, source.size() - 1) + 1; cut-- > begin;) {
                const char ch = source[cut];
                const bool separator =
                    ch == ';' || ch == '\n' ||
                    (ch == '&' && cut > begin && source[cut - 1] != '&' && source[cut - 1] != '>' &&
                     source[cut - 1] != '|' && cut + 1 < source.size() &&
                     std::string_view("&>^").find(source[cut + 1]) == std::string_view::npos);
                if (!separator || source.find('\n', cut + 1) >= failed) {
                    continue;
                }
                std::string prefix = source.substr(begin, cut + 1 - begin);
                try {
                    syntax::Parser probe(prefix, syntax::with_runtime_extensions(rules));
                    while (probe.next_complete_command()) {
                    }
                } catch (const syntax::SyntaxError&) {
                    continue;
                }
                status = execute_source(prefix, line, aliases_expanded, skip_validation);
                if (control_flow.pending() || cjsh_env::exit_requested() ||
                    input_stop_depth == block_depth() + 1 ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(status) ||
                    parameter_expansion_failed()) {
                    return status;
                }
                line += static_cast<size_t>(std::count(prefix.begin(), prefix.end(), '\n'));
                rest = cut + 1;
                break;
            }
            // The validator reports the error with its own diagnostic when it finds one.
            next_block_line_base = line;
            return with_validated_input(
                parse_into_lines(source.substr(rest)), false, false, nullptr, [&](bool) {
                    const auto text = std::string_view(source).substr(0, failed);
                    const auto number = first_line + 1 + std::count(text.begin(), text.end(), '\n');
                    print_error({ErrorType::SYNTAX_ERROR,
                                 "",
                                 "line " + std::to_string(number) + ": " + error.what(),
                                 {}});
                    // eval and . return 2. The validator stops a POSIX shell for its errors.
                    return block_depth() == 1 ? stop_input(cjsh_env::script_error_exit(2)) : 2;
                });
        }
        if (!command) {
            return status;
        }
        const std::string_view view = std::string_view(source).substr(base);
        const size_t text_line = line;
        line += static_cast<size_t>(std::count(source.begin() + static_cast<std::ptrdiff_t>(begin),
                                               source.begin() + static_cast<std::ptrdiff_t>(end),
                                               '\n'));
        input_stop_depth = 0;
        std::string text = source.substr(begin, end - begin);
        // POSIX mode expands aliases in the text of a command before it runs, as bash
        // does. An alias can change the grammar, so the expanded text is read again.
        // Native mode expands the alias of each simple command when it runs.
        std::string expanded;
        if (!aliases_expanded && config::is_posix_mode() && !shell->get_aliases().empty() &&
            list_has_alias(*command, view)) {
            expanded = parser->expand_aliases(text);
            // An alias can leave the command open, as alias a= does before "| a". The
            // next complete command then continues it.
            syntax::CompletenessCheck check;
            while (expanded != text &&
                   !check.complete(expanded, syntax::with_runtime_extensions(rules))) {
                std::optional<syntax::List> next;
                try {
                    next = tree->next_complete_command();
                } catch (const syntax::SyntaxError&) {
                    break;
                }
                if (!next) {
                    break;
                }
                const size_t next_end = base + tree->offset();
                line += static_cast<size_t>(
                    std::count(source.begin() + static_cast<std::ptrdiff_t>(end),
                               source.begin() + static_cast<std::ptrdiff_t>(next_end), '\n'));
                end = next_end;
                text = source.substr(begin, end - begin);
                expanded = parser->expand_aliases(text);
                check.reset();
            }
        }
        if (!expanded.empty() && expanded != text) {
            status = execute_source(expanded, text_line, true);
        } else {
            // Allow runtime aliases when the scan found a name and the text stayed unchanged.
            const bool runtime = std::exchange(runtime_aliases, !expanded.empty());
            const auto previous_source =
                std::exchange(expanded_alias_source, aliases_expanded ? view.data() : nullptr);
            log_execution_path("tree");
            status = execute_tree_list(*command, view, begin - base, text_line, &text);
            expanded_alias_source = previous_source;
            runtime_aliases = runtime;
        }
        begin = end;
        if (control_flow.pending() || cjsh_env::exit_requested() ||
            input_stop_depth == block_depth() + 1 ||
            shell_script_interpreter::detail::is_terminating_signal_exit_code(status) ||
            parameter_expansion_failed()) {
            return status;
        }
        // A command such as set -o posix or shopt -s extglob changes the grammar.
        const syntax::GrammarRules current = syntax::current_grammar_rules();
        if (std::memcmp(&current, &rules, sizeof(rules)) != 0) {
            rules = current;
            base = begin;
            tree.emplace(std::string_view(source).substr(base),
                         syntax::with_runtime_extensions(rules));
        }
    }
}

int ShellScriptInterpreter::execute_compound(const syntax::Command& command,
                                             std::string_view source, size_t line) try {
    // Run a nested list of this command. Its lines count from the command.
    const auto run = [&](const syntax::List& list) {
        return execute_tree_list(list, source, command.span.begin, line, nullptr);
    };
    // True when the command must not go on after a list returned status.
    const auto stopped = [&](int status) {
        return control_flow.pending() || cjsh_env::exit_requested() ||
               input_stop_depth == block_depth() + 1 ||
               shell_script_interpreter::detail::is_terminating_signal_exit_code(status) ||
               parameter_expansion_failed();
    };
    // A failure in a condition is a tested result, not an errexit.
    const auto test = [&](const syntax::List& list) {
        Shell::ErrexitScope scope(shell.get());
        return run(list);
    };
    // After a list of a loop: consume break and continue for this loop. True when
    // the loop ends, with status set to the status of the loop.
    const auto loop_ends = [&](int& status) {
        if (control_flow.pending()) {
            const int flow_status = control_flow.status();
            switch (control_flow.consume_loop()) {
                case ControlFlowKind::Continue:
                    status = 0;
                    return false;
                case ControlFlowKind::Break:
                    status = flow_status;
                    return true;
                default:
                    return true;  // return unwinds through the loop
            }
        }
        return stopped(status);
    };
    switch (command.kind) {
        case syntax::CommandKind::Coprocess:
            return run_coprocess(command.name,
                                 std::string(source.substr(command.span.begin,
                                                           command.span.end - command.span.begin)),
                                 shell.get(), [&] { return run(command.lists.front()); });
        case syntax::CommandKind::Group:
            return run(command.lists.front());
        case syntax::CommandKind::Subshell:
            return execute_subshell_body([&] { return run(command.lists.front()); });
        case syntax::CommandKind::If: {
            // lists: condition, body, [condition, body]..., [else body]
            const auto& lists = command.lists;
            size_t i = 0;
            for (; i + 1 < lists.size(); i += 2) {
                const int condition = test(lists[i]);
                if (stopped(condition)) {
                    return condition;
                }
                if (condition == 0) {
                    return run(lists[i + 1]);
                }
            }
            return i < lists.size() ? run(lists[i]) : 0;
        }
        case syntax::CommandKind::While:
        case syntax::CommandKind::Until: {
            LoopScope loop_scope(*this);
            int status = 0;
            for (;;) {
                if (auto signal =
                        shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                int condition = test(command.lists[0]);
                if (control_flow.pending()) {
                    if (loop_ends(condition)) {
                        return condition;
                    }
                    continue;
                }
                if (stopped(condition)) {
                    return condition;
                }
                if ((condition == 0) != (command.kind == syntax::CommandKind::While)) {
                    return status;
                }
                status = run(command.lists[1]);
                if (loop_ends(status)) {
                    return status;
                }
            }
        }
        case syntax::CommandKind::For:
        case syntax::CommandKind::Select: {
            const bool is_for = command.kind == syntax::CommandKind::For;
            std::vector<std::string> items;
            if (!command.has_in) {
                items = flags::get_positional_parameters();
            } else if (std::all_of(command.words.begin(), command.words.end(),
                                   [&](const syntax::Word& word) {
                                       return word_fields_supported(word, source);
                                   })) {
                // The words expand from their parts, as the words of a simple command.
                for (const auto& word : command.words) {
                    for (auto& field : expand_word_fields(word, source)) {
                        items.push_back(std::move(field));
                    }
                }
            } else if (!command.words.empty()) {
                std::vector<Edit> edits;
                EditCollector(source, edits).words(command.words);
                std::sort(edits.begin(), edits.end(),
                          [](const Edit& a, const Edit& b) { return a.begin < b.begin; });
                const std::string text = render(source, command.words.front().span.begin,
                                                command.words.back().span.end, edits);
                const auto run_body = [this](const std::string& body) {
                    return execute_source(body);
                };
                CommandSubstitutionEvaluator evaluator(
                    CommandSubstitutionEvaluator::create_command_executor(run_body));
                // A fixed command prefix keeps the words out of alias and assignment handling.
                const std::string prefix = (is_for ? "for " : "select ") + command.name + " in ";
                auto tokens =
                    parser->parse_command(prefix + evaluator.expand_substitutions(text).text);
                if (tokens.size() >= 3) {
                    items.assign(tokens.begin() + 3, tokens.end());
                }
            }
            if (parameter_expansion_failed()) {
                return 1;
            }
            LoopScope loop_scope(*this);
            int status = 0;
            bool show_menu = true;
            for (size_t i = 0; is_for ? i < items.size() : !items.empty(); ++i) {
                if (auto signal =
                        shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                if (is_for) {
                    assign_loop_variable(command.name, items[i]);
                } else {
                    if (show_menu) {
                        for (size_t n = 0; n < items.size(); ++n) {
                            std::cerr << (n + 1) << ") " << items[n] << '\n';
                        }
                        show_menu = false;
                    }
                    std::cerr << (cjsh_env::shell_variable_is_set("PS3")
                                      ? cjsh_env::get_shell_variable_value("PS3")
                                      : std::string("#? "))
                              << std::flush;
                    std::string reply;
                    if (!std::getline(std::cin, reply)) {
                        std::cerr << '\n';
                        return 1;
                    }
                    assign_loop_variable("REPLY", reply);
                    if (reply.empty()) {
                        show_menu = true;
                        continue;
                    }
                    // A number outside the list selects nothing.
                    std::string selected_value;
                    if (auto selected_index =
                            loop_evaluator::parse_select_choice(reply, items.size())) {
                        selected_value = items[*selected_index];
                    }
                    assign_loop_variable(command.name, selected_value);
                }
                status = run(command.lists.front());
                if (loop_ends(status)) {
                    return status;
                }
            }
            return status;
        }
        case syntax::CommandKind::Case: {
            const auto operand = [&](const syntax::Word& word, bool pattern) {
                if (match_word_supported(word, source)) {
                    return expand_match_word(word, source, pattern);
                }
                std::vector<Edit> edits;
                EditCollector(source, edits).word(word);
                std::sort(edits.begin(), edits.end(),
                          [](const Edit& a, const Edit& b) { return a.begin < b.begin; });
                std::string text = render(source, word.span.begin, word.span.end, edits);
                if (text.find_first_of("$`") != std::string::npos) {
                    text = expand_all_substitutions(
                        text, [this](const std::string& body) { return execute_source(body); });
                }
                if (pattern) {
                    parser->expand_env_vars(text);
                    (void)strip_subst_literal_markers(text);
                } else {
                    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') &&
                        text.back() == text.front()) {
                        text = text.substr(1, text.size() - 2);
                    }
                    (void)strip_subst_literal_markers(text);
                    parser->expand_env_vars_selective(text);
                }
                return strip_noenv_sentinels(text).first;
            };
            const std::string value = operand(command.words.front(), false);
            if (parameter_expansion_failed()) {
                return 1;
            }
            int status = 0;
            bool fall_through = false;  // the last body ended with ;&
            for (const auto& item : command.items) {
                if (!fall_through) {
                    const auto matches = [&](const syntax::Word& word) {
                        return pattern_matcher.matches_pattern(value, operand(word, true), false);
                    };
                    if (!std::any_of(item.patterns.begin(), item.patterns.end(), matches)) {
                        continue;
                    }
                }
                status = item.body ? run(*item.body) : 0;
                if (stopped(status) || item.terminator != ";&" && item.terminator != ";;&") {
                    return status;
                }
                fall_through = item.terminator == ";&";
            }
            return status;
        }
        case syntax::CommandKind::Function: {
            if (readonly_function_manager_is(command.name)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "readonly",
                             command.name + ": readonly function",
                             {}});
                return 1;
            }
            // The function keeps a copy of the source of its body, with its here-documents.
            const syntax::Command& body = command.children.front();
            const size_t begin = body.span.begin;
            auto definition = std::make_shared<function_evaluator::FunctionDefinition>();
            definition->tree_source = std::make_shared<const std::string>(
                source.substr(begin, here_document_end(body, body.span.end) - begin));
            syntax::List list;
            list.span = body.span;
            list.items.emplace_back();
            list.items.back().span = list.items.back().and_or.span = body.span;
            list.items.back().and_or.pipelines.emplace_back();
            list.items.back().and_or.pipelines.back().span = body.span;
            list.items.back().and_or.pipelines.back().commands.push_back(body);
            shift_spans(list, begin);
            definition->tree_list = std::make_shared<const syntax::List>(std::move(list));
            definition->tree_line = line + count_lines(source, command.span.begin, begin);
            functions[command.name] = std::move(definition);
            return 0;
        }
        case syntax::CommandKind::Arithmetic: {
            std::string result;
            if (!expand_value_part(command.words.front().parts.front(), source, false, result)) {
                return 1;
            }
            return result == "0" ? 1 : 0;
        }
        case syntax::CommandKind::Test: {
            std::unordered_map<std::string, size_t> word_markers;
            std::string expression;
            for (size_t i = 0; i < command.words.size(); ++i) {
                const auto& word = command.words[i];
                const auto span = word.span;
                const std::string_view text = source.substr(span.begin, span.end - span.begin);
                if (word.parts.empty()) {
                    expression += text;
                } else {
                    const std::string marker = "CJSH_WORD_" + std::to_string(i);
                    word_markers.emplace(marker, i);
                    expression += marker;
                }
                expression += ' ';
            }
            const auto execute_test = [&](const std::string& segment) {
                const std::string trimmed = shell_script_interpreter::detail::trim(segment);
                if (trimmed == "true") {
                    return 0;
                }
                if (trimmed == "false") {
                    return 1;
                }
                std::istringstream words(trimmed);
                std::vector<std::string> args{"[["};
                std::vector<std::optional<size_t>> source_words{std::nullopt};
                std::string token;
                while (words >> token) {
                    const auto marker = word_markers.find(token);
                    if (marker == word_markers.end()) {
                        args.push_back(std::move(token));
                        source_words.push_back(std::nullopt);
                        continue;
                    }
                    const syntax::Word& word = command.words[marker->second];
                    const std::string op = args.size() > 1 ? args.back() : std::string{};
                    if (op == "=~") {
                        std::string regex;
                        for (const auto& part : word.parts) {
                            std::string value;
                            (void)expand_value_part(part, source, false, value);
                            const bool quoted =
                                part.kind == syntax::WordPartKind::SingleQuoted ||
                                part.kind == syntax::WordPartKind::DoubleQuoted ||
                                part.kind == syntax::WordPartKind::DollarSingleQuoted ||
                                part.kind == syntax::WordPartKind::Escape;
                            for (const char ch : value) {
                                if (quoted && std::string_view("\\.^$|()[]{}*+?").find(ch) !=
                                                  std::string_view::npos) {
                                    regex += '\\';
                                }
                                regex += ch;
                            }
                        }
                        args.push_back(std::move(regex));
                    } else {
                        const bool pattern = op == "=" || op == "==" || op == "!=";
                        args.push_back(pattern ? expand_match_word(word, source, true)
                                               : expand_match_word(word, source, false));
                    }
                    source_words.push_back(marker->second);
                }
                if (parameter_expansion_failed()) {
                    return 1;
                }
                size_t left = 1;
                bool negate = false;
                if (args.size() == 5 && args[1] == "!") {
                    left = 2;
                    negate = true;
                }
                const size_t op = left + 1;
                const size_t right = left + 2;
                if (args.size() == right + 1 && source_words[right] &&
                    (args[op] == "=" || args[op] == "==" || args[op] == "!=")) {
                    const auto& right_word = command.words[*source_words[right]];
                    const std::string pattern = expand_match_word(right_word, source, true);
                    bool escaped = false;
                    bool active_pattern = false;
                    for (size_t i = 0; i < pattern.size(); ++i) {
                        if (escaped) {
                            escaped = false;
                        } else if (pattern[i] == '\\') {
                            escaped = true;
                        } else if (std::string_view("*?[").find(pattern[i]) !=
                                       std::string_view::npos ||
                                   (config::extglob_enabled && i + 1 < pattern.size() &&
                                    pattern[i + 1] == '(' &&
                                    std::string_view("?*+@!").find(pattern[i]) !=
                                        std::string_view::npos)) {
                            active_pattern = true;
                            break;
                        }
                    }
                    bool matched = active_pattern
                                       ? pattern_matcher.matches_pattern(args[left], pattern)
                                       : args[left] == expand_match_word(right_word, source, false);
                    if (args[op] == "!=" || negate) {
                        matched = !matched;
                    }
                    return matched ? 0 : 1;
                }
                args.emplace_back("]]");
                return runtime_commands::execute_runtime_command(args, shell.get());
            };
            return conditional_evaluator::evaluate_logical_condition(expression, execute_test);
        }
        case syntax::CommandKind::ArithmeticFor: {
            const syntax::Span span = command.arithmetic;
            std::array<std::string, 3> parts;
            if (span.end - span.begin < 4 ||
                !split_arithmetic_for(source.substr(span.begin + 2, span.end - span.begin - 4),
                                      parts)) {
                print_error({ErrorType::SYNTAX_ERROR,
                             "for",
                             "invalid C-style loop header; expected ((init; condition; update))",
                             {}});
                return 2;
            }
            // An empty expression is true. A failed evaluation ends the loop with status 1.
            const auto evaluate = [&](const std::string& expression, long long& value) {
                if (expression.find_first_not_of(" \t\n") == std::string::npos) {
                    value = 1;
                    return true;
                }
                try {
                    value = evaluate_arithmetic_expression(expression);
                    return true;
                } catch (const std::exception& e) {
                    print_error(
                        {ErrorType::RUNTIME_ERROR,
                         "for",
                         std::string("failed to evaluate arithmetic expression: ") + e.what(),
                         {}});
                    return false;
                }
            };
            LoopScope loop_scope(*this);
            long long value = 0;
            if (!evaluate(parts[0], value)) {
                return 1;
            }
            int status = 0;
            for (;;) {
                if (auto signal =
                        shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                if (!evaluate(parts[1], value)) {
                    return 1;
                }
                if (value == 0) {
                    return status;
                }
                status = run(command.lists.front());
                if (loop_ends(status)) {
                    return status;
                }
                if (!evaluate(parts[2], value)) {
                    return 1;
                }
            }
        }
        default:
            return 1;
    }
} catch (const std::runtime_error& error) {
    const auto text = source.substr(command.span.begin, command.span.end - command.span.begin);
    return handle_runtime_exception(std::string(text), error, line + 1);
}

namespace {

bool scalar_special_parameter(std::string_view name) {
    return name == "*" || name == "$" || name == "!" || name == "-";
}

// True for the name of a parameter that a plain $name or ${name} reads directly.
bool is_plain_parameter(std::string_view name) {
    if (name.empty()) {
        return false;
    }
    if (std::all_of(name.begin(), name.end(),
                    [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; })) {
        return true;
    }
    if (name == "?" || name == "#" || scalar_special_parameter(name)) {
        return true;
    }
    return is_valid_identifier(std::string(name));
}

std::string_view parameter_name(std::string_view text) {
    const bool braced = text.size() > 2 && text[1] == '{';
    return braced ? text.substr(2, text.size() - 3) : text.substr(1);
}

std::string_view tilde_prefix(const syntax::Word& word, std::string_view source) {
    if (word.parts.empty() || word.parts.front().kind != syntax::WordPartKind::Literal) {
        return {};
    }
    const syntax::Span span = word.parts.front().span;
    const std::string_view text = source.substr(span.begin, span.end - span.begin);
    if (text.empty() || text.front() != '~') {
        return {};
    }
    return text.substr(0, std::min(text.find('/'), text.size()));
}

std::optional<std::string> tilde_home(std::string_view prefix) {
    if (prefix == "~") {
        if (cjsh_env::shell_variable_is_set("HOME")) {
            return cjsh_env::get_shell_variable_value("HOME");
        }
        const auto& home = cjsh_filesystem::g_user_home_path();
        return home.empty() ? std::nullopt : std::optional<std::string>(home.string());
    }
    if (prefix.size() > 1) {
        if (const passwd* entry = getpwnam(std::string(prefix.substr(1)).c_str())) {
            return entry->pw_dir;
        }
    }
    return std::nullopt;
}

// A native ${name[@]}, ${name[*]}, ${!name[@]}, or ${!name[*]}: one value for each
// element or key.
struct ArrayFields {
    std::string name;
    bool keys = false;
    bool star = false;
    std::string_view operation;
};

std::optional<ArrayFields> array_fields(std::string_view text) {
    if (config::is_posix_mode() || text.substr(0, 2) != "${") {
        return std::nullopt;
    }
    std::string_view expr = parameter_name(text);
    const bool keys = !expr.empty() && expr.front() == '!';
    if (keys) {
        expr.remove_prefix(1);
    }
    const size_t bracket = expr.find('[');
    if (bracket == std::string_view::npos ||
        (expr.substr(bracket, 3) != "[@]" && expr.substr(bracket, 3) != "[*]")) {
        return std::nullopt;
    }
    const auto operation = expr.substr(bracket + 3);
    const auto symbol = operation.substr(operation.substr(0, 1) == ":" ? 1 : 0, 1);
    if (!operation.empty() && (keys || (symbol != "+" && symbol != "-"))) {
        return std::nullopt;
    }
    const std::string name(expr.substr(0, bracket));
    if (!is_valid_identifier(name)) {
        return std::nullopt;
    }
    return ArrayFields{name, keys, expr[bracket + 1] == '*', operation};
}

size_t parameter_operator_offset(std::string_view text) {
    const auto expr = parameter_name(text);
    const size_t posix = posix_parameter_name_end(expr);
    if (posix != std::string_view::npos || config::is_posix_mode()) {
        return posix;
    }
    if (auto array = array_fields(text); array && !array->operation.empty()) {
        return expr.size() - array->operation.size();
    }
    const size_t end = expr.find_first_of(":/^,");
    if (end != std::string_view::npos &&
        (is_plain_parameter(expr.substr(0, end)) || expr.substr(0, end) == "@")) {
        return end;
    }
    return std::string_view::npos;
}

// A scalar operator reads the parameter and evaluates its operand only when selected.
bool scalar_operator(std::string_view text) {
    if (text.substr(0, 2) != "${") {
        return false;
    }
    const auto expr = parameter_name(text);
    const size_t end = parameter_operator_offset(text);
    return end != std::string_view::npos && (end < expr.size() || (expr.front() == '#' && end > 1));
}

// Locate the subscript before evaluating it. Its value can contain operator characters.
std::optional<syntax::Span> parameter_subscript(const syntax::WordPart& part,
                                                std::string_view source) {
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    if (config::is_posix_mode() || text.substr(0, 2) != "${") {
        return std::nullopt;
    }
    auto expr = parameter_name(text);
    if (!expr.empty() && (expr.front() == '#' || expr.front() == '!')) {
        expr.remove_prefix(1);
    }
    const size_t open = expr.find('[');
    if (open == std::string_view::npos || !is_valid_identifier(std::string(expr.substr(0, open)))) {
        return std::nullopt;
    }
    const size_t begin = static_cast<size_t>(expr.data() - source.data()) + open + 1;
    auto child = part.parts.begin();
    int depth = 1;
    for (size_t pos = begin; pos < part.span.end - 1; ++pos) {
        if (child != part.parts.end() && pos == child->span.begin) {
            pos = child->span.end - 1;
            ++child;
        } else if (source[pos] == '\\') {
            ++pos;
        } else if (source[pos] == '[') {
            ++depth;
        } else if (source[pos] == ']' && --depth == 0) {
            return syntax::Span{begin, pos};
        }
    }
    return std::nullopt;
}

// True when expand_value_part can expand the part, without side effects.
bool value_part_supported(const syntax::WordPart& part, std::string_view source, bool quoted) {
    switch (part.kind) {
        case syntax::WordPartKind::Literal:
        case syntax::WordPartKind::Escape:
        case syntax::WordPartKind::SingleQuoted:
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote:
            return true;
        case syntax::WordPartKind::Arithmetic:
            return std::all_of(part.parts.begin(), part.parts.end(), [&](const auto& child) {
                return child.kind != syntax::WordPartKind::SingleQuoted &&
                       child.kind != syntax::WordPartKind::DollarSingleQuoted &&
                       value_part_supported(child, source, true);
            });
        case syntax::WordPartKind::DollarSingleQuoted:
            return !quoted;
        case syntax::WordPartKind::DoubleQuoted:
            return std::all_of(part.parts.begin(), part.parts.end(),
                               [&](const syntax::WordPart& inner) {
                                   return value_part_supported(inner, source, true);
                               });
        case syntax::WordPartKind::Parameter:
            return std::all_of(part.parts.begin(), part.parts.end(), [&](const auto& child) {
                return value_part_supported(child, source, quoted);
            });
        default:
            return false;
    }
}

bool match_word_supported(const syntax::Word& word, std::string_view source) {
    return !word.parts.empty() && tilde_prefix(word, source).empty() &&
           std::all_of(word.parts.begin(), word.parts.end(),
                       [&](const auto& part) { return value_part_supported(part, source, false); });
}

// True for a word that is one <( ) or >( ).
bool process_substitution(const syntax::Word& word) {
    return word.parts.size() == 1 &&
           word.parts.front().kind == syntax::WordPartKind::ProcessSubstitution;
}

// A redirection target may start with a tilde prefix that ends in its first part.
bool redirect_target_supported(const syntax::Word& word, std::string_view source) {
    if (process_substitution(word)) {
        return true;
    }
    const std::string_view tilde = tilde_prefix(word, source);
    if (tilde.empty()) {
        return match_word_supported(word, source);
    }
    const syntax::Span first = word.parts.front().span;
    return (tilde.size() < first.end - first.begin || word.parts.size() == 1) &&
           std::all_of(word.parts.begin(), word.parts.end(),
                       [&](const auto& part) { return value_part_supported(part, source, false); });
}

// bash always sets these variables. cjsh does not set them yet, and before C4
// set -u did not report them in native mode.
bool is_bash_dynamic_variable(std::string_view name) {
    constexpr std::array dynamic_variables{std::string_view{"PPID"},    std::string_view{"RANDOM"},
                                           std::string_view{"LINENO"},  std::string_view{"SECONDS"},
                                           std::string_view{"UID"},     std::string_view{"EUID"},
                                           std::string_view{"BASHPID"}, std::string_view{"OPTIND"}};
    return std::any_of(dynamic_variables.begin(), dynamic_variables.end(),
                       [name](std::string_view dynamic) { return name == dynamic; });
}

// With set -u, an unset parameter is an error that ends a non-interactive shell.
void check_parameter_set(std::string_view name) {
    if (!shell->get_shell_option(ShellOption::Nounset) || name == "@" || name == "*" ||
        name.size() == 1 &&
            std::string_view("?#$!-0").find(name.front()) != std::string_view::npos) {
        return;
    }
    const bool set =
        std::all_of(name.begin(), name.end(),
                    [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; })
            ? std::stoul(std::string(name)) <= flags::get_positional_parameter_count()
            : cjsh_env::shell_variable_is_set(std::string(name));
    if (set) {
        return;
    }
    if (is_bash_dynamic_variable(name)) {
        return;
    }
    throw std::runtime_error(std::string(name) + ": parameter not set");
}

}  // namespace

bool ShellScriptInterpreter::try_expand_here_document(std::string& body) {
    if (body.find_first_of("$`\\") == std::string::npos) {
        return true;
    }
    syntax::Parser reader(body, syntax::with_runtime_extensions(syntax::current_grammar_rules()));
    syntax::Word word;
    try {
        word = reader.here_document_word();
    } catch (const syntax::SyntaxError&) {
        return false;
    }
    if (!std::all_of(word.parts.begin(), word.parts.end(),
                     [&](const auto& part) { return value_part_supported(part, body, true); })) {
        return false;
    }
    std::string expanded;
    expanded.reserve(body.size());
    for (const auto& part : word.parts) {
        if (!expand_value_part(part, body, true, expanded)) {
            break;
        }
    }
    body = std::move(expanded);
    return true;
}

std::string ShellScriptInterpreter::expand_tree_parameter(
    const syntax::WordPart& part, std::string_view source, bool quoted,
    const std::function<void(const syntax::Word&, const std::optional<std::string>&)>&
        emit_default) {
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    const auto expr = parameter_name(text);
    const auto index = parameter_subscript(part, source);
    const size_t op =
        index ? index->end + 1 - (part.span.begin + 2) : parameter_operator_offset(text);
    const size_t symbol = op < expr.size() && expr[op] == ':' ? op + 1 : op;
    const bool alternate = symbol < expr.size() && (expr[symbol] == '+' || expr[symbol] == '-');
    const auto expand_operand = [&](const std::string& operand) {
        const size_t end = part.span.end - 1;
        return expand_parameter_operand(part, source, quoted, {end - operand.size(), end},
                                        alternate ? emit_default : nullptr);
    };
    const auto expand_pattern = [&](const std::string& pattern) {
        if (op >= expr.size()) {
            return pattern;
        }
        const bool doubled = op + 1 < expr.size() && expr[op] == expr[op + 1];
        const size_t begin = part.span.begin + 2 + op + (doubled ? 2 : 1);
        return expand_parameter_operand(part, source, false, {begin, begin + pattern.size()}, {},
                                        true);
    };
    if (index) {
        std::string resolved(
            source.substr(part.span.begin + 2, index->begin - part.span.begin - 2));
        resolved += expand_parameter_operand(part, source, false, *index, {});
        resolved += ']';
        const size_t name_end = resolved.size();
        resolved += expr.substr(op);
        return expand_parameter_expression(resolved, quoted, expand_operand, name_end,
                                           expand_pattern);
    }
    if (!config::is_posix_mode() && op < expr.size() && expr[op] == ':' && !part.parts.empty() &&
        symbol < expr.size() &&
        std::string_view("-+=?").find(expr[symbol]) == std::string_view::npos) {
        const auto numbers = expand_parameter_operand(
            part, source, false, {part.span.begin + 3 + op, part.span.end - 1}, {});
        const size_t colon = numbers.find(':');
        std::string slice(expr.substr(0, op));
        slice += ": " + std::to_string(evaluate_arithmetic_expression(numbers.substr(0, colon)));
        if (colon != std::string::npos) {
            slice +=
                ":" + std::to_string(evaluate_arithmetic_expression(numbers.substr(colon + 1)));
        }
        return expand_parameter_expression(slice, quoted);
    }
    return expand_parameter_expression(std::string(expr), quoted, expand_operand, 1,
                                       expand_pattern);
}

std::string ShellScriptInterpreter::expand_parameter_operand(
    const syntax::WordPart& part, std::string_view source, bool quoted, syntax::Span span,
    const std::function<void(const syntax::Word&, const std::optional<std::string>&)>& emit_default,
    bool pattern) {
    const size_t begin = span.begin;
    const size_t end = span.end;
    syntax::Word word;
    word.span = {begin, end};
    size_t pos = begin;
    auto child = std::find_if(part.parts.begin(), part.parts.end(),
                              [&](const auto& item) { return item.span.begin >= begin; });
    while (pos < end) {
        if (child != part.parts.end() && child->span.begin == pos) {
            if (child->span.end > end) {
                throw std::runtime_error("invalid parameter operand");
            }
            word.parts.push_back(*child);
            if (quoted && child->kind == syntax::WordPartKind::SingleQuoted) {
                word.parts.back().kind = syntax::WordPartKind::Literal;
            }
            pos = child->span.end;
            ++child;
            continue;
        }
        const size_t limit = child == part.parts.end() ? end : std::min(end, child->span.begin);
        const size_t start = pos++;
        syntax::WordPart segment;
        if (source[start] == '\\' && pos < limit &&
            (!quoted ||
             std::string_view("$\x60\"\\}\n").find(source[pos]) != std::string_view::npos)) {
            segment.kind = syntax::WordPartKind::Escape;
            ++pos;
        } else {
            while (pos < limit && source[pos] != '\\') {
                ++pos;
            }
        }
        segment.span = {start, pos};
        word.parts.push_back(std::move(segment));
    }
    std::optional<std::string> home;
    if (!quoted && !word.parts.empty()) {
        const auto tilde = tilde_prefix(word, source);
        auto& first = word.parts.front().span;
        if (!tilde.empty() && (begin + tilde.size() < first.end || word.parts.size() == 1)) {
            home = tilde_home(tilde);
            if (home) {
                first.begin += tilde.size();
            }
        }
    }
    if (pattern) {
        return home.value_or("") + expand_match_word(word, source, true);
    }
    if (emit_default) {
        emit_default(word, home);
        return {};
    }
    std::string result = home.value_or("");
    for (const auto& item : word.parts) {
        (void)expand_value_part(item, source, quoted, result);
    }
    return result;
}

bool ShellScriptInterpreter::expand_value_part(const syntax::WordPart& part,
                                               std::string_view source, bool quoted,
                                               std::string& out) {
    if (&part == skipped_part_) {
        return true;
    }
    const std::string_view text = source.substr(part.span.begin, part.span.end - part.span.begin);
    switch (part.kind) {
        case syntax::WordPartKind::Literal:
            out.append(text);
            return true;
        case syntax::WordPartKind::Escape:
            if (text.size() == 2 && text[1] != '\n') {
                out += text[1];
            }
            return true;
        case syntax::WordPartKind::SingleQuoted:
            out.append(text.substr(1, text.size() - 2));
            return true;
        case syntax::WordPartKind::DollarSingleQuoted: {
            size_t end = 0;
            std::string serialized;
            if (quoted || !decode_dollar_single_quote(source, part.span.begin, end, serialized) ||
                end != part.span.end) {
                return false;
            }
            // The decoder writes the value as one single-quoted string.
            for (size_t i = 1; i + 1 < serialized.size(); ++i) {
                if (serialized.compare(i, 4, "'\\''") == 0) {
                    out += '\'';
                    i += 3;
                } else {
                    out += serialized[i];
                }
            }
            return true;
        }
        case syntax::WordPartKind::DoubleQuoted: {
            // The text between the expansions keeps each backslash that does not
            // quote $, `, ", \, or a newline.
            size_t pos = part.span.begin + 1;
            const size_t end = part.span.end - 1;
            size_t next_part = 0;
            while (pos < end) {
                if (next_part < part.parts.size() && part.parts[next_part].span.begin == pos) {
                    if (!expand_value_part(part.parts[next_part], source, true, out)) {
                        return false;
                    }
                    pos = part.parts[next_part++].span.end;
                    continue;
                }
                const char ch = source[pos];
                if (ch == '\\' && pos + 1 < end &&
                    std::string_view("$`\"\\\n").find(source[pos + 1]) != std::string_view::npos) {
                    if (source[pos + 1] != '\n') {
                        out += source[pos + 1];
                    }
                    pos += 2;
                    continue;
                }
                out += ch;
                ++pos;
            }
            return true;
        }
        case syntax::WordPartKind::Parameter: {
            const bool braced = text.size() > 2 && text[1] == '{';
            const std::string_view name = braced ? text.substr(2, text.size() - 3) : text.substr(1);
            if (braced && (!is_plain_parameter(name) || !part.parts.empty())) {
                out += expand_tree_parameter(part, source, quoted);
                return !parameter_expansion_failed();
            }
            if (scalar_special_parameter(name)) {
                out += parameter_utils::get_special_parameter_value(std::string(name), shell.get());
                return true;
            }
            check_parameter_set(name);
            out += is_bash_dynamic_variable(name)
                       ? cjsh_env::get_shell_variable_value(std::string(name))
                       : expand_parameter_expression(std::string(name), quoted);
            return !parameter_expansion_failed();
        }
        case syntax::WordPartKind::Arithmetic: {
            // The grammar permits a line continuation between either pair of parentheses.
            size_t pos = source.find('(', source.find('(', part.span.begin) + 1) + 1;
            const size_t end = source.rfind(')', part.span.end - 2);
            const size_t begin = pos;
            std::string expression;
            for (const auto& child : part.parts) {
                expression += render(source, pos, child.span.begin, {});
                if (!expand_value_part(child, source, true, expression)) {
                    return false;
                }
                pos = child.span.end;
            }
            expression += render(source, pos, end, {});
            try {
                out += std::to_string(evaluate_arithmetic_expression(expression));
            } catch (const std::runtime_error& error) {
                throw std::runtime_error(std::string(error.what()) + " while evaluating $((" +
                                         render(source, begin, end, {}) + "))");
            }
            return true;
        }
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote: {
            const auto run = [this](const std::string& body) {
                return shell->get_shell_option(ShellOption::Errtrace) ? shell->execute(body)
                                                                      : execute_source(body);
            };
            auto capture = CommandSubstitutionEvaluator::create_command_executor(run);
            const auto [value, status] = capture(
                part.kind == syntax::WordPartKind::Backquote
                    ? part.unescaped_text
                    : std::string(text.substr(0, text.size() - 1).substr(text.find('(') + 1)));
            check_expansion_signals();
            last_substitution_exit_status = status;
            pending_assignment_exit_status = status;
            out += value;
            return true;
        }
        default:
            return false;
    }
}

std::string ShellScriptInterpreter::expand_match_word(const syntax::Word& word,
                                                      std::string_view source, bool pattern) {
    std::string result;
    const auto append = [&](const std::string& value, bool quoted) {
        for (const char ch : value) {
            if (pattern && quoted &&
                (std::string_view("*?[]\\").find(ch) != std::string_view::npos ||
                 (config::extglob_enabled &&
                  std::string_view("+@!()|").find(ch) != std::string_view::npos))) {
                result += '\\';
            }
            result += ch;
        }
    };
    std::function<void(const syntax::WordPart&)> append_part;
    append_part = [&](const syntax::WordPart& part) {
        if (part.kind == syntax::WordPartKind::ExtendedGlob) {
            result += '(';
            size_t pos = part.span.begin + 1;
            for (const auto& child : part.parts) {
                result.append(source.substr(pos, child.span.begin - pos));
                append_part(child);
                pos = child.span.end;
            }
            result.append(source.substr(pos, part.span.end - pos - 1));
            result += ')';
            return;
        }
        std::string value;
        const std::string_view text =
            source.substr(part.span.begin, part.span.end - part.span.begin);
        if (pattern && part.kind == syntax::WordPartKind::Parameter && scalar_operator(text)) {
            value = expand_tree_parameter(
                part, source, false,
                [&](const syntax::Word& operand, const std::optional<std::string>& home) {
                    if (home) {
                        append(*home, true);
                    }
                    result += expand_match_word(operand, source, true);
                });
        } else {
            (void)expand_value_part(part, source, false, value);
        }
        const bool quoted = part.kind == syntax::WordPartKind::SingleQuoted ||
                            part.kind == syntax::WordPartKind::DoubleQuoted ||
                            part.kind == syntax::WordPartKind::DollarSingleQuoted ||
                            part.kind == syntax::WordPartKind::Escape;
        append(value, quoted);
    };
    for (const auto& part : word.parts) {
        append_part(part);
    }
    return result;
}

bool ShellScriptInterpreter::expand_word_value(const syntax::Word& word, std::string_view source,
                                               size_t begin, std::string& out) {
    // An assignment value expands a tilde prefix at its start and after each
    // unquoted colon (POSIX, bash 5.3, dash). The prefix ends at / or :.
    const size_t value_start = out.size();
    const auto append_literal = [&](std::string_view text, bool last_part) {
        for (size_t i = 0; i < text.size();) {
            const bool after_colon =
                i > 0 ? text[i - 1] == ':' : out.size() > value_start && out.back() == ':';
            if (text[i] == '~' && (out.size() == value_start || after_colon)) {
                const size_t stop = text.find_first_of("/:", i);
                const size_t end = stop == std::string_view::npos ? text.size() : stop;
                const auto home = stop != std::string_view::npos || last_part
                                      ? tilde_home(text.substr(i, end - i))
                                      : std::nullopt;
                if (home) {
                    out += *home;
                    i = end;
                    continue;
                }
            }
            out += text[i++];
        }
    };
    for (size_t index = 0; index < word.parts.size(); ++index) {
        const syntax::WordPart& part = word.parts[index];
        const bool last_part = index + 1 == word.parts.size();
        if (part.span.end <= begin) {
            continue;
        }
        if (part.span.begin < begin) {
            // Only a literal holds the name and = of an assignment.
            if (part.kind != syntax::WordPartKind::Literal) {
                return false;
            }
            append_literal(source.substr(begin, part.span.end - begin), last_part);
            continue;
        }
        if (part.kind == syntax::WordPartKind::Literal) {
            append_literal(source.substr(part.span.begin, part.span.end - part.span.begin),
                           last_part);
            continue;
        }
        if (!expand_value_part(part, source, false, out)) {
            return false;
        }
    }
    return true;
}

std::optional<int> ShellScriptInterpreter::try_tree_assignments(const syntax::Command& command,
                                                                std::string_view source,
                                                                bool redirections_applied) try {
    if (command.kind != syntax::CommandKind::Simple || command.assignments.empty() ||
        !command.words.empty() || (!command.redirections.empty() && !redirections_applied)) {
        return std::nullopt;
    }
    const auto& parts = command.assignments.front().parts;
    if (!config::is_posix_mode() && command.assignments.size() == 1 && parts.size() == 2 &&
        parts.front().kind == syntax::WordPartKind::Literal &&
        parts.back().kind == syntax::WordPartKind::ArrayLiteral) {
        const auto prefix = parts.front().span;
        const auto target = source.substr(prefix.begin, prefix.end - prefix.begin);
        if (target.empty() || target.back() != '=') {
            return std::nullopt;
        }
        bool append = false;
        const auto name =
            normalize_assignment_target(std::string(target.substr(0, target.size() - 1)), append);
        const auto& elements = parts.back().elements;
        if (!is_valid_identifier(name) ||
            !std::all_of(elements.begin(), elements.end(), [&](const auto& element) {
                return word_fields_supported(element, source);
            })) {
            return std::nullopt;
        }
        last_substitution_exit_status.reset();
        pending_assignment_exit_status.reset();
        std::vector<std::string> values;
        for (const auto& element : elements) {
            for (auto& field : expand_word_fields(element, source)) {
                values.push_back(std::move(field));
            }
        }
        check_expansion_signals();
        return set_last_status(assign_array_values(name, values, append));
    }
    for (const auto& word : command.assignments) {
        for (const auto& part : word.parts) {
            if (!value_part_supported(part, source, false)) {
                return std::nullopt;
            }
        }
    }
    std::vector<std::string> assignments;
    std::vector<bool> append_targets;
    std::vector<bool> dynamic_targets;
    bool extended_target = false;
    for (const auto& word : command.assignments) {
        const auto literal = source.substr(word.span.begin, word.span.end - word.span.begin);
        const size_t equals = literal.find('=');
        if (equals == std::string_view::npos || !equals) {
            return std::nullopt;
        }
        const auto has_dynamic_target_part = [&](const auto& self,
                                                 const syntax::WordPart& part) -> bool {
            switch (part.kind) {
                case syntax::WordPartKind::Parameter:
                case syntax::WordPartKind::Arithmetic:
                case syntax::WordPartKind::CommandSubstitution:
                case syntax::WordPartKind::Backquote:
                case syntax::WordPartKind::ProcessSubstitution:
                    return true;
                default:
                    return std::any_of(part.parts.begin(), part.parts.end(),
                                       [&](const auto& nested) { return self(self, nested); });
            }
        };
        const size_t equals_offset = word.span.begin + equals;
        const bool dynamic_target =
            std::any_of(word.parts.begin(), word.parts.end(), [&](const auto& part) {
                return part.span.begin < equals_offset &&
                       has_dynamic_target_part(has_dynamic_target_part, part);
            });
        std::string target(literal.substr(0, equals));
        bool append = false;
        target = normalize_assignment_target(std::move(target), append);
        const std::string base_name = assignment_target_base_name(target);
        if (!is_valid_identifier(base_name)) {
            return std::nullopt;
        }
        extended_target = extended_target || append || target.find('[') != std::string::npos;
        assignments.emplace_back(literal.substr(0, equals + 1));
        append_targets.push_back(append);
        dynamic_targets.push_back(dynamic_target);
    }
    // The status of the last command substitution becomes the status of the command.
    last_substitution_exit_status.reset();
    pending_assignment_exit_status.reset();
    // name="$name..." appends the rest of the value. A long value then grows in place.
    if (assignments.size() == 1 && !extended_target) {
        const syntax::Word& word = command.assignments.front();
        const std::string name = assignments.front().substr(0, assignments.front().size() - 1);
        const size_t value_begin = word.span.begin + assignments.front().size();
        const syntax::WordPart* first = nullptr;
        for (const auto& part : word.parts) {
            if (part.span.end > value_begin) {
                first = &part;
                break;
            }
        }
        if (first != nullptr && first->span.begin == value_begin &&
            first->kind == syntax::WordPartKind::DoubleQuoted && !first->parts.empty() &&
            first->parts.front().span.begin == first->span.begin + 1) {
            first = &first->parts.front();
        }
        const std::string_view first_text =
            first == nullptr
                ? std::string_view()
                : source.substr(first->span.begin, first->span.end - first->span.begin);
        if (first != nullptr && first->kind == syntax::WordPartKind::Parameter &&
            first->span.begin <= value_begin + 1 &&
            (first_text == "$" + name || first_text == "${" + name + "}") &&
            !readonly_manager_is(name)) {
            // The parameter that the append keeps is still checked for set -u.
            check_parameter_set(name);
            std::string suffix;
            // An expansion error throws, so a guard clears the skipped part.
            struct SkipScope {
                const syntax::WordPart*& part;
                ~SkipScope() {
                    part = nullptr;
                }
            } skip_scope{skipped_part_};
            skipped_part_ = first;
            const bool expanded = expand_word_value(word, source, value_begin, suffix);
            if (!expanded || parameter_expansion_failed()) {
                return set_last_status(1);
            }
            // A child that SIGINT ended can make this shell end by SIGINT too.
            if (auto signal =
                    shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                return set_last_status(*signal);
            }
            if (!variable_manager.append_to_variable(name, suffix)) {
                return set_last_status(1);
            }
            const int status =
                pending_assignment_exit_status.value_or(last_substitution_exit_status.value_or(0));
            last_substitution_exit_status.reset();
            pending_assignment_exit_status.reset();
            return set_last_status(status);
        }
    }
    // Each assignment expands and takes effect before the next one, as POSIX and
    // bash 5.3 do: x=a y=$x sets y to a.
    std::optional<int> substitution_status;
    for (size_t i = 0; i < assignments.size(); ++i) {
        const syntax::Word& word = command.assignments[i];
        const std::string target = assignments[i].substr(0, assignments[i].size() - 1);
        bool append = append_targets[i];
        std::string expanded_target = target;
        if (dynamic_targets[i]) {
            syntax::Word target_word = word;
            const size_t end = word.span.begin + assignments[i].size() - 1;
            target_word.span.end = end;
            target_word.parts.erase(
                std::remove_if(target_word.parts.begin(), target_word.parts.end(),
                               [end](const auto& part) { return part.span.begin >= end; }),
                target_word.parts.end());
            if (!target_word.parts.empty() && target_word.parts.back().span.end > end) {
                target_word.parts.back().span.end = end;
            }
            expanded_target.clear();
            if (!expand_word_value(target_word, source, target_word.span.begin, expanded_target) ||
                parameter_expansion_failed()) {
                return set_last_status(1);
            }
        }
        const std::string normalized_target = normalize_assignment_target(expanded_target, append);
        const std::string name = assignment_target_base_name(normalized_target);
        if (!expand_word_value(word, source, word.span.begin + assignments[i].size(),
                               assignments[i]) ||
            parameter_expansion_failed()) {
            return set_last_status(1);
        }
        if (auto signal = shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
            return set_last_status(*signal);
        }
        if (pending_assignment_exit_status) {
            substitution_status = pending_assignment_exit_status;
        }
        if (config::is_posix_mode() &&
            (append || normalized_target.find('[') != std::string::npos)) {
            print_error({ErrorType::SYNTAX_ERROR,
                         "assignment",
                         append ? "[POSIX006] += assignments are disabled in POSIX mode"
                                : "[POSIX005] Arrays are disabled in POSIX mode",
                         {}});
            return set_last_status(cjsh_env::posix_error_exit(2));
        }
        // A readonly target reports its error and ends the command.
        if (readonly_manager_is(name)) {
            return set_last_status(handle_env_assignment({assignments[i]}));
        }
        if (!variable_manager.assign_variable(
                normalized_target, assignments[i].substr(assignments[i].find('=') + 1), append)) {
            return set_last_status(handle_env_assignment({assignments[i]}));
        }
    }
    return set_last_status(substitution_status.value_or(0));
} catch (const std::runtime_error& error) {
    // The expansion stops at a signal or an expansion error with an exception.
    const auto text = source.substr(command.span.begin, command.span.end - command.span.begin);
    return set_last_status(handle_runtime_exception(std::string(text), error, current_line_number));
}

namespace {

constexpr char kQuoteMarker = '\x1F';  // the pattern quotes the next character

// Builds the fields of one word. pattern holds the text with the quote marker
// before each quoted character, for pathname expansion.
class FieldBuilder {
   public:
    struct Field {
        std::string text;
        std::string pattern;
        bool glob = false;  // an unquoted character can match file names
    };

    explicit FieldBuilder(std::string ifs) : ifs_(std::move(ifs)) {
    }

    void quoted(std::string_view text) {
        started_ = true;
        pending_ = false;
        for (const char ch : text) {
            field_.text += ch;
            field_.pattern += kQuoteMarker;
            field_.pattern += ch;
        }
    }

    // Unquoted source text. It gets no field splitting.
    void literal(std::string_view text) {
        if (text.empty()) {
            return;
        }
        started_ = true;
        pending_ = false;
        unquoted(text);
    }

    // The result of an unquoted expansion. IFS splits it into fields. Each
    // non-whitespace IFS character and the IFS whitespace next to it end one field.
    void expansion(std::string_view text) {
        for (const char ch : text) {
            if (ifs_.find(ch) == std::string::npos) {
                started_ = true;
                pending_ = false;
                unquoted(std::string_view(&ch, 1));
            } else if (ch == ' ' || ch == '\t' || ch == '\n') {
                if (started_) {
                    finish();
                    pending_ = true;
                }
            } else {
                if (started_ || !pending_) {
                    finish();
                }
                pending_ = false;
            }
        }
    }

    void mark_started() {
        started_ = true;
    }

    // The field has a pattern that the wildcard matcher reads, such as @(a|b).
    void mark_glob() {
        field_.glob = true;
    }

    // End the field, as between the parameters of $@.
    void field_break() {
        if (started_) {
            finish();
        }
        pending_ = false;
    }

    std::vector<Field> done() {
        if (started_) {
            finish();
        }
        return std::move(fields_);
    }

   private:
    void unquoted(std::string_view text) {
        field_.text.append(text);
        for (const char ch : text) {
            // A quote marker in the data must not quote the next character.
            if (ch == kQuoteMarker) {
                field_.pattern += kQuoteMarker;
            }
            field_.pattern += ch;
            field_.glob = field_.glob || ch == '*' || ch == '?' || ch == '[';
        }
    }

    void finish() {
        fields_.push_back(std::move(field_));
        field_ = {};
        started_ = false;
    }

    std::string ifs_;
    std::vector<Field> fields_;
    Field field_;
    bool started_ = false;  // the field exists, also when it is empty
    bool pending_ = false;  // IFS whitespace ended the last field
};

// True for a parameter that the field expansion reads by name.
bool is_field_parameter(std::string_view name) {
    return is_plain_parameter(name) || name == "@";
}

// The tilde prefix of a word: ~ or ~name up to the first slash, when the first
// part starts with it. Empty when the word has none.

bool field_part_supported(const syntax::WordPart& part, std::string_view source, bool quoted) {
    const std::string_view text = source.substr(part.span.begin, part.span.end - part.span.begin);
    switch (part.kind) {
        case syntax::WordPartKind::Literal:
            return true;
        case syntax::WordPartKind::Escape:
        case syntax::WordPartKind::SingleQuoted:
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote:
            return true;
        case syntax::WordPartKind::Arithmetic:
            return value_part_supported(part, source, quoted);
        case syntax::WordPartKind::DollarSingleQuoted:
            return !quoted;
        case syntax::WordPartKind::ProcessSubstitution:
            return !quoted;
        case syntax::WordPartKind::ExtendedGlob:
            return config::extglob_enabled && !quoted &&
                   std::all_of(part.parts.begin(), part.parts.end(),
                               [&](const syntax::WordPart& inner) {
                                   return field_part_supported(inner, source, false);
                               });
        case syntax::WordPartKind::DoubleQuoted:
            return std::all_of(part.parts.begin(), part.parts.end(),
                               [&](const syntax::WordPart& inner) {
                                   return field_part_supported(inner, source, true);
                               });
        case syntax::WordPartKind::Parameter:
            return value_part_supported(part, source, quoted);
        default:
            return false;
    }
}

bool literal_brace_word(const syntax::Word& word, std::string_view source) {
    if (config::is_posix_mode() || word.parts.empty()) {
        return false;
    }
    const auto text = source.substr(word.span.begin, word.span.end - word.span.begin);
    if (text.empty() || text.front() == '~' || text.find(kQuoteMarker) != std::string_view::npos) {
        return false;
    }
    bool has_brace = false;
    for (const auto& part : word.parts) {
        const auto part_text = source.substr(part.span.begin, part.span.end - part.span.begin);
        if (part.kind == syntax::WordPartKind::Literal) {
            has_brace = has_brace || part_text.find('{') != std::string_view::npos;
        } else if (part.kind == syntax::WordPartKind::Escape && part_text.size() == 2 &&
                   (part_text[1] == '{' || part_text[1] == '}')) {
            has_brace = true;
        } else {
            return false;
        }
    }
    return has_brace;
}

bool mixed_brace_word(const syntax::Word& word, std::string_view source) {
    if (config::is_posix_mode() || word.parts.empty() || source[word.span.begin] == '~') {
        return false;
    }
    bool has_brace = false;
    bool has_expansion = false;
    for (const auto& part : word.parts) {
        const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
        if (part.kind == syntax::WordPartKind::Literal) {
            has_brace = has_brace || text.find('{') != std::string_view::npos;
            continue;
        }
        if (part.kind == syntax::WordPartKind::Parameter ||
            part.kind == syntax::WordPartKind::CommandSubstitution ||
            part.kind == syntax::WordPartKind::Arithmetic) {
            has_expansion = true;
            continue;
        }
        return false;
    }
    return has_brace && has_expansion;
}

bool word_fields_supported(const syntax::Word& word, std::string_view source) {
    if (literal_brace_word(word, source)) {
        return true;
    }
    const std::string_view tilde = tilde_prefix(word, source);
    if (!tilde.empty()) {
        // A tilde prefix must end in the first part, and name a login or HOME.
        const syntax::Span span = word.parts.front().span;
        const bool ends_in_part = tilde.size() < span.end - span.begin || word.parts.size() == 1;
        const bool name_ok =
            std::all_of(tilde.begin() + 1, tilde.end(),
                        [](char ch) {
                            return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' ||
                                   ch == '.' || ch == '-';
                        }) &&
            tilde != "~-";
        if (!ends_in_part || !name_ok) {
            return false;
        }
    }
    return std::all_of(word.parts.begin(), word.parts.end(), [&](const syntax::WordPart& part) {
        return field_part_supported(part, source, false);
    });
}

// The text of a field as one single-quoted shell word.
std::string single_quoted(std::string_view text) {
    std::string out = "'";
    for (const char ch : text) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out += ch;
        }
    }
    out += '\'';
    return out;
}

bool command_wrapper(std::string_view name) {
    return name == "command" || name == "builtin" || name == "exec";
}

bool declaration_utility(std::string_view name) {
    return name == "export" || name == "local" || name == "declare" || name == "typeset" ||
           name == "readonly";
}

// Return the length of an unquoted scalar assignment prefix.
size_t assignment_prefix(const syntax::Word& word, std::string_view source) {
    if (word.parts.empty() || word.parts.front().kind != syntax::WordPartKind::Literal) {
        return 0;
    }
    const auto first = word.parts.front().span;
    const auto literal = source.substr(first.begin, first.end - first.begin);
    const size_t equals = literal.find('=');
    if (equals == std::string_view::npos ||
        !is_valid_identifier(std::string(literal.substr(0, equals)))) {
        return 0;
    }
    return equals + 1;
}

// Return the length of the prefix of a native declaration operand: a name, an
// optional [subscript], an optional +, and =. bash assigns such an operand without
// field splitting. POSIX mode reads only name=.
size_t operand_prefix(const syntax::Word& word, std::string_view source) {
    if (config::is_posix_mode()) {
        return assignment_prefix(word, source);
    }
    const auto text = source.substr(word.span.begin, word.span.end - word.span.begin);
    size_t i = 0;
    while (i < text.size() &&
           (std::isalnum(static_cast<unsigned char>(text[i])) != 0 || text[i] == '_')) {
        ++i;
    }
    if (i == 0 || std::isdigit(static_cast<unsigned char>(text[0])) != 0) {
        return 0;
    }
    if (i < text.size() && text[i] == '[') {
        int depth = 0;
        for (; i < text.size(); ++i) {
            if (text[i] == '[') {
                ++depth;
            } else if (text[i] == ']' && --depth == 0) {
                break;
            }
        }
        if (i++ == text.size()) {
            return 0;
        }
    }
    if (i < text.size() && text[i] == '+') {
        ++i;
    }
    return i < text.size() && text[i] == '=' ? i + 1 : 0;
}

// The ( words ) of a declaration operand such as name=(a b), or null.
const syntax::WordPart* array_operand(const syntax::Word& word, size_t prefix) {
    if (word.parts.size() != 2 || word.parts.front().kind != syntax::WordPartKind::Literal ||
        word.parts.front().span.end != word.span.begin + prefix ||
        word.parts.back().kind != syntax::WordPartKind::ArrayLiteral) {
        return nullptr;
    }
    return &word.parts.back();
}

// True for a declaration operand such as $0 or $1=value. The declaration gets the
// text, and reports that a special parameter is readonly.
bool special_parameter_operand(const syntax::Word& word, std::string_view source) {
    const auto& first = word.parts.front();
    if (first.kind != syntax::WordPartKind::Parameter || first.span.end - first.span.begin != 2 ||
        std::string_view("0123456789?$#*@!").find(source[first.span.begin + 1]) ==
            std::string_view::npos) {
        return false;
    }
    return word.parts.size() == 1 || (word.parts[1].kind == syntax::WordPartKind::Literal &&
                                      source[word.parts[1].span.begin] == '=');
}

}  // namespace

std::vector<std::string> ShellScriptInterpreter::expand_word_fields(const syntax::Word& word,
                                                                    std::string_view source) {
    if (mixed_brace_word(word, source)) {
        ExpansionEngine brace_engine(shell.get());
        const std::string text(source.substr(word.span.begin, word.span.end - word.span.begin));
        std::vector<std::string> expanded;
        for (const auto& alternative : brace_engine.expand_braces(text)) {
            if (alternative == text) {
                break;
            }
            const auto scan = syntax::Parser::scan(
                alternative, syntax::with_runtime_extensions(syntax::current_grammar_rules()));
            if (scan.tokens.size() != 1 ||
                scan.tokens.front().kind != syntax::ScanTokenKind::Word) {
                return {text};
            }
            auto fields = expand_word_fields(scan.tokens.front().word, alternative);
            expanded.insert(expanded.end(), std::make_move_iterator(fields.begin()),
                            std::make_move_iterator(fields.end()));
        }
        if (!expanded.empty()) {
            return expanded;
        }
    }
    const std::string ifs = cjsh_env::shell_variable_is_set("IFS")
                                ? cjsh_env::get_shell_variable_value("IFS")
                                : std::string(" \t\n");
    FieldBuilder fields(ifs);
    const auto positional = [] { return flags::get_positional_parameters(); };
    // The elements or keys of an array. A set scalar is element 0.
    const auto array_values = [this](const ArrayFields& array) {
        std::vector<std::string> values;
        auto entries = variable_manager.get_array_entries(array.name);
        if (entries.empty() && !variable_manager.is_indexed_array(array.name) &&
            !variable_manager.is_associative_array(array.name) &&
            variable_manager.variable_is_set(array.name)) {
            entries.emplace_back("0", variable_manager.get_variable_value(array.name));
        }
        values.reserve(entries.size());
        for (auto& [key, value] : entries) {
            values.push_back(std::move(array.keys ? key : value));
        }
        return values;
    };
    const auto joined = [&](const std::vector<std::string>& values) {
        std::string out;
        for (size_t i = 0; i < values.size(); ++i) {
            if (i > 0 && !ifs.empty()) {
                out += ifs.front();
            }
            out += values[i];
        }
        return out;
    };

    std::function<void(const syntax::WordPart&, bool)> expand_part;
    expand_part = [&](const syntax::WordPart& part, bool quoted) {
        const std::string_view text =
            source.substr(part.span.begin, part.span.end - part.span.begin);
        switch (part.kind) {
            case syntax::WordPartKind::Literal:
                if (quoted) {
                    fields.quoted(text);
                } else {
                    fields.literal(text);
                }
                break;
            case syntax::WordPartKind::ExtendedGlob:
                if (quoted || part.parts.empty()) {
                    if (quoted) {
                        fields.quoted(text);
                    } else {
                        fields.literal(text);
                    }
                } else {
                    fields.literal(text.substr(0, 1));
                    size_t cursor = part.span.begin + 1;
                    for (const auto& inner : part.parts) {
                        if (inner.span.begin > cursor) {
                            fields.literal(source.substr(cursor, inner.span.begin - cursor));
                        }
                        expand_part(inner, false);
                        cursor = inner.span.end;
                    }
                    const size_t end = part.span.end - 1;
                    if (cursor < end) {
                        fields.literal(source.substr(cursor, end - cursor));
                    }
                    fields.literal(text.substr(text.size() - 1));
                }
                if (!quoted) {
                    fields.mark_glob();
                }
                break;
            case syntax::WordPartKind::Escape:
                if (text.size() == 2 && text[1] != '\n') {
                    fields.quoted(text.substr(1));
                }
                break;
            case syntax::WordPartKind::SingleQuoted:
                fields.quoted(text.substr(1, text.size() - 2));
                break;
            case syntax::WordPartKind::DollarSingleQuoted: {
                std::string value;
                (void)expand_value_part(part, source, false, value);
                fields.quoted(value);
                break;
            }
            case syntax::WordPartKind::DoubleQuoted: {
                // "$@" alone gives no field without positional parameters.
                const auto only_text =
                    part.parts.size() == 1
                        ? source.substr(part.parts.front().span.begin,
                                        part.parts.front().span.end - part.parts.front().span.begin)
                        : std::string_view{};
                const auto only_array = array_fields(only_text);
                const bool only_all =
                    part.parts.size() == 1 &&
                    part.parts.front().kind == syntax::WordPartKind::Parameter &&
                    part.parts.front().span.begin == part.span.begin + 1 &&
                    part.parts.front().span.end + 1 == part.span.end &&
                    (parameter_name(only_text) == "@" || (only_array && !only_array->star));
                if (!only_all) {
                    fields.mark_started();
                }
                size_t pos = part.span.begin + 1;
                const size_t end = part.span.end - 1;
                size_t next_part = 0;
                std::string pending_text;
                const auto flush = [&] {
                    if (!pending_text.empty()) {
                        fields.quoted(pending_text);
                        pending_text.clear();
                    }
                };
                while (pos < end) {
                    if (next_part < part.parts.size() && part.parts[next_part].span.begin == pos) {
                        flush();
                        expand_part(part.parts[next_part], true);
                        pos = part.parts[next_part++].span.end;
                        continue;
                    }
                    const char ch = source[pos];
                    if (ch == '\\' && pos + 1 < end &&
                        std::string_view("$`\"\\\n").find(source[pos + 1]) !=
                            std::string_view::npos) {
                        if (source[pos + 1] != '\n') {
                            pending_text += source[pos + 1];
                        }
                        pos += 2;
                        continue;
                    }
                    pending_text += ch;
                    ++pos;
                }
                flush();
                break;
            }
            case syntax::WordPartKind::Parameter: {
                const std::string_view name = parameter_name(text);
                bool emitted = false;
                const auto emit = [&](const syntax::Word& operand,
                                      const std::optional<std::string>& home) {
                    emitted = true;
                    if (home) {
                        fields.quoted(*home);
                    }
                    for (const auto& inner : operand.parts) {
                        if (!quoted && inner.kind == syntax::WordPartKind::Literal) {
                            const auto literal =
                                source.substr(inner.span.begin, inner.span.end - inner.span.begin);
                            if (config::extglob_enabled &&
                                literal.find('(') != std::string_view::npos) {
                                fields.mark_glob();
                            }
                            fields.expansion(literal);
                        } else {
                            expand_part(inner, quoted);
                        }
                    }
                };
                const auto array = array_fields(text);
                if (name == "@" || name == "*" || array) {
                    const auto values = array ? array_values(*array) : positional();
                    if (array && !array->operation.empty()) {
                        auto operand = array->operation;
                        const bool check_null = operand.front() == ':';
                        operand.remove_prefix(check_null ? 1 : 0);
                        const bool plus = operand.front() == '+';
                        operand.remove_prefix(1);
                        const bool null = quoted && array->star
                                              ? joined(values).empty()
                                              : values.size() == 1 && values.front().empty();
                        const bool present = !values.empty() && !(check_null && null);
                        if (present == plus) {
                            if (quoted && operand.empty()) {
                                fields.mark_started();
                            }
                            const size_t end = part.span.end - 1;
                            (void)expand_parameter_operand(part, source, quoted,
                                                           {end - operand.size(), end}, emit);
                            break;
                        }
                        if (plus) {
                            if (quoted && !values.empty()) {
                                fields.mark_started();
                            }
                            break;
                        }
                    }
                    if (quoted && (array ? array->star : name == "*")) {
                        fields.quoted(joined(values));
                        break;
                    }
                    // Unquoted, bash 5.3 joins the parameters with the first IFS
                    // character and splits the result. So an empty parameter is a field
                    // when IFS has no whitespace.
                    if (!quoted && !ifs.empty()) {
                        fields.expansion(joined(values));
                        break;
                    }
                    for (size_t i = 0; i < values.size(); ++i) {
                        if (i > 0) {
                            fields.field_break();
                        }
                        if (quoted) {
                            fields.quoted(values[i]);
                        } else {
                            fields.expansion(values[i]);
                        }
                    }
                    break;
                }
                if (text.substr(0, 2) == "${" &&
                    (!is_field_parameter(name) || !part.parts.empty())) {
                    const std::string result = expand_tree_parameter(part, source, quoted, emit);
                    if (!emitted) {
                        if (quoted) {
                            fields.quoted(result);
                        } else {
                            fields.expansion(result);
                        }
                    }
                    break;
                }
                if (!is_field_parameter(name)) {
                    const std::string value =
                        expand_parameter_expression(std::string(name), quoted);
                    if (quoted) {
                        fields.quoted(value);
                    } else {
                        fields.expansion(value);
                    }
                    break;
                }
                check_parameter_set(name);
                std::string value;
                if (scalar_special_parameter(name)) {
                    value = parameter_utils::get_special_parameter_value(std::string(name),
                                                                         shell.get());
                } else if (is_bash_dynamic_variable(name)) {
                    value = cjsh_env::get_shell_variable_value(std::string(name));
                } else {
                    value = expand_parameter_expression(std::string(name), quoted);
                }
                if (quoted) {
                    fields.quoted(value);
                } else {
                    fields.expansion(value);
                }
                break;
            }
            case syntax::WordPartKind::ProcessSubstitution:
                // The pipeline replaces this text with the path of its FIFO.
                fields.quoted(text);
                break;
            case syntax::WordPartKind::Arithmetic:
            case syntax::WordPartKind::CommandSubstitution:
            case syntax::WordPartKind::Backquote: {
                std::string value;
                (void)expand_value_part(part, source, quoted, value);
                if (quoted) {
                    fields.quoted(value);
                } else {
                    fields.expansion(value);
                }
                break;
            }
            default:
                break;
        }
    };

    const std::string_view tilde = tilde_prefix(word, source);
    ExpansionEngine engine(shell.get());
    const bool brace_word = literal_brace_word(word, source);
    for (size_t i = 0; i < word.parts.size(); ++i) {
        const syntax::WordPart& part = word.parts[i];
        if (brace_word && i == 0) {
            std::string text;
            for (const auto& brace_part : word.parts) {
                const std::string_view part_text = source.substr(
                    brace_part.span.begin, brace_part.span.end - brace_part.span.begin);
                if (brace_part.kind == syntax::WordPartKind::Escape) {
                    text += '\x1F';
                    text += part_text[1];
                } else {
                    text += part_text;
                }
            }
            if (!looks_like_assignment(text)) {
                for (const auto& value : engine.expand_braces(text)) {
                    std::string literal = value;
                    literal.erase(std::remove(literal.begin(), literal.end(), '\x1F'),
                                  literal.end());
                    fields.literal(literal);
                    fields.field_break();
                }
                break;
            }
        }
        if (i == 0 && !tilde.empty()) {
            const auto home = tilde_home(tilde);
            const std::string_view text =
                source.substr(part.span.begin, part.span.end - part.span.begin);
            if (home) {
                fields.quoted(*home);
                fields.literal(text.substr(tilde.size()));
            } else {
                fields.literal(text);
            }
            continue;
        }
        expand_part(part, false);
    }

    std::vector<std::string> out;
    for (auto& field : fields.done()) {
        if (field.glob && !shell->get_shell_option(ShellOption::Noglob)) {
            for (auto& match : engine.expand_wildcards(field.pattern)) {
                out.push_back(std::move(match));
            }
        } else {
            out.push_back(std::move(field.text));
        }
    }
    return out;
}

namespace {
bool can_expand_arguments(const syntax::Command& command, std::string_view source,
                          bool accepts_computed_name) {
    if (command.kind != syntax::CommandKind::Simple) {
        return false;
    }
    const auto scalar_supported = [&](const syntax::Word& word) {
        return std::all_of(word.parts.begin(), word.parts.end(), [&](const auto& part) {
            return value_part_supported(part, source, false);
        });
    };
    if (command.words.empty()) {
        return std::all_of(command.assignments.begin(), command.assignments.end(),
                           [&](const auto& word) { return scalar_supported(word); });
    }
    const syntax::Word& name = command.words.front();
    // A subscript with quotes, as in d['key']=value, makes a word that the legacy
    // executor assigns.
    if (!config::is_posix_mode() && operand_prefix(name, source) != 0) {
        return false;
    }
    std::string literal;
    for (const auto& part : name.parts) {
        if (part.kind != syntax::WordPartKind::Literal) {
            literal.clear();
            break;
        }
        literal.append(source.substr(part.span.begin, part.span.end - part.span.begin));
    }
    const bool computed = literal.empty() ||
                          (literal != "[" && literal.find_first_of("*?[{") != std::string::npos) ||
                          !tilde_prefix(name, source).empty();
    if (computed && (!accepts_computed_name || !word_fields_supported(name, source))) {
        return false;
    }
    if (literal == "coproc" && !config::is_posix_mode()) {
        return false;
    }
    const bool wrapper = command_wrapper(literal);
    if (wrapper && !accepts_computed_name) {
        return false;
    }
    const bool declaration = declaration_utility(literal);
    if (declaration && !accepts_computed_name) {
        return false;
    }
    for (const auto& word : command.assignments) {
        if (assignment_prefix(word, source) == 0 || !scalar_supported(word)) {
            return false;
        }
    }
    for (size_t i = 1; i < command.words.size(); ++i) {
        const auto& word = command.words[i];
        if (computed || declaration || wrapper) {
            // An operand without a literal name before = is an ordinary word, as in bash.
            if (const size_t prefix = operand_prefix(word, source)) {
                if (const auto* array = array_operand(word, prefix)) {
                    if (!std::all_of(array->elements.begin(), array->elements.end(),
                                     [&](const syntax::Word& element) {
                                         return word_fields_supported(element, source);
                                     })) {
                        return false;
                    }
                } else if (!scalar_supported(word)) {
                    return false;
                }
                if (declaration || wrapper) {
                    continue;
                }
            }
        }
        if (!word_fields_supported(command.words[i], source)) {
            return false;
        }
    }

    return true;
}
}  // namespace

void ShellScriptInterpreter::expand_arguments(
    const syntax::Command& command, std::string_view source,
    cjsh::FunctionRef<void(size_t, std::string, size_t)> emit) {
    const auto emit_assignment = [&](const syntax::Word& word, size_t prefix) {
        std::string value(source.substr(word.span.begin, prefix));
        (void)expand_word_value(word, source, word.span.begin + prefix, value);
        emit(word.span.begin, std::move(value), prefix);
    };
    for (const auto& word : command.assignments) {
        const auto text = source.substr(word.span.begin, word.span.end - word.span.begin);
        const size_t equals = text.find('=');
        emit_assignment(word, equals == std::string_view::npos ? 0 : equals + 1);
    }
    if (command.words.empty()) {
        return;
    }
    const auto& name = command.words.front();
    auto names = expand_word_fields(name, source);
    bool found_name = !names.empty();
    bool scalar_operands =
        found_name && (declaration_utility(names.front()) || command_wrapper(names.front()));
    for (auto& field : names) {
        const size_t length = field.size();
        emit(name.span.begin, std::move(field), length);
    }
    for (size_t i = 1; i < command.words.size(); ++i) {
        if (scalar_operands) {
            const size_t prefix = operand_prefix(command.words[i], source);
            // The declaration reads name=(a b) as the arguments name=, (, a, b, and ).
            if (const auto* array = prefix ? array_operand(command.words[i], prefix) : nullptr) {
                const size_t begin = command.words[i].span.begin;
                emit(begin, std::string(source.substr(begin, prefix)), prefix);
                emit(array->span.begin, "(", 0);
                for (const auto& element : array->elements) {
                    for (auto& field : expand_word_fields(element, source)) {
                        emit(element.span.begin, std::move(field), 0);
                    }
                }
                emit(array->span.end - 1, ")", 0);
                continue;
            }
            if (prefix) {
                emit_assignment(command.words[i], prefix);
                continue;
            }
            if (special_parameter_operand(command.words[i], source)) {
                const auto span = command.words[i].span;
                emit(span.begin, std::string(source.substr(span.begin, span.end - span.begin)), 0);
                continue;
            }
        }
        for (auto& field : expand_word_fields(command.words[i], source)) {
            if (!found_name) {
                found_name = true;
                scalar_operands = declaration_utility(field) || command_wrapper(field);
            }
            emit(command.words[i].span.begin, std::move(field), 0);
        }
    }
}

std::optional<std::string> ShellScriptInterpreter::render_expanded_command(
    const syntax::Command& command, std::string_view source,
    const std::vector<std::string>& redirections) {
    if (!can_expand_arguments(command, source, false) ||
        std::any_of(command.words.begin(), command.words.end(), [](const syntax::Word& word) {
            return std::any_of(word.parts.begin(), word.parts.end(), [](const auto& part) {
                return part.kind == syntax::WordPartKind::ProcessSubstitution;
            });
        })) {
        return std::nullopt;
    }
    std::vector<std::pair<size_t, std::string>> items;
    expand_arguments(command, source, [&](size_t position, std::string value, size_t prefix) {
        if (prefix == 0 || prefix != value.size()) {
            value = value.substr(0, prefix) + single_quoted(std::string_view(value).substr(prefix));
        }
        items.emplace_back(position, std::move(value));
    });
    for (size_t i = 0; i < command.redirections.size(); ++i) {
        items.emplace_back(command.redirections[i].span.begin, redirections[i]);
    }
    std::stable_sort(items.begin(), items.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string text;
    for (const auto& item : items) {
        if (!text.empty()) {
            text += ' ';
        }
        text += item.second;
    }
    return text;
}

int ShellScriptInterpreter::run_tree_node(const std::string& id) {
    const auto it = tree_nodes.find(static_cast<size_t>(std::strtoull(id.c_str(), nullptr, 10)));
    if (it == tree_nodes.end()) {
        return 1;
    }
    const TreeNode node = it->second;
    if (node.command->kind == syntax::CommandKind::Simple && node.command->words.empty()) {
        if (!node.command->assignments.empty()) {
            if (node.pipeline_size > 1) {
                print_error({ErrorType::COMMAND_NOT_FOUND, ErrorSeverity::ERROR,
                             node.assignment_command, "",
                             suggestion_utils::generate_command_suggestions_if_enabled(
                                 node.assignment_command)});
                return set_last_status(exit_command_not_found);
            }
            if (const auto status = try_tree_assignments(*node.command, node.source, true)) {
                return *status;
            }
            std::vector<std::string> arguments;
            expand_arguments(*node.command, node.source, [&](size_t, std::string value, size_t) {
                arguments.push_back(std::move(value));
            });
            return set_last_status(dispatch_arguments(std::move(arguments)));
        }
        if (node.pipeline_size > 1) {
            const std::string message =
                "command " + std::to_string(node.pipeline_stage) + " in pipeline is empty";
            print_error({ErrorType::INVALID_ARGUMENT, "", message, {}});
            return set_last_status(1);
        }
        return set_last_status(0);
    }
    int status = execute_compound(*node.command, node.source, node.line);
    tree_status_exempt = body_checks_status(node.command->kind);
    // Errexit in the body stops the input of the block that runs this command.
    if (input_stop_depth == block_depth() + 1) {
        status = stop_input(status);
    }
    return status;
}

std::string ShellScriptInterpreter::tree_node_text(const std::string& id) const {
    const auto it = tree_nodes.find(static_cast<size_t>(std::strtoull(id.c_str(), nullptr, 10)));
    if (it == tree_nodes.end()) {
        return id;
    }
    const syntax::Span span = it->second.command->span;
    return std::string(it->second.source.substr(span.begin, span.end - span.begin));
}
