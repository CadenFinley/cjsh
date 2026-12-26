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
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "arithmetic_evaluator.h"
#include "builtin.h"
#include "cjsh_filesystem.h"
#include "control_flow.h"
#include "coproc_command.h"
#include "double_bracket_command.h"
#include "error_out.h"
#include "exec.h"
#include "expansion_engine.h"
#include "flags.h"
#include "function_evaluator.h"
#include "function_ref.h"
#include "grammar_rules.h"
#include "interpreter.h"
#include "interpreter_utils.h"
#include "numeric_utils.h"
#include "parameter_utils.h"
#include "parser.h"
#include "parser_utils.h"
#include "pipeline_status_utils.h"
#include "pipeline_timer.h"
#include "prompt.h"
#include "read_command.h"
#include "readonly_command.h"
#include "script_dispatch.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "syntax_parser.h"
#include "syntax_printer.h"
#include "syntax_tree.h"
#include "test_expression_utils.h"
#include "trap_command.h"
#include "variable_manager.h"
#include "word_scanner.h"

namespace {

bool process_substitution(const syntax::Word& word);
struct TildePrefix {
    std::string text;
    size_t suffix_part = 0;
    size_t suffix_offset = 0;
};
std::optional<std::string> home_of_prefix(std::string_view prefix);
std::optional<TildePrefix> tilde_prefix(const syntax::Word& word, std::string_view source);
syntax::Word word_after_tilde_prefix(const syntax::Word& word, const TildePrefix& prefix);
std::optional<std::string> tilde_home(std::string_view prefix, bool slash_follows = false);
std::optional<std::string> tilde_home(const TildePrefix& prefix, std::string_view source);
std::optional<syntax::Word> expand_assignment_word_tildes(const syntax::Word& word,
                                                          std::string_view source);
size_t operand_prefix(const syntax::Word& word, std::string_view source);
bool word_fields_supported(const syntax::Word& word, std::string_view source);

std::optional<size_t> parse_select_choice(std::string_view reply, size_t item_count) {
    while (!reply.empty() && std::isspace(static_cast<unsigned char>(reply.front()))) {
        reply.remove_prefix(1);
    }
    while (!reply.empty() && std::isspace(static_cast<unsigned char>(reply.back()))) {
        reply.remove_suffix(1);
    }
    if (reply.empty() || !std::all_of(reply.begin(), reply.end(), [](char ch) {
            return std::isdigit(static_cast<unsigned char>(ch)) != 0;
        })) {
        return std::nullopt;
    }
    long parsed = 0;
    if (!numeric_utils::parse_long_strict(reply, parsed) || parsed <= 0 ||
        static_cast<unsigned long>(parsed) > item_count) {
        return std::nullopt;
    }
    return static_cast<size_t>(parsed) - 1;
}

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

std::string arithmetic_text(std::string_view source, size_t begin, size_t end) {
    if (begin >= end) {
        return {};
    }
    const auto text = source.substr(begin, end - begin);
    if (text.find('\\') == std::string_view::npos) {
        return std::string(text);
    }
    std::string result;
    for (size_t i = begin; i < end; ++i) {
        if (source[i] == '\\' && i + 1 < end) {
            if (source[i + 1] != '\n') {
                result.append(source.substr(i, 2));
            }
            ++i;
        } else {
            result += source[i];
        }
    }
    return result;
}

CommandRedirectionType tree_redirection_type(const syntax::Redirection& redirect) {
    using Type = CommandRedirectionType;
    if (redirect.here_document) {
        return Type::HereDoc;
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
    throw std::runtime_error("unsupported redirection: " + redirect.op);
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

// A backquote body and a here-document body are copies of a part of their source text. When
// the aliases of the source text are expanded, the aliases of the copy are expanded, too.
class ExpandedAliasCopy {
   public:
    ExpandedAliasCopy(const char*& expanded_source, std::string_view source, std::string_view copy)
        : expanded_source_(expanded_source), previous_(expanded_source) {
        if (!copy.empty() && source.data() == expanded_source) {
            expanded_source_ = copy.data();
        }
    }
    ~ExpandedAliasCopy() {
        expanded_source_ = previous_;
    }
    ExpandedAliasCopy(const ExpandedAliasCopy&) = delete;
    ExpandedAliasCopy& operator=(const ExpandedAliasCopy&) = delete;

   private:
    const char*& expanded_source_;
    const char* previous_;
};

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

// The terminator of a list item that runs in the background: &, &^, or &^!.
std::string_view background_terminator(const syntax::ListItem& item, std::string_view source) {
    if (item.span.end <= item.and_or.span.end) {
        return {};
    }
    std::string_view rest =
        source.substr(item.and_or.span.end, item.span.end - item.and_or.span.end);
    if (rest.find('&') == std::string_view::npos) {
        return {};
    }
    for (const std::string_view op : {"&^!", "&^", "&"}) {
        if (rest.find(op) != std::string_view::npos) {
            return op;
        }
    }
    return {};
}

bool part_has_process_substitution(const syntax::WordPart& part) {
    return part.kind == syntax::WordPartKind::ProcessSubstitution ||
           std::any_of(part.parts().begin(), part.parts().end(), part_has_process_substitution);
}

bool word_has_process_substitution(const syntax::Word& word) {
    return std::any_of(word.parts.begin(), word.parts.end(), part_has_process_substitution);
}

bool pipeline_has_process_substitution(const syntax::Pipeline& pipeline) {
    for (const auto& command : pipeline.commands) {
        if (std::any_of(command.assignments.begin(), command.assignments.end(),
                        word_has_process_substitution) ||
            std::any_of(command.words.begin(), command.words.end(),
                        word_has_process_substitution) ||
            std::any_of(command.redirections.begin(), command.redirections.end(),
                        [](const syntax::Redirection& redirection) {
                            return word_has_process_substitution(redirection.target);
                        })) {
            return true;
        }
    }
    return false;
}

// The number of newlines in source between begin and end.
size_t count_lines(std::string_view source, size_t begin, size_t end) {
    size_t count = 0;
    const char* ptr = source.data() + begin;
    const char* const stop = source.data() + end;
    while (ptr < stop) {
        const void* nl = std::memchr(ptr, '\n', static_cast<size_t>(stop - ptr));
        if (nl == nullptr) {
            break;
        }
        ++count;
        ptr = static_cast<const char*>(nl) + 1;
    }
    return count;
}

bool is_fast_standalone_builtin(std::string_view name) {
    if (name.empty() || name.size() > 8) {
        return false;
    }
    switch (name[0]) {
        case '[':
            return name.size() == 1;
        case ':':
            return name.size() == 1;
        case 'e':
            return name == "echo";
        case 't':
            return name == "test" || name == "true";
        case 'f':
            return name == "false";
        case 'b':
            return name == "break";
        case 'c':
            return name == "continue";
        case 'r':
            return name == "return";
        case 'p':
            return name == "printf";
        default:
            return false;
    }
}

bool is_valid_echo_flag(std::string_view arg) {
    if (arg.size() < 2 || arg[0] != '-') {
        return false;
    }
    for (size_t i = 1; i < arg.size(); ++i) {
        if (arg[i] != 'n' && arg[i] != 'e' && arg[i] != 'E') {
            return false;
        }
    }
    return true;
}

bool printf_format_width_bounded(std::string_view format) {
    if (format.find('*') != std::string_view::npos) {
        return false;
    }
    size_t current = 0;
    for (const char ch : format) {
        if (ch >= '0' && ch <= '9') {
            current = current * 10 + static_cast<size_t>(ch - '0');
            if (current > 64) {
                return false;
            }
        } else {
            current = 0;
        }
    }
    return true;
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
    if (auto* parts = std::get_if<syntax::WordPart::Parts>(&part.payload)) {
        for (auto& child : *parts) {
            shift_spans(child, offset);
        }
    } else if (auto* elements = std::get_if<syntax::WordPart::Elements>(&part.payload)) {
        for (auto& element : *elements) {
            shift_spans(element, offset);
        }
    } else if (auto* substitution = std::get_if<syntax::WordPart::Substitution>(&part.payload);
               substitution && part.kind != syntax::WordPartKind::Backquote) {
        auto body = std::make_shared<syntax::List>(*substitution->body);
        shift_spans(*body, offset);
        substitution->body = std::move(body);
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
size_t here_document_end(const syntax::List& list, size_t end);

size_t here_document_end(const syntax::WordPart& part, size_t end) {
    for (const auto& child : part.parts()) {
        end = here_document_end(child, end);
    }
    if (const auto* substitution = std::get_if<syntax::WordPart::Substitution>(&part.payload);
        substitution && part.kind != syntax::WordPartKind::Backquote) {
        end = here_document_end(*substitution->body, end);
    }
    return end;
}

size_t here_document_end(const syntax::Word& word, size_t end) {
    for (const auto& part : word.parts) {
        end = here_document_end(part, end);
    }
    return end;
}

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
    for (const auto& assignment : command.assignments) {
        end = here_document_end(assignment, end);
    }
    for (const auto& word : command.words) {
        end = here_document_end(word, end);
    }
    for (const auto& redirection : command.redirections) {
        end = here_document_end(redirection.target, end);
        if (redirection.here_document) {
            end = std::max(end, redirection.here_document->body.end);
        }
    }
    for (const auto& list : command.lists) {
        end = here_document_end(list, end);
    }
    for (const auto& item : command.items) {
        for (const auto& pattern : item.patterns) {
            end = here_document_end(pattern, end);
        }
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
// A readonly variable reports an error and ends the loop.
bool assign_loop_variable(const std::string& name, const std::string& value) {
    if (!readonly_manager_can_assign(name, "assignment")) {
        return false;
    }
    return cjsh_env::set_shell_or_local_variable_value(shell.get(), name, value) ||
           cjsh_env::set_shell_variable_value(name, value);
}

size_t parameter_open_brace(std::string_view text);
std::string_view parameter_name(std::string_view text);

// The text that an Escape part gives. A line continuation gives nothing. A backslash at the
// end of the input gives a backslash, as in Bash and dash.
std::string_view escape_value(std::string_view text) {
    if (text.size() < 2) {
        return text;
    }
    return text[1] == '\n' ? std::string_view() : text.substr(1);
}
struct JoinedParameterSource {
    std::string text;
    std::vector<size_t> raw_offsets;
    size_t raw_offset(size_t logical_offset) const {
        return logical_offset < raw_offsets.size() ? raw_offsets[logical_offset]
                                                   : raw_offsets.back();
    }
};
std::optional<JoinedParameterSource> joined_parameter_source(std::string_view text);
bool posix_parameter_supported(std::string_view expression);

struct PosixTreeIssue {
    std::string code;
    std::string message;
};

std::optional<PosixTreeIssue> posix_tree_issue(const syntax::List& list, std::string_view source,
                                               bool check_execution);

std::optional<PosixTreeIssue> posix_pipeline_issue(const syntax::Pipeline& pipeline,
                                                   std::string_view source, bool check_execution,
                                                   bool check_builtins = true) {
    const auto check_part = [&](const auto& self, const syntax::WordPart& part,
                                bool allow_runtime) -> std::optional<PosixTreeIssue> {
        if (part.kind == syntax::WordPartKind::Literal) {
            return std::nullopt;
        }
        const auto part_text = source.substr(part.span.begin, part.span.end - part.span.begin);
        if (part.kind == syntax::WordPartKind::Parameter &&
            parameter_open_brace(part_text) != std::string_view::npos &&
            !posix_parameter_supported(parameter_name(part_text)) &&
            (allow_runtime || part_text.find('[') == std::string_view::npos ||
             part_text[part_text.size() - 2] != ']')) {
            return PosixTreeIssue{"POSIX014", "Parameter expansion is disabled in POSIX mode"};
        }
        if (part.kind == syntax::WordPartKind::ProcessSubstitution) {
            return PosixTreeIssue{"POSIX003", "Process substitution is disabled in POSIX mode"};
        }
        if (part.kind == syntax::WordPartKind::ArrayLiteral) {
            return PosixTreeIssue{"POSIX005", "Arrays are disabled in POSIX mode"};
        }
        for (const auto& child : part.parts()) {
            if (const auto issue = self(self, child, allow_runtime)) {
                return issue;
            }
        }
        if (const auto* substitution = std::get_if<syntax::WordPart::Substitution>(&part.payload)) {
            const auto body_source = part.kind == syntax::WordPartKind::Backquote
                                         ? std::string_view(substitution->text)
                                         : source;
            if (const auto issue = posix_tree_issue(*substitution->body, body_source, false)) {
                return issue;
            }
        }
        return std::nullopt;
    };
    const auto check_word = [&](const syntax::Word& word,
                                bool allow_runtime) -> std::optional<PosixTreeIssue> {
        for (const auto& part : word.parts) {
            if (auto issue = check_part(check_part, part, allow_runtime)) {
                return issue;
            }
        }
        return std::nullopt;
    };
    const auto check_command = [&](const auto& self, const syntax::Command& command,
                                   bool allow_runtime) -> std::optional<PosixTreeIssue> {
        switch (command.kind) {
            case syntax::CommandKind::Test:
                return PosixTreeIssue{"POSIX001", "'[[' conditionals are disabled in POSIX mode"};
            case syntax::CommandKind::Arithmetic:
            case syntax::CommandKind::ArithmeticFor:
                return PosixTreeIssue{
                    "POSIX015", "Arithmetic commands and C-style loops are disabled in POSIX mode"};
            case syntax::CommandKind::Select:
                return PosixTreeIssue{"POSIX016", "'select' is disabled in POSIX mode"};
            default:
                break;
        }

        const auto text = source.substr(command.span.begin, command.span.end - command.span.begin);
        if (command.kind == syntax::CommandKind::Function && text.substr(0, 8) == "function" &&
            text.size() > 8 && std::isspace(static_cast<unsigned char>(text[8]))) {
            return PosixTreeIssue{"POSIX002", "The 'function' keyword is disabled in POSIX mode"};
        }
        if (check_builtins && allow_runtime && command.kind == syntax::CommandKind::Simple &&
            !command.words.empty()) {
            const auto word =
                source.substr(command.words.front().span.begin,
                              command.words.front().span.end - command.words.front().span.begin);
            if (word == "source") {
                return PosixTreeIssue{"POSIX009", "'source' is disabled in POSIX mode"};
            }
            if (word == "local" && command.words.size() > 1 &&
                (source[command.words[1].span.begin] == '-' ||
                 source[command.words[1].span.begin] == '+')) {
                return PosixTreeIssue{"POSIX010", "'local' options are disabled in POSIX mode"};
            }
            if (word == "declare" || word == "typeset") {
                return PosixTreeIssue{"POSIX011",
                                      "'" + std::string(word) + "' is disabled in POSIX mode"};
            }
        }
        for (const auto& redirection : command.redirections) {
            if (redirection.op == "<<<") {
                return PosixTreeIssue{"POSIX004", "Here-strings are disabled in POSIX mode"};
            }
            if (redirection.op == "&>" || redirection.op == "&>>") {
                return PosixTreeIssue{"POSIX008", "'&>' redirections are disabled in POSIX mode"};
            }
            if (const auto issue = check_word(redirection.target, allow_runtime)) {
                return issue;
            }
        }
        for (const auto& word : command.assignments) {
            if (const auto issue = check_word(word, allow_runtime)) {
                return issue;
            }
        }
        for (const auto& word : command.words) {
            if (const auto issue = check_word(word, allow_runtime)) {
                return issue;
            }
        }
        for (const auto& item : command.items) {
            if (item.terminator == ";;&") {
                return PosixTreeIssue{"POSIX013",
                                      "case pattern continuation (;;&) is disabled in POSIX mode"};
            }
            if (item.body) {
                if (const auto issue = posix_tree_issue(*item.body, source, false)) {
                    return issue;
                }
            }
        }
        for (const auto& child : command.children) {
            if (const auto issue = self(self, child, false)) {
                return issue;
            }
        }
        for (const auto& nested : command.lists) {
            if (const auto issue = posix_tree_issue(nested, source, false)) {
                return issue;
            }
        }
        return std::nullopt;
    };

    if (pipeline.auto_background != syntax::AutoBackground::None) {
        return PosixTreeIssue{"POSIX012",
                              "'&^' auto-background operators are disabled in POSIX mode"};
    }
    if (std::find(pipeline.operators.begin(), pipeline.operators.end(), "|&") !=
        pipeline.operators.end()) {
        return PosixTreeIssue{"POSIX007", "'|&' pipelines are disabled in POSIX mode"};
    }
    for (const auto& command : pipeline.commands) {
        if (const auto issue = check_command(check_command, command, check_execution)) {
            return issue;
        }
    }
    return std::nullopt;
}

std::optional<PosixTreeIssue> posix_tree_issue(const syntax::List& list, std::string_view source,
                                               bool check_execution) {
    for (const auto& item : list.items) {
        if (background_terminator(item, source).size() > 1) {
            return PosixTreeIssue{"POSIX012",
                                  "'&^' auto-background operators are disabled in POSIX mode"};
        }
        for (const auto& pipeline : item.and_or.pipelines) {
            if (auto issue = posix_pipeline_issue(pipeline, source, check_execution)) {
                return issue;
            }
        }
    }
    return std::nullopt;
}

bool parse_fast_signed_decimal(std::string_view text, long long& out) {
    const size_t len = text.size();
    if (len == 0) {
        return false;
    }
    size_t pos = 0;
    bool negative = false;
    if (text[0] == '-') {
        negative = true;
        pos = 1;
        if (pos == len) {
            return false;
        }
    }
    const size_t digits = len - pos;
    if (digits > 18) {
        return false;
    }
    long long value = 0;
    for (size_t i = pos; i < len; ++i) {
        const char ch = text[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10 + (ch - '0');
    }
    out = negative ? -value : value;
    return true;
}

bool extract_plain_param_name(const syntax::WordPart& part, std::string_view source,
                              std::string_view& out_name) {
    if (part.kind != syntax::WordPartKind::Parameter || !part.generated_text().empty()) {
        return false;
    }
    const std::string_view raw = source.substr(part.span.begin, part.span.end - part.span.begin);
    if (raw.size() < 2 || raw[0] != '$') {
        return false;
    }
    std::string_view inner;
    if (raw[1] == '{') {
        if (raw.size() < 4 || raw.back() != '}') {
            return false;
        }
        inner = raw.substr(2, raw.size() - 3);
    } else {
        inner = raw.substr(1);
    }
    if (!is_valid_identifier(inner)) {
        return false;
    }
    out_name = inner;
    return true;
}

bool is_simple_case_literal_match(std::string_view value, std::string_view pattern, bool& matched) {
    if (pattern == "*") {
        matched = true;
        return true;
    }
    if ((!pattern.empty() && pattern.front() == '~') ||
        pattern.find_first_of("\\'\"?[()|+@!") != std::string_view::npos) {
        return false;
    }
    const size_t star = pattern.find('*');
    if (star == std::string_view::npos) {
        matched = (value == pattern);
        return true;
    }
    if (star == 0 && pattern.find('*', 1) == std::string_view::npos) {
        const std::string_view suffix = pattern.substr(1);
        matched = value.size() >= suffix.size() &&
                  value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
        return true;
    }
    if (star == pattern.size() - 1) {
        const std::string_view prefix = pattern.substr(0, star);
        matched = value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
        return true;
    }
    return false;
}

bool is_bash_dynamic_variable(std::string_view name);

}  // namespace

int ShellScriptInterpreter::execute_tree_list(const syntax::List& list, std::string_view source,
                                              size_t begin, size_t line, bool source_command) {
    if (config::is_posix_mode() && !skip_validation_mode) {
        if (const auto issue = posix_tree_issue(list, source, false)) {
            print_error(
                {ErrorType::SYNTAX_ERROR, "", "[" + issue->code + "] " + issue->message, {}});
            return stop_input(block_depth() == 1 ? cjsh_env::script_error_exit(2)
                                                 : cjsh_env::posix_error_exit(2));
        }
    }
    // The line of the source offset counted, for error line numbers.
    size_t counted = begin;
    const auto line_at = [&](size_t offset) {
        if (offset > counted) {
            line += count_lines(source, counted, offset);
            counted = offset;
        }
        return line;
    };

    const bool list_tail = std::exchange(subshell_tail_exec_allowed_, false);
    int last_code = 0;
    for (size_t item_idx = 0; item_idx < list.items.size(); ++item_idx) {
        const auto& item = list.items[item_idx];
        const std::string_view item_terminator = background_terminator(item, source);
        const bool is_last_item = (item_idx + 1 == list.items.size()) && item_terminator.empty();
        // A background and-or list runs as one job.
        std::optional<syntax::AndOr> background;
        const bool background_pipeline_with_process_substitution =
            item_terminator == "&" && item.and_or.pipelines.size() == 1 &&
            pipeline_has_process_substitution(item.and_or.pipelines.front());
        if (!item_terminator.empty() &&
            (item.and_or.pipelines.size() > 1 || item.and_or.pipelines.front().timed ||
             background_pipeline_with_process_substitution)) {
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
                if (and_or.operators[i - 1] == "&&" && last_code != 0) {
                    continue;
                }
                if (and_or.operators[i - 1] == "||" && last_code == 0) {
                    continue;
                }
            }
            const auto& pipeline = and_or.pipelines[i];
            if (config::is_posix_mode() && !skip_validation_mode) {
                if (const auto issue =
                        posix_pipeline_issue(pipeline, source, true, source_command)) {
                    print_error({ErrorType::SYNTAX_ERROR,
                                 "",
                                 "[" + issue->code + "] " + issue->message,
                                 {}});
                    return stop_input(block_depth() == 1 ? cjsh_env::script_error_exit(2)
                                                         : cjsh_env::posix_error_exit(2));
                }
            }
            const std::string_view terminator =
                pipeline.auto_background == syntax::AutoBackground::Notify   ? "&^"
                : pipeline.auto_background == syntax::AutoBackground::Silent ? "&^!"
                                                                             : item_terminator;
            const bool pipeline_tail = list_tail && is_last_item &&
                                       (i + 1 == and_or.pipelines.size()) && !pipeline.negated &&
                                       !pipeline.timed && terminator.empty() &&
                                       pipeline.commands.size() == 1;
            // A failure in a pipeline before && or || is a tested result, not an errexit.
            Shell::ErrexitScope scope(shell.get(), i + 1 < and_or.pipelines.size());
            input_stop_depth = 0;
            if (shell->get_shell_option(ShellOption::Noexec)) {
                last_code = 0;
                continue;
            }
            const size_t pipeline_line = line_at(pipeline.span.begin);
            ActiveLineScope pipeline_line_scope(pipeline_line + 1, source, pipeline.span.begin);
            if (!announce_pipeline(pipeline, source, terminator, pipeline_line)) {
                continue;
            }
            // A command with only assignments runs from its word parts.
            if (pipeline.commands.size() == 1 && terminator.empty() && !pipeline.negated &&
                pipeline.span.begin == pipeline.commands.front().span.begin &&
                pipeline.commands.front().kind == syntax::CommandKind::Simple &&
                pipeline.commands.front().words.empty() &&
                pipeline.commands.front().redirections.empty() &&
                !pipeline.commands.front().assignments.empty()) {
                if (const auto status = try_tree_assignments(pipeline.commands.front(), source)) {
                    cjsh_env::set_underscore_variable("");
                    last_code = *status;
                    if (config::is_bash_mode()) {
                        shell->executor->set_last_single_pipeline_status(last_code);
                        (void)set_last_status(last_code);
                    }
                    if (last_code != 0 && !control_flow.pending() &&
                        failure_stops_shell(last_code)) {
                        input_stop_depth = block_depth() + 1;
                        return cjsh_env::errexit_exit(last_code);
                    }
                    if (control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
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
                subshell_tail_exec_allowed_ = pipeline_tail;
                compound_header_failed_ = false;
                last_code =
                    set_last_status(execute_compound(command, source, line_at(command.span.begin)));
                const bool header_failed = std::exchange(compound_header_failed_, false);
                subshell_tail_exec_allowed_ = false;
                if (header_failed && last_code != 0 && !control_flow.pending() &&
                    failure_stops_shell(last_code)) {
                    input_stop_depth = block_depth() + 1;
                    return cjsh_env::errexit_exit(last_code);
                }
                if (control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
                    input_stop_depth == block_depth() + 1 ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code) ||
                    parameter_expansion_failed()) {
                    return last_code;
                }
                continue;
            }
            // Standalone (( ... )) and [[ ... ]] without redirections skip pipeline setup.
            if (pipeline.commands.size() == 1 && terminator.empty() && !pipeline.negated &&
                !pipeline.timed && pipeline.span.begin == pipeline.commands.front().span.begin &&
                pipeline.commands.front().redirections.empty() &&
                (pipeline.commands.front().kind == syntax::CommandKind::Arithmetic ||
                 pipeline.commands.front().kind == syntax::CommandKind::Test)) {
                const syntax::Command& command = pipeline.commands.front();
                last_code = with_tree_command(pipeline_line, [&] {
                    if (auto signal =
                            shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                        return set_last_status(*signal);
                    }
                    if (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) {
                        return set_last_status(128 + SIGINT);
                    }
                    int status = execute_compound(command, source, pipeline_line);
                    if (shell && shell->executor) {
                        shell->executor->set_last_single_pipeline_status(status);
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
                    if (failure_stops_shell(status)) {
                        return stop_input(cjsh_env::errexit_exit(status));
                    }
                    return status;
                });
                if (control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
                    input_stop_depth == block_depth() + 1 || parameter_expansion_failed() ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code)) {
                    return last_code;
                }
                continue;
            }
            if (pipeline.commands.size() == 1 && terminator.empty() && !pipeline.negated &&
                !pipeline.timed && pipeline.span.begin == pipeline.commands.front().span.begin &&
                pipeline.commands.front().kind == syntax::CommandKind::Simple &&
                pipeline.commands.front().assignments.empty() &&
                pipeline.commands.front().redirections.empty() &&
                !pipeline.commands.front().words.empty() &&
                !shell->get_shell_option(ShellOption::Xtrace) && shell->get_aliases().empty() &&
                shell->get_builtins() != nullptr) {
                const syntax::Command& stage = pipeline.commands.front();
                const syntax::Word& head = stage.words.front();
                if (head.parts.size() == 1 &&
                    head.parts.front().kind == syntax::WordPartKind::Literal &&
                    head.parts.front().generated_text().empty()) {
                    const std::string_view cmd_name =
                        source.substr(head.span.begin, head.span.end - head.span.begin);
                    if (is_fast_standalone_builtin(cmd_name) &&
                        !shell->get_builtins()->is_builtin_disabled(std::string(cmd_name)) &&
                        (functions.empty() || !has_function(std::string(cmd_name))) &&
                        std::none_of(stage.words.begin(), stage.words.end(),
                                     word_has_process_substitution)) {
                        last_code = with_tree_command(pipeline_line, [&] {
                            if (auto signal = shell_script_interpreter::detail::
                                    collect_pending_signal_exit_code()) {
                                return set_last_status(*signal);
                            }
                            if (SignalHandler::startup_interrupted() &&
                                !SignalHandler::executing_trap()) {
                                return set_last_status(128 + SIGINT);
                            }
                            int status = 0;
                            bool handled = false;
                            if (stage.words.size() == 1 &&
                                (cmd_name == ":" || cmd_name == "true" || cmd_name == "false")) {
                                shell->mark_terminal_dirty();
                                cjsh_env::set_underscore_variable(cmd_name);
                                status = cmd_name == "false" ? 1 : 0;
                                handled = true;
                            } else if (stage.words.size() == 1 &&
                                       (cmd_name == "break" || cmd_name == "continue") &&
                                       enclosing_loop_count() > 0) {
                                shell->mark_terminal_dirty();
                                control_flow.request_loop(cmd_name == "break"
                                                              ? ControlFlowKind::Break
                                                              : ControlFlowKind::Continue,
                                                          1);
                                cjsh_env::set_underscore_variable(cmd_name);
                                status = 0;
                                handled = true;
                            } else if (cmd_name == "return" && stage.words.size() <= 2 &&
                                       (in_function_scope() || in_source_scope())) {
                                if (stage.words.size() == 1) {
                                    shell->mark_terminal_dirty();
                                    // A trap action returns the status from before the action.
                                    status = trap_manager_active_return_status(
                                                 function_scope_depth(), source_scope_depth())
                                                 .value_or(pipeline_status_utils::last_status());
                                    control_flow.request_return(status);
                                    cjsh_env::set_underscore_variable("return");
                                    handled = true;
                                } else {
                                    const syntax::Word& code_word = stage.words[1];
                                    if (code_word.parts.size() == 1 &&
                                        code_word.parts[0].kind == syntax::WordPartKind::Literal &&
                                        code_word.parts[0].generated_text().empty()) {
                                        const std::string_view code_text = source.substr(
                                            code_word.span.begin,
                                            code_word.span.end - code_word.span.begin);
                                        long long parsed_code = 0;
                                        if (parse_fast_signed_decimal(code_text, parsed_code) &&
                                            parsed_code >= 0 && parsed_code <= 255) {
                                            shell->mark_terminal_dirty();
                                            status = static_cast<int>(parsed_code);
                                            control_flow.request_return(status);
                                            cjsh_env::set_underscore_variable(code_text);
                                            handled = true;
                                        }
                                    }
                                }
                            } else if (cmd_name == "[" || cmd_name == "test") {
                                const bool is_bracket = cmd_name == "[";
                                const size_t expected_binary = is_bracket ? 5 : 4;
                                const size_t expected_unary = is_bracket ? 4 : 3;
                                const bool closing_ok =
                                    !is_bracket ||
                                    (stage.words.back().parts.size() == 1 &&
                                     stage.words.back().parts[0].kind ==
                                         syntax::WordPartKind::Literal &&
                                     stage.words.back().parts[0].generated_text().empty() &&
                                     source.substr(stage.words.back().span.begin,
                                                   stage.words.back().span.end -
                                                       stage.words.back().span.begin) == "]");
                                if (closing_ok && (stage.words.size() == expected_binary ||
                                                   stage.words.size() == expected_unary)) {
                                    const bool is_binary = stage.words.size() == expected_binary;
                                    const syntax::Word& op_word = stage.words[is_binary ? 2 : 1];
                                    if (op_word.parts.size() == 1 &&
                                        op_word.parts[0].kind == syntax::WordPartKind::Literal &&
                                        op_word.parts[0].generated_text().empty()) {
                                        const std::string_view op =
                                            source.substr(op_word.span.begin,
                                                          op_word.span.end - op_word.span.begin);
                                        enum class FastTestOp : std::uint8_t {
                                            None,
                                            Eq,
                                            Ne,
                                            Lt,
                                            Le,
                                            Gt,
                                            Ge,
                                            StrEq,
                                            StrNe,
                                            NonEmpty,
                                            Empty
                                        };
                                        FastTestOp fast_op = FastTestOp::None;
                                        if (is_binary) {
                                            if (op.size() == 3 && op[0] == '-') {
                                                if (op == "-eq") {
                                                    fast_op = FastTestOp::Eq;
                                                } else if (op == "-ne") {
                                                    fast_op = FastTestOp::Ne;
                                                } else if (op == "-lt") {
                                                    fast_op = FastTestOp::Lt;
                                                } else if (op == "-le") {
                                                    fast_op = FastTestOp::Le;
                                                } else if (op == "-gt") {
                                                    fast_op = FastTestOp::Gt;
                                                } else if (op == "-ge") {
                                                    fast_op = FastTestOp::Ge;
                                                }
                                            } else if (op == "=" ||
                                                       (op == "==" && !config::is_posix_mode())) {
                                                fast_op = FastTestOp::StrEq;
                                            } else if (op == "!=") {
                                                fast_op = FastTestOp::StrNe;
                                            }
                                        } else if (op == "-n") {
                                            fast_op = FastTestOp::NonEmpty;
                                        } else if (op == "-z") {
                                            fast_op = FastTestOp::Empty;
                                        }
                                        if (fast_op != FastTestOp::None) {
                                            const bool is_numeric_op = fast_op >= FastTestOp::Eq &&
                                                                       fast_op <= FastTestOp::Ge;
                                            std::string ifs_storage;
                                            const std::string_view ifs =
                                                cjsh_env::get_ifs_delimiters_view(ifs_storage);
                                            const bool default_ifs = (ifs == " \t\n");
                                            const bool noglob =
                                                shell->get_shell_option(ShellOption::Noglob);
                                            const bool nounset =
                                                shell->get_shell_option(ShellOption::Nounset);

                                            struct FastOperand {
                                                const syntax::WordPart* arith = nullptr;
                                                std::string_view text;
                                                long long num = 0;
                                                bool has_num = false;
                                            };
                                            const auto prepare_operand =
                                                [&](const syntax::Word& w,
                                                    FastOperand& out) -> bool {
                                                if (w.parts.size() != 1) {
                                                    return false;
                                                }
                                                const syntax::WordPart& part = w.parts[0];
                                                if (&part == skipped_part_ ||
                                                    !part.generated_text().empty()) {
                                                    return false;
                                                }
                                                if (part.kind == syntax::WordPartKind::Literal) {
                                                    const std::string_view raw = source.substr(
                                                        part.span.begin,
                                                        part.span.end - part.span.begin);
                                                    if ((!raw.empty() && raw[0] == '~') ||
                                                        raw.find_first_of("{}*?[]") !=
                                                            std::string_view::npos) {
                                                        return false;
                                                    }
                                                    if (is_numeric_op) {
                                                        if (!parse_fast_signed_decimal(raw,
                                                                                       out.num)) {
                                                            return false;
                                                        }
                                                        out.has_num = true;
                                                    }
                                                    out.text = raw;
                                                    return true;
                                                }
                                                if (part.kind == syntax::WordPartKind::Arithmetic) {
                                                    if (!default_ifs || !is_numeric_op) {
                                                        return false;
                                                    }
                                                    out.arith = &part;
                                                    return true;
                                                }
                                                if (part.kind == syntax::WordPartKind::Parameter) {
                                                    if (!default_ifs) {
                                                        return false;
                                                    }
                                                    std::string_view name_view;
                                                    if (!extract_plain_param_name(part, source,
                                                                                  name_view)) {
                                                        return false;
                                                    }
                                                    const auto lookup =
                                                        variable_manager.find_plain_scalar_ptr(
                                                            std::string(name_view));
                                                    if (!lookup.resolved ||
                                                        lookup.value == nullptr ||
                                                        lookup.value->empty()) {
                                                        return false;
                                                    }
                                                    const std::string_view val = *lookup.value;
                                                    if (is_numeric_op) {
                                                        if (!parse_fast_signed_decimal(val,
                                                                                       out.num)) {
                                                            return false;
                                                        }
                                                        out.has_num = true;
                                                    } else {
                                                        for (const char ch : val) {
                                                            if (ch == ' ' || ch == '\t' ||
                                                                ch == '\n' ||
                                                                (!noglob &&
                                                                 (ch == '*' || ch == '?' ||
                                                                  ch == '['))) {
                                                                return false;
                                                            }
                                                        }
                                                    }
                                                    out.text = val;
                                                    return true;
                                                }
                                                if (part.kind ==
                                                    syntax::WordPartKind::DoubleQuoted) {
                                                    const auto& inner_parts = part.parts();
                                                    if (inner_parts.empty()) {
                                                        const std::string_view inner =
                                                            source.substr(part.span.begin + 1,
                                                                          part.span.end -
                                                                              part.span.begin - 2);
                                                        if (inner.find('\\') !=
                                                            std::string_view::npos) {
                                                            return false;
                                                        }
                                                        if (is_numeric_op) {
                                                            if (!parse_fast_signed_decimal(
                                                                    inner, out.num)) {
                                                                return false;
                                                            }
                                                            out.has_num = true;
                                                        }
                                                        out.text = inner;
                                                        return true;
                                                    }
                                                    if (inner_parts.size() == 1 &&
                                                        inner_parts[0].span.begin ==
                                                            part.span.begin + 1 &&
                                                        inner_parts[0].span.end ==
                                                            part.span.end - 1) {
                                                        std::string_view name_view;
                                                        if (!extract_plain_param_name(
                                                                inner_parts[0], source,
                                                                name_view)) {
                                                            return false;
                                                        }
                                                        const auto lookup =
                                                            variable_manager.find_plain_scalar_ptr(
                                                                std::string(name_view));
                                                        if (!lookup.resolved) {
                                                            return false;
                                                        }
                                                        if (lookup.value == nullptr) {
                                                            if (nounset) {
                                                                return false;
                                                            }
                                                            if (is_numeric_op) {
                                                                return false;
                                                            }
                                                            out.text = {};
                                                            return true;
                                                        }
                                                        const std::string_view val = *lookup.value;
                                                        if (is_numeric_op) {
                                                            if (!parse_fast_signed_decimal(
                                                                    val, out.num)) {
                                                                return false;
                                                            }
                                                            out.has_num = true;
                                                        }
                                                        out.text = val;
                                                        return true;
                                                    }
                                                }
                                                return false;
                                            };

                                            FastOperand lhs;
                                            FastOperand rhs;
                                            const bool ready =
                                                is_binary ? (prepare_operand(stage.words[1], lhs) &&
                                                             prepare_operand(stage.words[3], rhs))
                                                          : prepare_operand(stage.words[2], lhs);
                                            if (ready) {
                                                bool eval_ok = true;
                                                if (lhs.arith != nullptr) {
                                                    eval_ok = evaluate_arithmetic_part(
                                                                  *lhs.arith, source, lhs.num) &&
                                                              !parameter_expansion_failed();
                                                    lhs.has_num = eval_ok;
                                                }
                                                if (eval_ok && is_binary && rhs.arith != nullptr) {
                                                    eval_ok = evaluate_arithmetic_part(
                                                                  *rhs.arith, source, rhs.num) &&
                                                              !parameter_expansion_failed();
                                                    rhs.has_num = eval_ok;
                                                }
                                                if (!eval_ok) {
                                                    status = 1;
                                                } else {
                                                    bool result = false;
                                                    switch (fast_op) {
                                                        case FastTestOp::Eq:
                                                            result = lhs.num == rhs.num;
                                                            break;
                                                        case FastTestOp::Ne:
                                                            result = lhs.num != rhs.num;
                                                            break;
                                                        case FastTestOp::Lt:
                                                            result = lhs.num < rhs.num;
                                                            break;
                                                        case FastTestOp::Le:
                                                            result = lhs.num <= rhs.num;
                                                            break;
                                                        case FastTestOp::Gt:
                                                            result = lhs.num > rhs.num;
                                                            break;
                                                        case FastTestOp::Ge:
                                                            result = lhs.num >= rhs.num;
                                                            break;
                                                        case FastTestOp::StrEq:
                                                            result = lhs.text == rhs.text;
                                                            break;
                                                        case FastTestOp::StrNe:
                                                            result = lhs.text != rhs.text;
                                                            break;
                                                        case FastTestOp::NonEmpty:
                                                            result = !lhs.text.empty();
                                                            break;
                                                        case FastTestOp::Empty:
                                                            result = lhs.text.empty();
                                                            break;
                                                        case FastTestOp::None:
                                                            break;
                                                    }
                                                    shell->mark_terminal_dirty();
                                                    status = result ? 0 : 1;
                                                    if (is_bracket) {
                                                        cjsh_env::set_underscore_variable("]");
                                                    } else {
                                                        const FastOperand& last =
                                                            is_binary ? rhs : lhs;
                                                        if (last.arith != nullptr) {
                                                            char num_buf[32];
                                                            const auto [ptr, ec] = std::to_chars(
                                                                num_buf, num_buf + sizeof(num_buf),
                                                                last.num);
                                                            if (ec == std::errc{}) {
                                                                cjsh_env::set_underscore_variable(
                                                                    std::string_view(
                                                                        num_buf,
                                                                        static_cast<size_t>(
                                                                            ptr - num_buf)));
                                                            }
                                                        } else {
                                                            cjsh_env::set_underscore_variable(
                                                                last.text);
                                                        }
                                                    }
                                                }
                                                handled = true;
                                            }
                                        }
                                    }
                                }
                            }
                            if (!handled) {
                                std::vector<std::string> args;
                                args.reserve(stage.words.size());
                                try {
                                    args.emplace_back(cmd_name);
                                    for (size_t w = 1; w < stage.words.size(); ++w) {
                                        expand_command_word(stage.words[w], source, args);
                                    }
                                    shell->mark_terminal_dirty();
                                    const auto builtin_status =
                                        shell->get_builtins()->try_builtin_or_runtime_command(args);
                                    status = builtin_status.value_or(1);
                                    cjsh_env::set_underscore_variable(args.back());
                                } catch (const std::runtime_error& error) {
                                    status = handle_runtime_exception(error);
                                }
                            }
                            if (shell && shell->executor) {
                                shell->executor->set_last_single_pipeline_status(status);
                            }
                            (void)set_last_status(status);
                            if (parameter_expansion_failed() || control_flow.pending() ||
                                shell_script_interpreter::detail::is_terminating_signal_exit_code(
                                    status)) {
                                return status;
                            }
                            if (auto signal = shell_script_interpreter::detail::
                                    collect_pending_signal_exit_code()) {
                                return set_last_status(*signal);
                            }
                            if (failure_stops_shell(status)) {
                                return stop_input(cjsh_env::errexit_exit(status));
                            }
                            return status;
                        });
                        if (control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
                            input_stop_depth == block_depth() + 1 || parameter_expansion_failed() ||
                            shell_script_interpreter::detail::is_terminating_signal_exit_code(
                                last_code)) {
                            return last_code;
                        }
                        continue;
                    }
                }
            }
            if (pipeline.commands.empty()) {
                if (pipeline.timed) {
                    const PipelineTimer timer(pipeline.time_posix);
                }
                last_code = set_last_status(pipeline.negated ? 1 : 0);
                continue;
            }
            if (auto status = try_alias_pipeline(pipeline, source, terminator, pipeline_line)) {
                last_code = *status;
                if (control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
                    input_stop_depth == block_depth() + 1 || parameter_expansion_failed() ||
                    shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code)) {
                    return last_code;
                }
                continue;
            }
            last_code = with_tree_command(pipeline_line, [&] {
                if (auto signal =
                        shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                if (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) {
                    return set_last_status(128 + SIGINT);
                }
                Shell::ErrexitScope negation(shell.get(), pipeline.negated);
                int status;
                try {
                    tree_status_exempt = false;
                    subshell_tail_exec_allowed_ = pipeline_tail;
                    status = execute_expanded_pipeline(pipeline, source, terminator, pipeline_line);
                    subshell_tail_exec_allowed_ = false;
                } catch (const std::runtime_error& error) {
                    subshell_tail_exec_allowed_ = false;
                    status = handle_runtime_exception(error);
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
                if (failure_stops_shell(status)) {
                    return stop_input(cjsh_env::errexit_exit(status));
                }
                return status;
            });
            if (control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
                input_stop_depth == block_depth() + 1 || parameter_expansion_failed() ||
                shell_script_interpreter::detail::is_terminating_signal_exit_code(last_code)) {
                return last_code;
            }
        }
    }
    // The legacy line loop stops a script after a command that is not found, also
    // when it ran before && or ||.
    if (last_code == exit_command_not_found && shell->should_abort_on_nonzero_exit(last_code)) {
        input_stop_depth = block_depth() + 1;
        return cjsh_env::errexit_exit(last_code);
    }
    return last_code;
}

// Return the source text of the body of a substitution.
std::string_view ShellScriptInterpreter::substitution_text(const syntax::WordPart& part,
                                                           std::string_view source) {
    const auto& substitution = std::get<syntax::WordPart::Substitution>(part.payload);
    if (part.kind == syntax::WordPartKind::Backquote) {
        return substitution.text;
    }
    // The body ends before the character that closes the substitution.
    const size_t begin = part.span.begin + substitution.body_offset;
    return part.span.end > begin + 1 ? source.substr(begin, part.span.end - 1 - begin)
                                     : std::string_view();
}

// Bash reads the body of a substitution again when the body runs, so the aliases of that
// time apply. POSIX mode does the same, as yash in POSIX mode and ksh do. The native dialect
// runs the body as parsed. The second read gives other commands only when an alias applies
// to the body, or when a newline separates two commands of the body.
ShellScriptInterpreter::SubstitutionRead ShellScriptInterpreter::substitution_read(
    const syntax::List& body, std::string_view text) {
    if ((!config::is_bash_mode() && !config::is_posix_mode()) ||
        !shell->get_shell_option(ShellOption::ExpandAliases)) {
        return SubstitutionRead::Tree;
    }
    if (!shell->get_aliases().empty() && parser->expand_aliases(std::string(text)) != text) {
        return SubstitutionRead::AliasText;
    }
    // One command takes the aliases of the time before it runs, on one line or on more.
    if (body.items.size() < 2) {
        return SubstitutionRead::Tree;
    }
    const size_t first = text.find_first_not_of(" \t\n");
    const size_t last = text.find_last_not_of(" \t\n");
    const bool lines = first != std::string_view::npos &&
                       text.substr(first, last - first + 1).find('\n') != std::string_view::npos;
    return lines ? SubstitutionRead::Text : SubstitutionRead::Tree;
}

// Run the body of a substitution. LINE counts the source lines before the body.
int ShellScriptInterpreter::run_substitution_body(SubstitutionRead read, const syntax::List& body,
                                                  std::string_view source, size_t begin,
                                                  size_t line, std::string_view text) {
    if (read == SubstitutionRead::Tree) {
        return execute_tree_list(body, source, begin, line, true);
    }
    // An alias value can hold a substitution that runs the same alias. Bash then starts
    // processes without end. This limit ends the chain.
    constexpr size_t kMaxAliasDepth = 128;
    const bool counted = read == SubstitutionRead::AliasText;
    if (counted && (alias_text_depth_ >= kMaxAliasDepth || cjsh_env::stack_nearly_exhausted())) {
        print_error({ErrorType::RUNTIME_ERROR, "alias", "maximum nesting depth exceeded", {}});
        return 1;
    }
    struct Restore {
        size_t& depth;
        size_t previous_depth;
        ~Restore() {
            depth = previous_depth;
        }
    } restore{alias_text_depth_, alias_text_depth_};
    alias_text_depth_ += counted ? 1 : 0;
    subshell_tail_exec_allowed_ = false;
    return execute_source(std::string(text), line, false, true);
}

int ShellScriptInterpreter::run_substitution_body(const syntax::List& body, std::string_view source,
                                                  size_t begin, size_t line,
                                                  std::string_view text) {
    return run_substitution_body(substitution_read(body, text), body, source, begin, line, text);
}

std::optional<int> ShellScriptInterpreter::try_alias_pipeline(const syntax::Pipeline& pipeline,
                                                              std::string_view source,
                                                              std::string_view terminator,
                                                              size_t line) {
    // POSIX mode and the bash dialect expand the aliases of a complete command before the
    // command runs. The native dialect expands the aliases of a pipeline, with its command
    // substitutions, when the pipeline runs. The expanded text does not expand again.
    if (config::is_posix_mode() || config::is_bash_mode() ||
        source.data() == expanded_alias_source || shell->get_aliases().empty() ||
        !shell->get_shell_option(ShellOption::ExpandAliases)) {
        return std::nullopt;
    }
    // A compound body expands its aliases when its own commands run.
    if (std::none_of(pipeline.commands.begin(), pipeline.commands.end(),
                     [&](const syntax::Command& stage) { return command_alias(stage, source); })) {
        return std::nullopt;
    }
    std::string text(source.substr(pipeline.span.begin, pipeline.span.end - pipeline.span.begin));
    if (!terminator.empty()) {
        text += ' ';
        text += terminator;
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
                text += '\n';
                pending_document = true;
            }
            const auto body = document->body;
            text.append(source.substr(body.begin, body.end - body.begin));
            if (body.end < source.size()) {
                text += document->delimiter;
                text += '\n';
            }
        }
    }
    const std::string expanded = parser->expand_aliases(text);
    if (expanded == text) {
        return std::nullopt;
    }
    return with_tree_command(line, [&] {
        int status;
        try {
            const auto replacement = syntax::parse_program(
                expanded, syntax::with_runtime_extensions(syntax::current_grammar_rules()));
            const auto previous = std::exchange(expanded_alias_source, expanded.data());
            status = execute_tree_list(replacement, expanded, 0, line);
            expanded_alias_source = previous;
        } catch (const syntax::SyntaxError&) {
            status = execute_source(expanded, line, true, true);
        }
        return input_stop_depth == block_depth() + 1 ? stop_input(status) : status;
    });
}

static bool word_part_has_expansion(const syntax::WordPart& part);

int ShellScriptInterpreter::execute_expanded_pipeline(const syntax::Pipeline& pipeline,
                                                      std::string_view source,
                                                      std::string_view terminator,
                                                      size_t pipeline_line) {
    const bool tail_exec = std::exchange(subshell_tail_exec_allowed_, false);
    if (pipeline.commands.empty()) {
        return 0;
    }
    std::optional<PipelineTimer> timer;
    if (pipeline.timed) {
        timer.emplace(pipeline.time_posix);
    }
    const size_t stage_count = pipeline.commands.size();
    // The descriptors that a stage keeps open for its command. See pin_command_redirections.
    struct KeptDescriptors {
        std::vector<int> fds;
        ~KeptDescriptors() {
            for (const int fd : fds) {
                cjsh_filesystem::safe_close(fd);
            }
        }
    } kept_descriptors;
    Command single_stage;
    std::vector<Command> pipeline_stages(stage_count > 1 ? stage_count : 0);
    Command* const stages = stage_count == 1 ? &single_stage : pipeline_stages.data();
    const auto prepare_stage = [&](Command& prepared, size_t i, size_t stage_line) -> int {
        const auto& stage = pipeline.commands[i];
        ActiveLineScope line_scope(stage_line + 1, source, stage.span.begin);
        if (tracks_bash_command_ && stage_count > 1 && stage.kind == syntax::CommandKind::Simple &&
            !trap_manager_action_running()) {
            variable_manager.set_bash_command(syntax::print_command(stage, source));
        }
        pending_assignment_exit_status.reset();
        try {
            std::optional<TreeNode> deferred_node;
            bool redirections_first = false;
            if (stage.kind == syntax::CommandKind::Subshell) {
                prepared.original_text =
                    source.substr(stage.span.begin, stage.span.end - stage.span.begin);
                // A subshell with redirections also runs in a child of the executor. That child
                // does the redirections, as in dash, Bash, and zsh. A copy of a replaced
                // descriptor in this process would stay open in each background command of
                // the subshell.
                prepared.subshell_job =
                    shell->is_job_control_enabled() || !stage.redirections.empty();
                prepared.subshell_stage = true;
                prepared.tree_action = [this, &stage, source, stage_line,
                                        job = prepared.subshell_job] {
                    return execute_subshell_body(
                        [&] {
                            return execute_tree_list(stage.lists.front(), source, stage.span.begin,
                                                     stage_line);
                        },
                        job, source.substr(stage.span.begin, stage.span.end - stage.span.begin));
                };
            } else if (stage.kind != syntax::CommandKind::Simple || stage.words.empty()) {
                TreeNode node{&stage, source, stage_line, i + 1, stage_count, 0};
                if (stage_count > 1 || !terminator.empty() || !stage.redirections.empty()) {
                    prepared.original_text =
                        source.substr(stage.span.begin, stage.span.end - stage.span.begin);
                }
                deferred_node = node;
            } else {
                // XCU 2.9.1 does the redirections of a command before it expands the prefix
                // assignments. dash, ksh, yash, and zsh do the same. Only an expansion and the
                // error of a readonly name can show the order.
                redirections_first =
                    config::is_posix_mode() && !stage.redirections.empty() &&
                    std::any_of(stage.assignments.begin(), stage.assignments.end(),
                                [source](const syntax::Word& word) {
                                    if (std::any_of(word.parts.begin(), word.parts.end(),
                                                    word_part_has_expansion)) {
                                        return true;
                                    }
                                    const auto text = source.substr(
                                        word.span.begin, word.span.end - word.span.begin);
                                    return readonly_manager_is_declared(
                                        std::string(text.substr(0, text.find('='))));
                                });
                expand_arguments(stage, source, prepared,
                                 redirections_first ? ArgumentPhase::Words : ArgumentPhase::All);
            }
            struct SavedNamedFdBinding {
                std::string name;
                bool had_value = false;
                std::string old_value;
            };
            auto saved_named_fds = std::make_shared<std::vector<SavedNamedFdBinding>>();
            std::vector<int> allocated_named_fds;
            auto restore_named_fds = [this, saved_named_fds] {
                for (auto it = saved_named_fds->rbegin(); it != saved_named_fds->rend(); ++it) {
                    if (it->had_value) {
                        (void)variable_manager.assign_variable(it->name, it->old_value, false);
                    } else {
                        (void)variable_manager.unset_variable(it->name);
                    }
                }
            };
            auto allocate_named_fd = [&]() -> int {
                int candidate = 10;
                while (candidate < 1024) {
                    const bool used_here =
                        std::find(allocated_named_fds.begin(), allocated_named_fds.end(),
                                  candidate) != allocated_named_fds.end() ||
                        prepared.redirects_fd(candidate);
                    if (!used_here && fcntl(candidate, F_GETFD) == -1 && errno == EBADF) {
                        allocated_named_fds.push_back(candidate);
                        return candidate;
                    }
                    ++candidate;
                }
                throw std::runtime_error("unable to allocate file descriptor");
            };
            for (const auto& redirect : stage.redirections) {
                auto type = tree_redirection_type(redirect);
                std::string value;
                const size_t redirection_index = prepared.redirection_order.size();
                if (redirect.here_document) {
                    value = here_document_body(source, *redirect.here_document);
                } else if (process_substitution(redirect.target)) {
                    value = source.substr(redirect.target.span.begin,
                                          redirect.target.span.end - redirect.target.span.begin);
                    auto substitution =
                        prepare_process_substitution(redirect.target.parts.front(), source);
                    substitution.destination = ProcessSubstitutionDestination::Redirection;
                    substitution.index = redirection_index;
                    prepared.process_substitutions.push_back(std::move(substitution));
                } else {
                    value = expand_redirection_target(redirect.target, source, redirect.op);
                }
                if (redirect.here_document && !redirect.here_document->quoted) {
                    expand_here_document(value, source);
                    if (parameter_expansion_failed()) {
                        restore_named_fds();
                        return 1;
                    }
                }
                int fd = redirect.fd;
                int target = -1;
                if (!redirect.fd_variable.empty()) {
                    if (type == CommandRedirectionType::Duplicate && value == "-") {
                        const auto existing =
                            variable_manager.get_variable_if_set(redirect.fd_variable);
                        int close_fd = -1;
                        if (!existing || existing->empty() ||
                            !numeric_utils::parse_int_strict(*existing, close_fd) || close_fd < 0) {
                            throw std::runtime_error("invalid file descriptor: " +
                                                     redirect.fd_variable);
                        }
                        prepared.add_redirection(CommandRedirectionType::Close, "", close_fd, -1);
                        continue;
                    }
                    const auto name =
                        redirect.fd_variable.substr(0, redirect.fd_variable.find('['));
                    if (!variable_manager.writable(name, "redirection")) {
                        throw std::runtime_error(redirect.fd_variable +
                                                 ": cannot assign file descriptor");
                    }
                    const int allocated_fd = allocate_named_fd();
                    const auto prior = variable_manager.get_variable_if_set(redirect.fd_variable);
                    saved_named_fds->push_back(
                        {redirect.fd_variable, prior.has_value(), prior.value_or("")});
                    if (!variable_manager.assign_variable(redirect.fd_variable,
                                                          std::to_string(allocated_fd), false)) {
                        throw std::runtime_error(redirect.fd_variable +
                                                 ": cannot assign file descriptor");
                    }
                    fd = allocated_fd;
                    if (type == CommandRedirectionType::Input) {
                        type = CommandRedirectionType::FdInput;
                    } else if (type == CommandRedirectionType::Output ||
                               type == CommandRedirectionType::StderrOutput) {
                        type = CommandRedirectionType::FdOutput;
                    }
                }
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
                                prepared.add_redirection(type, "", fd, target);
                            }
                            prepared.add_redirection(CommandRedirectionType::Close, "", target);
                            continue;
                        }
                    } else if (!digits && redirect.op == ">&" && fd == STDOUT_FILENO &&
                               redirect.fd_variable.empty() && !config::is_posix_mode()) {
                        type = CommandRedirectionType::BothOutput;
                    } else if (config::is_posix_mode()) {
                        throw std::runtime_error("invalid file descriptor: " + value);
                    } else {
                        throw std::runtime_error(value + ": ambiguous redirect");
                    }
                } else if (type == CommandRedirectionType::ReadWrite && fd < 0) {
                    fd = STDIN_FILENO;
                }
                prepared.add_redirection(type, std::move(value), fd, target);
                if (redirect.op == "&>>") {
                    prepared.add_redirection(CommandRedirectionType::Duplicate, "", STDERR_FILENO,
                                             STDOUT_FILENO);
                }
            }
            prepared.named_fds = allocated_named_fds;
            if (!saved_named_fds->empty()) {
                prepared.rollback_named_fds = restore_named_fds;
            }
            if (i < pipeline.operators.size() && pipeline.operators[i] == "|&") {
                prepared.add_redirection(CommandRedirectionType::Duplicate, "", STDERR_FILENO,
                                         STDOUT_FILENO);
            }
            if (redirections_first) {
                bool invoked = false;
                bool readonly_name = false;
                const int status = shell->executor->pin_command_redirections(
                    prepared,
                    [&] {
                        expand_arguments(stage, source, prepared, ArgumentPhase::Assignments);
                        // Report a readonly name while the redirections of the command apply.
                        std::vector<std::pair<std::string, std::string>> assignments;
                        const size_t first_word = prepared.collect_env_assignments(assignments);
                        readonly_name = !cjsh_env::remove_readonly_assignments(
                            assignments, first_word < prepared.args.size());
                        return readonly_name ? cjsh_env::readonly_assignment_exit() : 0;
                    },
                    kept_descriptors.fds, invoked);
                if (!invoked || readonly_name) {
                    // A redirection or an assignment failed. The stage starts no command and
                    // gives the status, so the pipeline applies its negation to it.
                    prepared.redirection_order.clear();
                    prepared.tree_action = [status] { return status; };
                } else if (status != 0) {
                    pending_assignment_exit_status.reset();
                    return status;
                }
            }
            prepared.empty_command_status =
                std::exchange(pending_assignment_exit_status, std::nullopt).value_or(0);
            if (deferred_node) {
                deferred_node->empty_command_status = prepared.empty_command_status;
                prepared.tree_action = [this, node = *deferred_node] {
                    return run_tree_node(node);
                };
                if (stage.kind == syntax::CommandKind::Simple && !allocated_named_fds.empty()) {
                    // Without a command word, the descriptors of {name}>file do not stay open.
                    prepared.tree_action = [action = std::move(prepared.tree_action),
                                            allocated_named_fds, restore_named_fds] {
                        const int status = action();
                        restore_named_fds();
                        for (const int descriptor : allocated_named_fds) {
                            cjsh_filesystem::safe_close(descriptor);
                        }
                        return status;
                    };
                }
            } else if (!prepared.tree_action && prepared.process_substitutions.empty() &&
                       (stage_count != 1 || pipeline.negated || !terminator.empty() ||
                        !prepared.redirection_order.empty())) {
                // The direct dispatch traces its own command. A command with a
                // redirection, a pipeline stage, and a negated or background command
                // write the trace here, before the redirections take effect. A command
                // with a process substitution writes it when the path is known.
                shell->trace_command(prepared.args, prepared.assignment_word_count);
            }
        } catch (const std::runtime_error& error) {
            if (prepared.rollback_named_fds) {
                prepared.rollback_named_fds();
            }
            pending_assignment_exit_status.reset();
            return handle_runtime_exception(error);
        }
        return 0;
    };
    const bool nounset = shell && shell->get_shell_option(ShellOption::Nounset);
    auto plain_param_is_side_effect_free = [&](const syntax::WordPart& part, bool quoted,
                                               bool allow_unset) -> bool {
        std::string_view param_name;
        if (!extract_plain_param_name(part, source, param_name) || param_name == "_" ||
            is_bash_dynamic_variable(param_name)) {
            return false;
        }
        const std::string name_str(param_name);
        const auto lookup = variable_manager.find_plain_scalar_ptr(name_str);
        if (!lookup.resolved) {
            return false;
        }
        if (lookup.value == nullptr) {
            return allow_unset && !nounset;
        }
        if (!quoted && lookup.value->find_first_of("*?[\\(") != std::string::npos) {
            return false;
        }
        return true;
    };
    auto word_is_side_effect_free_literal = [&](const syntax::Word& word,
                                                bool allow_unset_param) -> bool {
        if (word.parts.empty()) {
            return false;
        }
        for (size_t part_idx = 0; part_idx < word.parts.size(); ++part_idx) {
            const auto& part = word.parts[part_idx];
            switch (part.kind) {
                case syntax::WordPartKind::Literal: {
                    const std::string_view text = std::string_view(source).substr(
                        part.span.begin, part.span.end - part.span.begin);
                    if (part_idx == 0 && !text.empty() && text.front() == '~') {
                        return false;
                    }
                    if (text.find_first_of("*?[{}") != std::string_view::npos) {
                        return false;
                    }
                    break;
                }
                case syntax::WordPartKind::Escape:
                case syntax::WordPartKind::SingleQuoted:
                    break;
                case syntax::WordPartKind::Parameter:
                    if (!plain_param_is_side_effect_free(part, false, allow_unset_param)) {
                        return false;
                    }
                    break;
                case syntax::WordPartKind::DoubleQuoted: {
                    for (const auto& sub : part.parts()) {
                        if (sub.kind == syntax::WordPartKind::Literal ||
                            sub.kind == syntax::WordPartKind::Escape) {
                            continue;
                        }
                        if (sub.kind == syntax::WordPartKind::Parameter &&
                            plain_param_is_side_effect_free(sub, true, allow_unset_param)) {
                            continue;
                        }
                        return false;
                    }
                    break;
                }
                default:
                    return false;
            }
        }
        return true;
    };
    auto redirection_can_prepare_in_parent = [&](const syntax::Redirection& redirect) -> bool {
        if (redirect.here_document || !redirect.fd_variable.empty()) {
            return false;
        }
        if (redirect.op == "<<<") {
            return false;
        }
        if (redirect.op == ">&" || redirect.op == "<&") {
            if (redirect.target.parts.size() != 1 ||
                redirect.target.parts[0].kind != syntax::WordPartKind::Literal ||
                !redirect.target.parts[0].generated_text().empty()) {
                return false;
            }
            const std::string_view target = std::string_view(source).substr(
                redirect.target.span.begin, redirect.target.span.end - redirect.target.span.begin);
            if (target == "-") {
                return true;
            }
            const bool move = target.size() > 1 && target.back() == '-';
            const std::string_view digits = move ? target.substr(0, target.size() - 1) : target;
            int parsed = -1;
            return !digits.empty() &&
                   digits.find_first_not_of("0123456789") == std::string_view::npos &&
                   numeric_utils::parse_int_strict(digits, parsed) && parsed >= 0;
        }
        return word_is_side_effect_free_literal(redirect.target, false);
    };
    auto stage_can_prepare_in_parent = [&](const syntax::Command& stage) -> bool {
        if (stage.kind != syntax::CommandKind::Simple || !stage.assignments.empty() ||
            stage.words.empty()) {
            return false;
        }
        if (shell && shell->get_shell_option(ShellOption::Xtrace)) {
            return false;
        }
        for (size_t word_idx = 0; word_idx < stage.words.size(); ++word_idx) {
            if (!word_is_side_effect_free_literal(stage.words[word_idx], word_idx > 0)) {
                return false;
            }
        }
        return std::all_of(stage.redirections.begin(), stage.redirections.end(),
                           redirection_can_prepare_in_parent);
    };
    size_t stage_counted = pipeline.span.begin;
    size_t stage_line = pipeline_line;
    for (size_t i = 0; i < stage_count; ++i) {
        const auto& stage = pipeline.commands[i];
        stage_line += static_cast<size_t>(
            std::count(source.begin() + static_cast<std::ptrdiff_t>(stage_counted),
                       source.begin() + static_cast<std::ptrdiff_t>(stage.span.begin), '\n'));
        stage_counted = stage.span.begin;
        Command& stage_cmd = stage_count == 1 ? single_stage : pipeline_stages[i];
        stage_cmd.source_line = stage_line + 1;
        // POSIX: jobs prints the command that the user gave, as Bash, yash, and zsh do. Bash
        // also prints the text of each here-document. dash and yash print one line.
        if (stage.kind == syntax::CommandKind::Simple &&
            (terminator == "&" || shell->is_job_control_enabled())) {
            stage_cmd.job_text = config::is_bash_mode() ? syntax::print_command(stage, source)
                                                        : syntax::print_command_line(stage, source);
        }
        // Expansions of a background command must not change the parent shell.
        if ((stage_count > 1 || terminator == "&") && !stage_can_prepare_in_parent(stage)) {
            stage_cmd.original_text =
                source.substr(stage.span.begin, stage.span.end - stage.span.begin);
            stage_cmd.prepare_in_child = [&, i, stage_line](Command& prepared) {
                return prepare_stage(prepared, i, stage_line);
            };
        } else {
            const int status = prepare_stage(stage_cmd, i, stage_line);
            if (status != 0) {
                return status;
            }
        }
    }
    std::optional<std::string> last_argument;
    if (stage_count == 1 && terminator.empty() &&
        pipeline.commands.front().kind == syntax::CommandKind::Simple) {
        last_argument = single_stage.args.size() > single_stage.assignment_word_count
                            ? single_stage.args.back()
                            : std::string();
    }

    if (tail_exec && stage_count == 1 && !pipeline.negated && !pipeline.timed &&
        terminator.empty() && !single_stage.tree_action &&
        single_stage.process_substitutions.empty() &&
        !trap_manager_has_active_traps_for_current_pid()) {
        single_stage.tail_exec = true;
    }
    const bool direct = stage_count == 1 && !pipeline.negated && terminator.empty() &&
                        !single_stage.tree_action && single_stage.redirection_order.empty() &&
                        single_stage.process_substitutions.empty();
    stages[0].negate_pipeline = pipeline.negated;
    auto& last_stage = stages[stage_count - 1];
    last_stage.background = terminator == "&";
    last_stage.auto_background_on_stop = terminator == "&^" || terminator == "&^!";
    last_stage.auto_background_on_stop_silent = terminator == "&^!";
    if (stage_count == 1 && !direct) {
        pipeline_stages.push_back(std::move(single_stage));
    }
    const int status =
        direct ? dispatch_arguments(std::move(single_stage)) : run_pipeline(pipeline_stages);

    if (direct) {
        shell->executor->set_last_single_pipeline_status(status);
    }
    if (last_argument) {
        cjsh_env::set_underscore_variable(*last_argument);
    }
    return status;
}

int ShellScriptInterpreter::execute_source(const std::string& source, size_t first_line,
                                           bool aliases_expanded, bool skip_validation,
                                           bool sourced_file, bool input_text) {
    ValidationScope validation_scope(skip_validation_mode, skip_validation);
    std::optional<BashCommandScope> command_scope;
    if (sourced_file) {
        (void)command_scope.emplace(*this);
    }
    tracks_bash_command_ =
        tracks_bash_command_ ||
        (!config::is_posix_mode() && source.find("BASH_COMMAND") != std::string::npos);
    struct SourcedFileScope {
        size_t& depth;
        bool active;
        explicit SourcedFileScope(size_t& value, bool enabled) : depth(value), active(enabled) {
            if (active) {
                ++depth;
            }
        }
        ~SourcedFileScope() {
            if (active) {
                --depth;
            }
        }
    } sourced_scope(sourced_file_depth, sourced_file);
    syntax::GrammarRules rules = syntax::current_grammar_rules();
    size_t base = 0;  // the offset in source of the text that the parser reads
    std::optional<syntax::Parser> tree;
    tree.emplace(std::string_view(source), syntax::with_runtime_extensions(rules));
    size_t begin = 0;
    size_t line = first_line;  // the number of source lines before begin
    int status = 0;
    // set -v writes each input line when the shell reads the line, before the commands of
    // the line run. A line that the shell read before the option came on is not written.
    size_t echoed = 0;  // the offset after the last line that the shell read
    const auto echo_input = [&](size_t end_offset) {
        const size_t to = std::min(end_offset, source.size());
        if (to <= echoed) {
            return;
        }
        const size_t from = std::exchange(echoed, to);
        if (!input_text || !shell->get_shell_option(ShellOption::Verbose)) {
            return;
        }
        std::string lines = source.substr(from, to - from);
        if (lines.back() != '\n') {
            lines.push_back('\n');
        }
        std::cerr << lines;
    };
    // The shell read the line of OFFSET to its end. A syntax error is in that line.
    const auto echo_line = [&](size_t offset) {
        const size_t newline = offset < source.size() ? source.find('\n', offset) : source.npos;
        echo_input(newline == source.npos ? source.size() : newline + 1);
    };
    // A quote that stays open makes the parser read to the end of the source.
    const auto echo_error = [&](size_t offset) {
        echo_line(std::max(offset, base + tree->offset()));
    };
    const auto parse_error_message = [&](const syntax::SyntaxError& error, size_t offset) {
        const auto prefix = std::string_view(source).substr(0, std::min(offset, source.size()));
        const size_t error_line =
            first_line + 1 + static_cast<size_t>(std::count(prefix.begin(), prefix.end(), '\n'));
        std::string message = "line " + std::to_string(error_line) + ": " + error.what();
        if (error.expected() == "'in'" && error.opener_offset() != static_cast<size_t>(-1)) {
            const size_t opener = std::min(base + error.opener_offset(), source.size());
            if (source.substr(opener, 4) == "case") {
                message += "; missing 'in' keyword";
            }
        }
        if (error.expected() == "'do'" && error.opener_offset() != static_cast<size_t>(-1)) {
            const size_t opener = std::min(base + error.opener_offset(), source.size());
            if (source.substr(opener, 3) == "for") {
                message += "; expected 'in' before the loop list";
            }
        }
        if (!get_error_source().empty()) {
            size_t opener_line = error_line;
            if (error.opener_offset() != static_cast<size_t>(-1)) {
                const size_t opener = std::min(base + error.opener_offset(), source.size());
                const auto opener_prefix = std::string_view(source).substr(0, opener);
                opener_line = first_line + 1 +
                              static_cast<size_t>(
                                  std::count(opener_prefix.begin(), opener_prefix.end(), '\n'));
            }
            message +=
                " (line " + std::to_string(opener_line) + ", source " + get_error_source() + ")";
        }
        return message;
    };
    for (;;) {
        std::optional<syntax::List> command;
        size_t end = 0;
        try {
            command = tree->next_complete_command();
            end = base + tree->offset();
        } catch (const syntax::FatalSyntaxError& error) {
            echo_error(base + error.offset());
            print_error({ErrorType::SYNTAX_ERROR,
                         "",
                         parse_error_message(error, base + error.offset()),
                         {}});
            return 2;
        } catch (const syntax::SyntaxError& error) {
            const size_t failed = base + error.offset();
            echo_error(failed);
            const size_t opener = error.opener_offset() == static_cast<size_t>(-1)
                                      ? source.size()
                                      : std::min(base + error.opener_offset(), source.size());
            std::string_view header =
                std::string_view(source).substr(opener, std::min(failed, source.size()) - opener);
            const bool starts_if =
                header.size() >= 2 && header.substr(0, 2) == "if" &&
                (header.size() == 2 || std::isspace(static_cast<unsigned char>(header[2])));
            if (starts_if) {
                header.remove_prefix(2);
            }
            const bool missing_if_condition =
                error.expected() == "'then'" && starts_if &&
                std::all_of(header.begin(), header.end(),
                            [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); });
            // An alias can supply a keyword or a parenthesis. The lines up to the error
            // run again with their aliases expanded, as in the legacy executor.
            if (!aliases_expanded && !shell->get_aliases().empty() &&
                (config::is_posix_mode() || shell->get_shell_option(ShellOption::ExpandAliases))) {
                size_t stop = std::min(source.find('\n', failed), source.size());
                std::string text = source.substr(begin, stop - begin);
                std::string expanded = parser->expand_aliases(text);
                // An alias can leave the command open, as alias s=';;' does in a case
                // command. The next lines then continue it.
                while (expanded != text && stop < source.size() &&
                       !syntax::CompletenessCheck().complete(
                           expanded, syntax::with_runtime_extensions(rules))) {
                    stop = std::min(source.find('\n', stop + 1), source.size());
                    text = source.substr(begin, stop - begin);
                    expanded = parser->expand_aliases(text);
                }
                bool parses = expanded != text;
                try {
                    syntax::Parser probe(expanded, syntax::with_runtime_extensions(rules));
                    while (parses && probe.next_complete_command()) {
                    }
                } catch (const syntax::SyntaxError&) {
                    parses = false;
                }
                if (parses) {
                    echo_line(stop);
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
            // No part of the complete command that has the error runs, as in bash and dash.
            if (config::is_posix_mode() && !get_error_source().empty() && missing_if_condition &&
                error.opener_offset() != static_cast<size_t>(-1)) {
                const auto opener_prefix = std::string_view(source).substr(0, opener);
                const size_t opener_line = first_line + 1 +
                                           static_cast<size_t>(std::count(
                                               opener_prefix.begin(), opener_prefix.end(), '\n'));
                const std::string location = " (line " + std::to_string(opener_line) + ", source " +
                                             get_error_source() + ")";
                print_error(
                    {ErrorType::SYNTAX_ERROR,
                     "",
                     "[SYN004] 'if' statement missing condition and 'then' keyword" + location,
                     {}});
            } else {
                print_error({ErrorType::SYNTAX_ERROR, "", parse_error_message(error, failed), {}});
            }
            const bool eval_or_dot = eval_execution_depth != 0 || sourced_file_depth != 0;
            if (eval_or_dot && config::is_posix_mode()) {
                // The error belongs to eval or dot. The command prefix removes the exit.
                const int result = posix_eval_syntax_error(2);
                return cjsh_env::exit_requested() ? stop_input(result) : result;
            }
            const bool missing_redirection_target =
                error.expected().rfind("a word after '", 0) == 0;
            if (missing_redirection_target && eval_or_dot) {
                return 2;
            }
            // A trap action with a syntax error does not end a shell outside POSIX mode.
            if (block_depth() == 0 && (config::is_posix_mode() || !trap_manager_action_running())) {
                return stop_input(cjsh_env::script_error_exit(2));
            }
            if (config::is_posix_mode()) {
                return stop_input(cjsh_env::posix_error_exit(2));
            }
            return 2;
        }
        if (!command) {
            echo_input(source.size());
            return status;
        }
        const std::string_view view = std::string_view(source).substr(base);
        const size_t text_line = line;
        line += static_cast<size_t>(std::count(source.begin() + static_cast<std::ptrdiff_t>(begin),
                                               source.begin() + static_cast<std::ptrdiff_t>(end),
                                               '\n'));
        input_stop_depth = 0;
        auto text = std::string_view(source).substr(begin, end - begin);
        // POSIX and Bash modes expand aliases in the text of a complete command before
        // it runs, so an alias defined on the same line does not affect later commands on
        // that line. Native mode expands the alias of each simple command when it runs.
        std::string expanded;
        const bool preexpand_aliases =
            config::is_posix_mode() ||
            (config::is_bash_mode() && shell->get_shell_option(ShellOption::ExpandAliases));
        if (!aliases_expanded && preexpand_aliases && !shell->get_aliases().empty()) {
            expanded = parser->expand_aliases(std::string(text));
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
                text = std::string_view(source).substr(begin, end - begin);
                expanded = parser->expand_aliases(std::string(text));
                check.reset();
            }
        }
        echo_input(end);
        if (!expanded.empty() && expanded != text) {
            status = execute_source(expanded, text_line, true);
        } else {
            const auto previous_source =
                std::exchange(expanded_alias_source, aliases_expanded ? view.data() : nullptr);

            list_abort_ = false;
            status = execute_tree_list(*command, view, begin - base, text_line, true);
            list_abort_ = false;
            expanded_alias_source = previous_source;
        }
        begin = end;
        if (control_flow.pending() || cjsh_env::exit_requested() ||
            input_stop_depth == block_depth() + 1 ||
            shell_script_interpreter::detail::is_terminating_signal_exit_code(status) ||
            parameter_expansion_failed()) {
            return status;
        }
        // cjshopt dialect and shopt can change the grammar for the next command.
        const syntax::GrammarRules current = syntax::current_grammar_rules();
        if (std::memcmp(&current, &rules, sizeof(rules)) != 0) {
            rules = current;
            base = begin;
            tree.emplace(std::string_view(source).substr(base),
                         syntax::with_runtime_extensions(rules));
        }
    }
}

static bool literal_start(const syntax::Word& word) {
    return !word.parts.empty() && word.parts.front().kind == syntax::WordPartKind::Literal;
}

int ShellScriptInterpreter::execute_conditional(const std::vector<syntax::Word>& words,
                                                std::string_view source) {
    if (config::is_posix_mode()) {
        print_error({ErrorType::INVALID_ARGUMENT, "[[", "'[[' is disabled in POSIX mode", {}});
        return 2;
    }
    const auto text = [&](size_t i) {
        const auto span = words[i].span;
        return source.substr(span.begin, span.end - span.begin);
    };
    const auto value = [&](size_t i) {
        return words[i].parts.empty() ? std::string(text(i))
                                      : expand_match_word(words[i], source, false, true);
    };
    const auto regex_word = [&](size_t i) {
        syntax::Word word = words[i];
        if (word.parts.empty()) {
            return std::string(text(i));
        }
        std::string expression;
        const auto tilde = tilde_prefix(word, source);
        if (const auto home = tilde ? tilde_home(*tilde, source) : std::nullopt) {
            // The home directory is text, not an expression.
            for (const char ch : *home) {
                if (std::string_view("\\.^$|()[]{}*+?").find(ch) != std::string_view::npos) {
                    expression += '\\';
                }
                expression += ch;
            }
            word = word_after_tilde_prefix(word, *tilde);
        }
        for (size_t n = 0; n < word.parts.size(); ++n) {
            const auto& part = word.parts[n];
            if (part.kind == syntax::WordPartKind::Literal && n + 1 < word.parts.size() &&
                word.parts[n + 1].kind == syntax::WordPartKind::DoubleQuoted &&
                part.span.end == word.parts[n + 1].span.begin &&
                source.substr(part.span.begin, part.span.end - part.span.begin) == "$") {
                continue;
            }
            const bool quoted = part.kind == syntax::WordPartKind::SingleQuoted ||
                                part.kind == syntax::WordPartKind::DoubleQuoted ||
                                part.kind == syntax::WordPartKind::DollarSingleQuoted ||
                                part.kind == syntax::WordPartKind::Escape;
            std::string expanded;
            (void)expand_value_part(part, source, false, expanded);
            for (const char ch : expanded) {
                if (quoted &&
                    std::string_view("\\.^$|()[]{}*+?").find(ch) != std::string_view::npos) {
                    expression += '\\';
                }
                expression += ch;
            }
        }
        return expression;
    };
    const auto literal = [&](size_t i) {
        return words[i].parts.size() == 1 &&
               words[i].parts.front().kind == syntax::WordPartKind::Literal;
    };
    // The parity of the ! operators directly before a term.
    bool inverted = false;
    const auto trace = [&](std::string_view left, std::string_view op, std::string_view right) {
        const auto operand = [](std::string_view text) { return text.empty() ? "''" : text; };
        std::string line = std::exchange(inverted, false) ? "[[ ! " : "[[ ";
        line.append(left).append(op) += ' ';
        prompt::write_trace_line(line.append(operand(right)) + " ]]");
    };
    const auto binary = [&](size_t left_word, std::string_view op) {
        const auto left = value(left_word);
        const size_t right_word = left_word + 2;
        const auto trace_with = [&](std::string_view right) {
            if (traces()) {
                trace((left.empty() ? "''" : left) + " ", op, right);
            }
        };
        if (op == "=~") {
            const auto expression = regex_word(right_word);
            trace_with(expression);
            return match_regular_expression(left, expression);
        }
        if (op == "==" || op == "=" || op == "!=") {
            struct ScopedExtglob {
                bool saved;
                ~ScopedExtglob() {
                    config::extglob_enabled = saved;
                }
            } extglob_guard{config::extglob_enabled};
            config::extglob_enabled = true;
            const auto pattern = expand_match_word(words[right_word], source, true, true);
            trace_with(pattern);
            const bool nocasematch =
                shell != nullptr && shell->get_shell_option(ShellOption::Nocasematch);
            const bool match =
                nocasematch ? pattern_matcher.matches_pattern(string_utils::to_lower_copy(left),
                                                              string_utils::to_lower_copy(pattern))
                            : pattern_matcher.matches_pattern(left, pattern);
            return match == (op != "!=") ? 0 : 1;
        }
        const auto right = value(right_word);
        trace_with(right);
        if (op == "<" || op == ">") {
            const int order = std::strcoll(left.c_str(), right.c_str());
            return (op == "<" ? order < 0 : order > 0) ? 0 : 1;
        }
        if (const auto result =
                test_expression_utils::evaluate_file_comparison(left, std::string(op), right)) {
            return *result ? 0 : 1;
        }
        try {
            const auto numeric = test_expression_utils::evaluate_numeric_comparison(
                std::to_string(evaluate_arithmetic_expression(left)), std::string(op),
                std::to_string(evaluate_arithmetic_expression(right)));
            return numeric.value_or(false) ? 0 : 1;
        } catch (const ArithmeticError& error) {
            print_error({ErrorType::RUNTIME_ERROR, "[[", error.what(), {}});
            return 1;
        }
    };
    const auto unary = [&](std::string_view op, size_t operand_word) {
        auto operand = value(operand_word);
        if (traces()) {
            trace("", op, operand);
        }
        if (op == "-v" && literal_start(words[operand_word])) {
            // The expansion of m[$key] is the key itself. A quoted 'm[$key]' is data.
            operand = variable_manager.quote_associative_subscript(std::move(operand));
        }
        return evaluate_unary_condition(std::string(op), operand) ? 0 : 1;
    };
    // The parser accepted the words, so each operator has its operands. With RUN false, the
    // functions only move the position.
    size_t pos = 0;
    const auto is_operator = [&](std::string_view op) {
        return pos < words.size() && words[pos].parts.empty() && text(pos) == op;
    };
    const auto term = [&](const auto& self, const auto& list, bool run) -> int {
        if (literal(pos) && text(pos) == "!") {
            ++pos;
            inverted = !inverted;
            const int status = self(self, list, run);
            return status <= 1 ? static_cast<int>(status == 0) : status;
        }
        if (is_operator("(")) {
            ++pos;
            inverted = false;
            const int status = list(self, list, run);
            ++pos;
            return status;
        }
        const size_t first = pos++;
        if (literal(first) && syntax::is_condition_unary_operator(text(first))) {
            ++pos;
            return run ? unary(text(first), first + 1) : 0;
        }
        const bool has_operator = pos < words.size() &&
                                  (words[pos].parts.empty() || literal(pos)) &&
                                  syntax::is_condition_binary_operator(text(pos));
        if (has_operator) {
            const auto op = text(pos);
            pos += 2;
            return run ? binary(first, op) : 0;
        }
        return run ? unary("-n", first) : 0;
    };
    const auto list = [&](const auto& term_function, const auto& self, bool run) -> int {
        const auto conjunction = [&](bool active) {
            int status = term_function(term_function, self, active);
            while (is_operator("&&")) {
                ++pos;
                const int next = term_function(term_function, self, active && status == 0);
                status = status == 0 ? next : status;
            }
            return status;
        };
        int status = conjunction(run);
        while (is_operator("||")) {
            ++pos;
            const int next = conjunction(run && status == 1);
            status = status == 1 ? next : status;
        }
        return status;
    };
    return list(term, list, true);
}

std::string ShellScriptInterpreter::expand_substitutions(std::string text) {
    expand_here_document(text);
    return text;
}

// Run the ERR trap after a command that returned status. True when errexit ends the shell.
bool ShellScriptInterpreter::failure_stops_shell(int status) {
    if (status == 0) {
        return false;
    }
    // Bash skips the trap after an expansion error. After an arithmetic error it also
    // ignores errexit and continues at the next line.
    const bool line_dropped = list_abort_;
    if (!line_dropped || !config::is_bash_mode()) {
        shell_script_interpreter::detail::run_err_trap(status);
        list_abort_ = line_dropped;
    } else if (arithmetic_abort_) {
        return false;
    }
    return shell->should_abort_on_nonzero_exit(status);
}

ShellScriptInterpreter::BashCommandScope::BashCommandScope(ShellScriptInterpreter& interpreter)
    : interpreter_(interpreter), saved_(interpreter.variable_manager.bash_command()) {
}

ShellScriptInterpreter::BashCommandScope::~BashCommandScope() {
    interpreter_.variable_manager.set_bash_command(std::move(saved_));
}

namespace {

bool is_expansion_region(const syntax::Region& region, std::string_view text) {
    switch (region.kind) {
        case syntax::RegionKind::Parameter:
        case syntax::RegionKind::CommandSubstitution:
        case syntax::RegionKind::Backquote:
        case syntax::RegionKind::ProcessSubstitution:
            return true;
        case syntax::RegionKind::Arithmetic:
            // The (( )) command is literal text. Only $(( )) expands.
            return text[region.span.begin] == '$';
        default:
            return false;
    }
}

[[noreturn]] void throw_unclosed_expansion(const syntax::Region& region) {
    switch (region.kind) {
        case syntax::RegionKind::Parameter:
            throw syntax::SyntaxError("unterminated parameter expansion: missing '}'",
                                      region.span.begin);
        case syntax::RegionKind::Backquote:
            throw syntax::SyntaxError("unterminated backquote", region.span.begin);
        default:
            throw syntax::SyntaxError("unexpected end of file (expected ')')", region.span.begin);
    }
}

// Return TEXT with the unclosed quote or escape at BEGIN closed as bash closes it in
// shell-expand-line. Bash drops the last character of an unclosed '...' or "...".
// After a literal $, it keeps the text, and the $ stays literal. A backslash at the
// end escapes nothing and goes away.
std::string close_unclosed_region(const std::string& text, const syntax::Region& region,
                                  bool literal_dollar) {
    const size_t begin = region.span.begin;
    switch (region.kind) {
        case syntax::RegionKind::Escape:
            return text.substr(0, begin);
        case syntax::RegionKind::SingleQuoted: {
            std::string content = text.substr(begin + 1);
            if (!content.empty()) {
                content.pop_back();
            }
            return text.substr(0, begin + 1) + content + "'";
        }
        case syntax::RegionKind::DollarSingleQuoted:
            // The $ becomes literal, and the next ' starts a plain single quote.
            if (text.find('\'', begin + 2) == std::string::npos) {
                return text.substr(0, begin) + "\\" + text.substr(begin) + "'";
            }
            return text.substr(0, begin) + "\\" + text.substr(begin);
        default: {
            std::string content = text.substr(begin + 1);
            if (!literal_dollar && !content.empty()) {
                content.pop_back();
            }
            const size_t last = content.find_last_not_of('\\');
            const size_t backslashes = content.size() - (last == std::string::npos ? 0 : last + 1);
            if (backslashes % 2 != 0) {
                content.pop_back();
            }
            std::string closed =
                literal_dollar ? text.substr(0, begin - 1) + "\\$" : text.substr(0, begin);
            closed += '"' + content + '"';
            // A construct that the quote cuts or leaves open is an error, as in bash.
            for (const auto& inner : syntax::scan_words(closed).regions) {
                if (inner.span.begin > closed.size() - content.size() - 2 && !inner.closed &&
                    is_expansion_region(inner, closed)) {
                    throw_unclosed_expansion(inner);
                }
            }
            return closed;
        }
    }
}

// Return the line as the source of one word, as bash reads it in shell-expand-line.
// Each character outside quotes and expansions becomes literal. With TILDE_PREFIX, a ~
// at the start stays a tilde prefix. Throw syntax::SyntaxError for an unclosed expansion.
std::string literal_word_source(std::string text, bool tilde_prefix) {
    for (;;) {
        std::string word;
        size_t pos = 0;
        const auto append_literal = [&](size_t end) {
            for (; pos < end; ++pos) {
                const auto ch = static_cast<unsigned char>(text[pos]);
                if (ch == '\n') {
                    word += "'\n'";
                } else if (std::isalnum(ch) != 0 || ch >= 0x80 ||
                           (ch == '~' && pos == 0 && tilde_prefix)) {
                    word += static_cast<char>(ch);
                } else {
                    word += '\\';
                    word += static_cast<char>(ch);
                }
            }
        };
        std::optional<std::string> rewritten;
        for (const auto& region : syntax::scan_words(text).regions) {
            const size_t begin = region.span.begin;
            if (begin < pos) {
                continue;
            }
            const bool expansion = is_expansion_region(region, text);
            const bool quote = region.kind == syntax::RegionKind::Escape ||
                               region.kind == syntax::RegionKind::SingleQuoted ||
                               region.kind == syntax::RegionKind::DollarSingleQuoted ||
                               region.kind == syntax::RegionKind::DoubleQuoted;
            const bool literal_dollar = region.kind == syntax::RegionKind::DoubleQuoted &&
                                        begin > pos && text[begin - 1] == '$';
            if (!region.closed && expansion) {
                throw_unclosed_expansion(region);
            }
            if (!region.closed && quote) {
                rewritten = close_unclosed_region(text, region, literal_dollar);
                break;
            }
            if (region.kind == syntax::RegionKind::Comment) {
                // In one word, # is literal and the rest of the line expands.
                append_literal(begin + 1);
                return word + literal_word_source(text.substr(pos), false);
            }
            if (!expansion && !quote) {
                // The inner regions of the other constructs still expand.
                continue;
            }
            // As in bash, $"..." expands as "...".
            append_literal(literal_dollar ? begin - 1 : begin);
            word.append(text, begin, region.span.end - begin);
            pos = region.span.end;
        }
        if (rewritten) {
            text = std::move(*rewritten);
            continue;
        }
        append_literal(text.size());
        return word;
    }
}

}  // namespace

std::optional<std::string> ShellScriptInterpreter::expand_line_as_word(std::string_view line) {
    std::string source;
    syntax::List list;
    try {
        source = ": " + literal_word_source(std::string(line), true);
        list = syntax::parse_program(source, syntax::current_grammar_rules());
    } catch (const syntax::SyntaxError& error) {
        print_error({ErrorType::SYNTAX_ERROR, "", error.what(), {}});
        set_last_status(1);
        return std::nullopt;
    }
    if (list.items.size() != 1 || list.items.front().and_or.pipelines.size() != 1 ||
        list.items.front().and_or.pipelines.front().commands.size() != 1) {
        return std::nullopt;
    }
    const syntax::Command& command = list.items.front().and_or.pipelines.front().commands.front();
    if (command.kind != syntax::CommandKind::Simple || command.words.size() != 2 ||
        !command.assignments.empty() || !command.redirections.empty()) {
        return std::nullopt;
    }

    // The printf arguments give each process substitution the path of its pipe.
    Command printf_command;
    printf_command.args = {"builtin", "printf", "%s\\0"};
    const size_t first_field = printf_command.args.size();
    {
        struct NoglobScope {
            bool previous;
            ~NoglobScope() {
                shell->set_shell_option(ShellOption::Noglob, previous);
            }
        } noglob{shell->get_shell_option(ShellOption::Noglob)};
        shell->set_shell_option(ShellOption::Noglob, true);
        pending_assignment_exit_status.reset();
        try {
            expand_word_fields(command.words[1], source, printf_command.args,
                               &printf_command.process_substitutions);
        } catch (const std::runtime_error& error) {
            // Report the error as a command with this word reports it.
            set_last_status(handle_runtime_exception(error));
            return std::nullopt;
        }
    }
    // As in bash, $? is the status of the last command substitution.
    if (pending_assignment_exit_status) {
        set_last_status(*std::exchange(pending_assignment_exit_status, std::nullopt));
    }

    std::vector<std::string> fields(printf_command.args.begin() + first_field,
                                    printf_command.args.end());
    if (!printf_command.process_substitutions.empty()) {
        // As in bash, each process substitution runs, and its path replaces it.
        const auto captured = exec_utils::execute_with_stdout_capture(
            [&] { return shell->executor->execute_pipeline({printf_command}); }, false);
        if (captured.exit_code != 0) {
            return std::nullopt;
        }
        fields.clear();
        for (size_t begin = 0; begin < captured.output.size();) {
            const size_t end = captured.output.find('\0', begin);
            if (end == std::string::npos) {
                break;
            }
            fields.push_back(captured.output.substr(begin, end - begin));
            begin = end + 1;
        }
    }
    std::string expanded;
    for (const auto& field : fields) {
        if (&field != &fields.front()) {
            expanded += ' ';
        }
        expanded += field;
    }
    return expanded;
}

int ShellScriptInterpreter::execute_eval(const std::string& source) {
    if (cjsh_env::stack_nearly_exhausted()) {
        throw std::runtime_error("eval: maximum nesting depth exceeded");
    }
    ++eval_execution_depth;
    struct EvalScope {
        size_t& depth;
        ~EvalScope() {
            --depth;
        }
    } scope{eval_execution_depth};
    const BashCommandScope command_scope(*this);
    // Bash counts the lines from the line of eval. dash and zsh start at 1.
    const size_t line = config::is_bash_mode() ? ActiveLineScope::current_line() : 0;
    // With set -v, Bash also writes the text that eval reads. dash and zsh do not.
    return execute_source(source, line > 0 ? line - 1 : 0, false, false, false,
                          config::is_bash_mode());
}

bool ShellScriptInterpreter::run_debug_trap() {
    return !trap_manager_has_active_debug_trap() || trap_manager_execute_debug_trap() == 0 ||
           !shell->get_shell_option(ShellOption::Extdebug);
}

// Set BASH_COMMAND and run the DEBUG trap for each command that the pipeline itself starts. A
// loop and a case command do this in execute_compound. Return false to skip the pipeline.
bool ShellScriptInterpreter::announce_pipeline(const syntax::Pipeline& pipeline,
                                               std::string_view source, std::string_view terminator,
                                               size_t pipeline_line) {
    const bool tracks = tracks_bash_command_ && !trap_manager_action_running();
    if (!tracks && !trap_manager_has_active_debug_trap()) {
        return true;
    }
    const bool alone = pipeline.commands.size() == 1 && terminator.empty();
    bool proceed = true;
    for (const auto& command : pipeline.commands) {
        const bool simple = command.kind == syntax::CommandKind::Simple;
        const bool condition = command.kind == syntax::CommandKind::Test ||
                               command.kind == syntax::CommandKind::Arithmetic;
        // Bash sets the text of a subshell only for the ERR trap.
        if (tracks && (simple || condition ||
                       (command.kind == syntax::CommandKind::Subshell && alone &&
                        trap_manager_has_active_err_trap()))) {
            variable_manager.set_bash_command(syntax::print_command(command, source));
        }
        if (simple || (condition && alone)) {
            const size_t line =
                pipeline_line + count_lines(source, pipeline.span.begin, command.span.begin);
            ActiveLineScope scope(line + 1, source, command.span.begin);
            proceed = run_debug_trap() && proceed;
        }
    }
    return proceed;
}

int ShellScriptInterpreter::execute_compound(const syntax::Command& command,
                                             std::string_view source, size_t line) try {
    const bool compound_tail = std::exchange(subshell_tail_exec_allowed_, false);
    // Run a nested list of this command. Its lines count from the command.
    const auto run = [&](const syntax::List& list) {
        return execute_tree_list(list, source, command.span.begin, line);
    };
    // Each iteration starts at the same source line.
    const auto prepare_loop_list = [&](const syntax::List& list) {
        const size_t first_line = line + count_lines(source, command.span.begin, list.span.begin);
        return [&, first_line] {
            return execute_tree_list(list, source, list.span.begin, first_line);
        };
    };
    // Set BASH_COMMAND and run the DEBUG trap for the head of a loop or a case command.
    const auto announce = [&](const auto& text) {
        if (tracks_bash_command_ && !trap_manager_action_running()) {
            variable_manager.set_bash_command(text());
        }
        return run_debug_trap();
    };
    const auto head = [&] { return syntax::print_command_head(command, source); };
    // Trace and announce the head of a loop or a case command. dash has no trace for a head.
    const auto announce_head = [&] {
        if (traces() && !config::is_posix_mode()) {
            std::string text = head();
            text.resize(text.find_last_not_of(' ') + 1);
            prompt::write_trace_line(text);
        }
        return announce(head);
    };
    // True when the command must not go on after a list returned status.
    const auto stopped = [&](int status) {
        return control_flow.pending() || cjsh_env::exit_requested() || list_abort_ ||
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
            subshell_tail_exec_allowed_ = compound_tail;
            return run(command.lists.front());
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
                    subshell_tail_exec_allowed_ = compound_tail;
                    return run(lists[i + 1]);
                }
            }
            if (i < lists.size()) {
                subshell_tail_exec_allowed_ = compound_tail;
                return run(lists[i]);
            }
            return 0;
        }
        case syntax::CommandKind::While:
        case syntax::CommandKind::Until: {
            LoopScope loop_scope(*this);
            const auto run_condition = prepare_loop_list(command.lists[0]);
            const auto run_body = prepare_loop_list(command.lists[1]);
            int status = 0;
            for (;;) {
                if (auto signal =
                        shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                int condition;
                {
                    Shell::ErrexitScope scope(shell.get());
                    condition = run_condition();
                }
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
                status = run_body();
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
            } else {
                for (const auto& word : command.words) {
                    expand_command_word(word, source, items);
                }
            }
            if (parameter_expansion_failed()) {
                return 1;
            }
            LoopScope loop_scope(*this);
            const auto run_body = prepare_loop_list(command.lists.front());
            int status = 0;
            bool show_menu = true;
            if (!is_for && !announce_head()) {
                return 0;
            }
            for (size_t i = 0; is_for ? i < items.size() : !items.empty(); ++i) {
                if (auto signal =
                        shell_script_interpreter::detail::collect_pending_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                if (is_for) {
                    if (!announce_head()) {
                        continue;
                    }
                    if (!assign_loop_variable(command.name, items[i])) {
                        return set_last_status(
                            config::is_posix_mode() ? cjsh_env::posix_error_exit(2) : 1);
                    }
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
                    // Read the line as bash does, with the read builtin. Later readers of
                    // standard input then get the bytes after this line.
                    if (read_command({"read"}, shell.get()) != 0) {
                        std::cerr << '\n';
                        return 1;
                    }
                    const std::string reply = variable_manager.get_variable_value("REPLY");
                    if (reply.empty()) {
                        show_menu = true;
                        continue;
                    }
                    // A number outside the list selects nothing.
                    std::string selected_value;
                    if (auto selected_index = parse_select_choice(reply, items.size())) {
                        selected_value = items[*selected_index];
                    }
                    if (!assign_loop_variable(command.name, selected_value)) {
                        return set_last_status(1);
                    }
                }
                status = run_body();
                if (loop_ends(status)) {
                    return status;
                }
            }
            return status;
        }
        case syntax::CommandKind::Case: {
            if (!announce_head()) {
                return 0;
            }
            const syntax::Word& subject_word = command.words.front();
            std::string value_storage;
            std::string_view value_view;
            bool fast_subject = false;
            if (subject_word.parts.size() == 1 && &subject_word.parts[0] != skipped_part_ &&
                !shell->get_shell_option(ShellOption::Nounset)) {
                std::string_view param_name;
                if (extract_plain_param_name(subject_word.parts[0], source, param_name)) {
                    const auto lookup =
                        variable_manager.find_plain_scalar_ptr(std::string(param_name));
                    if (lookup.resolved) {
                        if (lookup.value != nullptr) {
                            value_view = *lookup.value;
                        }
                        fast_subject = true;
                    }
                }
            }
            if (!fast_subject) {
                value_storage = expand_match_word(subject_word, source, false, true);
                if (parameter_expansion_failed()) {
                    return 1;
                }
                value_view = value_storage;
            }
            const bool nocasematch = !config::is_posix_mode() && shell != nullptr &&
                                     shell->get_shell_option(ShellOption::Nocasematch);
            // Copy the subject before code runs that can change or free the variable.
            const auto own_subject = [&] {
                if (fast_subject) {
                    value_storage.assign(value_view.data(), value_view.size());
                    value_view = value_storage;
                    fast_subject = false;
                }
            };
            int status = 0;
            bool fall_through = false;  // the last body ended with ;&
            for (const auto& item : command.items) {
                if (!fall_through) {
                    const auto matches = [&](const syntax::Word& word) {
                        if (!nocasematch && word.parts.size() == 1 &&
                            word.parts[0].kind == syntax::WordPartKind::Literal &&
                            word.parts[0].generated_text().empty() &&
                            &word.parts[0] != skipped_part_) {
                            const std::string_view raw_pattern =
                                source.substr(word.span.begin, word.span.end - word.span.begin);
                            bool matched = false;
                            if (is_simple_case_literal_match(value_view, raw_pattern, matched)) {
                                return matched;
                            }
                        }
                        own_subject();
                        const std::string pat = expand_match_word(word, source, true, true);
                        if (nocasematch) {
                            return pattern_matcher.matches_pattern(
                                string_utils::to_lower_copy(value_storage),
                                string_utils::to_lower_copy(pat), false);
                        }
                        return pattern_matcher.matches_pattern(value_storage, pat, false);
                    };
                    if (!std::any_of(item.patterns.begin(), item.patterns.end(), matches)) {
                        continue;
                    }
                }
                if (item.terminator == ";;&") {
                    own_subject();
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
            definition->defined_source =
                !error_source.empty() ? error_source : variable_manager.get_variable_value("0");
            functions[command.name] = std::move(definition);
            if (exported_function_manager_is(command.name)) {
                exported_function_manager_set(
                    command.name,
                    get_function_definition_text(command.name).value_or(command.name));
            }
            return 0;
        }
        case syntax::CommandKind::Arithmetic: {
            long long value = 0;
            try {
                if (!evaluate_arithmetic_part(command.words.front().parts.front(), source, value,
                                              traces())) {
                    return 1;
                }
            } catch (const ArithmeticError& error) {
                print_error({ErrorType::RUNTIME_ERROR, "((", error.what(), {}});
                return 1;
            }
            return value == 0 ? 1 : 0;
        }
        case syntax::CommandKind::Test:
            return execute_conditional(command.words, source);
        case syntax::CommandKind::ArithmeticFor: {
            const auto& parts = command.words;
            const auto evaluate = [&](const syntax::Word& word, long long& value) {
                if (!announce([&] { return syntax::print_loop_expression(word, source); })) {
                    value = 0;
                    return true;
                }
                std::string expression_storage;
                std::string_view expression;
                if (word.parts.empty()) {
                    const auto raw =
                        source.substr(word.span.begin, word.span.end - word.span.begin);
                    if (raw.find('\\') == std::string_view::npos) {
                        expression = raw;
                    } else {
                        expression_storage =
                            arithmetic_text(source, word.span.begin, word.span.end);
                        expression = expression_storage;
                    }
                } else {
                    if (!expand_arithmetic_text(word.parts, source, word.span.begin, word.span.end,
                                                expression_storage)) {
                        return false;
                    }
                    expression = expression_storage;
                }
                expression.remove_prefix(
                    std::min(expression.find_first_not_of(" \t\n"), expression.size()));
                if (expression.empty()) {
                    expression = "1";
                }
                if (traces()) {
                    trace_arithmetic_command(expression);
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
            const auto run_body = prepare_loop_list(command.lists.front());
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
                status = run_body();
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
    compound_header_failed_ = true;
    return handle_runtime_exception(error);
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
    return is_valid_identifier(name);
}

size_t parameter_open_brace(std::string_view text) {
    size_t pos = 1;
    while (pos + 1 < text.size() && text[pos] == '\\' && text[pos + 1] == '\n') {
        pos += 2;
    }
    return pos < text.size() && text[pos] == '{' ? pos : std::string_view::npos;
}

std::string_view parameter_name(std::string_view text) {
    const size_t brace = parameter_open_brace(text);
    return brace != std::string_view::npos && text.size() > brace + 1
               ? text.substr(brace + 1, text.size() - brace - 2)
               : text.substr(1);
}

std::optional<JoinedParameterSource> joined_parameter_source(std::string_view text) {
    if (text.find("\\\n") == std::string_view::npos) {
        return std::nullopt;
    }
    JoinedParameterSource joined;
    joined.text.reserve(text.size());
    joined.raw_offsets.reserve(text.size() + 1);
    char quote = '\0';
    bool removed = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\\' && i + 1 < text.size()) {
            if (text[i + 1] == '\n' && quote != '\'') {
                ++i;
                removed = true;
                continue;
            }
            if (quote != '\'' && (quote != '"' || std::string_view("$`\\\"").find(text[i + 1]) !=
                                                      std::string_view::npos)) {
                joined.raw_offsets.push_back(i);
                joined.text += text[i];
                joined.raw_offsets.push_back(i + 1);
                joined.text += text[i + 1];
                ++i;
                continue;
            }
        }
        if (quote == '\0' && (ch == '\'' || ch == '"')) {
            quote = ch;
        } else if (quote == ch) {
            quote = '\0';
        }
        joined.raw_offsets.push_back(i);
        joined.text += ch;
    }
    if (!removed) {
        return std::nullopt;
    }
    joined.raw_offsets.push_back(text.size());
    return joined;
}

bool posix_parameter_supported(std::string_view expression) {
    const auto joined = joined_parameter_source(expression);
    return posix_parameter_name_end(joined ? std::string_view(joined->text) : expression) !=
           std::string_view::npos;
}

std::optional<TildePrefix> tilde_prefix(const syntax::Word& word, std::string_view source) {
    // In Bash, a colon ends the prefix in each word. POSIX has this rule only for assignments.
    const std::string_view prefix_end = config::is_bash_mode() ? "/:" : "/";
    if (word.parts.empty() || word.parts.front().kind != syntax::WordPartKind::Literal) {
        return std::nullopt;
    }
    const auto part_literal = [&](const syntax::WordPart& part) -> std::string_view {
        return !part.generated_text().empty()
                   ? part.generated_text()
                   : source.substr(part.span.begin, part.span.end - part.span.begin);
    };
    const auto first = part_literal(word.parts.front());
    if (first.empty() || first.front() != '~') {
        return std::nullopt;
    }
    if (!config::is_posix_mode() && word.parts.front().generated_text().empty()) {
        const std::string_view raw = source.substr(word.parts.front().span.begin,
                                                   word.span.end - word.parts.front().span.begin);
        const size_t continuation = raw.find("\\\n");
        const size_t slash = raw.find('/');
        if (continuation != std::string_view::npos &&
            (slash == std::string_view::npos || continuation < slash) &&
            (continuation != 1 || continuation + 2 >= raw.size() || raw[continuation + 2] != '/')) {
            return std::nullopt;
        }
    }
    TildePrefix prefix;
    bool native_continuation = false;
    for (size_t i = 0; i < word.parts.size(); ++i) {
        const auto& part = word.parts[i];
        const auto text = part.kind == syntax::WordPartKind::Literal
                              ? part_literal(part)
                              : source.substr(part.span.begin, part.span.end - part.span.begin);
        if (part.kind == syntax::WordPartKind::Literal) {
            if (native_continuation && (text.empty() || text.front() != '/')) {
                return std::nullopt;
            }
            native_continuation = false;
            const size_t slash = text.find_first_of(prefix_end);
            const size_t end = slash == std::string_view::npos ? text.size() : slash;
            prefix.text.append(text.substr(0, end));
            if (slash != std::string_view::npos) {
                if (!part.generated_text().empty()) {
                    return std::nullopt;
                }
                prefix.suffix_part = i;
                prefix.suffix_offset = part.span.begin + slash;
                return prefix;
            }
            continue;
        }
        if (part.kind == syntax::WordPartKind::Escape && text == "\\\n" &&
            (config::is_posix_mode() || prefix.text == "~")) {
            native_continuation = !config::is_posix_mode();
            continue;
        }
        // Only the native dialect ends the prefix at an escaped slash. Bash and dash keep ~\/.
        if (part.kind == syntax::WordPartKind::Escape && text == "\\/" &&
            !config::is_posix_mode() && !config::is_bash_mode()) {
            prefix.suffix_part = i;
            prefix.suffix_offset = part.span.begin;
            return prefix;
        }
        return std::nullopt;
    }
    prefix.suffix_part = word.parts.size();
    prefix.suffix_offset = word.span.end;
    return prefix;
}

syntax::Word word_after_tilde_prefix(const syntax::Word& word, const TildePrefix& prefix) {
    syntax::Word rest;
    rest.span = {prefix.suffix_offset, word.span.end};
    for (size_t i = prefix.suffix_part; i < word.parts.size(); ++i) {
        if (word.parts[i].span.end <= prefix.suffix_offset) {
            continue;
        }
        rest.parts.push_back(word.parts[i]);
        if (i == prefix.suffix_part && rest.parts.back().span.begin < prefix.suffix_offset) {
            rest.parts.back().span.begin = prefix.suffix_offset;
        }
    }
    return rest;
}

// POSIX.1-2024: before a slash, a home that ends with a slash loses that slash.
std::optional<std::string> tilde_home(std::string_view prefix, bool slash_follows) {
    auto home = home_of_prefix(prefix);
    if (home && slash_follows && config::is_posix_mode() && !home->empty() && home->back() == '/') {
        home->pop_back();
    }
    return home;
}

std::optional<std::string> tilde_home(const TildePrefix& prefix, std::string_view source) {
    return tilde_home(prefix.text,
                      prefix.suffix_offset < source.size() && source[prefix.suffix_offset] == '/');
}

std::optional<std::string> home_of_prefix(std::string_view prefix) {
    if (prefix == "~") {
        if (cjsh_env::shell_variable_is_set("HOME")) {
            return cjsh_env::get_shell_variable_value("HOME");
        }
        const auto& home = cjsh_filesystem::g_user_home_path();
        return home.empty() ? std::nullopt : std::optional<std::string>(home.string());
    }
    if (!config::is_posix_mode() && (prefix == "~+" || prefix == "~-")) {
        const char* name = prefix == "~+" ? "PWD" : "OLDPWD";
        if (cjsh_env::shell_variable_is_set(name)) {
            return cjsh_env::get_shell_variable_value(name);
        }
        return std::nullopt;
    }
    if (prefix.size() > 1) {
        if (const passwd* entry = getpwnam(std::string(prefix.substr(1)).c_str())) {
            return entry->pw_dir;
        }
    }
    return std::nullopt;
}

// True when the text ends at POS or an operation of a native ${parameter} starts there.
bool parameter_operation_at(std::string_view expr, size_t pos) {
    if (pos == expr.size()) {
        return true;
    }
    if (expr[pos] == '@') {
        return pos + 2 == expr.size() &&
               std::string_view("UuLQEPAKak").find(expr[pos + 1]) != std::string_view::npos;
    }
    if (expr[pos] == ':') {
        return pos + 1 < expr.size();
    }
    return std::string_view("#%/^,~-=?+").find(expr[pos]) != std::string_view::npos;
}

// The end of the parameter in the text of a native ${expression}. SUBSCRIPT_END is the
// offset after a subscript, or npos without a valid one. Throws when the text is not a
// parameter with an optional prefix and an optional operation.
size_t parameter_end(std::string_view expr, size_t subscript_end) {
    // Returns BEGIN when no parameter starts there.
    const auto name_end = [&](size_t begin, std::string_view special) {
        size_t end = begin;
        if (end < expr.size() && is_valid_identifier_start(expr[end])) {
            while (end < expr.size() && is_valid_identifier_char(expr[end])) {
                ++end;
            }
            return end < expr.size() && expr[end] == '[' ? subscript_end : end;
        }
        while (end < expr.size() && std::isdigit(static_cast<unsigned char>(expr[end])) != 0) {
            ++end;
        }
        const bool symbol =
            end == begin && end < expr.size() && special.find(expr[end]) != std::string_view::npos;
        return symbol ? end + 1 : end;
    };
    size_t end = 0;
    if (expr.size() > 1 && expr.front() == '#') {
        // ${#name} is a length. ${#%word} applies an operation to $#.
        if (name_end(1, "@*#?$!-") == expr.size()) {
            return expr.size();
        }
        const bool no_operand =
            expr.size() == 2 && std::string_view("%=+/").find(expr[1]) != std::string_view::npos;
        end = no_operand ? std::string_view::npos : 1;
    } else if (expr.size() > 1 && expr.front() == '!') {
        // ${!name} is indirect, and ${!name*} lists names. ${!-word} applies an operation to $!.
        end = name_end(1, "@*#?");
        if (end + 1 == expr.size() && (expr[end] == '*' || expr[end] == '@') &&
            is_valid_identifier(expr.substr(1, end - 1))) {
            return end;
        }
    } else {
        end = name_end(0, "@*#?$!-");
    }
    if (end == 0 || end == std::string_view::npos || !parameter_operation_at(expr, end)) {
        // Bash also ends the shell for an unknown transformation.
        const bool transformation = end < expr.size() && end > 0 && expr[end] == '@';
        throw std::runtime_error((transformation ? "parameter expansion error: ${" : "${") +
                                 std::string(expr) + "}: bad substitution");
    }
    return end;
}

}  // namespace

// A native ${name[@]}, ${name[*]}, ${!name[@]}, ${!name[*]}, ${!prefix@}, or ${!prefix*}:
// one value for each element, key, or matching variable name.
struct ShellScriptInterpreter::ArrayFields {
    std::string name;
    bool keys = false;
    bool star = false;
    std::string_view operation;
    bool prefix_names = false;
};

namespace {

using ArrayFields = ShellScriptInterpreter::ArrayFields;

std::optional<ArrayFields> array_fields(std::string_view text) {
    if (parameter_open_brace(text) == std::string_view::npos) {
        return std::nullopt;
    }
    std::string_view expr = parameter_name(text);
    // POSIX mode has no arrays. It applies only a pattern removal to each positional
    // parameter, as Bash, ksh, and yash do.
    const bool posix = config::is_posix_mode();
    if (expr.size() > 1 && (expr.front() == '@' || expr.front() == '*') &&
        parameter_operation_at(expr, 1) && (!posix || expr[1] == '%' || expr[1] == '#')) {
        return ArrayFields{std::string(expr.substr(0, 1)), false, expr.front() == '*',
                           expr.substr(1), false};
    }
    if (posix) {
        return std::nullopt;
    }
    if (expr.size() >= 3 && expr.front() == '!' && (expr.back() == '@' || expr.back() == '*') &&
        expr.find('[') == std::string_view::npos) {
        const std::string_view prefix = expr.substr(1, expr.size() - 2);
        if (is_valid_identifier(prefix)) {
            return ArrayFields{std::string(prefix), false, expr.back() == '*', {}, true};
        }
    }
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
    if (!operation.empty() && (keys || !parameter_operation_at(operation, 0))) {
        return std::nullopt;
    }
    const std::string name(expr.substr(0, bracket));
    if (!is_valid_identifier(name)) {
        return std::nullopt;
    }
    return ArrayFields{name, keys, expr[bracket + 1] == '*', operation, false};
}

// The array for a parameter name that a variable holds: @, *, name[@], or name[*].
std::optional<ArrayFields> named_array_fields(const std::string& name, std::string_view operation) {
    if (name == "@" || name == "*") {
        return ArrayFields{name, false, name == "*", operation, false};
    }
    if (name.size() < 4) {
        return std::nullopt;
    }
    const std::string_view tail = std::string_view(name).substr(name.size() - 3);
    const std::string base = name.substr(0, name.size() - 3);
    if ((tail != "[@]" && tail != "[*]") || !is_valid_identifier(base)) {
        return std::nullopt;
    }
    return ArrayFields{base, false, tail[1] == '*', operation, false};
}

std::optional<ArrayFields> nameref_array_fields(const VariableManager& variables,
                                                std::string_view name) {
    if (config::is_posix_mode() || !variables.has_any_nameref() || !is_valid_identifier(name)) {
        return std::nullopt;
    }
    const std::string name_str(name);
    if (!variables.is_nameref(name_str)) {
        return std::nullopt;
    }
    const std::string target = variables.resolve_nameref_reference(name_str);
    return target.size() < 4 ? std::nullopt : named_array_fields(target, {});
}

// True when a parameter can select its operand, as ${parameter-word} and ${parameter+word} do.
// Only such an expansion calls its operand callback.
bool may_select_operand(std::string_view text) {
    return text.find_first_of("+-") != std::string_view::npos;
}

// True when a parameter can select an operand that holds a tilde. In an assignment value, only
// such an operand needs the callback: each colon of the operand can start a tilde prefix.
bool operand_may_hold_tilde(std::string_view text) {
    return text.find('~') != std::string_view::npos && may_select_operand(text);
}

// False for an operation that tests the parameter: + - = ? with or without a colon.
bool is_array_transform(std::string_view operation) {
    if (operation.empty()) {
        return false;
    }
    const size_t symbol = operation.front() == ':' ? 1 : 0;
    return symbol == operation.size() ||
           std::string_view("+-=?").find(operation[symbol]) == std::string_view::npos;
}

// POSIX mode expands a test of $@ or $*, such as ${@-word}, as one text. That text cannot
// give one field for each of two or more positional parameters, as dash and Bash do.
std::optional<ArrayFields> posix_positional_test_fields(std::string_view text) {
    if (!config::is_posix_mode() || flags::get_positional_parameter_count() < 2 ||
        parameter_open_brace(text) == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view expr = parameter_name(text);
    if (expr.size() < 2 || (expr.front() != '@' && expr.front() != '*') ||
        is_array_transform(expr.substr(1))) {
        return std::nullopt;
    }
    return ArrayFields{std::string(expr.substr(0, 1)), false, expr.front() == '*', expr.substr(1),
                       false};
}

// A slice whose offset and length cannot assign a variable or run a command. Such a
// slice reads only the elements that it selects, so its callers skip array_values.
// Other slices copy the values first and evaluate the offset and length after that.
bool is_array_slice(std::string_view operation) {
    if (!is_array_transform(operation) || operation.front() != ':') {
        return false;
    }
    for (size_t i = 0; i < operation.size(); ++i) {
        const char ch = operation[i];
        const char next = i + 1 < operation.size() ? operation[i + 1] : '\0';
        if (ch == '=' || ch == '`' || ((ch == '+' || ch == '-') && next == ch) ||
            (ch == '$' && next == '(' && operation.substr(i, 3) != "$((")) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> array_values(const VariableManager& variables, const ArrayFields& array) {
    if (array.prefix_names) {
        std::vector<std::string> matches;
        auto names = variables.get_variable_names();
        for (const std::string_view name : VariableManager::dynamic_names()) {
            if (std::find(names.begin(), names.end(), name) == names.end()) {
                names.emplace_back(name);
            }
        }
        for (const auto& candidate : names) {
            if (candidate.rfind(array.name, 0) == 0 && cjsh_env::is_valid_env_name(candidate) &&
                (variables.variable_is_set(candidate) || variables.is_indexed_array(candidate) ||
                 variables.is_associative_array(candidate))) {
                matches.push_back(candidate);
            }
        }
        std::sort(matches.begin(), matches.end());
        return matches;
    }
    if (array.name == "@" || array.name == "*") {
        return flags::get_positional_parameters();
    }
    if (variables.is_nameref(array.name) &&
        variables.resolve_nameref_reference(array.name).find('[') != std::string::npos) {
        return {};  // an element or name[@] has no elements
    }
    std::vector<std::string> values;
    auto entries = variables.get_array_entries(array.name);
    if (entries.empty() && !variables.is_indexed_array(array.name) &&
        !variables.is_associative_array(array.name) && variables.variable_is_set(array.name)) {
        entries.emplace_back("0", variables.get_variable_value(array.name));
    }
    values.reserve(entries.size());
    for (auto& [key, value] : entries) {
        values.push_back(std::move(array.keys ? key : value));
    }
    return values;
}

// The text of an array where the shell does not split fields, as in an assignment.
std::string join_array(const std::vector<std::string>& values, const ArrayFields& array,
                       bool quoted) {
    const bool positional = array.name == "@" || array.name == "*";
    bool space = false;
    // Bash puts a space between the values of an @ form, or the first IFS character. Its
    // choice depends on the operation. Other shells use the IFS character for $@.
    if (!array.star && !array.prefix_names && (!positional || config::is_bash_mode())) {
        const bool plain = !array.keys && !is_array_transform(array.operation);
        const bool by_quotes =
            array.keys || (!plain && std::string_view("^,~/:").find(array.operation.front()) !=
                                         std::string_view::npos);
        space = plain || (by_quotes && !quoted);
    }
    const std::string ifs = cjsh_env::get_ifs_delimiters();
    return string_utils::join_strings(values, space ? " " : string_utils::first_character(ifs));
}

size_t arithmetic_slice_separator(std::string_view source) {
    int depth = 0;
    int conditions = 0;
    for (size_t i = 0; i < source.size(); ++i) {
        switch (source[i]) {
            case '(':
                ++depth;
                break;
            case ')':
                --depth;
                break;
            case '?':
                if (depth == 0) {
                    ++conditions;
                }
                break;
            case ':':
                if (depth == 0 && conditions-- == 0) {
                    return i;
                }
                break;
        }
    }
    return std::string_view::npos;
}

// Locate the subscript before evaluating it. Its value can contain operator characters.
std::optional<syntax::Span> parameter_subscript(const syntax::WordPart& part,
                                                std::string_view source) {
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    if (config::is_posix_mode() || parameter_open_brace(text) == std::string_view::npos) {
        return std::nullopt;
    }
    auto expr = parameter_name(text);
    if (!expr.empty() && (expr.front() == '#' || expr.front() == '!')) {
        expr.remove_prefix(1);
    }
    const size_t open = expr.find('[');
    if (open == std::string_view::npos || !is_valid_identifier(expr.substr(0, open))) {
        return std::nullopt;
    }
    const size_t begin = static_cast<size_t>(expr.data() - source.data()) + open + 1;
    const auto& children = part.parts();
    auto child = children.begin();
    int depth = 1;
    for (size_t pos = begin; pos < part.span.end - 1; ++pos) {
        if (child != children.end() && pos == child->span.begin) {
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

// The offset in the text of a ${expression} where its operation starts. TEXT is the source
// of the part without line continuations.
size_t operation_offset(const syntax::WordPart& part, std::string_view source,
                        std::string_view text) {
    if (config::is_posix_mode()) {
        return posix_parameter_name_end(parameter_name(text));
    }
    size_t subscript_end = std::string_view::npos;
    // An empty subscript is not valid.
    if (const auto index = parameter_subscript(part, source); index && index->begin < index->end) {
        subscript_end = index->end + 1 - part.span.begin;
        const auto raw = source.substr(part.span.begin, part.span.end - part.span.begin);
        if (const auto joined = joined_parameter_source(raw)) {
            const auto& offsets = joined->raw_offsets;
            subscript_end = static_cast<size_t>(
                std::lower_bound(offsets.begin(), offsets.end(), subscript_end) - offsets.begin());
        }
        subscript_end -= parameter_open_brace(text) + 1;
    }
    return parameter_end(parameter_name(text), subscript_end);
}

// The span of the last SIZE characters of the text in ${expression}. SIZE does not count a
// line continuation.
syntax::Span operand_span(const syntax::WordPart& part, std::string_view source, size_t size) {
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    const auto joined = joined_parameter_source(text);
    const size_t offset = (joined ? joined->text.size() : text.size()) - 1 - size;
    return {part.span.begin + (joined ? joined->raw_offset(offset) : offset), part.span.end - 1};
}

// The parsed form of name[subscript] from the value of a variable.
struct ElementReference {
    std::string source;
    syntax::Word word;
    syntax::Span subscript;

    const syntax::WordPart& part() const {
        return word.parts.front();
    }
};

// Returns std::nullopt for text that is not a name with one complete subscript.
std::optional<ElementReference> parse_element_reference(std::string_view text) {
    if (!is_valid_identifier(text.substr(0, text.find('[')))) {
        return std::nullopt;
    }
    ElementReference reference;
    reference.source = "${" + std::string(text) + "}";
    try {
        syntax::Parser reader(reference.source,
                              syntax::with_runtime_extensions(syntax::current_grammar_rules()));
        reference.word = reader.here_document_word();
    } catch (const syntax::SyntaxError&) {
        return std::nullopt;
    }
    if (reference.word.parts.size() != 1 ||
        reference.part().kind != syntax::WordPartKind::Parameter) {
        return std::nullopt;
    }
    const auto index = parameter_subscript(reference.part(), reference.source);
    if (!index || index->begin == index->end || index->end + 2 != reference.source.size()) {
        return std::nullopt;
    }
    reference.subscript = *index;
    return reference;
}

bool contains_command(const syntax::WordPart& part) {
    return part.kind == syntax::WordPartKind::CommandSubstitution ||
           part.kind == syntax::WordPartKind::Backquote ||
           part.kind == syntax::WordPartKind::ProcessSubstitution ||
           std::any_of(part.parts().begin(), part.parts().end(), contains_command);
}

// True when expand_value_part can expand the part, without side effects.
bool value_part_supported(const syntax::WordPart& part, std::string_view source, bool quoted) {
    switch (part.kind) {
        case syntax::WordPartKind::Literal:
        case syntax::WordPartKind::Escape:
        case syntax::WordPartKind::SingleQuoted:
        case syntax::WordPartKind::DollarSingleQuoted:
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote:
            return true;
        case syntax::WordPartKind::Arithmetic:
            return std::all_of(part.parts().begin(), part.parts().end(), [&](const auto& child) {
                return child.kind == syntax::WordPartKind::DollarSingleQuoted ||
                       value_part_supported(child, source, true);
            });
        case syntax::WordPartKind::DoubleQuoted:
            return std::all_of(part.parts().begin(), part.parts().end(),
                               [&](const syntax::WordPart& inner) {
                                   return value_part_supported(inner, source, true);
                               });
        case syntax::WordPartKind::ExtendedGlob:
            return config::extglob_enabled && !quoted &&
                   std::all_of(part.parts().begin(), part.parts().end(), [&](const auto& child) {
                       return value_part_supported(child, source, false);
                   });
        case syntax::WordPartKind::Parameter:
            return std::all_of(part.parts().begin(), part.parts().end(), [&](const auto& child) {
                return value_part_supported(child, source, quoted);
            });
        default:
            return false;
    }
}

// True for a word that is one <( ) or >( ).
bool process_substitution(const syntax::Word& word) {
    return word.parts.size() == 1 &&
           word.parts.front().kind == syntax::WordPartKind::ProcessSubstitution;
}

// Built-in dynamic variables that are always set even under set -u.
bool is_bash_dynamic_variable(std::string_view name) {
    if (name == "PPID" || name == "LINENO" || name == "OPTIND") {
        return true;
    }
    if (config::is_posix_mode()) {
        return false;
    }
    if (name == "RANDOM") {
        return config::is_bash_mode();
    }
    return name == "BASHPID" || name == "BASH_SUBSHELL" || name == "SRANDOM" || name == "SECONDS" ||
           name == "EPOCHSECONDS" || name == "EPOCHREALTIME" || name == "SHELLOPTS" ||
           name == "BASHOPTS" || name == "HISTCMD" || name == "BASH_COMMAND" ||
           name == "DIRSTACK" || name == "BASH_VERSINFO" || name == "UID" || name == "EUID" ||
           name == "OSTYPE" || name == "HOSTTYPE" || name == "MACHTYPE";
}

bool is_plain_ascii_literal_pattern(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](char ch) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        return uc != 0 && uc < 128 && ch != '*' && ch != '?' && ch != '[' && ch != '\\' &&
               ch != '"' && ch != '\'' && ch != '(' && ch != ')' && ch != '|' && ch != '$' &&
               ch != '`' && ch != '~';
    });
}

bool is_ascii_byte_safe(std::string_view text) {
    if (MB_CUR_MAX == 1) {
        return true;
    }
    return std::all_of(text.begin(), text.end(),
                       [](char ch) { return ch != '\0' && static_cast<unsigned char>(ch) < 128; });
}

// With set -u, an unset parameter is an error that ends a non-interactive shell.
void check_parameter_set(std::string_view name) {
    if (!shell->get_shell_option(ShellOption::Nounset) || name == "@" || name == "*" ||
        name.size() == 1 &&
            std::string_view("?#$-0").find(name.front()) != std::string_view::npos) {
        return;
    }
    bool set = false;
    if (name == "!") {
        set = !parameter_utils::get_special_parameter_value("!", shell.get()).empty();
    } else if (std::all_of(name.begin(), name.end(), [](char ch) {
                   return std::isdigit(static_cast<unsigned char>(ch)) != 0;
               })) {
        // an index too large to parse is unset, and so is ${00}, which expands to nothing.
        size_t index = 0;
        const auto parsed = std::from_chars(name.data(), name.data() + name.size(), index);
        set = parsed.ec == std::errc() && index >= 1 &&
              index <= flags::get_positional_parameter_count();
    } else {
        set = cjsh_env::shell_variable_is_set(std::string(name));
    }
    if (set) {
        return;
    }
    // The variable manager knows if PPID, OPTIND, or LINENO is set.
    if (name != "PPID" && name != "OPTIND" && name != "LINENO" && is_bash_dynamic_variable(name)) {
        return;
    }
    throw std::runtime_error(std::string(name) + ": parameter not set");
}

}  // namespace

std::vector<ShellScriptInterpreter::PromptExpansion> ShellScriptInterpreter::expand_prompt(
    std::string_view text) {
    std::vector<PromptExpansion> values;
    const auto saved_status = pending_assignment_exit_status;
    try {
        syntax::Parser reader(text,
                              syntax::with_runtime_extensions(syntax::current_grammar_rules()));
        for (const auto& part : reader.prompt_expansions()) {
            std::string value;
            if (!expand_value_part(part, text, true, value)) {
                break;
            }
            values.push_back({part.span, std::move(value)});
        }
    } catch (const std::runtime_error&) {
        // Keep invalid expressions visible so the user can correct PS1.
    }
    pending_assignment_exit_status = saved_status;
    return values;
}

void ShellScriptInterpreter::expand_here_document(std::string& body, std::string_view source) {
    if (body.find_first_of("$`\\") == std::string::npos) {
        return;
    }
    const ExpandedAliasCopy copy(expanded_alias_source, source, body);
    syntax::Parser reader(body, syntax::with_runtime_extensions(syntax::current_grammar_rules()));
    const auto word = reader.here_document_word();
    std::string expanded;
    expanded.reserve(body.size());
    for (const auto& part : word.parts) {
        if (!expand_value_part(part, body, true, expanded)) {
            if (parameter_expansion_failed()) {
                return;
            }
            throw std::runtime_error("invalid here-document expansion");
        }
    }
    body = std::move(expanded);
}

std::string ShellScriptInterpreter::expand_tree_parameter(
    const syntax::WordPart& part, std::string_view source, bool quoted,
    const std::function<void(const syntax::Word&, const std::optional<std::string>&)>& emit_default,
    std::vector<std::string>* elements, const IndirectParameter* parameter) {
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    const auto joined = joined_parameter_source(text);
    const std::string_view logical_text = joined ? std::string_view(joined->text) : text;
    const size_t brace = parameter_open_brace(logical_text);
    const size_t expression_begin = brace == std::string_view::npos ? 1 : brace + 1;
    const auto raw_offset = [&](size_t logical_offset) {
        return part.span.begin + (joined ? joined->raw_offset(logical_offset) : logical_offset);
    };
    const auto expr = parameter_name(logical_text);
    // Fast path for ${#identifier}: read scalar length without evaluator setup.
    // No fast path calls EMIT_DEFAULT, because no operation here selects its operand.
    if (elements == nullptr && brace != std::string_view::npos && part.parts().empty() &&
        expr.size() > 1 && expr[0] == '#' && is_valid_identifier(expr.substr(1))) {
        const std::string name(expr.substr(1));
        // Each other name goes to the general expansion. A name reference can name an array.
        if (const auto lookup = variable_manager.find_plain_scalar_ptr(name); lookup.resolved) {
            if (lookup.value == nullptr) {
                if (shell && shell->get_shell_option(ShellOption::Nounset)) {
                    throw std::runtime_error(name + ": parameter not set");
                }
                return "0";
            }
            const size_t length = string_utils::character_count(*lookup.value);
            char buffer[32];
            const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), length);
            return ec == std::errc{} ? std::string(buffer, static_cast<size_t>(ptr - buffer))
                                     : std::to_string(length);
        }
    }
    // Fast path for simple prefix/suffix strip and literal global/first substitution
    // without allocating std::function wrappers or copying the variable value.
    if (elements == nullptr && !joined && brace != std::string_view::npos && !expr.empty() &&
        is_valid_identifier_start(expr[0])) {
        size_t id_end = 1;
        while (id_end < expr.size() && is_valid_identifier_char(expr[id_end])) {
            ++id_end;
        }
        const std::string_view var_view = expr.substr(0, id_end);
        if (id_end < expr.size() && !is_bash_dynamic_variable(var_view)) {
            const char op0 = expr[id_end];
            const char op1 = (id_end + 1 < expr.size()) ? expr[id_end + 1] : '\0';
            if ((op0 == '#' || op0 == '%') && part.parts().empty()) {
                const bool longest = (op1 == op0);
                const std::string_view pat = expr.substr(id_end + (longest ? 2 : 1));
                const bool simple_lit = !pat.empty() && is_plain_ascii_literal_pattern(pat);
                const bool star_prefix = op0 == '#' && pat.size() > 1 && pat.front() == '*' &&
                                         is_plain_ascii_literal_pattern(pat.substr(1));
                const bool star_suffix =
                    op0 == '%' && pat.size() > 1 && pat.back() == '*' &&
                    is_plain_ascii_literal_pattern(pat.substr(0, pat.size() - 1));
                if (simple_lit || star_prefix || star_suffix) {
                    const std::string name(var_view);
                    const auto lookup = variable_manager.find_plain_scalar_ptr(name);
                    if (lookup.resolved) {
                        if (lookup.value == nullptr) {
                            if (shell && shell->get_shell_option(ShellOption::Nounset)) {
                                throw std::runtime_error("parameter expansion error: " + name +
                                                         ": parameter not set");
                            }
                            return {};
                        }
                        const std::string& val = *lookup.value;
                        if (val.empty()) {
                            return {};
                        }
                        if (is_ascii_byte_safe(val)) {
                            if (op0 == '#') {
                                if (simple_lit) {
                                    return val.compare(0, pat.size(), pat) == 0
                                               ? val.substr(pat.size())
                                               : val;
                                }
                                const std::string_view tail = pat.substr(1);
                                const size_t hit = longest ? val.rfind(tail) : val.find(tail);
                                return hit == std::string::npos ? val
                                                                : val.substr(hit + tail.size());
                            }
                            if (simple_lit) {
                                return (pat.size() <= val.size() &&
                                        val.compare(val.size() - pat.size(), pat.size(), pat) == 0)
                                           ? val.substr(0, val.size() - pat.size())
                                           : val;
                            }
                            const std::string_view head = pat.substr(0, pat.size() - 1);
                            const size_t hit = longest ? val.find(head) : val.rfind(head);
                            return hit == std::string::npos ? val : val.substr(0, hit);
                        }
                    }
                }
            } else if (op0 == '/' && !config::is_posix_mode() &&
                       !(shell && shell->get_shell_option(ShellOption::Nocasematch))) {
                // The general expansion handles the nocasematch option and & in a replacement.
                const bool global = (op1 == '/');
                const std::string_view rest = expr.substr(id_end + (global ? 2 : 1));
                if (part.parts().empty() && !rest.empty() &&
                    (global || (rest[0] != '#' && rest[0] != '%'))) {
                    // Handle plain literal or single escaped slash (e.g. ${s//\//_}).
                    std::string pat_buf;
                    std::string_view pat_view;
                    std::string_view rep_view;
                    bool handled = false;
                    if (rest.size() >= 3 && rest[0] == '\\' && rest[1] == '/' && rest[2] == '/') {
                        pat_view = "/";
                        rep_view = rest.substr(3);
                        handled = is_plain_ascii_literal_pattern(rep_view);
                    } else if (const size_t slash = rest.find('/');
                               slash != std::string_view::npos && slash > 0) {
                        pat_view = rest.substr(0, slash);
                        rep_view = rest.substr(slash + 1);
                        handled = is_plain_ascii_literal_pattern(pat_view) &&
                                  is_plain_ascii_literal_pattern(rep_view);
                    }
                    if (handled && rep_view.find('&') == std::string_view::npos) {
                        const std::string name(var_view);
                        const auto lookup = variable_manager.find_plain_scalar_ptr(name);
                        if (lookup.resolved) {
                            if (lookup.value == nullptr) {
                                if (shell && shell->get_shell_option(ShellOption::Nounset)) {
                                    throw std::runtime_error("parameter expansion error: " + name +
                                                             ": parameter not set");
                                }
                                return {};
                            }
                            if (lookup.value->empty()) {
                                return {};
                            }
                            const std::string& val = *lookup.value;
                            if (global && pat_view.size() == 1 && rep_view.size() <= 1) {
                                const char target = pat_view[0];
                                const size_t first = val.find(target);
                                if (first == std::string::npos) {
                                    return val;
                                }
                                if (rep_view.empty()) {
                                    std::string filtered;
                                    filtered.reserve(val.size());
                                    filtered.append(val, 0, first);
                                    for (size_t i = first + 1; i < val.size(); ++i) {
                                        if (val[i] != target) {
                                            filtered.push_back(val[i]);
                                        }
                                    }
                                    return filtered;
                                }
                                std::string replaced = val;
                                const char rep_ch = rep_view[0];
                                for (size_t i = first; i < replaced.size(); ++i) {
                                    if (replaced[i] == target) {
                                        replaced[i] = rep_ch;
                                    }
                                }
                                return replaced;
                            }
                            size_t hit = val.find(pat_view);
                            if (hit == std::string::npos) {
                                return val;
                            }
                            std::string out_val;
                            out_val.reserve(val.size() + rep_view.size());
                            size_t cursor = 0;
                            do {
                                out_val.append(val, cursor, hit - cursor);
                                out_val.append(rep_view);
                                cursor = hit + pat_view.size();
                                if (!global) {
                                    break;
                                }
                                hit = val.find(pat_view, cursor);
                            } while (hit != std::string::npos);
                            out_val.append(val, cursor, std::string::npos);
                            return out_val;
                        }
                    }
                } else if (global && part.parts().size() == 1 && rest.size() >= 3 &&
                           rest.front() == '$' && rest.back() == '/') {
                    // Fast path for ${var//$pat/} where pat is a plain scalar (e.g.
                    // vampire_numbers).
                    const std::string_view pat_var = rest.substr(1, rest.size() - 2);
                    if (is_valid_identifier(pat_var) && !is_bash_dynamic_variable(pat_var)) {
                        const std::string pat_name(pat_var);
                        const auto pat_lookup = variable_manager.find_plain_scalar_ptr(pat_name);
                        if (pat_lookup.resolved && pat_lookup.value != nullptr &&
                            pat_lookup.value->size() == 1 &&
                            is_plain_ascii_literal_pattern(*pat_lookup.value)) {
                            const std::string name(var_view);
                            const auto val_lookup = variable_manager.find_plain_scalar_ptr(name);
                            if (val_lookup.resolved) {
                                if (val_lookup.value == nullptr) {
                                    if (shell && shell->get_shell_option(ShellOption::Nounset)) {
                                        throw std::runtime_error("parameter expansion error: " +
                                                                 name + ": parameter not set");
                                    }
                                    return {};
                                }
                                if (val_lookup.value->empty()) {
                                    return {};
                                }
                                const std::string& val = *val_lookup.value;
                                const char target = (*pat_lookup.value)[0];
                                const size_t first = val.find(target);
                                if (first == std::string::npos) {
                                    return val;
                                }
                                std::string filtered;
                                filtered.reserve(val.size());
                                filtered.append(val, 0, first);
                                for (size_t i = first + 1; i < val.size(); ++i) {
                                    if (val[i] != target) {
                                        filtered.push_back(val[i]);
                                    }
                                }
                                return filtered;
                            }
                        }
                    }
                }
            }
        }
    }
    const auto index = parameter_subscript(part, source);
    const size_t op = operation_offset(part, source, logical_text);
    const size_t symbol = op < expr.size() && expr[op] == ':' ? op + 1 : op;
    const bool alternate = symbol < expr.size() && (expr[symbol] == '+' || expr[symbol] == '-');
    const auto expand_operand = [&](const std::string& operand) {
        const size_t end = part.span.end - 1;
        const size_t operand_offset = logical_text.size() - 1 - operand.size();
        const bool is_replacement = op < expr.size() && expr[op] == '/';
        return expand_parameter_operand(part, source, quoted, {raw_offset(operand_offset), end},
                                        alternate ? emit_default : nullptr, false, is_replacement);
    };
    const auto expand_pattern = [&](const std::string& pattern) {
        if (op >= expr.size()) {
            return pattern;
        }
        const bool doubled = op + 1 < expr.size() && expr[op] == expr[op + 1];
        const size_t begin = expression_begin + op + (doubled ? 2 : 1);
        return expand_parameter_operand(
            part, source, false, {raw_offset(begin), raw_offset(begin + pattern.size())}, {}, true);
    };
    const bool slice = !config::is_posix_mode() && op < expr.size() && expr[op] == ':' &&
                       (symbol == expr.size() ||
                        std::string_view("-+=?").find(expr[symbol]) == std::string_view::npos);
    const auto slice_suffix = [&] {
        const auto numbers = expand_parameter_operand(
            part, source, true, {raw_offset(expression_begin + op + 1), part.span.end - 1}, {});
        const size_t colon = arithmetic_slice_separator(numbers);
        std::string suffix =
            ": " + std::to_string(evaluate_arithmetic_expression(numbers.substr(0, colon)));
        if (colon != std::string::npos) {
            suffix +=
                ":" + std::to_string(evaluate_arithmetic_expression(numbers.substr(colon + 1)));
        }
        return suffix;
    };
    const auto expand_resolved = [&](std::string resolved) {
        const size_t name_end = resolved.size();
        resolved += slice ? slice_suffix() : std::string(expr.substr(op));
        return expand_parameter_expression(resolved, expand_operand, name_end, expand_pattern,
                                           elements);
    };
    std::optional<IndirectParameter> indirect;
    if (parameter == nullptr) {
        indirect = indirect_parameter(part, source, expr, op);
        parameter = indirect ? &*indirect : nullptr;
    }
    if (parameter != nullptr) {
        if (parameter->is_value) {
            const IndirectParameter target{parameter->name, parameter->label, false};
            std::vector<std::string> value{parameter->name};
            (void)expand_tree_parameter(part, source, quoted, {}, &value, &target);
            return std::move(value.front());
        }
        if (symbol < expr.size() && expr[symbol] == '=') {
            if (parameter->name.empty()) {
                throw std::runtime_error(parameter->label + ": invalid indirect expansion");
            }
            if (!is_valid_identifier(parameter->name)) {
                // Only an assignment needs a name. A present value stays.
                const auto value = variable_manager.get_variable_if_set(parameter->name);
                if (!value || (symbol != op && value->empty())) {
                    throw std::runtime_error(parameter->name + ": invalid variable name");
                }
            }
            return expand_resolved(parameter->name);
        }
        if (elements != nullptr) {
            return expand_resolved(parameter->name);
        }
        // A message about a missing value names the reference.
        const auto value = variable_manager.get_variable_if_set(parameter->name);
        const std::string_view operation = expr.substr(op);
        const bool attributes =  // an array without elements has attributes, too
            (operation == "@a" || operation == "@A") && !parameter->name.empty();
        const bool missing = (!value && !attributes) || (symbol != op && symbol < expr.size() &&
                                                         expr[symbol] == '?' && value->empty());
        return expand_resolved(missing ? parameter->label : parameter->name);
    }
    if (index) {
        return expand_resolved(expand_parameter_name(part, source, *index, expr));
    }
    if (slice) {
        return expand_parameter_expression(std::string(expr.substr(0, op)) + slice_suffix());
    }
    return expand_parameter_expression(std::string(expr), expand_operand, 1, expand_pattern,
                                       elements);
}

// The name of a parameter with its subscript expanded. EXPR can start with # or !.
std::string ShellScriptInterpreter::expand_parameter_name(const syntax::WordPart& part,
                                                          std::string_view source,
                                                          syntax::Span subscript,
                                                          std::string_view expr) {
    std::string resolved(expr.substr(0, expr.find('[') + 1));
    std::string key(source.substr(subscript.begin, subscript.end - subscript.begin));
    if (key != "@" && key != "*") {
        const size_t name_begin = resolved.front() == '#' || resolved.front() == '!' ? 1 : 0;
        const bool associative = variable_manager.is_associative_array(
            resolved.substr(name_begin, resolved.size() - name_begin - 1));
        // The subscript of an indexed array is arithmetic text, as in double quotes.
        key = expand_parameter_operand(part, source, !associative, subscript, {});
        if (associative) {
            key = cjsh_env::quote_shell_value(key);
        } else if (key.empty() || key.find_first_not_of("0123456789") != std::string::npos) {
            // Evaluate the subscript one time, and report its errors here.
            const long long index = evaluate_subscript(key);
            key = std::to_string(index);
            if (index < 0 && resolved.front() == '#') {
                const auto entries =
                    variable_manager.get_array_entries(resolved.substr(1, resolved.size() - 2));
                if (entries.empty() || std::stoll(entries.back().first) + index < -1) {
                    throw std::runtime_error("[" + key + "]: bad array subscript");
                }
            }
        }
    }
    resolved += key;
    resolved += ']';
    return resolved;
}

// Expand the subscript of a name that comes from a value, as in printf -v 'a[$i]'. QUOTED
// is true for arithmetic text and false for the key of an associative array. The value is
// data, so a command substitution in it does not run.
std::string ShellScriptInterpreter::expand_subscript(std::string_view text, bool quoted) {
    const auto reference = parse_element_reference("a[" + std::string(text) + "]");
    if (!reference) {
        // A key can hold any text, such as one quote character.
        if (!quoted) {
            return std::string(text);
        }
        throw std::runtime_error("[" + std::string(text) + "]: bad array subscript");
    }
    if (contains_command(reference->part())) {
        throw std::runtime_error(std::string(text) +
                                 ": a subscript from a value cannot run a command");
    }
    return expand_parameter_operand(reference->part(), reference->source, quoted,
                                    reference->subscript, {});
}

// The parameter that ${!reference} selects. OP is the offset of the operation in EXPR. Returns
// std::nullopt for another expansion, such as ${!prefix*} and ${!array[@]}. Throws for a
// reference that Bash does not accept.
std::optional<ShellScriptInterpreter::IndirectParameter> ShellScriptInterpreter::indirect_parameter(
    const syntax::WordPart& part, std::string_view source, std::string_view expr, size_t op) {
    if (config::is_posix_mode() || op < 2 || op > expr.size() || expr.front() != '!') {
        return std::nullopt;
    }
    std::string reference(expr.substr(1, op - 1));
    IndirectParameter result{{}, '!' + reference, false};
    if (const auto index = parameter_subscript(part, source)) {
        const auto key = source.substr(index->begin, index->end - index->begin);
        if (op == expr.size() && (key == "@" || key == "*")) {
            return std::nullopt;
        }
        reference = expand_parameter_name(part, source, *index, expr).substr(1);
    } else if (op + 1 == expr.size() && (expr[op] == '*' || expr[op] == '@')) {
        return std::nullopt;
    }
    if (is_valid_identifier(reference)) {
        if (variable_manager.is_nameref(reference)) {
            result.name = variable_manager.get_nameref_target(reference);
            result.is_value = !result.name.empty();
            if (result.is_value) {
                return result;
            }
        }
        if (!variable_manager.variable_is_set(reference) &&
            !variable_manager.is_declared_unset(reference) &&
            !variable_manager.is_indexed_array(reference) &&
            !variable_manager.is_associative_array(reference)) {
            const auto exported = cjsh_env::exported_variable_names();
            if (!std::binary_search(exported.begin(), exported.end(), reference)) {
                throw std::runtime_error(reference + ": invalid indirect expansion");
            }
        }
    }
    auto name = variable_manager.get_variable_if_set(reference);
    if (!name) {
        const std::string array = reference.substr(0, reference.find('['));
        const bool all = !variable_manager.is_indexed_array(array) &&
                         !variable_manager.is_associative_array(array) && reference.size() > 3 &&
                         (reference.compare(reference.size() - 3, 3, "[@]") == 0 ||
                          reference.compare(reference.size() - 3, 3, "[*]") == 0);
        if (all) {
            throw std::runtime_error(reference + ": invalid indirect expansion");
        }
        return result;
    }
    result.name = std::move(*name);
    const bool number =
        !result.name.empty() && result.name.find_first_not_of("0123456789") == std::string::npos;
    const bool special =
        result.name.size() == 1 &&
        std::string_view("@*#?$!-").find(result.name.front()) != std::string_view::npos;
    if (number || special || is_valid_identifier(result.name)) {
        return result;
    }
    const auto target = parse_element_reference(result.name);
    if (!target) {
        throw std::runtime_error(result.name + ": invalid variable name");
    }
    if (contains_command(target->part())) {
        // Bash runs the command. The value is data, so this shell does not.
        throw std::runtime_error(result.name + ": a subscript from a value cannot run a command");
    }
    result.name =
        expand_parameter_name(target->part(), target->source, target->subscript, result.name);
    return result;
}

// The array that a parameter expands to, when it expands to separate values. INDIRECT
// receives the result for ${!reference}.
std::optional<ArrayFields> ShellScriptInterpreter::parameter_array(
    const syntax::WordPart& part, std::string_view source, std::string_view text,
    std::optional<IndirectParameter>& indirect) {
    const auto expr = parameter_name(text);
    if (expr == "@" || expr == "*") {
        return ArrayFields{std::string(expr), false, expr == "*", {}, false};
    }
    if (auto array = array_fields(text)) {
        return array;
    }
    if (config::is_posix_mode()) {
        return std::nullopt;
    }
    if (auto array = nameref_array_fields(variable_manager, expr)) {
        return array;
    }
    if (expr.size() < 2 || expr.front() != '!') {
        return std::nullopt;
    }
    const size_t op = operation_offset(part, source, text);
    indirect = indirect_parameter(part, source, expr, op);
    return indirect && !indirect->is_value ? named_array_fields(indirect->name, expr.substr(op))
                                           : std::nullopt;
}

// Apply the operation of an array to its values. Returns the span of the operand when the
// operation selects it in place of the values, as ${array[@]-word} does.
std::optional<syntax::Span> ShellScriptInterpreter::apply_array_operation(
    const syntax::WordPart& part, std::string_view source, bool quoted, const ArrayFields& array,
    const IndirectParameter* parameter, std::vector<std::string>& values) {
    if (array.operation.empty()) {
        return std::nullopt;
    }
    if (is_array_transform(array.operation)) {
        transform_array_fields(part, source, quoted, array, parameter, values);
        return std::nullopt;
    }
    const bool check_null = array.operation.front() == ':';
    const char symbol = array.operation[check_null ? 1 : 0];
    const auto operand = operand_span(part, source, array.operation.size() - (check_null ? 2 : 1));
    const bool null = quoted && array.star ? join_array(values, array, quoted).empty()
                                           : values.size() == 1 && values.front().empty();
    const bool present = !values.empty() && !(check_null && null);
    if (symbol == '+') {
        if (present) {
            return operand;
        }
        // "${array[@]:+word}" gives one empty field when the array has a null value.
        values.assign(values.empty() ? 0 : 1, {});
        return std::nullopt;
    }
    if (present) {
        return std::nullopt;
    }
    if (symbol == '-') {
        return operand;
    }
    const bool positional = array.name == "@" || array.name == "*";
    std::string name = positional ? array.name : array.name + (array.star ? "[*]" : "[@]");
    if (symbol == '=') {
        if (parameter != nullptr) {
            throw std::runtime_error(name + ": invalid variable name");
        }
        throw std::runtime_error(positional ? "$" + name + ": cannot assign in this way"
                                            : name + ": bad array subscript");
    }
    if (parameter != nullptr) {
        name = parameter->label;
    }
    std::string message = expand_parameter_operand(part, source, quoted, operand, {});
    if (message.empty()) {
        message = check_null ? "parameter null or not set" : "parameter not set";
    }
    throw std::runtime_error("parameter expansion error: " + name + ": " + message);
}

void ShellScriptInterpreter::transform_array_fields(const syntax::WordPart& part,
                                                    std::string_view source, bool quoted,
                                                    const ArrayFields& array,
                                                    const IndirectParameter* parameter,
                                                    std::vector<std::string>& values) {
    const std::string& name = array.name;
    const std::string_view operation = array.operation;
    if (operation.front() != ':') {
        if (operation.size() == 2 && operation.front() == '@' && name != "@" && name != "*") {
            const char transform = operation[1];
            if (transform == 'a' && values.empty()) {
                // An array that never had a value has one field for its attributes.
                if ((variable_manager.get_variable_attributes(name) &
                     VariableManager::AttrUnassigned) != 0) {
                    std::vector<std::string> fields(1);
                    (void)expand_parameter_expression(name + "@a", {}, name.size(), {}, &fields);
                    values = std::move(fields);
                }
                return;
            }
            const bool is_indexed = variable_manager.is_indexed_array(name);
            const bool is_assoc = variable_manager.is_associative_array(name);
            if ((is_indexed || is_assoc) &&
                (transform == 'A' || transform == 'K' || transform == 'k')) {
                const auto entries = variable_manager.get_array_entries(name);
                if (transform == 'A') {
                    std::string attrs = is_assoc ? "A" : "a";
                    if (readonly_manager_is(name)) {
                        attrs.push_back('r');
                    }
                    values.clear();
                    values.push_back("declare -" + attrs + " " + name + "=" +
                                     cjsh_env::format_array_assignment(entries, is_assoc));
                    return;
                }
                if (transform == 'K') {
                    // The text of the array assignment without the brackets and the
                    // equals signs.
                    std::string joined_kv;
                    for (const auto& [key, val] : entries) {
                        if (!is_assoc && !joined_kv.empty()) {
                            joined_kv.push_back(' ');
                        }
                        const std::string assignment =
                            cjsh_env::format_array_assignment({{key, val}}, is_assoc);
                        const size_t key_end = assignment.find("]=");
                        joined_kv.append(assignment, 2, key_end - 2);
                        joined_kv.push_back(' ');
                        joined_kv.append(assignment, key_end + 2, assignment.size() - key_end - 3);
                    }
                    values.clear();
                    values.push_back(std::move(joined_kv));
                    return;
                }
                values.clear();
                values.reserve(entries.size() * 2);
                for (const auto& [key, val] : entries) {
                    values.push_back(key);
                    values.push_back(val);
                }
                return;
            }
        }
        (void)expand_tree_parameter(part, source, quoted, {}, &values, parameter);
        return;
    }
    const bool positional_values = name == "@" || name == "*";
    const std::string range = expand_parameter_operand(
        part, source, true, operand_span(part, source, operation.size() - 1), {});
    const size_t separator = arithmetic_slice_separator(range);
    const auto evaluate_length = [&] {
        long long length = std::numeric_limits<long long>::max();
        if (separator != std::string::npos) {
            length = evaluate_arithmetic_expression(range.substr(separator + 1));
            if (length < 0) {
                throw ArithmeticError(std::to_string(length) + ": substring expression < 0");
            }
        }
        return length;
    };
    long long start = evaluate_arithmetic_expression(range.substr(0, separator));
    std::optional<long long> length;
    if (is_array_slice(operation)) {
        // The caller did not copy the values. Copy only the selected elements of the
        // positional parameters or of a stored indexed array.
        length = evaluate_length();
        if (positional_values) {
            values.clear();
            const auto count = static_cast<long long>(flags::get_positional_parameter_count());
            long long remaining = *length;
            if (start == 0) {
                if (remaining > 0) {
                    values.push_back(variable_manager.get_variable_value("0"));
                    --remaining;
                }
            } else {
                start += start > 0 ? -1 : count;
            }
            for (; start >= 0 && start < count && remaining > 0; ++start, --remaining) {
                values.push_back(flags::get_positional_parameter(static_cast<size_t>(start)));
            }
            return;
        }
        if (!array.keys && !array.prefix_names && variable_manager.is_indexed_array(name)) {
            if (auto selected = variable_manager.get_indexed_array_slice(name, start, *length)) {
                values = std::move(*selected);
                return;
            }
        }
        values = array_values(variable_manager, array);
    }
    if (positional_values && start == 0) {
        values.insert(values.begin(), variable_manager.get_variable_value("0"));
    } else if (start > 0 && (positional_values || variable_manager.is_associative_array(name))) {
        // Like Bash, the elements of an associative array count from 1, too.
        --start;
    }
    const auto size = static_cast<long long>(values.size());
    if (!positional_values && variable_manager.is_indexed_array(name)) {
        const auto entries = variable_manager.get_array_entries(name);
        if (start < 0 && !entries.empty()) {
            start = std::stoll(entries.back().first) + (start + 1);
        }
        if (start >= 0) {
            const auto entry = std::lower_bound(
                entries.begin(), entries.end(), start,
                [](const auto& item, long long index) { return std::stoll(item.first) < index; });
            start = static_cast<long long>(entry - entries.begin());
        }
    } else if (start < 0) {
        start += size;
    }
    if (!length) {
        length = evaluate_length();
    }
    if (start < 0 || start >= size) {
        values.clear();
    } else {
        values.erase(values.begin(), values.begin() + start);
        if (*length < static_cast<long long>(values.size())) {
            values.resize(static_cast<size_t>(*length));
        }
    }
}

std::string ShellScriptInterpreter::expand_parameter_operand(
    const syntax::WordPart& part, std::string_view source, bool quoted, syntax::Span span,
    const std::function<void(const syntax::Word&, const std::optional<std::string>&)>& emit_default,
    bool pattern, bool unescape_all_backslashes) {
    const size_t begin = span.begin;
    const size_t end = span.end;
    const auto& children = part.parts();
    auto child = std::find_if(children.begin(), children.end(),
                              [&](const auto& item) { return item.span.begin >= begin; });
    const bool mark_patsub_amp = unescape_all_backslashes && !config::is_posix_mode() &&
                                 shell != nullptr &&
                                 shell->get_shell_option(ShellOption::PatsubReplacement);
    if (!emit_default && !mark_patsub_amp &&
        (child == children.end() || child->span.begin >= end)) {
        const std::string_view raw = source.substr(begin, end - begin);
        if (raw.find_first_of("\\'\"~") == std::string_view::npos) {
            return std::string(raw);
        }
    }
    syntax::Word word;
    word.span = {begin, end};
    size_t pos = begin;
    while (pos < end) {
        if (child != children.end() && child->span.begin == pos) {
            if (child->span.end > end) {
                throw std::runtime_error("invalid parameter operand");
            }
            word.parts.push_back(*child);
            if (quoted && !unescape_all_backslashes &&
                child->kind == syntax::WordPartKind::SingleQuoted) {
                word.parts.back().kind = syntax::WordPartKind::Literal;
            }
            pos = child->span.end;
            ++child;
            continue;
        }
        const size_t limit = child == children.end() ? end : std::min(end, child->span.begin);
        const size_t start = pos++;
        syntax::WordPart segment;
        if (source[start] == '\\' && pos < limit &&
            (!quoted || unescape_all_backslashes ||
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
    // A replacement expands a tilde prefix and its own quotes, even inside double quotes.
    if ((!quoted || unescape_all_backslashes) && !word.parts.empty()) {
        const auto tilde = tilde_prefix(word, source);
        if (tilde && (tilde->suffix_part == word.parts.size() ||
                      word.parts[tilde->suffix_part].kind == syntax::WordPartKind::Literal)) {
            home = tilde_home(*tilde, source);
            if (home) {
                word = word_after_tilde_prefix(word, *tilde);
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
    auto append_marked = [&](std::string_view piece, bool quote_ampersand) {
        if (!mark_patsub_amp) {
            result.append(piece);
            return;
        }
        for (char ch : piece) {
            if (ch == '\x1F' || (quote_ampersand && ch == '&')) {
                result.push_back('\x1F');
            }
            result.push_back(ch);
        }
    };
    for (const auto& item : word.parts) {
        const bool part_quoted = quoted && (!unescape_all_backslashes ||
                                            item.kind != syntax::WordPartKind::DollarSingleQuoted);
        if (!mark_patsub_amp) {
            (void)expand_value_part(item, source, part_quoted, result);
            continue;
        }
        std::string piece;
        (void)expand_value_part(item, source, part_quoted, piece);
        const bool literal_amp = item.kind == syntax::WordPartKind::Escape ||
                                 item.kind == syntax::WordPartKind::SingleQuoted ||
                                 item.kind == syntax::WordPartKind::DoubleQuoted ||
                                 item.kind == syntax::WordPartKind::DollarSingleQuoted;
        append_marked(piece, literal_amp);
    }
    return result;
}

namespace {

bool inline_safe_literal(std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view("_./:,@%+=-").find(c) != std::string_view::npos;
    });
}

bool inline_safe_quoted_text(std::string_view text) {
    return text.find_first_of("\\$`!\"") == std::string_view::npos;
}

}  // namespace

bool ShellScriptInterpreter::try_input_redirection_substitution(const syntax::List& body,
                                                                std::string_view source,
                                                                std::string& output, int& status) {
    if (config::is_posix_mode() || body.items.size() != 1 ||
        shell->get_shell_option(ShellOption::Noexec)) {
        return false;
    }
    const auto& item = body.items.front();
    if (item.background || item.and_or.pipelines.size() != 1) {
        return false;
    }
    const auto& pipeline = item.and_or.pipelines.front();
    if (pipeline.negated || pipeline.timed || pipeline.commands.size() != 1 ||
        pipeline.auto_background != syntax::AutoBackground::None) {
        return false;
    }
    const auto& command = pipeline.commands.front();
    if (command.kind != syntax::CommandKind::Simple || !command.words.empty() ||
        !command.assignments.empty() || command.redirections.size() != 1) {
        return false;
    }
    const auto& redir = command.redirections.front();
    if (redir.op != "<" || redir.fd > 0 || redir.here_document || !redir.fd_variable.empty()) {
        return false;
    }

    if (process_substitution(redir.target)) {
        const auto& proc_part = redir.target.parts.front();
        const auto* proc_sub = std::get_if<syntax::WordPart::Substitution>(&proc_part.payload);
        if (!proc_sub || !proc_sub->body) {
            return false;
        }
        const size_t active_line = ActiveLineScope::line_at(source, proc_part.span.begin);
        auto captured = exec_utils::execute_with_stdout_capture(
            [&] {
                shell->set_shell_option(ShellOption::Verbose, false);
                subshell_tail_exec_allowed_ = true;
                const int rc = run_substitution_body(*proc_sub->body, source, proc_part.span.begin,
                                                     active_line ? active_line - 1 : 0,
                                                     substitution_text(proc_part, source));
                subshell_tail_exec_allowed_ = false;
                std::cout.flush();
                std::cerr.flush();
                std::clog.flush();
                (void)std::fflush(nullptr);
                return read_exit_code_or(rc);
            },
            false);
        output = std::move(captured.output);
        status = 0;
        return true;
    }

    std::string path;
    try {
        path = expand_redirection_target(redir.target, source, redir.op);
    } catch (const std::runtime_error& error) {
        status = handle_runtime_exception(error);
        return true;
    }
    if (parameter_expansion_failed()) {
        status = 1;
        return true;
    }

    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        print_error_errno({ErrorType::FILE_NOT_FOUND, "", path, {}});
        output.clear();
        status = 1;
        return true;
    }
    output.clear();
    char buf[8192];
    for (;;) {
        const ssize_t nread = read(fd, buf, sizeof(buf));
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            print_error_errno({ErrorType::RUNTIME_ERROR, "", path, {}});
            cjsh_filesystem::safe_close(fd);
            status = 1;
            return true;
        }
        if (nread == 0) {
            break;
        }
        output.append(buf, static_cast<size_t>(nread));
    }
    cjsh_filesystem::safe_close(fd);
    status = 0;
    return true;
}

// Run echo or printf in the shell when a fork cannot change the result. This path accepts only
// literal words, quoted "$name", and simple unquoted $name without IFS or glob bytes, with at
// most 200 bytes of arguments. All other bodies use the forked path. Widen this path only with a
// test that compares it to the forked path.
bool ShellScriptInterpreter::try_inline_substitution(const syntax::List& body,
                                                     std::string_view source, std::string& output,
                                                     int& status) {
    if (body.items.size() != 1 || shell->get_shell_option(ShellOption::Xtrace) ||
        shell->get_shell_option(ShellOption::Noexec)) {
        return false;
    }
    const auto& item = body.items.front();
    if (item.background || item.and_or.pipelines.size() != 1) {
        return false;
    }
    const auto& pipeline = item.and_or.pipelines.front();
    if (pipeline.negated || pipeline.timed || pipeline.commands.size() != 1 ||
        pipeline.auto_background != syntax::AutoBackground::None) {
        return false;
    }
    const auto& command = pipeline.commands.front();
    if (command.kind != syntax::CommandKind::Simple || !command.assignments.empty() ||
        !command.redirections.empty() || command.words.empty() || command.words.size() > 8) {
        return false;
    }

    const auto expand_simple_param = [&](std::string_view raw, std::string& value) -> bool {
        std::string_view name = raw;
        if (name.size() > 3 && name[1] == '{' && name.back() == '}') {
            name = name.substr(2, name.size() - 3);
        } else if (name.size() > 1) {
            name.remove_prefix(1);
        }
        if (!is_valid_identifier(name) || name == "_" || is_bash_dynamic_variable(name)) {
            return false;
        }
        const std::string var_name(name);
        const auto lookup = variable_manager.find_plain_scalar_ptr(var_name);
        if (lookup.resolved) {
            if (lookup.value == nullptr) {
                return false;
            }
            value = *lookup.value;
            return true;
        }
        if (!variable_manager.variable_is_set(var_name)) {
            return false;
        }
        value = expand_parameter_expression(var_name);
        return true;
    };

    std::string ifs_storage;
    std::optional<std::string_view> ifs;
    std::vector<std::string> args;
    args.reserve(command.words.size());
    size_t total = 0;
    for (const auto& word : command.words) {
        std::string text;
        for (const auto& part : word.parts) {
            const std::string_view raw =
                source.substr(part.span.begin, part.span.end - part.span.begin);
            if (part.kind == syntax::WordPartKind::Literal) {
                if (!inline_safe_literal(raw)) {
                    return false;
                }
                text += raw;
            } else if (part.kind == syntax::WordPartKind::Parameter && part.parts().empty()) {
                std::string value;
                if (!expand_simple_param(raw, value) || value.empty()) {
                    return false;
                }
                if (!ifs) {
                    ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
                }
                if (!ifs->empty() && value.find_first_of(*ifs) != std::string::npos) {
                    return false;
                }
                if (value.find_first_of("*?[\\(") != std::string::npos) {
                    return false;
                }
                text += value;
            } else if (part.kind == syntax::WordPartKind::SingleQuoted) {
                if (raw.size() < 2 || raw.front() != '\'' || raw.back() != '\'') {
                    return false;
                }
                text += raw.substr(1, raw.size() - 2);
            } else if (part.kind == syntax::WordPartKind::DoubleQuoted) {
                if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') {
                    return false;
                }
                size_t pos = part.span.begin + 1;
                const size_t end = part.span.end - 1;
                for (const auto& child : part.parts()) {
                    if (child.kind != syntax::WordPartKind::Parameter || !child.parts().empty() ||
                        child.span.begin < pos || child.span.end > end) {
                        return false;
                    }
                    const std::string_view gap = source.substr(pos, child.span.begin - pos);
                    if (!inline_safe_quoted_text(gap)) {
                        return false;
                    }
                    text += gap;
                    std::string value;
                    if (!expand_simple_param(
                            source.substr(child.span.begin, child.span.end - child.span.begin),
                            value)) {
                        return false;
                    }
                    text += value;
                    pos = child.span.end;
                }
                const std::string_view tail = source.substr(pos, end - pos);
                if (!inline_safe_quoted_text(tail)) {
                    return false;
                }
                text += tail;
            } else {
                return false;
            }
        }
        total += text.size();
        args.push_back(std::move(text));
    }
    if (total > 200) {
        return false;
    }
    const std::string& name = args.front();
    if ((name != "echo" && name != "printf") || has_function(name) ||
        shell->get_aliases().count(name) != 0 ||
        (shell->get_builtins() != nullptr && shell->get_builtins()->is_builtin_disabled(name))) {
        return false;
    }
    if (name == "echo") {
        static const std::string kPosixlyCorrect = "POSIXLY_CORRECT";
        if (!cjsh_env::shell_variable_is_set(kPosixlyCorrect) &&
            (args.size() != 2 || (args[1] != "--help" && args[1] != "-h"))) {
            bool append_newline = true;
            bool interpret_escapes = false;
            size_t arg_idx = 1;
            while (arg_idx < args.size() && is_valid_echo_flag(args[arg_idx])) {
                for (size_t i = 1; i < args[arg_idx].size(); ++i) {
                    const char flag = args[arg_idx][i];
                    if (flag == 'n') {
                        append_newline = false;
                    } else if (flag == 'e') {
                        interpret_escapes = true;
                    } else if (flag == 'E') {
                        interpret_escapes = false;
                    }
                }
                ++arg_idx;
            }
            if (!interpret_escapes) {
                output.clear();
                output.reserve(total + args.size() + 1);
                for (size_t i = arg_idx; i < args.size(); ++i) {
                    if (i > arg_idx) {
                        output.push_back(' ');
                    }
                    output += args[i];
                }
                if (append_newline) {
                    output.push_back('\n');
                }
                status = 0;
                return true;
            }
        }
    }
    if (name == "printf") {
        // -v assigns a variable, and an unbounded width in the format can grow the output.
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "-v") {
                return false;
            }
        }
        if (args.size() > 1 && !printf_format_width_bounded(args[1])) {
            return false;
        }
    }
    auto captured = exec_utils::run_builtin_with_stdout_capture(args);
    if (!captured) {
        return false;
    }
    output = std::move(captured->output);
    status = captured->exit_code;
    return true;
}

bool ShellScriptInterpreter::try_spawn_substitution(const syntax::List& body,
                                                    std::string_view source, std::string& output,
                                                    int& status) {
    if (body.items.size() != 1 || shell->get_shell_option(ShellOption::Xtrace) ||
        shell->get_shell_option(ShellOption::Noexec)) {
        return false;
    }
    const auto& item = body.items.front();
    if (item.background || item.and_or.pipelines.size() != 1) {
        return false;
    }
    const auto& pipeline = item.and_or.pipelines.front();
    if (pipeline.negated || pipeline.timed || pipeline.commands.size() != 1 ||
        pipeline.auto_background != syntax::AutoBackground::None) {
        return false;
    }
    const auto& command = pipeline.commands.front();
    if (command.kind != syntax::CommandKind::Simple || !command.assignments.empty() ||
        command.words.empty()) {
        return false;
    }
    if (config::is_posix_mode() && !skip_validation_mode &&
        (posix_tree_issue(body, source, false).has_value() ||
         posix_pipeline_issue(pipeline, source, true, true).has_value())) {
        return false;
    }

    // Without job control and without a terminal, a forked worker stays in the group of the
    // shell and relays signals to a group that holds the command and its descendants. A spawned
    // command cannot be in both groups, so only the forked path is correct there.
    if (!shell->monitor_groups_substitutions() && !SignalHandler::has_controlling_terminal()) {
        return false;
    }

    const bool nounset = shell->get_shell_option(ShellOption::Nounset);
    const auto expand_simple_param = [&](const syntax::WordPart& part, bool quoted,
                                         std::string& value) -> bool {
        std::string_view name;
        if (!extract_plain_param_name(part, source, name) || name == "_" ||
            is_bash_dynamic_variable(name)) {
            return false;
        }
        const std::string var_name(name);
        const auto lookup = variable_manager.find_plain_scalar_ptr(var_name);
        if (!lookup.resolved) {
            return false;
        }
        if (lookup.value == nullptr) {
            if (nounset || !quoted) {
                return false;
            }
            value.clear();
            return true;
        }
        value = *lookup.value;
        return true;
    };

    std::string ifs_storage;
    std::optional<std::string_view> ifs;
    const auto expand_pure_word = [&](const syntax::Word& word, bool split_and_glob,
                                      std::string& out) -> bool {
        if (word.parts.empty()) {
            return false;
        }
        out.clear();
        for (size_t part_idx = 0; part_idx < word.parts.size(); ++part_idx) {
            const auto& part = word.parts[part_idx];
            if (!part.generated_text().empty()) {
                return false;
            }
            const std::string_view raw =
                source.substr(part.span.begin, part.span.end - part.span.begin);
            switch (part.kind) {
                case syntax::WordPartKind::Literal:
                    if (part_idx == 0 && !raw.empty() && raw.front() == '~') {
                        return false;
                    }
                    if (split_and_glob && raw.find_first_of("*?[{}") != std::string_view::npos) {
                        return false;
                    }
                    out.append(raw);
                    break;
                case syntax::WordPartKind::Escape:
                    out.append(escape_value(raw));
                    break;
                case syntax::WordPartKind::SingleQuoted:
                    if (raw.size() < 2 || raw.front() != '\'' || raw.back() != '\'') {
                        return false;
                    }
                    out.append(raw.substr(1, raw.size() - 2));
                    break;
                case syntax::WordPartKind::Parameter: {
                    if (!part.parts().empty()) {
                        return false;
                    }
                    std::string value;
                    if (!expand_simple_param(part, !split_and_glob, value)) {
                        return false;
                    }
                    if (split_and_glob) {
                        if (value.empty()) {
                            return false;
                        }
                        if (!ifs) {
                            ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
                        }
                        if (!ifs->empty() && value.find_first_of(*ifs) != std::string::npos) {
                            return false;
                        }
                        if (value.find_first_of("*?[\\(") != std::string::npos) {
                            return false;
                        }
                    }
                    out.append(value);
                    break;
                }
                case syntax::WordPartKind::DoubleQuoted: {
                    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') {
                        return false;
                    }
                    size_t pos = part.span.begin + 1;
                    const size_t end = part.span.end - 1;
                    for (const auto& child : part.parts()) {
                        if (child.kind != syntax::WordPartKind::Parameter ||
                            !child.parts().empty() || child.span.begin < pos ||
                            child.span.end > end) {
                            return false;
                        }
                        const std::string_view gap = source.substr(pos, child.span.begin - pos);
                        if (!inline_safe_quoted_text(gap)) {
                            return false;
                        }
                        out.append(gap);
                        std::string value;
                        if (!expand_simple_param(child, true, value)) {
                            return false;
                        }
                        out.append(value);
                        pos = child.span.end;
                    }
                    const std::string_view tail = source.substr(pos, end - pos);
                    if (!inline_safe_quoted_text(tail)) {
                        return false;
                    }
                    out.append(tail);
                    break;
                }
                default:
                    return false;
            }
        }
        return true;
    };

    std::vector<std::string> args;
    args.reserve(command.words.size());
    for (const auto& word : command.words) {
        std::string expanded;
        if (!expand_pure_word(word, true, expanded)) {
            return false;
        }
        args.push_back(std::move(expanded));
    }
    if (args.empty() || args.front().empty()) {
        return false;
    }

    const std::string& name = args.front();
    if (shell->get_aliases().count(name) != 0 || has_function(name)) {
        return false;
    }
    Built_ins* builtins = shell->get_builtins();
    if (builtins != nullptr && builtins->is_builtin_or_runtime_command(name) != 0) {
        return false;
    }
    if (should_interpret_as_cjsh_script(name)) {
        return false;
    }

    Command prepared_redirs;
    for (const auto& redirect : command.redirections) {
        if (redirect.here_document || !redirect.fd_variable.empty() || redirect.op == "<<<") {
            return false;
        }
        std::string value;
        if (!expand_pure_word(redirect.target, !config::is_posix_mode(), value)) {
            return false;
        }
        CommandRedirectionType type = CommandRedirectionType::Output;
        try {
            type = tree_redirection_type(redirect);
        } catch (...) {
            return false;
        }
        int fd = redirect.fd;
        int target = -1;
        if (type == CommandRedirectionType::Duplicate) {
            if (fd < 0) {
                fd = redirect.op == ">&" ? STDOUT_FILENO : STDIN_FILENO;
            }
            const bool move = value.size() > 1 && value.back() == '-';
            const auto number = std::string_view(value).substr(0, value.size() - (move ? 1 : 0));
            const bool digits =
                !number.empty() && number.find_first_not_of("0123456789") == std::string_view::npos;
            if (value == "-") {
                type = CommandRedirectionType::Close;
            } else if (digits && numeric_utils::parse_int_strict(number, target)) {
                if (move) {
                    if (target != fd) {
                        prepared_redirs.add_redirection(type, "", fd, target);
                    }
                    prepared_redirs.add_redirection(CommandRedirectionType::Close, "", target);
                    continue;
                }
            } else if (!digits && redirect.op == ">&" && fd == STDOUT_FILENO &&
                       !config::is_posix_mode()) {
                type = CommandRedirectionType::BothOutput;
            } else {
                return false;
            }
        } else if (type == CommandRedirectionType::ReadWrite && fd < 0) {
            fd = STDIN_FILENO;
        }
        prepared_redirs.add_redirection(type, std::move(value), fd, target);
        if (redirect.op == "&>>") {
            prepared_redirs.add_redirection(CommandRedirectionType::Duplicate, "", STDERR_FILENO,
                                            STDOUT_FILENO);
        }
    }

    const std::string exec_path = cjsh_filesystem::resolve_executable_readonly(name);
    if (exec_path.empty() ||
        script_dispatch::build_extension_interpreter_args(args, exec_path.c_str()).has_value()) {
        return false;
    }

    auto captured = exec_utils::spawn_external_with_stdout_capture(
        args, exec_path, prepared_redirs.redirection_order);
    if (!captured) {
        return false;
    }
    output = std::move(captured->output);
    status = captured->exit_code;
    return true;
}

// Expand the text of an arithmetic expression as double-quoted text. Single quotes stay
// in a subscript, because they quote an associative key. Elsewhere the native dialect
// removes them, and the other dialects report them as invalid operands.
bool ShellScriptInterpreter::expand_arithmetic_text(const std::vector<syntax::WordPart>& parts,
                                                    std::string_view source, size_t begin,
                                                    size_t end, std::string& out) {
    const bool native = !config::is_bash_mode() && !config::is_posix_mode();
    const auto keep_quotes = [&] {
        return !native ||
               std::count(out.begin(), out.end(), '[') > std::count(out.begin(), out.end(), ']');
    };
    for (const auto& part : parts) {
        const bool locale_quote = part.kind == syntax::WordPartKind::DoubleQuoted &&
                                  part.span.begin > begin && source[part.span.begin - 1] == '$';
        out += arithmetic_text(source, begin, part.span.begin - locale_quote);
        if (part.kind == syntax::WordPartKind::SingleQuoted) {
            const size_t mark = keep_quotes() ? 0 : 1;
            out +=
                source.substr(part.span.begin + mark, part.span.end - part.span.begin - 2 * mark);
        } else if (part.kind == syntax::WordPartKind::DollarSingleQuoted) {
            const std::string_view mark = keep_quotes() ? "'" : "";
            out += mark;
            if (!expand_value_part(part, source, false, out)) {
                return false;
            }
            out += mark;
        } else if (!expand_value_part(part, source, true, out)) {
            return false;
        }
        begin = part.span.end;
    }
    out += arithmetic_text(source, begin, end);
    return true;
}

bool ShellScriptInterpreter::evaluate_arithmetic_part(const syntax::WordPart& part,
                                                      std::string_view source, long long& out,
                                                      bool trace) {
    // The grammar permits a line continuation between either pair of parentheses.
    size_t pos = 0;
    size_t end = 0;
    if (source[part.span.end - 1] == ']') {
        pos = source.find('[', part.span.begin) + 1;
        end = part.span.end - 1;
    } else if (part.span.begin + 4 <= part.span.end && source[part.span.end - 1] == ')' &&
               source[part.span.end - 2] == ')') {
        if (source[part.span.begin] == '$' && source[part.span.begin + 1] == '(' &&
            source[part.span.begin + 2] == '(') {
            pos = part.span.begin + 3;
            end = part.span.end - 2;
        } else if (source[part.span.begin] == '(' && source[part.span.begin + 1] == '(') {
            pos = part.span.begin + 2;
            end = part.span.end - 2;
        }
    }
    if (pos == 0) {
        pos = source.find('(', source.find('(', part.span.begin) + 1) + 1;
        end = source.rfind(')', part.span.end - 2);
    }
    const size_t begin = pos;
    std::string expression_storage;
    std::string_view expression;
    const auto& children = part.parts();
    if (children.empty()) {
        const auto raw = source.substr(pos, end - pos);
        if (raw.find('\\') == std::string_view::npos) {
            expression = raw;
        } else {
            expression_storage = arithmetic_text(source, pos, end);
            expression = expression_storage;
        }
    } else {
        if (!expand_arithmetic_text(children, source, pos, end, expression_storage)) {
            return false;
        }
        expression = expression_storage;
    }
    if (trace) {
        trace_arithmetic_command(expression);
    }
    const auto describe = [&](const std::runtime_error& error) {
        return std::string(error.what()) + " while evaluating $((" +
               arithmetic_text(source, begin, end) + "))";
    };
    try {
        out = evaluate_arithmetic_expression(expression);
    } catch (const ArithmeticError& error) {
        throw ArithmeticError(describe(error));
    } catch (const SubscriptError& error) {
        throw SubscriptError(describe(error));
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(describe(error));
    }
    return true;
}

// Run ${ command; } or ${| command; } in this shell. As in bash, the body has the
// scope of a function: return ends it, and local and declare stay inside it.
int ShellScriptInterpreter::execute_nofork_substitution(
    const syntax::WordPart::Substitution& substitution, cjsh::FunctionRef<int()> run_list,
    std::string& value) {
    constexpr int kFirstPrivateDescriptor = 10;
    const auto run_body = [&] {
        variable_manager.push_scope();
        struct Scope {
            ShellScriptInterpreter& self;
            bool errexit;
            ~Scope() {
                self.variable_manager.pop_scope();
                shell->set_shell_option(ShellOption::Errexit, errexit);
            }
        } scope{*this, shell->get_shell_option(ShellOption::Errexit)};
        if (config::is_bash_mode() && !shell->get_shell_option(ShellOption::InheritErrexit)) {
            shell->set_shell_option(ShellOption::Errexit, false);
        }
        if (substitution.reply_capture) {
            variable_manager.declare_local_unset("REPLY");
        }
        int status = run_list();
        if (const auto returned = control_flow.consume_return()) {
            status = *returned;
        }
        if (substitution.reply_capture && variable_manager.is_current_local_variable("REPLY")) {
            value = variable_manager.get_variable_value("REPLY");
        }
        return status;
    };
    if (substitution.reply_capture) {
        return run_body();
    }

    char path[] = "/tmp/cjsh_nofork_XXXXXX";
    const int file = mkstemp(path);
    if (file < 0) {
        throw std::runtime_error("failed to create temporary file for command substitution");
    }
    (void)unlink(path);
    std::cout.flush();
    (void)std::fflush(stdout);
    // The commands run in this shell, so keep these descriptors away from the ones they use.
    const int capture = fcntl(file, F_DUPFD_CLOEXEC, kFirstPrivateDescriptor);
    const int saved_stdout =
        file == STDOUT_FILENO ? -1 : fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, kFirstPrivateDescriptor);
    cjsh_filesystem::safe_close(file);
    if (capture < 0) {
        cjsh_filesystem::safe_close(saved_stdout);
        throw std::runtime_error("failed to redirect stdout for command substitution");
    }
    struct Capture {
        int file;
        int saved_stdout;
        void restore_stdout() const {
            std::cout.flush();
            (void)std::fflush(stdout);
            if (saved_stdout >= 0) {
                (void)dup2(saved_stdout, STDOUT_FILENO);
            } else {
                (void)close(STDOUT_FILENO);
            }
            cjsh_filesystem::safe_close(saved_stdout);
        }
        ~Capture() {
            if (file >= 0) {
                restore_stdout();
                cjsh_filesystem::safe_close(file);
            }
        }
    } guard{capture, saved_stdout};
    if (dup2(capture, STDOUT_FILENO) < 0) {
        throw std::runtime_error("failed to redirect stdout for command substitution");
    }
    const int status = run_body();
    guard.file = -1;
    guard.restore_stdout();

    (void)lseek(capture, 0, SEEK_SET);
    char buffer[4096];
    for (;;) {
        const ssize_t count = read(capture, buffer, sizeof(buffer));
        if (count > 0) {
            value.append(buffer, static_cast<size_t>(count));
        } else if (count == 0 || errno != EINTR) {
            break;
        }
    }
    cjsh_filesystem::safe_close(capture);
    const auto nul = std::remove(value.begin(), value.end(), '\0');
    if (nul != value.end()) {
        value.erase(nul, value.end());
        print_error({ErrorType::UNKNOWN_ERROR,
                     ErrorSeverity::WARNING,
                     "warning",
                     "command substitution: ignored null byte in input",
                     {}});
    }
    value = string_utils::trim_trailing_newlines_copy(std::move(value));
    return status;
}

// Expand a parameter to one value, without field splitting. EMIT_DEFAULT receives the word
// that ${parameter-word} or ${parameter+word} selects.
bool ShellScriptInterpreter::expand_parameter_value(
    const syntax::WordPart& part, std::string_view source, bool quoted,
    const std::function<void(const syntax::Word&, const std::optional<std::string>&)>& emit_default,
    std::string& out) {
    const std::string_view text = source.substr(part.span.begin, part.span.end - part.span.begin);
    const auto joined = joined_parameter_source(text);
    const std::string_view logical_text = joined ? std::string_view(joined->text) : text;
    const std::string_view name = parameter_name(logical_text);
    std::optional<IndirectParameter> indirect;
    const auto array = parameter_array(part, source, logical_text, indirect);
    const IndirectParameter* parameter = indirect ? &*indirect : nullptr;
    if (array) {
        auto values = is_array_slice(array->operation) ? std::vector<std::string>{}
                                                       : array_values(variable_manager, *array);
        const auto operand = apply_array_operation(part, source, quoted, *array, parameter, values);
        out += operand ? expand_parameter_operand(part, source, quoted, *operand, emit_default)
                       : join_array(values, *array, quoted);
        return !parameter_expansion_failed();
    }
    if (parameter_open_brace(logical_text) != std::string_view::npos &&
        (!is_plain_parameter(name) || !part.parts().empty())) {
        out += expand_tree_parameter(part, source, quoted, emit_default, nullptr, parameter);
        return !parameter_expansion_failed();
    }
    check_parameter_set(name);
    if (scalar_special_parameter(name)) {
        out += parameter_utils::get_special_parameter_value(std::string(name), shell.get());
        return true;
    }
    out += is_bash_dynamic_variable(name) ? cjsh_env::get_shell_variable_value(std::string(name))
                                          : expand_parameter_expression(std::string(name));
    return !parameter_expansion_failed();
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
            out.append(escape_value(text));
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
            const auto& children = part.parts();
            size_t next_part = 0;
            while (pos < end) {
                if (next_part < children.size() && children[next_part].span.begin == pos) {
                    if (!expand_value_part(children[next_part], source, true, out)) {
                        return false;
                    }
                    pos = children[next_part++].span.end;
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
        case syntax::WordPartKind::ExtendedGlob: {
            out += '(';
            size_t pos = part.span.begin + 1;
            const size_t end = part.span.end - 1;
            for (const auto& child : part.parts()) {
                out.append(source.substr(pos, child.span.begin - pos));
                if (!expand_value_part(child, source, quoted, out)) {
                    return false;
                }
                pos = child.span.end;
            }
            out.append(source.substr(pos, end - pos));
            out += ')';
            return true;
        }
        case syntax::WordPartKind::Parameter:
            return expand_parameter_value(part, source, quoted, {}, out);
        case syntax::WordPartKind::Arithmetic: {
            long long value = 0;
            if (!evaluate_arithmetic_part(part, source, value)) {
                return false;
            }
            char buffer[32];
            const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
            if (ec == std::errc{}) {
                out.append(buffer, static_cast<size_t>(ptr - buffer));
            } else {
                out += std::to_string(value);
            }
            return true;
        }
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote: {
            const auto* substitution = std::get_if<syntax::WordPart::Substitution>(&part.payload);
            if (!substitution) {
                return false;
            }
            const bool backquote = part.kind == syntax::WordPartKind::Backquote;
            const std::string_view body_source = backquote ? substitution->text : source;
            const ExpandedAliasCopy copy(expanded_alias_source, source,
                                         backquote ? body_source : std::string_view());
            const size_t body_begin = backquote ? 0 : part.span.begin;
            const size_t active_line = ActiveLineScope::line_at(source, part.span.begin);
            const std::string_view body_text = substitution_text(part, source);
            const SubstitutionRead body_read = substitution_read(*substitution->body, body_text);
            const auto run_body = [&] {
                return run_substitution_body(body_read, *substitution->body, body_source,
                                             body_begin, active_line ? active_line - 1 : 0,
                                             body_text);
            };
            if (!backquote && substitution->no_fork) {
                std::string value;
                const int status = execute_nofork_substitution(*substitution, run_body, value);
                check_expansion_signals();
                pending_assignment_exit_status = status;
                out += value;
                return true;
            }
            exec_utils::CommandOutput captured{"", -1, false, ""};
            const bool parsed = body_read == SubstitutionRead::Tree;
            if (parsed && try_input_redirection_substitution(*substitution->body, body_source,
                                                             captured.output, captured.exit_code)) {
                captured.success = true;
            } else if (parsed && !backquote &&
                       (try_inline_substitution(*substitution->body, body_source, captured.output,
                                                captured.exit_code) ||
                        try_spawn_substitution(*substitution->body, body_source, captured.output,
                                               captured.exit_code))) {
                captured.success = true;
            } else {
                captured = exec_utils::execute_with_stdout_capture(
                    [&] {
                        shell->set_shell_option(ShellOption::Verbose, false);
                        if (config::is_bash_mode() &&
                            !shell->get_shell_option(ShellOption::InheritErrexit)) {
                            shell->set_shell_option(ShellOption::Errexit, false);
                        }
                        subshell_tail_exec_allowed_ = true;
                        ++substitution_depth;
                        const int status = run_body();
                        subshell_tail_exec_allowed_ = false;
                        std::cout.flush();
                        std::cerr.flush();
                        std::clog.flush();
                        (void)std::fflush(nullptr);
                        return read_exit_code_or(status);
                    },
                    false);
            }
            check_expansion_signals();
            const int status = captured.exit_code < 0 ? 1 : captured.exit_code;
            pending_assignment_exit_status = status;
            const auto nul = std::remove(captured.output.begin(), captured.output.end(), '\0');
            if (nul != captured.output.end()) {
                captured.output.erase(nul, captured.output.end());
                print_error({ErrorType::UNKNOWN_ERROR,
                             ErrorSeverity::WARNING,
                             "warning",
                             "command substitution: ignored null byte in input",
                             {}});
            }
            out += string_utils::trim_trailing_newlines_copy(std::move(captured.output));
            return true;
        }
        default:
            return false;
    }
}

std::string ShellScriptInterpreter::expand_redirection_target(const syntax::Word& target,
                                                              std::string_view source,
                                                              std::string_view op) {
    if (op == "<<<" || config::is_posix_mode()) {
        const auto tilde = tilde_prefix(target, source);
        const auto home = tilde ? tilde_home(*tilde, source) : std::nullopt;
        // The target expands as a word without its tilde prefix, after the home.
        return home ? *home +
                          expand_match_word(word_after_tilde_prefix(target, *tilde), source, false)
                    : expand_match_word(target, source, false);
    }
    // Like Bash, split the target and expand a glob in it. More than one word is an error.
    // Only Bash also expands a glob after >& and <&. Native mode uses a glob when one path
    // matches. POSIX allows an interactive shell no more than that.
    const bool duplicate = op == ">&" || op == "<&";
    std::vector<std::string> fields;
    expand_word_fields(target, source, fields, nullptr,
                       config::is_bash_mode() ? Pathnames::All
                       : duplicate            ? Pathnames::Off
                                              : Pathnames::OneMatch);
    if (fields.size() == 1) {
        return std::move(fields.front());
    }
    if (!parameter_expansion_failed()) {
        throw std::runtime_error(
            std::string(source.substr(target.span.begin, target.span.end - target.span.begin)) +
            ": ambiguous redirect");
    }
    return {};
}

std::string ShellScriptInterpreter::expand_match_word(const syntax::Word& word,
                                                      std::string_view source, bool pattern,
                                                      bool expand_tilde) {
    // A lone unquoted literal, such as a case pattern, expands to its own text.
    if (word.parts.size() == 1 && word.parts.front().kind == syntax::WordPartKind::Literal &&
        &word.parts.front() != skipped_part_) {
        const auto& part = word.parts.front();
        const std::string_view text =
            source.substr(part.span.begin, part.span.end - part.span.begin);
        if (!expand_tilde || text.empty() || text.front() != '~') {
            return std::string(text);
        }
    }
    std::string result;
    bool in_bracket = false;
    const auto append = [&](const std::string& value, bool quoted) {
        bool escaped = false;
        for (const char ch : value) {
            if (pattern && quoted &&
                (std::string_view("*?[]\\").find(ch) != std::string_view::npos ||
                 (in_bracket && std::string_view("-!^:.=").find(ch) != std::string_view::npos) ||
                 (config::extglob_enabled &&
                  std::string_view("+@!()|").find(ch) != std::string_view::npos))) {
                result += '\\';
            }
            result += ch;
            in_bracket = in_bracket || (!quoted && !escaped && ch == '[');
            escaped = !quoted && !escaped && ch == '\\';
        }
    };
    if (expand_tilde) {
        if (const auto prefix = tilde_prefix(word, source)) {
            if (const auto home = tilde_home(*prefix, source)) {
                append(*home, true);
                return result +
                       expand_match_word(word_after_tilde_prefix(word, *prefix), source, pattern);
            }
        }
    }
    const auto append_part = [&](const auto& self, const syntax::WordPart& part) -> void {
        if (part.kind == syntax::WordPartKind::ExtendedGlob) {
            result += '(';
            size_t pos = part.span.begin + 1;
            for (const auto& child : part.parts()) {
                result.append(source.substr(pos, child.span.begin - pos));
                self(self, child);
                pos = child.span.end;
            }
            result.append(source.substr(pos, part.span.end - pos - 1));
            result += ')';
            return;
        }
        std::string value;
        const std::string_view text =
            source.substr(part.span.begin, part.span.end - part.span.begin);
        if (pattern && part.kind == syntax::WordPartKind::Parameter && may_select_operand(text)) {
            (void)expand_parameter_value(
                part, source, false,
                [&](const syntax::Word& operand, const std::optional<std::string>& home) {
                    if (home) {
                        append(*home, true);
                    }
                    result += expand_match_word(operand, source, true);
                },
                value);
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
        append_part(append_part, part);
    }
    return result;
}

bool ShellScriptInterpreter::expand_word_value(const syntax::Word& word, std::string_view source,
                                               size_t begin, std::string& out) {
    // An assignment value expands a tilde prefix at its start and after each
    // unquoted colon (POSIX, bash 5.3, dash). The prefix ends at / or :.
    const size_t value_start = out.size();
    // False when an expansion or a quoted part stands directly before the literal. Then the
    // first character of the literal does not start the value or follow an unquoted colon,
    // also when the part before it gave no text: a=${empty}~ keeps the tilde.
    bool literal_before = true;
    const auto append_literal = [&](std::string_view text, bool last_part) {
        for (size_t i = 0; i < text.size();) {
            const bool after_colon =
                i > 0 ? text[i - 1] == ':'
                      : literal_before && out.size() > value_start && out.back() == ':';
            const bool leading =
                literal_before && out.size() == value_start && skipped_part_ == nullptr;
            if (text[i] == '~' && (leading || after_colon)) {
                const size_t stop = text.find_first_of("/:", i);
                const size_t end = stop == std::string_view::npos ? text.size() : stop;
                const auto home =
                    stop != std::string_view::npos || last_part
                        ? tilde_home(text.substr(i, end - i),
                                     stop != std::string_view::npos && text[end] == '/')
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
        const auto part_text = source.substr(part.span.begin, part.span.end - part.span.begin);
        if (part.kind == syntax::WordPartKind::Literal) {
            append_literal(part_text, last_part);
            literal_before = true;
            continue;
        }
        // A line continuation gives no text and joins the literals on its two sides.
        if (part.kind != syntax::WordPartKind::Escape || part_text != "\\\n") {
            literal_before = false;
        }
        const bool expanded =
            part.kind == syntax::WordPartKind::Parameter && &part != skipped_part_ &&
                    operand_may_hold_tilde(
                        source.substr(part.span.begin, part.span.end - part.span.begin))
                ? expand_parameter_value(
                      part, source, false,
                      [&](const syntax::Word& operand, const std::optional<std::string>& home) {
                          // The operand is a part of the value, so each colon can start a prefix.
                          out += home.value_or("");
                          (void)expand_word_value(operand, source, operand.span.begin, out);
                      },
                      out)
                : expand_value_part(part, source, false, out);
        if (!expanded) {
            return false;
        }
    }
    return true;
}

static bool word_part_has_expansion(const syntax::WordPart& part) {
    switch (part.kind) {
        case syntax::WordPartKind::Parameter:
        case syntax::WordPartKind::Arithmetic:
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote:
        case syntax::WordPartKind::ProcessSubstitution:
            return true;
        default:
            return std::any_of(part.parts().begin(), part.parts().end(), word_part_has_expansion);
    }
}

std::optional<int> ShellScriptInterpreter::try_tree_assignments(const syntax::Command& command,
                                                                std::string_view source,
                                                                bool redirections_applied,
                                                                int default_status) try {
    if (command.kind != syntax::CommandKind::Simple || command.assignments.empty() ||
        !command.words.empty() || (!command.redirections.empty() && !redirections_applied)) {
        return std::nullopt;
    }
    const bool xtrace_enabled = shell && shell->get_shell_option(ShellOption::Xtrace);
    for (const auto& word : command.assignments) {
        const auto& parts = word.parts;
        if (!config::is_posix_mode() && parts.size() == 2 &&
            parts.front().kind == syntax::WordPartKind::Literal &&
            parts.back().kind == syntax::WordPartKind::ArrayLiteral) {
            const auto prefix = parts.front().span;
            const auto target = source.substr(prefix.begin, prefix.end - prefix.begin);
            if (target.empty() || target.back() != '=') {
                return std::nullopt;
            }
            bool append = false;
            const auto name = normalize_assignment_target(
                std::string(target.substr(0, target.size() - 1)), append);
            if (command.assignments.size() == 1 && !xtrace_enabled && default_status == 0) {
                pending_assignment_exit_status.reset();
                return set_last_status(assign_array_values(
                    name, expand_array_elements(parts.back(), source, name), append));
            }
            continue;
        }
        for (const auto& part : word.parts) {
            if (!value_part_supported(part, source, false)) {
                return std::nullopt;
            }
        }
    }
    // One NAME=value whose name is plain literal text runs without the general setup.
    // name="$name..." keeps the general path, which appends in place.
    if (command.assignments.size() == 1 && !xtrace_enabled) {
        const syntax::Word& word = command.assignments.front();
        const auto literal = source.substr(word.span.begin, word.span.end - word.span.begin);
        const size_t equals = literal.find('=');
        const syntax::WordPart* head = word.parts.empty() ? nullptr : &word.parts.front();
        if (equals != std::string_view::npos && equals > 0 && head != nullptr &&
            head->kind == syntax::WordPartKind::Literal && head->generated_text().empty() &&
            head->span.begin == word.span.begin && head->span.end > word.span.begin + equals) {
            const std::string name(literal.substr(0, equals));
            const size_t value_begin = word.span.begin + equals + 1;
            const syntax::WordPart* first = nullptr;
            for (const auto& part : word.parts) {
                if (part.span.end > value_begin) {
                    first = &part;
                    break;
                }
            }
            if (first != nullptr && first->kind == syntax::WordPartKind::DoubleQuoted &&
                !first->parts().empty()) {
                first = &first->parts().front();
            }
            const auto names_target = [&](const syntax::WordPart* part) {
                if (part == nullptr || part->kind != syntax::WordPartKind::Parameter) {
                    return false;
                }
                std::string_view text =
                    source.substr(part->span.begin, part->span.end - part->span.begin);
                if (text.size() > 3 && text[1] == '{') {
                    text = text.substr(2, text.size() - 3);
                } else {
                    text.remove_prefix(1);
                }
                return text == name;
            };
            if (is_valid_identifier(name) && !names_target(first)) {
                if (word.parts.size() == 2 && word.parts[0].span.end == value_begin &&
                    word.parts[1].kind == syntax::WordPartKind::Arithmetic &&
                    word.parts[1].span.begin == value_begin &&
                    word.parts[1].span.end == word.span.end && !readonly_manager_is(name) &&
                    !variable_manager.is_nameref(name)) {
                    pending_assignment_exit_status.reset();
                    long long numeric_value = 0;
                    if (!evaluate_arithmetic_part(word.parts[1], source, numeric_value) ||
                        parameter_expansion_failed()) {
                        return set_last_status(1);
                    }
                    if (auto signal = shell_script_interpreter::detail::
                            collect_expansion_signal_exit_code()) {
                        return set_last_status(*signal);
                    }
                    const std::optional<int> substitution_status = pending_assignment_exit_status;
                    if (!variable_manager.assign_numeric_variable(name, numeric_value)) {
                        return set_last_status(
                            handle_env_assignment({name + "=" + std::to_string(numeric_value)}));
                    }
                    return set_last_status(substitution_status.value_or(default_status));
                }
                pending_assignment_exit_status.reset();
                std::string value;
                if (!expand_word_value(word, source, value_begin, value) ||
                    parameter_expansion_failed()) {
                    return set_last_status(1);
                }
                if (auto signal =
                        shell_script_interpreter::detail::collect_expansion_signal_exit_code()) {
                    return set_last_status(*signal);
                }
                const std::optional<int> substitution_status = pending_assignment_exit_status;
                const bool is_ro = readonly_manager_is(name) ||
                                   (variable_manager.is_nameref(name) &&
                                    readonly_manager_is(variable_manager.write_target_name(name)));
                if (is_ro) {
                    const int status = handle_env_assignment({name + "=" + value});
                    if (config::is_bash_mode() && status != 0) {
                        list_abort_ = true;
                    }
                    return set_last_status(status);
                }
                if (!variable_manager.assign_variable(name, value, false)) {
                    if (config::is_bash_mode()) {
                        list_abort_ = true;
                    }
                    return set_last_status(1);
                }
                return set_last_status(substitution_status.value_or(default_status));
            }
        }
    }
    std::vector<std::string> assignments;
    std::vector<size_t> value_offsets;
    std::vector<bool> append_targets;
    std::vector<bool> dynamic_targets;
    bool extended_target = false;
    auto find_assignment_equals = [](std::string_view text, bool allow_indexed) -> size_t {
        if (text.empty() || !is_valid_identifier_start(text[0])) {
            return text.find('=');
        }
        size_t idx = 1;
        while (idx < text.size() && is_valid_identifier_char(text[idx])) {
            ++idx;
        }
        if (allow_indexed && idx < text.size() && text[idx] == '[') {
            int depth = 0;
            char quote = '\0';
            while (idx < text.size()) {
                const char ch = text[idx];
                if (ch == '\\' && quote != '\'' && idx + 1 < text.size()) {
                    idx += 2;
                    continue;
                }
                if (quote != '\0') {
                    if (ch == quote) {
                        quote = '\0';
                    }
                    ++idx;
                    continue;
                }
                if (ch == '\'' || ch == '"') {
                    quote = ch;
                    ++idx;
                    continue;
                }
                if (ch == '[') {
                    ++depth;
                } else if (ch == ']') {
                    --depth;
                    if (depth == 0) {
                        ++idx;
                        break;
                    }
                }
                ++idx;
            }
        }
        if (allow_indexed && idx < text.size() && text[idx] == '+') {
            ++idx;
        }
        if (idx < text.size() && text[idx] == '=') {
            return idx;
        }
        return text.find('=');
    };
    for (const auto& word : command.assignments) {
        const auto literal = source.substr(word.span.begin, word.span.end - word.span.begin);
        const size_t equals = find_assignment_equals(literal, !config::is_posix_mode());
        if (equals == std::string_view::npos || !equals) {
            return std::nullopt;
        }
        const size_t equals_offset = word.span.begin + equals;
        const bool dynamic_target =
            std::any_of(word.parts.begin(), word.parts.end(), [&](const auto& part) {
                return part.span.begin < equals_offset &&
                       (word_part_has_expansion(part) ||
                        part.kind != syntax::WordPartKind::Literal);
            });
        std::string prefix = syntax::join_word_prefix(word, source, equals_offset + 1);
        std::string target(prefix.substr(0, prefix.size() - 1));
        bool append = false;
        target = normalize_assignment_target(std::move(target), append);
        const std::string base_name = assignment_target_base_name(target);
        if (!is_valid_identifier(base_name)) {
            return std::nullopt;
        }
        extended_target = extended_target || append || target.find('[') != std::string::npos;
        assignments.push_back(std::move(prefix));
        value_offsets.push_back(equals_offset + 1);
        append_targets.push_back(append);
        dynamic_targets.push_back(dynamic_target);
    }
    // The status of the last command substitution becomes the status of the command.
    pending_assignment_exit_status.reset();
    // name="$name..." appends the rest of the value. A long value then grows in place.
    if (assignments.size() == 1 && !extended_target) {
        const syntax::Word& word = command.assignments.front();
        const std::string name = assignments.front().substr(0, assignments.front().size() - 1);
        const size_t value_begin = value_offsets.front();
        const syntax::WordPart* first = nullptr;
        for (const auto& part : word.parts) {
            if (part.span.end > value_begin) {
                first = &part;
                break;
            }
        }
        if (first != nullptr && first->span.begin == value_begin &&
            first->kind == syntax::WordPartKind::DoubleQuoted && !first->parts().empty() &&
            first->parts().front().span.begin == first->span.begin + 1) {
            first = &first->parts().front();
        }
        const std::string_view first_text =
            first == nullptr
                ? std::string_view()
                : source.substr(first->span.begin, first->span.end - first->span.begin);
        const auto can_change_value = [&](const auto& self, const syntax::WordPart& part) -> bool {
            switch (part.kind) {
                case syntax::WordPartKind::Parameter:
                    return &part != first &&
                           !is_plain_parameter(parameter_name(
                               source.substr(part.span.begin, part.span.end - part.span.begin)));
                case syntax::WordPartKind::Arithmetic:
                case syntax::WordPartKind::CommandSubstitution:
                case syntax::WordPartKind::Backquote:
                    return true;
                default:
                    return std::any_of(part.parts().begin(), part.parts().end(),
                                       [&](const auto& child) { return self(self, child); });
            }
        };
        if (first != nullptr && first->kind == syntax::WordPartKind::Parameter &&
            first->span.begin <= value_begin + 1 &&
            (first_text == "$" + name || first_text == "${" + name + "}") &&
            !readonly_manager_is(name) &&
            std::none_of(word.parts.begin(), word.parts.end(), [&](const auto& part) {
                return can_change_value(can_change_value, part);
            })) {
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
                    shell_script_interpreter::detail::collect_expansion_signal_exit_code()) {
                return set_last_status(*signal);
            }
            if (!variable_manager.append_to_variable(name, suffix)) {
                return set_last_status(1);
            }
            if (shell && shell->get_shell_option(ShellOption::Xtrace)) {
                const std::string new_value = variable_manager.get_variable_value(name);
                prompt::write_trace_line(
                    name + '=' +
                    (new_value.empty() ? std::string() : cjsh_env::quote_trace_value(new_value)));
            }
            const int status = pending_assignment_exit_status.value_or(default_status);
            pending_assignment_exit_status.reset();
            return set_last_status(status);
        }
    }
    // Each assignment expands and takes effect before the next one, as POSIX and
    // bash 5.3 do: x=a y=$x sets y to a.
    const auto trace_xtrace_value = [](const std::string& val) -> std::string {
        return val.empty() ? std::string() : cjsh_env::quote_trace_value(val);
    };
    std::optional<int> substitution_status;
    for (size_t i = 0; i < assignments.size(); ++i) {
        const syntax::Word& word = command.assignments[i];
        const std::string target = assignments[i].substr(0, assignments[i].size() - 1);
        bool append = append_targets[i];
        std::string expanded_target = target;
        const bool tilde_key =
            target.find("[~") != std::string::npos &&
            variable_manager.is_associative_array(assignment_target_base_name(target));
        if (dynamic_targets[i] || tilde_key) {
            syntax::Word target_word = word;
            const size_t end = value_offsets[i] - 1;
            target_word.span.end = end;
            target_word.parts.erase(
                std::remove_if(target_word.parts.begin(), target_word.parts.end(),
                               [end](const auto& part) { return part.span.begin >= end; }),
                target_word.parts.end());
            if (!target_word.parts.empty() && target_word.parts.back().span.end > end) {
                target_word.parts.back().span.end = end;
            }
            expanded_target.clear();
            if (!expand_assignment_target(target_word, source, tilde_key, expanded_target) ||
                parameter_expansion_failed()) {
                return set_last_status(1);
            }
        }
        std::string normalized_target = variable_manager.quote_associative_subscript(
            normalize_assignment_target(expanded_target, append));
        const std::string name = assignment_target_base_name(normalized_target);
        if (normalized_target.size() == name.size() + 2 && !config::is_posix_mode()) {
            // An expansion can give an empty subscript, which is element 0.
            if (!dynamic_targets[i] || variable_manager.is_associative_array(name)) {
                throw std::runtime_error(normalized_target + ": bad array subscript");
            }
            normalized_target.insert(normalized_target.size() - 1, 1, '0');
        }
        if (word.parts.back().kind == syntax::WordPartKind::ArrayLiteral) {
            const auto values = expand_array_elements(word.parts.back(), source, name);
            if (pending_assignment_exit_status) {
                substitution_status = std::exchange(pending_assignment_exit_status, std::nullopt);
            }
            trace_array_assignment(normalized_target + (append ? "+=" : "="), word.parts.back(),
                                   source, values);
            const int status = assign_array_values(normalized_target, values, append);
            if (status != 0) {
                return set_last_status(status);
            }
            continue;
        }
        const size_t rhs_start = assignments[i].size();
        if (!expand_word_value(word, source, value_offsets[i], assignments[i]) ||
            parameter_expansion_failed()) {
            return set_last_status(1);
        }
        if (auto signal = shell_script_interpreter::detail::collect_expansion_signal_exit_code()) {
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
        const std::string rhs_value = assignments[i].substr(rhs_start);
        if (xtrace_enabled) {
            prompt::write_trace_line(normalized_target + (append ? "+=" : "=") +
                                     trace_xtrace_value(rhs_value));
        }
        // A readonly target, or a nameref to one, reports its error and ends the command.
        if (readonly_manager_is(name) ||
            readonly_manager_is(variable_manager.write_target_name(normalized_target))) {
            const int status = handle_env_assignment({assignments[i]});
            if (config::is_bash_mode() && status != 0) {
                list_abort_ = true;
            }
            return set_last_status(status);
        }
        if (!variable_manager.assign_variable(normalized_target, rhs_value, append)) {
            if (config::is_bash_mode()) {
                list_abort_ = true;
            }
            return set_last_status(1);
        }
    }
    return set_last_status(substitution_status.value_or(default_status));
} catch (const std::runtime_error& error) {
    // The expansion stops at a signal or an expansion error with an exception.
    return set_last_status(handle_runtime_exception(error));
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
        std::vector<ProcessSubstitution> substitutions;
        bool glob = false;  // an unquoted character can match file names
    };

    explicit FieldBuilder(std::string_view ifs) {
        if (std::any_of(ifs.begin(), ifs.end(), [](unsigned char ch) { return ch >= 0x80; }) &&
            MB_CUR_MAX > 1) {
            std::mbstate_t state{};
            while (!ifs.empty()) {
                const size_t length = string_utils::character_length(ifs, state);
                ifs_characters_.push_back(ifs.substr(0, length));
                ifs.remove_prefix(length);
            }
        } else {
            for (const unsigned char ch : ifs) {
                ifs_bytes_[ch] = true;
            }
        }
    }

    void quoted(std::string_view text) {
        started_ = true;
        pending_ = false;
        field_.text.append(text);
        for (const char ch : text) {
            field_.pattern += kQuoteMarker;
            field_.pattern += ch;
        }
    }

    // Append unquoted text that belongs to one field.
    void literal(std::string_view text) {
        if (text.empty()) {
            return;
        }
        started_ = true;
        pending_ = false;
        field_.text.append(text);
        field_.glob = field_.glob || std::any_of(text.begin(), text.end(), [](char ch) {
                          return ch == '*' || ch == '?' || ch == '[';
                      });
        if (text.find(kQuoteMarker) == std::string_view::npos) {
            field_.pattern.append(text);
            return;
        }
        for (const char ch : text) {
            if (ch == kQuoteMarker) {
                // A literal marker must not quote the next character.
                field_.pattern += kQuoteMarker;
            }
            field_.pattern += ch;
        }
    }

    // The result of an unquoted expansion. IFS splits it into fields. Each
    // non-whitespace IFS character and the IFS whitespace next to it end one field.
    void expansion(std::string_view text) {
        size_t begin = 0;
        const auto split = [&](size_t offset, size_t length) {
            literal(text.substr(begin, offset - begin));
            delimiter(text.substr(offset, length));
            begin = offset + length;
        };
        if (ifs_characters_.empty()) {
            for (size_t i = 0; i < text.size(); ++i) {
                if (ifs_bytes_[static_cast<unsigned char>(text[i])]) {
                    split(i, 1);
                }
            }
        } else {
            std::mbstate_t state{};
            for (size_t i = 0; i < text.size();) {
                const size_t length = string_utils::character_length(text.substr(i), state);
                const auto ch = text.substr(i, length);
                if (std::find(ifs_characters_.begin(), ifs_characters_.end(), ch) !=
                    ifs_characters_.end()) {
                    split(i, length);
                }
                i += length;
            }
        }
        literal(text.substr(begin));
    }

    void mark_started() {
        started_ = true;
    }

    void process_substitution(ProcessSubstitution substitution) {
        substitution.byte_offset = field_.text.size();
        quoted(substitution.spelling);
        field_.substitutions.push_back(std::move(substitution));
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
    void delimiter(std::string_view ch) {
        if (ch == " " || ch == "\t" || ch == "\n") {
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

    void finish() {
        fields_.push_back(std::move(field_));
        field_ = {};
        started_ = false;
    }

    std::array<bool, 256> ifs_bytes_{};
    std::vector<std::string_view> ifs_characters_;
    std::vector<Field> fields_;
    Field field_;
    bool started_ = false;  // the field exists, also when it is empty
    bool pending_ = false;  // IFS whitespace ended the last field
};

// True for a parameter that the field expansion reads by name.
bool is_field_parameter(std::string_view name) {
    return is_plain_parameter(name) || name == "@";
}

bool field_part_supported(const syntax::WordPart& part, std::string_view source, bool quoted) {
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
                   std::all_of(part.parts().begin(), part.parts().end(),
                               [&](const syntax::WordPart& inner) {
                                   return field_part_supported(inner, source, false);
                               });
        case syntax::WordPartKind::DoubleQuoted:
            return std::all_of(part.parts().begin(), part.parts().end(),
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
    if (text.empty() || text.find('~') != std::string_view::npos ||
        text.find(kQuoteMarker) != std::string_view::npos) {
        return false;
    }
    bool has_brace = false;
    for (const auto& part : word.parts) {
        if (!part.generated_text().empty()) {
            return false;
        }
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

// Only unquoted literal parts supply brace delimiters. Each choice retains its parsed expansions.
struct BraceChoices {
    size_t open;
    size_t close;
    std::vector<size_t> commas;
};

struct BraceRange {
    size_t open;
    size_t close;
    std::vector<std::string> values;
};

std::optional<BraceChoices> mixed_brace_choices(const syntax::Word& word, std::string_view source) {
    if (config::is_posix_mode() || word.parts.empty() ||
        !shell->get_shell_option(ShellOption::BraceExpand) || literal_brace_word(word, source)) {
        return std::nullopt;
    }
    std::vector<BraceChoices> stack;
    std::optional<BraceChoices> selected;
    for (const auto& part : word.parts) {
        if (part.kind != syntax::WordPartKind::Literal || !part.generated_text().empty()) {
            continue;
        }
        for (size_t i = part.span.begin; i < part.span.end; ++i) {
            if (source[i] == '{') {
                stack.push_back(BraceChoices{i, 0, {}});
            } else if (!stack.empty()) {
                if (source[i] == ',') {
                    stack.back().commas.push_back(i);
                } else if (source[i] == '}') {
                    BraceChoices finished = std::move(stack.back());
                    stack.pop_back();
                    if (!finished.commas.empty() && (!selected || finished.open < selected->open)) {
                        finished.close = i;
                        selected = std::move(finished);
                    }
                    if (stack.empty() && selected) {
                        return selected;
                    }
                }
            }
        }
    }
    return selected;
}

std::optional<BraceRange> mixed_brace_range(const syntax::Word& word, std::string_view source) {
    if (config::is_posix_mode() || word.parts.empty() ||
        !shell->get_shell_option(ShellOption::BraceExpand) || literal_brace_word(word, source)) {
        return std::nullopt;
    }
    ExpansionEngine engine(shell.get());
    std::vector<size_t> opens;
    for (const auto& part : word.parts) {
        if (part.kind != syntax::WordPartKind::Literal || !part.generated_text().empty()) {
            continue;
        }
        for (size_t i = part.span.begin; i < part.span.end; ++i) {
            if (source[i] == '{') {
                opens.push_back(i);
                continue;
            }
            if (source[i] != '}' || opens.empty()) {
                continue;
            }
            const size_t open = opens.back();
            opens.pop_back();
            const std::string_view text = source.substr(open, i - open + 1);
            if (open < part.span.begin || text.find("..") == std::string_view::npos ||
                text.find(',') != std::string_view::npos) {
                continue;
            }
            const auto values = engine.expand_braces(std::string(text));
            if (values.size() > 1 || (values.size() == 1 && values.front() != text)) {
                return BraceRange{open, i, values};
            }
        }
    }
    return std::nullopt;
}

void append_word_range(syntax::Word& out, const syntax::Word& word, size_t begin, size_t end) {
    for (const auto& part : word.parts) {
        const size_t first = std::max(begin, part.span.begin);
        const size_t last = std::min(end, part.span.end);
        if (first < last) {
            out.parts.push_back(part);
            out.parts.back().span = {first, last};
        }
    }
}

// In Bash, a word such as PREFIX=~/x expands a tilde prefix after the = and after each colon.
// Return the word with each home directory as quoted text, or nothing without a prefix.
std::optional<syntax::Word> expand_assignment_word_tildes(const syntax::Word& word,
                                                          std::string_view source) {
    if (!config::is_bash_mode() || word.parts.empty() ||
        word.parts.front().kind != syntax::WordPartKind::Literal ||
        source.substr(word.span.begin, word.span.end - word.span.begin).find('~') ==
            std::string_view::npos) {
        return std::nullopt;
    }
    // Brace expansion comes first, and its results are not assignments.
    const size_t prefix = literal_brace_word(word, source) ? 0 : operand_prefix(word, source);
    if (prefix == 0) {
        return std::nullopt;
    }
    const size_t value_begin = word.span.begin + prefix;
    std::optional<syntax::Word> result;
    for (const auto& part : word.parts) {
        size_t begin = part.span.begin;
        if (part.kind == syntax::WordPartKind::Literal && part.generated_text().empty()) {
            for (size_t i = std::max(begin, value_begin); i < part.span.end; ++i) {
                if (source[i] != '~' || (i != value_begin && source[i - 1] != ':')) {
                    continue;
                }
                const size_t stop = std::min(source.find_first_of("/:", i), part.span.end);
                if (stop == part.span.end && stop != word.span.end) {
                    continue;
                }
                const auto home = tilde_home(source.substr(i, stop - i));
                if (!home) {
                    continue;
                }
                if (!result) {
                    result.emplace();
                    result->span = word.span;
                    append_word_range(*result, word, word.span.begin, part.span.begin);
                }
                if (begin < i) {
                    result->parts.push_back(part);
                    result->parts.back().span = {begin, i};
                }
                syntax::WordPart quoted_home;
                quoted_home.kind = syntax::WordPartKind::SingleQuoted;
                quoted_home.span = {i, stop};
                quoted_home.payload = '\'' + *home + '\'';
                result->parts.push_back(std::move(quoted_home));
                begin = stop;
                i = stop - 1;
            }
        }
        if (result && begin < part.span.end) {
            result->parts.push_back(part);
            result->parts.back().span.begin = begin;
        }
    }
    return result;
}

bool word_fields_supported(const syntax::Word& word, std::string_view source) {
    if (literal_brace_word(word, source)) {
        return true;
    }
    const auto tilde = tilde_prefix(word, source);
    if (tilde) {
        const bool name_ok =
            std::all_of(tilde->text.begin() + 1, tilde->text.end(),
                        [](char ch) {
                            return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' ||
                                   ch == '.' || ch == '-';
                        }) &&
            tilde->text != "~-";
        if (!name_ok) {
            return false;
        }
    }
    return std::all_of(word.parts.begin(), word.parts.end(), [&](const syntax::WordPart& part) {
        return field_part_supported(part, source, false);
    });
}

bool command_wrapper(std::string_view name) {
    return name == "command" || name == "builtin" || name == "exec";
}

bool declaration_utility(std::string_view name) {
    return name == "export" || name == "local" || name == "declare" || name == "typeset" ||
           name == "readonly";
}

bool is_text_assignment_utility(std::string_view name) {
    return name == "eval" || name == "let" || name == "alias";
}

// Return the length of an unquoted scalar assignment prefix.
size_t assignment_prefix(const syntax::Word& word, std::string_view source) {
    if (word.parts.empty() || word.parts.front().kind != syntax::WordPartKind::Literal) {
        return 0;
    }
    const auto first = word.parts.front().span;
    const auto literal = source.substr(first.begin, first.end - first.begin);
    const size_t equals = literal.find('=');
    if (equals == std::string_view::npos || !is_valid_identifier(literal.substr(0, equals))) {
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
        char quote = '\0';
        for (; i < text.size(); ++i) {
            const char ch = text[i];
            if (ch == '\\' && quote != '\'' && i + 1 < text.size()) {
                ++i;
                continue;
            }
            if (quote != '\0') {
                if (ch == quote) {
                    quote = '\0';
                }
                continue;
            }
            if (ch == '\'' || ch == '"') {
                quote = ch;
                continue;
            }
            if (ch == '[') {
                ++depth;
            } else if (ch == ']' && --depth == 0) {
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

ProcessSubstitution ShellScriptInterpreter::prepare_process_substitution(
    const syntax::WordPart& part, std::string_view source) {
    ProcessSubstitution result;
    result.spelling = source.substr(part.span.begin, part.span.end - part.span.begin);
    const size_t line = ActiveLineScope::line_at(source, part.span.begin);
    const auto& substitution = std::get<syntax::WordPart::Substitution>(part.payload);
    result.execute = [this, body = substitution.body, source, begin = part.span.begin, line,
                      text = substitution_text(part, source)] {
        // The body is one trace level below the command that reads or writes it.
        ++substitution_depth;
        const int status = run_substitution_body(*body, source, begin, line ? line - 1 : 0, text);
        --substitution_depth;
        return status;
    };
    return result;
}

// Expand NAME[key] with the text after it. With EXPAND_TILDE, the key can start with a tilde
// prefix. With KEY_ONLY, the text is the key of an array element and has no name.
bool ShellScriptInterpreter::expand_assignment_target(const syntax::Word& target,
                                                      std::string_view source, bool expand_tilde,
                                                      std::string& out, bool key_only) {
    const auto text = source.substr(target.span.begin, target.span.end - target.span.begin);
    const size_t open = text.find("[~");
    const size_t close = text.rfind(']');
    if (expand_tilde && open < close && close != std::string_view::npos) {
        syntax::Word key;
        key.span = {target.span.begin + open + 1, target.span.begin + close};
        append_word_range(key, target, key.span.begin, key.span.end);
        const auto prefix = tilde_prefix(key, source);
        if (const auto home = prefix ? tilde_home(*prefix, source) : std::nullopt) {
            const auto rest = word_after_tilde_prefix(key, *prefix);
            out.append(text.substr(0, open + 1));
            out += *home;
            const bool expanded = expand_word_value(rest, source, rest.span.begin, out);
            out.append(text.substr(close));
            return expanded;
        }
    }
    // The subscript of an indexed array is arithmetic text, where single quotes stay.
    const bool single_quoted =
        std::any_of(target.parts.begin(), target.parts.end(), [](const auto& part) {
            return part.kind == syntax::WordPartKind::SingleQuoted ||
                   part.kind == syntax::WordPartKind::DollarSingleQuoted;
        });
    const size_t name_end = text.find('[');
    if (single_quoted && !key_only && name_end != std::string_view::npos &&
        !variable_manager.is_associative_array(std::string(text.substr(0, name_end)))) {
        return expand_arithmetic_text(target.parts, source, target.span.begin, target.span.end,
                                      out);
    }
    return expand_word_value(target, source, target.span.begin, out);
}

namespace {

struct ArrayElementKey {
    size_t close;   // the offset of ]
    size_t equals;  // the offset of =
};

// Find the unquoted [key]= or [key]+= that starts an array element.
std::optional<ArrayElementKey> array_element_key(const syntax::Word& element,
                                                 std::string_view source) {
    if (element.parts.empty() || element.parts.front().kind != syntax::WordPartKind::Literal ||
        source.substr(element.span.begin, 1) != "[") {
        return std::nullopt;
    }
    size_t depth = 0;
    for (const auto& part : element.parts) {
        if (part.kind != syntax::WordPartKind::Literal) {
            continue;
        }
        for (size_t pos = part.span.begin; pos < part.span.end; ++pos) {
            if (source[pos] == '[') {
                ++depth;
            } else if (source[pos] == ']' && --depth == 0) {
                const auto rest = source.substr(pos + 1, part.span.end - pos - 1);
                if (rest.substr(0, 1) == "=") {
                    return ArrayElementKey{pos, pos + 1};
                }
                if (rest.substr(0, 2) == "+=") {
                    return ArrayElementKey{pos, pos + 2};
                }
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

// Return the array literal when LIST is only name=( ... ) up to END.
const syntax::WordPart* single_array_assignment(const syntax::List& list, size_t end) {
    if (list.items.size() != 1 || list.items.front().and_or.pipelines.size() != 1 ||
        list.items.front().and_or.pipelines.front().commands.size() != 1) {
        return nullptr;
    }
    const auto& command = list.items.front().and_or.pipelines.front().commands.front();
    if (command.assignments.size() != 1 || !command.words.empty() ||
        !command.redirections.empty()) {
        return nullptr;
    }
    const auto& parts = command.assignments.front().parts;
    return parts.back().kind == syntax::WordPartKind::ArrayLiteral && parts.back().span.end == end
               ? &parts.back()
               : nullptr;
}

bool part_runs_command(const syntax::WordPart& part, std::string_view source) {
    switch (part.kind) {
        case syntax::WordPartKind::CommandSubstitution:
        case syntax::WordPartKind::Backquote:
        case syntax::WordPartKind::ProcessSubstitution:
            return true;
        case syntax::WordPartKind::Parameter:
        case syntax::WordPartKind::Arithmetic: {
            // Nested text can hold a substitution that has no part of its own.
            const auto text =
                source.substr(part.span.begin + 1, part.span.end - part.span.begin - 1);
            return text.find('`') != std::string_view::npos ||
                   text.find("$(") != std::string_view::npos;
        }
        default:
            return std::any_of(part.parts().begin(), part.parts().end(),
                               [&](const auto& child) { return part_runs_command(child, source); });
    }
}

}  // namespace

std::vector<VariableManager::ArrayElement> ShellScriptInterpreter::expand_array_elements(
    const syntax::WordPart& array, std::string_view source, const std::string& name) {
    const auto& words = std::get<syntax::WordPart::Elements>(array.payload);
    const bool associative = variable_manager.is_associative_array(name);
    // The elements of an associative array are keys and values unless the first has a subscript.
    const bool pairs = associative && !words.empty() && !array_element_key(words.front(), source);
    std::vector<VariableManager::ArrayElement> out;
    out.reserve(words.size());
    std::vector<std::string> fields;
    for (const auto& word : words) {
        const auto key = pairs ? std::nullopt : array_element_key(word, source);
        if (!key && !associative) {
            fields.clear();
            expand_word_fields(word, source, fields);
            for (auto& field : fields) {
                out.push_back({std::move(field), std::nullopt, false});
            }
            continue;
        }
        VariableManager::ArrayElement element;
        size_t value_begin = word.span.begin;
        if (key) {
            syntax::Word target;
            target.span = {word.span.begin, key->close + 1};
            append_word_range(target, word, target.span.begin, target.span.end);
            std::string text;
            (void)expand_assignment_target(target, source, associative, text, true);
            element.key = text.substr(1, text.size() - 2);
            element.append = source[key->equals - 1] == '+';
            value_begin = key->equals + 1;
        }
        if (value_begin < word.span.end) {
            (void)expand_word_value(word, source, value_begin, element.value);
        }
        out.push_back(std::move(element));
    }
    check_expansion_signals();
    return out;
}

std::vector<VariableManager::ArrayElement> ShellScriptInterpreter::expand_array_text(
    const std::string& text, const std::string& name) {
    const std::string source = "a=" + text;
    std::optional<syntax::List> list;
    try {
        list = syntax::parse_program(
            source, syntax::with_runtime_extensions(syntax::current_grammar_rules()));
    } catch (const syntax::SyntaxError& error) {
        throw std::runtime_error(name + ": " + error.what() + ": array declaration failed");
    }
    const syntax::WordPart* array = single_array_assignment(*list, source.size());
    if (array == nullptr) {
        throw std::runtime_error(name + ": syntax error: array declaration failed");
    }
    // The text can come from data, so it cannot run a command.
    for (const auto& word : std::get<syntax::WordPart::Elements>(array->payload)) {
        if (std::any_of(word.parts.begin(), word.parts.end(),
                        [&](const auto& part) { return part_runs_command(part, source); })) {
            throw std::runtime_error(
                name + ": an array value cannot run a command: " + "array declaration failed");
        }
    }
    return expand_array_elements(*array, source, name);
}

bool ShellScriptInterpreter::traces() const {
    return shell && shell->get_shell_option(ShellOption::Xtrace);
}

void ShellScriptInterpreter::trace_arithmetic_command(std::string_view expression) {
    prompt::write_trace_line("(( " + std::string(expression) + " ))");
}

void ShellScriptInterpreter::trace_array_assignment(
    const std::string& target, const syntax::WordPart& array, std::string_view source,
    const std::vector<VariableManager::ArrayElement>& elements, bool declaration) const {
    if (!traces()) {
        return;
    }
    std::string line = target + "(";
    if (declaration) {
        // Bash quotes each expanded element of a declaration utility.
        for (const auto& element : elements) {
            if (element.key) {
                line += "[" + cjsh_env::quote_shell_value(*element.key) +
                        (element.append ? "]+=" : "]=");
            }
            line += cjsh_env::quote_shell_value(element.value) + " ";
        }
    } else if (config::is_bash_mode()) {
        // Bash traces the text of the elements.
        for (const auto& word : std::get<syntax::WordPart::Elements>(array.payload)) {
            line.append(source.substr(word.span.begin, word.span.end - word.span.begin)) += ' ';
        }
    } else {
        for (const auto& element : elements) {
            if (element.key) {
                line += "[" + *element.key + (element.append ? "]+=" : "]=");
            }
            line += (element.value.empty() ? std::string()
                                           : cjsh_env::quote_trace_value(element.value)) +
                    " ";
        }
    }
    if (line.back() == ' ') {
        line.pop_back();
    }
    prompt::write_trace_line(line + ")");
}

// Assign the array of a declaration operand such as declare -a name=( ... ). The variable
// gets its attributes first. The utility then receives only the name.
void ShellScriptInterpreter::assign_declaration_array(const std::string& utility,
                                                      const std::vector<std::string>& options,
                                                      std::string target,
                                                      const syntax::WordPart& array,
                                                      std::string_view source) {
    const std::string text = target;
    target.pop_back();
    bool append = false;
    const std::string name = normalize_assignment_target(target, append);
    const bool makes_local = utility != "export" && utility != "readonly";
    std::string flags;
    for (const auto& option : options) {
        for (const char flag : option.substr(option.front() == '-' ? 1 : option.size())) {
            if (std::string_view(makes_local ? "aAcgIilu" : "aA").find(flag) !=
                std::string_view::npos) {
                flags.push_back(flag);
            }
        }
    }
    if (is_valid_identifier(name)) {
        if (readonly_manager_is(name)) {
            throw std::runtime_error(name + ": readonly variable");
        }
        const bool global = flags.find('g') != std::string::npos || !in_function_scope();
        const bool associative = flags.find('A') != std::string::npos;
        if (makes_local ? (!global || !flags.empty()) : !flags.empty()) {
            const bool local = makes_local ? !global : is_local_variable(name);
            if (makes_local && local && !variable_manager.is_current_local_variable(name)) {
                variable_manager.declare_local(name, flags.find('I') != std::string::npos);
            }
            for (const auto [flag, attribute] : {std::pair{'i', VariableManager::AttrInteger},
                                                 std::pair{'l', VariableManager::AttrLowercase},
                                                 std::pair{'u', VariableManager::AttrUppercase},
                                                 std::pair{'c', VariableManager::AttrCapitalize}}) {
                if (flags.find(flag) != std::string::npos) {
                    variable_manager.set_variable_attribute(name, attribute, true, local, !local);
                }
            }
            // A plain local a=( ... ) keeps an associative array of the same scope.
            const bool keeps_type =
                !associative && (!local || variable_manager.is_current_local_variable(name)) &&
                flags.find('a') == std::string::npos && variable_manager.is_associative_array(name);
            if (!keeps_type &&
                !variable_manager.declare_array_attribute(name, associative, local, !local)) {
                throw std::runtime_error(
                    name + ": cannot convert " +
                    (associative ? "indexed to associative" : "associative to indexed") +
                    " array: array declaration failed");
            }
        }
        const auto elements = expand_array_elements(array, source, name);
        trace_array_assignment(text, array, source, elements, true);
        if (!variable_manager.assign_array_literal(name, elements, append, makes_local && global)) {
            throw std::runtime_error(name + ": array declaration failed");
        }
        return;
    }
    throw std::runtime_error(is_valid_identifier(assignment_target_base_name(name))
                                 ? name + ": cannot assign list to array member"
                                 : name + ": array declaration failed");
}

std::vector<std::string> ShellScriptInterpreter::expand_word_list(std::string text) {
    std::string ifs_storage;
    const std::string ifs(cjsh_env::get_ifs_delimiters_view(ifs_storage));
    std::vector<syntax::Word> words;
    for (bool closed = false; !closed;) {
        try {
            syntax::Parser reader(text,
                                  syntax::with_runtime_extensions(syntax::current_grammar_rules()));
            words = reader.word_list(ifs);
            closed = true;
        } catch (const syntax::SyntaxError& error) {
            const std::string_view message = error.what();
            if (message == "unterminated single quote") {
                text.push_back('\'');
            } else if (message == "unterminated double quote") {
                text.push_back('"');
            } else {
                throw;
            }
        }
    }
    std::vector<std::string> out;
    for (const auto& word : words) {
        expand_word_fields(word, text, out, nullptr, Pathnames::Off);
    }
    return out;
}

void ShellScriptInterpreter::expand_command_word(const syntax::Word& word, std::string_view source,
                                                 std::vector<std::string>& out,
                                                 std::vector<ProcessSubstitution>* substitutions) {
    // This function runs for each word of each command, so it must stay small.
    if (config::is_bash_mode()) {
        expand_bash_command_word(word, source, out, substitutions);
    } else {
        expand_word_fields(word, source, out, substitutions);
    }
}

void ShellScriptInterpreter::expand_bash_command_word(
    const syntax::Word& word, std::string_view source, std::vector<std::string>& out,
    std::vector<ProcessSubstitution>* substitutions) {
    const auto with_homes = expand_assignment_word_tildes(word, source);
    expand_word_fields(with_homes ? *with_homes : word, source, out, substitutions);
}

namespace {

// Append the text of a word that is one plain literal. Return false for each other word.
// This word is the most frequent one, so it gets a function with a small stack frame.
bool append_plain_literal(const syntax::Word& word, std::string_view source,
                          std::vector<std::string>& out) {
    const auto& part = word.parts.front();
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    if (part.kind != syntax::WordPartKind::Literal || !part.generated_text().empty() ||
        text.empty() || text.front() == '~' ||
        (text != "[" && text.find_first_of("{*?[") != std::string_view::npos)) {
        return false;
    }
    out.emplace_back(text);
    return true;
}

}  // namespace

// Expand a word of one part that needs no general expansion: a quoted text, $((expression)),
// "$name", or $name. Return false for each other word.
bool ShellScriptInterpreter::expand_single_part_word(const syntax::Word& word,
                                                     std::string_view source,
                                                     std::vector<std::string>& out,
                                                     Pathnames pathnames) {
    const auto& part = word.parts.front();
    const auto text = source.substr(part.span.begin, part.span.end - part.span.begin);
    if (part.kind == syntax::WordPartKind::SingleQuoted ||
        (part.kind == syntax::WordPartKind::DoubleQuoted && part.parts().empty() &&
         text.find('\\') == std::string_view::npos)) {
        out.emplace_back(text.substr(1, text.size() - 2));
        return true;
    }
    if (part.kind == syntax::WordPartKind::Arithmetic) {
        std::string ifs_storage;
        const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
        if (ifs == " \t\n" || ifs.find_first_of("-0123456789") == std::string_view::npos) {
            std::string value;
            if (expand_value_part(part, source, false, value)) {
                out.push_back(std::move(value));
            }
            return true;
        }
    }
    // "$name" is one field, with no splitting or pathname expansion.
    if (part.kind == syntax::WordPartKind::DoubleQuoted && part.parts().size() == 1) {
        const auto& inner = part.parts().front();
        const auto inner_text = source.substr(inner.span.begin, inner.span.end - inner.span.begin);
        if (inner.kind == syntax::WordPartKind::Parameter && inner.parts().empty() &&
            inner.span.begin == part.span.begin + 1 && inner.span.end + 1 == part.span.end &&
            inner_text.size() > 1 && inner_text.front() == '$' &&
            inner_text.find('\\') == std::string_view::npos &&
            parameter_open_brace(inner_text) == std::string_view::npos) {
            const std::string_view name = inner_text.substr(1);
            if (name == "@") {
                const auto& params = flags::get_positional_parameters();
                out.insert(out.end(), params.begin(), params.end());
                return true;
            }
            if (name.size() == 1 && name.front() >= '1' && name.front() <= '9') {
                check_parameter_set(name);
                out.push_back(flags::get_positional_parameter(name.front() - '1'));
                return true;
            }
            if (is_valid_identifier(name) && !is_bash_dynamic_variable(name)) {
                const std::string var_name(name);
                const auto lookup = variable_manager.find_plain_scalar_ptr(var_name);
                if (lookup.resolved) {
                    if (lookup.value == nullptr) {
                        if (shell->get_shell_option(ShellOption::Nounset)) {
                            throw std::runtime_error("parameter expansion error: " + var_name +
                                                     ": parameter not set");
                        }
                        out.emplace_back();
                        return true;
                    }
                    out.push_back(*lookup.value);
                    return true;
                }
                if (!nameref_array_fields(variable_manager, name)) {
                    check_parameter_set(name);
                    out.push_back(expand_parameter_expression(var_name));
                    return true;
                }
            }
        }
    }
    // An unquoted $name gives no field when empty, and splits directly when
    // pathname expansion cannot change its value.
    if (part.kind == syntax::WordPartKind::Parameter && part.parts().empty() && text.size() > 1 &&
        text.front() == '$' && text.find('\\') == std::string_view::npos &&
        parameter_open_brace(text) == std::string_view::npos) {
        const std::string_view name = text.substr(1);
        if (is_valid_identifier(name) && !is_bash_dynamic_variable(name) &&
            !nameref_array_fields(variable_manager, name)) {
            static constexpr auto kExpandFlags = [] {
                std::array<std::uint8_t, 256> flags{};
                flags[static_cast<unsigned char>('*')] = 1U;
                flags[static_cast<unsigned char>('?')] = 1U;
                flags[static_cast<unsigned char>('[')] = 1U;
                flags[static_cast<unsigned char>('\\')] = 1U;
                flags[static_cast<unsigned char>('(')] = 2U;
                flags[static_cast<unsigned char>(' ')] = 4U;
                flags[static_cast<unsigned char>('\t')] = 4U;
                flags[static_cast<unsigned char>('\n')] = 4U;
                return flags;
            }();
            const std::string var_name(name);
            std::string value_storage;
            std::string_view value_view;
            const auto lookup = variable_manager.find_plain_scalar_ptr(var_name);
            if (lookup.resolved) {
                if (lookup.value == nullptr) {
                    if (shell->get_shell_option(ShellOption::Nounset)) {
                        throw std::runtime_error("parameter expansion error: " + var_name +
                                                 ": parameter not set");
                    }
                    return true;
                }
                value_view = *lookup.value;
            } else {
                check_parameter_set(name);
                value_storage = expand_parameter_expression(var_name);
                value_view = value_storage;
            }
            if (value_view.empty()) {
                return true;
            }
            std::string ifs_storage;
            const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
            const std::uint8_t glob_mask =
                pathnames != Pathnames::Off && !shell->get_shell_option(ShellOption::Noglob)
                    ? static_cast<std::uint8_t>(1U | (config::extglob_enabled ? 2U : 0U))
                    : 0U;
            if (ifs == " \t\n") {
                const char* const data = value_view.data();
                const size_t len = value_view.size();
                std::uint8_t seen = 0;
                for (size_t idx = 0; idx < len; ++idx) {
                    seen |= kExpandFlags[static_cast<unsigned char>(data[idx])];
                }
                if ((seen & glob_mask) == 0) {
                    if ((seen & 4U) == 0) {
                        if (!value_storage.empty() && value_view.data() == value_storage.data()) {
                            out.push_back(std::move(value_storage));
                        } else {
                            out.emplace_back(value_view);
                        }
                        return true;
                    }
                    if (len >= 32) {
                        out.reserve(out.size() + len / 4);
                    }
                    size_t pos = 0;
                    while (pos < len) {
                        while (pos < len &&
                               (kExpandFlags[static_cast<unsigned char>(data[pos])] & 4U) != 0) {
                            ++pos;
                        }
                        if (pos >= len) {
                            break;
                        }
                        const size_t start = pos;
                        while (pos < len &&
                               (kExpandFlags[static_cast<unsigned char>(data[pos])] & 4U) == 0) {
                            ++pos;
                        }
                        out.emplace_back(data + start, pos - start);
                    }
                    return true;
                }
            } else {
                const bool no_glob =
                    glob_mask == 0 ||
                    (value_view.find_first_of("*?[\\") == std::string_view::npos &&
                     (!config::extglob_enabled || value_view.find('(') == std::string_view::npos));
                if (no_glob &&
                    (ifs.empty() || value_view.find_first_of(ifs) == std::string_view::npos)) {
                    if (!value_storage.empty() && value_view.data() == value_storage.data()) {
                        out.push_back(std::move(value_storage));
                    } else {
                        out.emplace_back(value_view);
                    }
                    return true;
                }
            }
        }
    }
    return false;
}

void ShellScriptInterpreter::expand_word_fields(const syntax::Word& word, std::string_view source,
                                                std::vector<std::string>& out,
                                                std::vector<ProcessSubstitution>* substitutions,
                                                Pathnames pathnames) {
    // The fast paths stay out of expand_complex_word, because its stack frame is large.
    if (word.parts.size() == 1 && (word.parts.front().kind == syntax::WordPartKind::Literal
                                       ? append_plain_literal(word, source, out)
                                       : expand_single_part_word(word, source, out, pathnames))) {
        return;
    }
    expand_complex_word(word, source, out, substitutions, pathnames);
}

void ShellScriptInterpreter::expand_complex_word(const syntax::Word& word, std::string_view source,
                                                 std::vector<std::string>& out,
                                                 std::vector<ProcessSubstitution>* substitutions,
                                                 Pathnames pathnames) {
    const auto choices = mixed_brace_choices(word, source);
    const auto range = mixed_brace_range(word, source);
    if (range && (!choices || range->open < choices->open)) {
        for (const auto& value : range->values) {
            syntax::Word selected;
            append_word_range(selected, word, word.span.begin, range->open);
            syntax::WordPart generated;
            generated.kind = syntax::WordPartKind::Literal;
            generated.span = {range->open, range->close + 1};
            generated.payload = value;
            selected.parts.push_back(std::move(generated));
            append_word_range(selected, word, range->close + 1, word.span.end);
            selected.span = selected.parts.empty() ? syntax::Span{word.span.begin, word.span.begin}
                                                   : syntax::Span{selected.parts.front().span.begin,
                                                                  selected.parts.back().span.end};
            expand_word_fields(selected, source, out, substitutions, pathnames);
        }
        return;
    }
    if (choices) {
        size_t start = choices->open + 1;
        auto commas = choices->commas;
        commas.push_back(choices->close);
        for (const size_t end : commas) {
            syntax::Word selected;
            append_word_range(selected, word, word.span.begin, choices->open);
            append_word_range(selected, word, start, end);
            append_word_range(selected, word, choices->close + 1, word.span.end);
            selected.span = selected.parts.empty() ? syntax::Span{word.span.begin, word.span.begin}
                                                   : syntax::Span{selected.parts.front().span.begin,
                                                                  selected.parts.back().span.end};
            expand_word_fields(selected, source, out, substitutions, pathnames);
            start = end + 1;
        }
        return;
    }
    std::string ifs_storage;
    const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
    if (word.parts.size() == 1 && word.parts.front().kind == syntax::WordPartKind::Arithmetic &&
        ifs.find_first_of("-0123456789") == std::string_view::npos) {
        std::string value;
        if (expand_value_part(word.parts.front(), source, false, value)) {
            out.push_back(std::move(value));
        }
        return;
    }
    FieldBuilder fields(ifs);
    const auto joined = [&](const std::vector<std::string>& values) {
        const auto separator = string_utils::first_character(ifs);
        std::string out;
        for (size_t i = 0; i < values.size(); ++i) {
            if (i > 0) {
                out += separator;
            }
            out += values[i];
        }
        return out;
    };

    std::function<void(const syntax::WordPart&, bool)> expand_part;
    expand_part = [&](const syntax::WordPart& part, bool quoted) {
        const std::string_view text =
            !part.generated_text().empty()
                ? part.generated_text()
                : source.substr(part.span.begin, part.span.end - part.span.begin);
        switch (part.kind) {
            case syntax::WordPartKind::Literal:
                if (quoted) {
                    fields.quoted(text);
                } else {
                    fields.literal(text);
                }
                break;
            case syntax::WordPartKind::ExtendedGlob:
                if (quoted || part.parts().empty()) {
                    if (quoted) {
                        fields.quoted(text);
                    } else {
                        fields.literal(text);
                    }
                } else {
                    fields.literal(text.substr(0, 1));
                    size_t cursor = part.span.begin + 1;
                    for (const auto& inner : part.parts()) {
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
                if (const auto value = escape_value(text); !value.empty()) {
                    fields.quoted(value);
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
                const auto& children = part.parts();
                const bool only_param = children.size() == 1 &&
                                        children.front().kind == syntax::WordPartKind::Parameter &&
                                        children.front().span.begin == part.span.begin + 1 &&
                                        children.front().span.end + 1 == part.span.end;
                // "$@" alone gives no field without positional parameters.
                if (!only_param) {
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
                    if (next_part < children.size() && children[next_part].span.begin == pos) {
                        flush();
                        expand_part(children[next_part], true);
                        pos = children[next_part++].span.end;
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
                const auto continued_parameter = joined_parameter_source(text);
                const std::string_view logical_text =
                    continued_parameter ? std::string_view(continued_parameter->text) : text;
                const std::string_view name = parameter_name(logical_text);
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
                std::optional<IndirectParameter> indirect;
                auto array = parameter_array(part, source, logical_text, indirect);
                if (!array) {
                    array = posix_positional_test_fields(logical_text);
                }
                const IndirectParameter* parameter = indirect ? &*indirect : nullptr;
                if (quoted && (!array || array->star)) {
                    fields.mark_started();
                }
                if (array) {
                    auto values = is_array_slice(array->operation)
                                      ? std::vector<std::string>{}
                                      : array_values(variable_manager, *array);
                    if (const auto operand = apply_array_operation(part, source, quoted, *array,
                                                                   parameter, values)) {
                        if (quoted && operand->begin == operand->end) {
                            fields.mark_started();
                        }
                        (void)expand_parameter_operand(part, source, quoted, *operand, emit);
                        break;
                    }
                    if (quoted && array->star) {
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
                if (parameter_open_brace(logical_text) != std::string_view::npos &&
                    (!is_field_parameter(name) || !part.parts().empty())) {
                    const std::string result =
                        expand_tree_parameter(part, source, quoted, emit, nullptr, parameter);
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
                    const std::string value = expand_parameter_expression(std::string(name));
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
                    value = expand_parameter_expression(std::string(name));
                }
                if (quoted) {
                    fields.quoted(value);
                } else {
                    fields.expansion(value);
                }
                break;
            }
            case syntax::WordPartKind::ProcessSubstitution:
                // The pipeline replaces this text with the path of its pipe.
                fields.process_substitution(prepare_process_substitution(part, source));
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

    const auto tilde = tilde_prefix(word, source);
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
                    text += part_text.back();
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
        if (i == 0 && tilde) {
            const auto home = tilde_home(*tilde, source);
            if (home) {
                const syntax::Word rest = word_after_tilde_prefix(word, *tilde);
                fields.quoted(*home);
                for (const auto& suffix : rest.parts) {
                    expand_part(suffix, false);
                }
                break;
            }
        }
        expand_part(part, false);
    }

    for (auto& field : fields.done()) {
        const size_t start = out.size();
        if (field.glob && pathnames != Pathnames::Off &&
            !shell->get_shell_option(ShellOption::Noglob)) {
            auto matches = engine.expand_wildcards(field.pattern);
            if (pathnames == Pathnames::OneMatch && matches.size() > 1) {
                out.push_back(std::move(field.text));
            } else {
                for (auto& match : matches) {
                    out.push_back(std::move(match));
                }
            }
        } else {
            out.push_back(std::move(field.text));
        }
        if (substitutions) {
            for (size_t index = start; index < out.size(); ++index) {
                for (auto item : field.substitutions) {
                    item.index = index;
                    substitutions->push_back(std::move(item));
                }
            }
        }
    }
}

void ShellScriptInterpreter::expand_arguments(const syntax::Command& command,
                                              std::string_view source, Command& prepared,
                                              ArgumentPhase phase) {
    const auto emit_assignment = [&](const syntax::Word& word, size_t prefix) {
        const size_t value_begin = word.span.begin + prefix;
        std::string value = syntax::join_word_prefix(word, source, value_begin);
        if (!config::is_posix_mode() && prefix > 1 && value.find('[') != std::string::npos) {
            const bool append = source[value_begin - 2] == '+';
            syntax::Word target;
            target.span = {word.span.begin, value_begin - 1 - append};
            append_word_range(target, word, target.span.begin, target.span.end);
            std::string reference;
            const bool associative = variable_manager.is_associative_array(
                std::string(source.substr(target.span.begin, value.find('['))));
            if (expand_assignment_target(target, source, associative, reference)) {
                value = variable_manager.quote_associative_subscript(std::move(reference));
                value += append ? "+=" : "=";
            }
        }
        (void)expand_word_value(word, source, word.span.begin + prefix, value);
        prepared.args.push_back(std::move(value));
    };
    prepared.args.reserve(command.assignments.size() + command.words.size());
    // POSIX expands the command words before the assignment words (XCU 2.9.1).
    const bool words_first =
        config::is_posix_mode() && !command.assignments.empty() && !command.words.empty();
    const auto expand_assignments = [&] {
        struct TempPrefixAssignmentGuard {
            VariableManager& manager;
            std::vector<VariableManager::TempScalarSnapshot> snapshots;
            ~TempPrefixAssignmentGuard() {
                for (auto it = snapshots.rbegin(); it != snapshots.rend(); ++it) {
                    manager.restore_temporary_scalar(*it);
                }
            }
        } prefix_guard{variable_manager, {}};

        for (size_t idx = 0; idx < command.assignments.size(); ++idx) {
            const auto& word = command.assignments[idx];
            const size_t prefix = operand_prefix(word, source);
            if (prefix > 0) {
                emit_assignment(word, prefix);
            } else {
                const auto text = source.substr(word.span.begin, word.span.end - word.span.begin);
                const size_t equals = text.find('=');
                emit_assignment(word, equals == std::string_view::npos ? 0 : equals + 1);
            }
            std::string& expanded = prepared.args.back();
            const size_t eq = expanded.find('=');
            if (!config::is_posix_mode() && !command.words.empty() && eq != std::string::npos) {
                if (const auto* array = array_operand(word, prefix)) {
                    // The command gets the words of an array literal as text, as in Bash.
                    expanded += '(';
                    const char* separator = "";
                    for (const auto& element :
                         std::get<syntax::WordPart::Elements>(array->payload)) {
                        expanded += std::exchange(separator, " ");
                        for (const auto& part : element.parts) {
                            if (part.kind == syntax::WordPartKind::Literal) {
                                expanded +=
                                    source.substr(part.span.begin, part.span.end - part.span.begin);
                            } else {
                                (void)expand_value_part(part, source, false, expanded);
                            }
                        }
                    }
                    expanded += ')';
                }
                if (eq > 1 && expanded[eq - 1] == '+' &&
                    is_valid_identifier(std::string_view(expanded).substr(0, eq - 1))) {
                    const std::string name = expanded.substr(0, eq - 1);
                    std::string target = name;
                    if (variable_manager.is_nameref(name)) {
                        const std::string resolved =
                            variable_manager.resolve_nameref_reference(name);
                        if (!resolved.empty() && is_valid_identifier(resolved)) {
                            target = resolved;
                        }
                    }
                    std::string assignment = target + "=";
                    assignment += variable_manager.appended_value(name, expanded.substr(eq + 1));
                    expanded = std::move(assignment);
                } else if (eq > 0 &&
                           is_valid_identifier(std::string_view(expanded).substr(0, eq))) {
                    const std::string name = expanded.substr(0, eq);
                    if (variable_manager.is_nameref(name)) {
                        const std::string resolved =
                            variable_manager.resolve_nameref_reference(name);
                        if (!resolved.empty() && is_valid_identifier(resolved) &&
                            resolved != name) {
                            expanded.replace(0, eq, resolved);
                        }
                    }
                }
            }
            if (idx + 1 < command.assignments.size()) {
                const size_t eq = expanded.find('=');
                if (eq != std::string::npos) {
                    const std::string name = expanded.substr(0, eq);
                    if (is_valid_identifier(name) && !readonly_manager_is_declared(name)) {
                        prefix_guard.snapshots.push_back(
                            variable_manager.bind_temporary_scalar(name, expanded.substr(eq + 1)));
                    }
                }
            }
        }
    };
    // Put the assignment words before the command words that PREPARED holds.
    const auto prepend_assignments = [&] {
        std::vector<std::string> words = std::move(prepared.args);
        prepared.args.clear();
        expand_assignments();
        prepared.assignment_word_count = prepared.args.size();
        prepared.args.insert(prepared.args.end(), std::make_move_iterator(words.begin()),
                             std::make_move_iterator(words.end()));
    };
    if (phase == ArgumentPhase::Assignments) {
        prepend_assignments();
        return;
    }
    if (!words_first) {
        expand_assignments();
    }
    size_t first = prepared.args.size();
    bool scalar_operands = false;
    // True for alias. Its NAME=value operands expand as assignments, as in dash and Bash.
    bool alias_operands = false;
    // False until the words give the name of the utility that runs.
    bool utility_known = false;
    // In the Bash dialect, only the unquoted name of the utility stops field splitting.
    bool literal_utility = !config::is_bash_mode();
    for (const auto& word : command.words) {
        if (scalar_operands) {
            const size_t prefix =
                alias_operands ? assignment_prefix(word, source) : operand_prefix(word, source);
            const auto* array = prefix ? array_operand(word, prefix) : nullptr;
            if (array != nullptr && !alias_operands) {
                const auto utility =
                    std::find_if(prepared.args.begin() + static_cast<std::ptrdiff_t>(first),
                                 prepared.args.end(), declaration_utility);
                if (utility != prepared.args.end()) {
                    const auto is_operand = [](const std::string& arg) {
                        return arg.size() < 2 || (arg[0] != '-' && arg[0] != '+') || arg == "--";
                    };
                    const auto last = std::find_if(utility + 1, prepared.args.end(), is_operand);
                    std::string target(source.substr(word.span.begin, prefix));
                    assign_declaration_array(*utility, {utility + 1, last}, target, *array, source);
                    target.pop_back();
                    bool append = false;
                    prepared.args.push_back(normalize_assignment_target(target, append));
                    continue;
                }
            }
            if (prefix && literal_utility && array == nullptr) {
                emit_assignment(word, prefix);
                continue;
            }
            if (!alias_operands && special_parameter_operand(word, source)) {
                prepared.args.emplace_back(
                    source.substr(word.span.begin, word.span.end - word.span.begin));
                continue;
            }
        }
        const size_t operand_index = prepared.args.size();
        const bool needs_name = operand_index == first;
        if (!needs_name && !config::is_posix_mode() &&
            is_text_assignment_utility(prepared.args[first])) {
            const size_t prefix = operand_prefix(word, source);
            if (const auto* array = prefix ? array_operand(word, prefix) : nullptr) {
                // The utility reads the literal as text.
                std::string text(source.substr(word.span.begin, prefix));
                text += '(';
                for (const auto& element : std::get<syntax::WordPart::Elements>(array->payload)) {
                    (void)expand_word_value(element, source, element.span.begin, text);
                    text += ' ';
                }
                if (text.back() == ' ') {
                    text.pop_back();
                }
                prepared.args.push_back(text + ')');
                continue;
            }
        }
        expand_command_word(word, source, prepared.args, &prepared.process_substitutions);
        const auto text = source.substr(word.span.begin, word.span.end - word.span.begin);
        if (!needs_name && prepared.args[first] == "unset" &&
            text.find('[') != std::string_view::npos &&
            std::any_of(word.parts.begin(), word.parts.end(), word_part_has_expansion)) {
            for (size_t i = operand_index; i < prepared.args.size(); ++i) {
                prepared.args[i] =
                    variable_manager.quote_associative_subscript(std::move(prepared.args[i]));
            }
        }
        if (needs_name && prepared.args.size() > first) {
            literal_utility = literal_utility || (&word == &command.words.front() &&
                                                  (declaration_utility(text) || text == "alias"));
        }
        if (!utility_known) {
            // command, builtin, and exec run the utility that follows their options. Only a
            // declaration utility or alias changes how the operands expand.
            size_t name = first;
            while (name < prepared.args.size() && command_wrapper(prepared.args[name])) {
                ++name;
                while (name < prepared.args.size() && prepared.args[name].size() > 1 &&
                       prepared.args[name].front() == '-' && prepared.args[name] != "--") {
                    ++name;
                }
                name += name < prepared.args.size() && prepared.args[name] == "--" ? 1 : 0;
            }
            if (name < prepared.args.size()) {
                utility_known = true;
                alias_operands = prepared.args[name] == "alias";
                scalar_operands = alias_operands || declaration_utility(prepared.args[name]);
            }
        }
    }
    // The environment of a command has no array elements.
    if (!config::is_posix_mode() && prepared.args.size() > first) {
        for (size_t i = first; i-- > 0;) {
            const std::string target = prepared.args[i].substr(0, prepared.args[i].find('='));
            if (target.find('[') == std::string::npos) {
                continue;
            }
            print_error(
                {ErrorType::INVALID_ARGUMENT, "", "`" + target + "': not a valid identifier", {}});
            prepared.args.erase(prepared.args.begin() + static_cast<std::ptrdiff_t>(i));
            for (auto& substitution : prepared.process_substitutions) {
                substitution.index -= substitution.index > i ? 1 : 0;
            }
            --first;
        }
    }
    prepared.assignment_word_count = first;
    if (words_first && phase == ArgumentPhase::All) {
        prepend_assignments();
    }
}

int ShellScriptInterpreter::run_tree_node(const TreeNode& node) {
    ActiveLineScope line_scope(node.line + 1, node.source, node.command->span.begin);
    if (node.command->kind == syntax::CommandKind::Simple && node.command->words.empty()) {
        if (!node.command->assignments.empty()) {
            if (node.pipeline_size > 1) {
                cjsh_env::set_underscore_variable("");
            }
            if (const auto status = try_tree_assignments(*node.command, node.source, true,
                                                         node.empty_command_status)) {
                return *status;
            }
            Command prepared;
            expand_arguments(*node.command, node.source, prepared);
            prepared.empty_command_status =
                std::exchange(pending_assignment_exit_status, std::nullopt)
                    .value_or(node.empty_command_status);
            return set_last_status(dispatch_arguments(std::move(prepared)));
        }
        if (node.pipeline_size > 1) {
            const std::string message =
                "command " + std::to_string(node.pipeline_stage) + " in pipeline is empty";
            print_error({ErrorType::INVALID_ARGUMENT, "", message, {}});
            return set_last_status(1);
        }
        return set_last_status(node.empty_command_status);
    }
    compound_header_failed_ = false;
    int status = execute_compound(*node.command, node.source, node.line);
    tree_status_exempt =
        body_checks_status(node.command->kind) && !std::exchange(compound_header_failed_, false);
    // Errexit in the body stops the input of the block that runs this command.
    if (input_stop_depth == block_depth() + 1) {
        status = stop_input(status);
    }
    return status;
}
