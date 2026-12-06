/*
  interpreter.cpp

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

#include "interpreter.h"

#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "arithmetic_evaluator.h"
#include "builtin.h"
#include "case_evaluator.h"
#include "command_substitution_evaluator.h"
#include "coproc_command.h"
#include "error_out.h"
#include "exec.h"
#include "flags.h"
#include "function_evaluator.h"
#include "function_ref.h"
#include "interpreter_utils.h"
#include "job_control.h"
#include "numeric_utils.h"
#include "parameter_expansion_evaluator.h"
#include "parameter_utils.h"
#include "parser.h"
#include "parser_utils.h"
#include "pipeline_status_utils.h"
#include "quote_info.h"
#include "readonly_command.h"
#include "redirection_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "suggestion_utils.h"
#include "tokenizer.h"
#include "variable_manager.h"
#include "wait_status_utils.h"

using shell_script_interpreter::detail::collect_pending_signal_exit_code;
using shell_script_interpreter::detail::compound_pipeline_stage_end;
using shell_script_interpreter::detail::contains_token;
using shell_script_interpreter::detail::control_flow_pending;
using shell_script_interpreter::detail::is_readable_file;
using shell_script_interpreter::detail::is_terminating_signal_exit_code;
using shell_script_interpreter::detail::process_line_for_validation;
using shell_script_interpreter::detail::run_err_trap;
using shell_script_interpreter::detail::set_last_err_trap_handled;
using shell_script_interpreter::detail::set_last_errexit_exempt;
using shell_script_interpreter::detail::should_skip_line;
using shell_script_interpreter::detail::strip_inline_comment;
using shell_script_interpreter::detail::trim;

// coordinate evaluation rather than treating parsing as a single up-front pass.
// structured evaluators choose which bodies run; command expansion and dispatch
// happen in that execution context, with Shell and Exec owning command launch.
// internal control-flow results must reach their enclosing function or loop.
namespace {

// distinguish fatal parameter expansion from an ordinary nonzero command result.
thread_local bool g_parameter_expansion_fatal_error = false;
// nesting level of execute_block. level 1 runs a script, a -c string, or a line of input.
thread_local int g_block_depth = 0;

constexpr std::string_view kSignalExitExceptionPrefix = "__CJSH_SIGNAL_EXIT__:";

// string-returning expansion paths use an internal exception to unwind on signal
// exit. the runtime-error boundary recognizes it without emitting a syntax error.
std::runtime_error make_signal_exit_exception(int exit_code) {
    return std::runtime_error(std::string(kSignalExitExceptionPrefix) + std::to_string(exit_code));
}

std::optional<int> parse_signal_exit_exception(std::string_view message) {
    if (message.rfind(kSignalExitExceptionPrefix, 0) != 0) {
        return std::nullopt;
    }

    std::string code_text(message.substr(kSignalExitExceptionPrefix.size()));
    if (code_text.empty()) {
        return std::nullopt;
    }

    try {
        return std::stoi(code_text);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

enum class LogicalOperator : std::uint8_t {
    And,
    Or
};

std::optional<LogicalOperator> parse_logical_operator(std::string_view op) {
    if (op == "&&") {
        return LogicalOperator::And;
    }
    if (op == "||") {
        return LogicalOperator::Or;
    }
    return std::nullopt;
}

struct ParsedAssignmentToken {
    std::string lhs;
    std::string rhs;
    bool append = false;
};

bool is_identifier_or_indexed_target(const std::string& lhs) {
    if (is_valid_identifier(lhs)) {
        return true;
    }

    size_t left_bracket = lhs.find('[');
    if (left_bracket == std::string::npos || lhs.back() != ']') {
        return false;
    }

    std::string name = lhs.substr(0, left_bracket);
    if (!is_valid_identifier(name)) {
        return false;
    }

    return (left_bracket + 2) < lhs.size();
}

bool parse_assignment_token(const std::string& token, ParsedAssignmentToken& parsed) {
    std::string lhs;
    std::string rhs;
    if (!split_on_first_equals(token, lhs, rhs, true)) {
        return false;
    }

    lhs = trim_whitespace(lhs);
    if (lhs.empty()) {
        return false;
    }

    bool append = false;
    if (!lhs.empty() && lhs.back() == '+') {
        append = true;
        lhs.pop_back();
    }

    if (!is_identifier_or_indexed_target(lhs)) {
        return false;
    }

    parsed.lhs = std::move(lhs);
    parsed.rhs = std::move(rhs);
    parsed.append = append;
    return true;
}

std::string assignment_base_name(const std::string& lhs) {
    size_t left_bracket = lhs.find('[');
    if (left_bracket == std::string::npos) {
        return lhs;
    }
    return lhs.substr(0, left_bracket);
}

bool parse_array_literal_assignment(const std::vector<std::string>& args, std::string& name,
                                    std::vector<std::string>& words, bool& append) {
    if (args.size() < 3) {
        return false;
    }

    ParsedAssignmentToken parsed;
    if (!parse_assignment_token(args[0], parsed) || !parsed.rhs.empty()) {
        return false;
    }

    if (parsed.lhs.find('[') != std::string::npos) {
        return false;
    }

    if (args[1] != "(") {
        return false;
    }

    int depth = 0;
    size_t closing_index = std::string::npos;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "(") {
            ++depth;
        } else if (args[i] == ")") {
            --depth;
            if (depth == 0) {
                closing_index = i;
                break;
            }
            if (depth < 0) {
                return false;
            }
        }
    }

    if (depth != 0 || closing_index == std::string::npos || closing_index != args.size() - 1) {
        return false;
    }

    name = parsed.lhs;
    append = parsed.append;
    words.assign(args.begin() + 2, args.end() - 1);
    return true;
}

enum class StatementKeyword : std::uint8_t {
    If,
    For,
    Select,
    While,
    Until,
    Case
};

std::optional<StatementKeyword> parse_statement_keyword_prefix(std::string_view text) {
    if (parser_starts_with_keyword_token(text, "if")) {
        return StatementKeyword::If;
    }
    if (parser_starts_with_keyword_token(text, "for")) {
        return StatementKeyword::For;
    }
    if (parser_starts_with_keyword_token(text, "select")) {
        return StatementKeyword::Select;
    }
    if (parser_starts_with_keyword_token(text, "while")) {
        return StatementKeyword::While;
    }
    if (parser_starts_with_keyword_token(text, "until")) {
        return StatementKeyword::Until;
    }
    if (parser_starts_with_keyword_token(text, "case")) {
        return StatementKeyword::Case;
    }
    return std::nullopt;
}

bool is_statement_keyword_prefix(std::string_view text, StatementKeyword keyword) {
    // Callers already know the keyword they need; do not classify the same
    // command against every other statement keyword first.
    switch (keyword) {
        case StatementKeyword::If:
            return parser_starts_with_keyword_token(text, "if");
        case StatementKeyword::For:
            return parser_starts_with_keyword_token(text, "for");
        case StatementKeyword::Select:
            return parser_starts_with_keyword_token(text, "select");
        case StatementKeyword::While:
            return parser_starts_with_keyword_token(text, "while");
        case StatementKeyword::Until:
            return parser_starts_with_keyword_token(text, "until");
        case StatementKeyword::Case:
            return parser_starts_with_keyword_token(text, "case");
    }
    return false;
}

bool is_loop_keyword(StatementKeyword keyword) {
    switch (keyword) {
        case StatementKeyword::For:
        case StatementKeyword::Select:
        case StatementKeyword::While:
        case StatementKeyword::Until:
            return true;
        case StatementKeyword::If:
        case StatementKeyword::Case:
            return false;
    }
    return false;
}

using RedirectOperator = redirection_utils::RedirectionOperator;

std::optional<RedirectOperator> parse_redirect_operator(std::string_view token) {
    return redirection_utils::parse_operator_token(token);
}

bool redirect_requires_operand(RedirectOperator op) {
    return redirection_utils::requires_operand(op);
}

int report_error_with_code(ErrorType type, ErrorSeverity severity, const std::string& command,
                           const std::string& message, const std::vector<std::string>& suggestions,
                           int code) {
    print_error({type, severity, command, message, suggestions});
    pipeline_status_utils::set_last_status_env(code);
    return code;
}

std::string sanitize_context(const std::string& text) {
    std::string sanitized = text;
    (void)sanitized.erase(std::remove(sanitized.begin(), sanitized.end(), '\n'), sanitized.end());
    (void)sanitized.erase(std::remove(sanitized.begin(), sanitized.end(), '\r'), sanitized.end());
    sanitized = trim(sanitized);
    if (sanitized.size() > 160) {
        sanitized.resize(157);
        (void)sanitized.append("...");
    }
    return sanitized;
}

void append_context_hint(std::vector<std::string>& suggestions, const std::string& text,
                         size_t line_number) {
    if (!config::error_suggestions_enabled) {
        return;
    }
    if (text.empty() && line_number == 0) {
        return;
    }

    std::ostringstream builder;
    std::string sanitized = sanitize_context(text);
    if (line_number > 0) {
        builder << "line " << line_number;
        if (!sanitized.empty()) {
            builder << ": " << sanitized;
        }
    } else if (!sanitized.empty()) {
        builder << sanitized;
    }

    if (builder.tellp() > 0) {
        suggestions.push_back("Context: " + builder.str());
    }
}

std::string strip_cjsh_prefix(std::string message) {
    const std::string prefix = "cjsh:";
    if (message.rfind(prefix, 0) == 0) {
        (void)message.erase(0, prefix.size());
        message = string_utils::trim_left_ascii_whitespace_copy(message);
    }
    if (message.rfind("cjsh ", 0) == 0) {
        (void)message.erase(0, 5);
        message = string_utils::trim_left_ascii_whitespace_copy(message);
    }
    return message;
}

std::vector<std::string> build_command_suggestions(const std::string& command_name) {
    return suggestion_utils::generate_command_suggestions_if_enabled(command_name);
}

}  // namespace

void ShellScriptInterpreter::check_expansion_signals() {
    if (auto signal = collect_pending_signal_exit_code()) {
        throw make_signal_exit_exception(*signal);
    }
    if (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) {
        throw make_signal_exit_exception(128 + SIGINT);
    }
}

// Translate expansion and evaluation failures into shell diagnostics and statuses.
// preserve signal-unwind results before classifying ordinary runtime messages.
int ShellScriptInterpreter::handle_runtime_exception(const std::string& text,
                                                     const std::runtime_error& e,
                                                     size_t line_number) {
    if (const auto* reported = dynamic_cast<const Parser::ReportedExpansionError*>(&e)) {
        g_parameter_expansion_fatal_error = true;
        return reported->status;
    }
    const std::string raw_message = e.what() ? std::string(e.what()) : "runtime error";

    if (auto signal_exit = parse_signal_exit_exception(raw_message)) {
        return *signal_exit;
    }

    std::string message = strip_cjsh_prefix(raw_message);
    std::vector<std::string> suggestions;
    auto add_context = [&] { append_context_hint(suggestions, text, line_number); };

    const std::string needle = "command not found: ";
    size_t pos = raw_message.find(needle);
    if (pos != std::string::npos) {
        std::string command_name = trim(raw_message.substr(pos + needle.length()));
        if (command_name.empty()) {
            command_name = trim(text);
        }
        suggestions = build_command_suggestions(command_name);
        add_context();
        return report_error_with_code(ErrorType::COMMAND_NOT_FOUND, ErrorSeverity::ERROR,
                                      command_name, "", suggestions,
                                      ShellScriptInterpreter::exit_command_not_found);
    }

    if (message == "expected a command after '!'") {
        if (config::error_suggestions_enabled) {
            suggestions.push_back("'!' inverts a command's exit status. Try '! false'.");
        }
        add_context();
        return report_error_with_code(ErrorType::SYNTAX_ERROR, ErrorSeverity::ERROR, "", message,
                                      suggestions, 2);
    }

    if (message.find("Unclosed quote") != std::string::npos ||
        message.find("missing closing") != std::string::npos ||
        message.find("syntax error near unexpected token") != std::string::npos) {
        if (config::error_suggestions_enabled) {
            suggestions.push_back("Make sure all quotes and delimiters are balanced.");
        }
        add_context();
        return report_error_with_code(ErrorType::SYNTAX_ERROR, ErrorSeverity::ERROR, "", message,
                                      suggestions, 2);
    }

    if (message.find("Failed to open") != std::string::npos ||
        message.find("Failed to redirect") != std::string::npos ||
        message.find("Failed to write") != std::string::npos) {
        if (config::error_suggestions_enabled) {
            suggestions.push_back("Check file permissions and paths.");
        }
        add_context();
        return report_error_with_code(ErrorType::FILE_NOT_FOUND, ErrorSeverity::ERROR, "", message,
                                      suggestions, 2);
    }

    int status = 2;
    if (message.find("parameter expansion error:") != std::string::npos ||
        (shell && shell->get_shell_option(ShellOption::Nounset) &&
         message.find(": parameter not set") != std::string::npos)) {
        g_parameter_expansion_fatal_error = true;
        status = cjsh_env::parameter_error_exit();
    } else if (config::is_posix_mode()) {
        (void)cjsh_env::posix_error_exit(2);
    }

    if (config::error_suggestions_enabled) {
        suggestions.push_back("Check command syntax and system resources.");
    }
    add_context();
    return report_error_with_code(ErrorType::RUNTIME_ERROR, ErrorSeverity::ERROR, "", message,
                                  suggestions, status);
}

namespace {

// The value of ${...} goes back into the command text, where its quotes are still
// syntax. Its words are already expanded, so an operator outside quotes is data.
std::string escape_unquoted_operators(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    char quote = '\0';
    int group_depth = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        const char ch = value[i];
        if (ch == '\\' && quote != '\'' && i + 1 < value.size()) {
            out.append(value, i, 2);
            ++i;
            continue;
        }
        // An extglob group keeps its parentheses and | as a pattern.
        const bool opens_group =
            ch == '(' && i > 0 && std::strchr("?*+@!", value[i - 1]) != nullptr;
        if (quote != '\0') {
            quote = ch == quote ? '\0' : quote;
        } else if (ch == '\'' || ch == '"') {
            quote = ch;
        } else if (opens_group || (group_depth > 0 && (ch == '(' || ch == '|'))) {
            ++group_depth;
            group_depth -= ch == '|' ? 1 : 0;
        } else if (group_depth > 0 && ch == ')') {
            --group_depth;
        } else if (std::strchr("|&;<>()", ch) != nullptr) {
            // The legacy tokenizer reads an escaped > as a redirection, but not a quoted one.
            out += '\'';
            out += ch;
            out += '\'';
            continue;
        }
        out += ch;
    }
    return out;
}

}  // namespace

int ShellScriptInterpreter::execute_arithmetic_command(const std::string& expression, bool negate) {
    if (config::is_posix_mode()) {
        print_error({ErrorType::SYNTAX_ERROR,
                     "arithmetic",
                     "arithmetic commands are disabled in POSIX mode",
                     {}});
        return cjsh_env::posix_error_exit(2);
    }
    std::string expanded = expand_all_substitutions(expression);
    if (parser != nullptr) {
        parser->expand_env_vars(expanded);
    }
    const bool nonzero = evaluate_arithmetic_expression(expanded) != 0;
    return set_last_status(nonzero != negate ? 0 : 1);
}

ShellScriptInterpreter::ShellScriptInterpreter() : parser(nullptr) {
}

ShellScriptInterpreter::~ShellScriptInterpreter() = default;

void ShellScriptInterpreter::set_parser(Parser* parser) {
    this->parser = parser;
}

void ShellScriptInterpreter::set_error_source(const std::string& source) {
    error_source = source;
}

const std::string& ShellScriptInterpreter::get_error_source() const {
    return error_source;
}

int ShellScriptInterpreter::stop_input(int status) {
    input_stop_depth = g_block_depth;
    return status;
}

int ShellScriptInterpreter::block_depth() {
    return g_block_depth;
}

bool ShellScriptInterpreter::parameter_expansion_failed() {
    return g_parameter_expansion_fatal_error;
}

std::vector<std::string> ShellScriptInterpreter::parse_into_lines(const std::string& script) {
    if (!parser) {
        return {};
    }
    return parser->parse_into_lines(script);
}

ShellScriptInterpreter::SyntaxError::SyntaxError(size_t line_num, const std::string& msg,
                                                 const std::string& line_content)
    : position({line_num, 0, 0}),
      severity(ErrorSeverity::ERROR),
      category(ErrorCategory::SYNTAX),
      error_code("SYN001"),
      message(msg),
      line_content(line_content) {
}

ShellScriptInterpreter::SyntaxError::SyntaxError(ErrorPosition pos, ErrorSeverity sev,
                                                 ErrorCategory cat, const std::string& code,
                                                 const std::string& msg,
                                                 const std::string& line_content,
                                                 const std::string& suggestion)
    : position(pos),
      severity(sev),
      category(cat),
      error_code(code),
      message(msg),
      line_content(line_content),
      suggestion(suggestion) {
}

VariableManager& ShellScriptInterpreter::get_variable_manager() {
    return variable_manager;
}

// evaluate a parenthesized body in a forked copy of shell state. the parent sees
// its status, not variable or directory mutations made while running the body.
int ShellScriptInterpreter::execute_subshell_body(cjsh::FunctionRef<int()> body) {
    pid_t pid = fork();
    if (pid == 0) {
        // without job control, stay in the shell's group so a group SIGINT reaches us.
        if (shell->is_job_control_enabled() && setpgid(0, 0) < 0) {
            print_error_errno(
                {ErrorType::RUNTIME_ERROR, "subshell", "setpgid failed in subshell child", {}});
        }

        int exit_code = 0;
        try {
            exit_code = body();
        } catch (...) {
            // Run the EXIT trap below, as bash and dash do after an error.
            exit_code = exec_utils::exception_exit_status();
        }
        exit_code = read_exit_code_or(exit_code);

        int child_status = 0;
        while (waitpid(-1, &child_status, WNOHANG) > 0) {
        }

        // exit() destroys function-local statics (including JobManager) before
        // the inherited shell cleanup callback, which then accesses freed state.
        // run shell hooks explicitly and leave C++ teardown to the parent.
        try {
            shell->run_exit_handlers(exit_code);
        } catch (...) {
            exec_utils::exit_child_after_exception();
        }
        exit_code = read_exit_code_or(exit_code);
        (void)std::cout.flush();
        (void)std::cerr.flush();
        (void)std::clog.flush();
        (void)std::fflush(nullptr);
        _exit(exit_code);
    } else if (pid > 0) {
        int status = 0;
        (void)exec_utils::wait_for_child(pid, &status);
        int exit_code = wait_status_utils::to_exit_code(status, 1);
        return set_last_status(exit_code);
    } else {
        print_error({ErrorType::RUNTIME_ERROR,
                     ErrorSeverity::ERROR,
                     "subshell",
                     "failed to fork for subshell execution",
                     {"Check system process limits."}});
        return 1;
    }
}

// invoke already expanded arguments with temporary positional parameters and a
// function-local variable scope. return is consumed here rather than escaping as
// an unwind request to the function's caller.
int ShellScriptInterpreter::execute_function_call(const std::vector<std::string>& expanded_args) {
    if (expanded_args.empty()) {
        return set_last_status(0);
    }

    auto function_it = functions.find(expanded_args[0]);
    if (function_it == functions.end()) {
        return set_last_status(127);
    }

    // keep the active definition alive if the body unsets or redefines itself.
    const auto function_definition = function_it->second;

    push_function_scope();

    std::vector<std::string> saved_params = flags::get_positional_parameters();

    std::vector<std::string> func_params;
    for (size_t pi = 1; pi < expanded_args.size(); ++pi) {
        func_params.push_back(expanded_args[pi]);
    }
    flags::set_positional_parameters(func_params);

    int exit_code = 0;
    if (function_definition->tree_list) {
        exit_code =
            execute_tree_list(*function_definition->tree_list, *function_definition->tree_source, 0,
                              function_definition->tree_line, nullptr);
    } else {
        exit_code = set_last_status(127);
    }

    if (auto returned = control_flow.consume_return()) {
        exit_code = *returned;
    }

    flags::set_positional_parameters(saved_params);

    pop_function_scope();

    return set_last_status(exit_code);
}

int ShellScriptInterpreter::invoke_function(const std::vector<std::string>& args) {
    if (args.empty()) {
        return set_last_status(0);
    }

    auto it = functions.find(args[0]);
    if (it == functions.end()) {
        return set_last_status(127);
    }

    return execute_function_call(args);
}

int ShellScriptInterpreter::assign_array_values(const std::string& name,
                                                const std::vector<std::string>& elements,
                                                bool append) {
    const int status =
        pending_assignment_exit_status.value_or(last_substitution_exit_status.value_or(0));
    pending_assignment_exit_status.reset();
    last_substitution_exit_status.reset();
    if (!readonly_manager_can_assign(name, "assignment")) {
        return 1;
    }
    if (!variable_manager.assign_array_literal(name, elements, append)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "assignment",
                     "invalid array assignment for '" + name + "'",
                     {}});
        return 1;
    }
    return status;
}

// recognize assignment-only commands before ordinary command dispatch. -1 means
// this is not an assignment-only form; nonnegative results are handled statuses.
// a successful assignment inherits its command substitution's status when present.
int ShellScriptInterpreter::handle_env_assignment(const std::vector<std::string>& expanded_args) {
    if (expanded_args.empty()) {
        return -1;
    }

    auto assignment_success_status = [this] {
        int status =
            pending_assignment_exit_status.value_or(last_substitution_exit_status.value_or(0));
        last_substitution_exit_status.reset();
        pending_assignment_exit_status.reset();
        return status;
    };

    auto clear_assignment_status = [this] {
        last_substitution_exit_status.reset();
        pending_assignment_exit_status.reset();
    };

    std::string literal_name;
    std::vector<std::string> literal_words;
    bool literal_append = false;
    if (parse_array_literal_assignment(expanded_args, literal_name, literal_words,
                                       literal_append)) {
        return assign_array_values(literal_name, literal_words, literal_append);
    }

    std::vector<ParsedAssignmentToken> assignments;
    for (const auto& arg : expanded_args) {
        ParsedAssignmentToken parsed;
        if (!parse_assignment_token(arg, parsed)) {
            return -1;
        }
        assignments.push_back(std::move(parsed));
    }
    for (const auto& parsed : assignments) {
        if (config::is_posix_mode() &&
            (parsed.append || parsed.lhs.find('[') != std::string::npos)) {
            print_error({ErrorType::SYNTAX_ERROR,
                         "assignment",
                         parsed.append ? "[POSIX006] += assignments are disabled in POSIX mode"
                                       : "[POSIX005] Arrays are disabled in POSIX mode",
                         {}});
            return cjsh_env::posix_error_exit(2);
        }

        std::string base_name = assignment_base_name(parsed.lhs);
        if (!readonly_manager_can_assign(base_name, "assignment")) {
            clear_assignment_status();
            return cjsh_env::posix_error_exit(1);
        }

        if (!variable_manager.assign_variable(parsed.lhs, parsed.rhs, parsed.append)) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "assignment",
                         "invalid assignment target: " + parsed.lhs,
                         {}});
            clear_assignment_status();
            return 1;
        }
    }
    return assignment_success_status();
}

int ShellScriptInterpreter::execute_cjsh_script(const std::string& path) {
    std::ifstream file(path);
    if (!file) {
        print_error({ErrorType::RUNTIME_ERROR, "", "Failed to open script file: " + path, {}});
        return 1;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    return execute_source(buffer.str());
}

// bypass pipeline construction only for text without compound-command syntax.
// parse_command still performs expansion, so a successful quick path must not be
// followed by another parse that repeats assignment or substitution side effects.
std::optional<int> ShellScriptInterpreter::try_execute_quick_command(
    const std::string& command_text) {
    if (!parser || command_text.find_first_of("|&;<>!(){}`") != std::string::npos) {
        return std::nullopt;
    }

    std::vector<std::string> quick_args = parser->parse_command(command_text);
    if (quick_args.empty()) {
        return 0;
    }

    if (quick_args.front() == "coproc") {
        return std::nullopt;
    }
    return dispatch_arguments(std::move(quick_args));
}

int ShellScriptInterpreter::dispatch_arguments(std::vector<std::string> quick_args) {
    if (quick_args.empty()) {
        return 0;
    }
    const std::string& program = quick_args.front();
    if (should_interpret_as_cjsh_script(program)) {
        return execute_cjsh_script(program);
    }

    int env_result = handle_env_assignment(quick_args);
    if (env_result >= 0) {
        return env_result;
    }

    if (functions.count(program) != 0U) {
        return execute_function_call(quick_args);
    }

    auto prepared = cjsh_env::prepare_command(std::move(quick_args));
    if (!prepared.assignments.empty() && !prepared.args.empty() &&
        functions.count(prepared.args.front()) != 0U) {
        Command function_command;
        function_command.args = std::move(prepared.original_args);
        return run_pipeline({function_command});
    }

    int exit_code = shell->execute_prepared_command(std::move(prepared));
    return set_last_status(exit_code);
}

// optimize a single unstructured line while retaining signal, status, and errexit
// boundaries. a declined fast path returns no value so full block dispatch can run.
int ShellScriptInterpreter::with_validated_input(
    const std::vector<std::string>& lines, bool skip_validation, std::optional<bool> preexpanded,
    cjsh::FunctionRef<int()> action) {
    if (control_flow.pending()) {
        return control_flow.status();
    }
    struct DepthScope {
        DepthScope() {
            ++g_block_depth;
        }
        ~DepthScope() {
            --g_block_depth;
        }
        DepthScope(const DepthScope&) = delete;
        DepthScope& operator=(const DepthScope&) = delete;
    } depth_scope;
    struct LineBaseScope {
        size_t& value;
        size_t previous;
        ~LineBaseScope() {
            value = previous;
        }
    } line_base_scope{block_line_base, block_line_base};
    // A nested block counts its own lines and validates its own lines.
    block_line_base = std::exchange(next_block_line_base, 0);
    const auto validation = std::exchange(next_block_validation, std::nullopt);
    const std::vector<std::string>& validated_lines = validation ? validation->lines : lines;
    struct AliasScope {
        bool& value;
        bool previous;
        ~AliasScope() {
            value = previous;
        }
    } alias_scope{aliases_preexpanded, aliases_preexpanded};
    if (preexpanded) {
        aliases_preexpanded = *preexpanded;
    }
    ValidationScope validation_scope(skip_validation_mode, skip_validation);

    if (shell) {
        shell->mark_terminal_dirty();
    }
    const bool effective_skip = skip_validation_mode;
    if (!effective_skip) {
        g_parameter_expansion_fatal_error = false;
    }

    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, "", "shell not initialized properly", {}});
    }

    if (parser == nullptr) {
        std::vector<std::string> empty_suggestions;
        ErrorInfo error(ErrorType::FATAL_ERROR, ErrorSeverity::CRITICAL, "",
                        "shell not initialized properly", empty_suggestions);
        print_error(error);
        return 1;
    }

    if (!effective_skip && !validated_lines.empty()) {
        const bool parsed_compound = validation && validation->compound &&
                                     config::is_posix_mode() &&
                                     !shell->get_shell_option(ShellOption::Noexec);
        if (has_syntax_errors(validated_lines, true, parsed_compound)) {
            std::vector<std::string> empty_suggestions;
            ErrorInfo error(ErrorType::SYNTAX_ERROR, ErrorSeverity::CRITICAL, "",
                            "Critical syntax errors detected in script block, process aborted",
                            empty_suggestions);
            print_error(error);
            // a syntax error ends a script. in eval, only POSIX mode ends it, as in dash.
            return stop_input(g_block_depth == 1 ? cjsh_env::script_error_exit(2)
                                                 : cjsh_env::posix_error_exit(2));
        }
    }

    // Both dialects validate syntax without allowing expansion, function invocation,
    // or the quick execution path to produce side effects under noexec.
    if (shell->get_shell_option(ShellOption::Noexec)) {
        return 0;
    }
    return action();
}

bool ShellScriptInterpreter::should_interpret_as_cjsh_script(const std::string& path) const {
    if (path.empty()) {
        return false;
    }

    const bool has_explicit_path = path.find('/') != std::string::npos;
    std::filesystem::path candidate(path);
    const std::string extension = string_utils::to_lower_copy(candidate.extension().string());

    if (!has_explicit_path && extension != ".cjsh") {
        return false;
    }

    if (!is_readable_file(path)) {
        return false;
    }

    if (extension == ".cjsh") {
        return true;
    }

    std::ifstream f(path);
    // most explicit paths name binaries. check the shebang before reading a line,
    // which may otherwise consume an entire binary with no newline.
    if (!f || f.get() != '#' || f.get() != '!') {
        return false;
    }
    std::string first_line;
    (void)std::getline(f, first_line);
    return first_line.find("cjsh") != std::string::npos;
}

// wire arithmetic reads and writes to live variable scope. assignments update an
// existing local binding first; POSIX readonly failures become expansion errors.
long long ShellScriptInterpreter::evaluate_arithmetic_expression(const std::string& expr) {
    auto var_reader = [this](const std::string& name) -> long long {
        std::string var_value = variable_manager.get_variable_value(name);
        if (var_value.empty()) {
            return 0;
        }

        char* end = nullptr;
        long long parsed_value = std::strtoll(var_value.c_str(), &end, 0);
        if (end == var_value.c_str()) {
            return 0;
        }

        return parsed_value;
    };

    auto var_writer = [this](const std::string& name, long long value) {
        if (config::is_posix_mode() && !readonly_manager_can_assign(name, "arithmetic")) {
            throw std::runtime_error("parameter expansion error: " + name + ": readonly variable");
        }
        std::string value_str = std::to_string(value);

        if (variable_manager.is_local_variable(name)) {
            (void)variable_manager.assign_variable(name, value_str);
            return;
        }

        variable_manager.set_environment_variable(name, value_str);
    };

    ArithmeticEvaluator evaluator(var_reader, var_writer);
    return evaluator.evaluate(expr);
}

// publish scalar status together with the executor's most recent pipeline vector.
// Control requests are carried separately from the published numeric status.
int ShellScriptInterpreter::set_last_status(int code) {
    Exec* executor = (shell && shell->executor) ? shell->executor.get() : nullptr;
    pipeline_status_utils::apply_execution_status_env(code, executor);

    return code;
}

// parsed commands cross into process/redirection ownership here. report executor
// diagnostics before exposing its result to subsequent expansions and conditions.
int ShellScriptInterpreter::run_pipeline(const std::vector<Command>& cmds) {
    if (!shell || !shell->executor) {
        return set_last_status(1);
    }

    int exit_code = shell->executor->execute_pipeline(cmds);
    shell->executor->print_error_if_needed(exit_code);
    return set_last_status(exit_code);
}

// supply parameter evaluation with live scope, assignment checks, array access,
// and context-sensitive word expansion. default words and patterns do not share
// ordinary argv splitting rules, especially inside a quoted POSIX expansion.
std::string ShellScriptInterpreter::expand_parameter_expression(
    const std::string& param_expr, bool quoted,
    const std::function<std::string(const std::string&)>& operand_expander, size_t name_end,
    const std::function<std::string(const std::string&)>& pattern_expander) {
    auto var_reader = [this](const std::string& name) -> std::string {
        if (config::is_posix_mode() && name == "-") {
            return parameter_utils::get_special_parameter_value("-", shell.get());
        }
        return variable_manager.get_variable_value(name);
    };

    auto var_writer = [this](const std::string& name, const std::string& value) {
        if (!readonly_manager_can_assign(name, "parameter expansion")) {
            if (config::is_posix_mode()) {
                throw std::runtime_error("parameter expansion error: " + name +
                                         ": readonly variable");
            }
            return;
        }

        (void)variable_manager.assign_variable(name, value, false);
    };

    auto var_checker = [this](const std::string& name) -> bool {
        if (config::is_posix_mode() && name == "-") {
            return true;
        }
        return variable_manager.variable_is_set(name);
    };

    auto pattern_match_fn = [this](const std::string& text, const std::string& pattern) -> bool {
        return pattern_matcher.matches_pattern(text, pattern);
    };

    auto array_length_reader = [this](const std::string& name) -> std::optional<size_t> {
        if (name == "@" || name == "*") {
            return flags::get_positional_parameter_count();
        }
        return variable_manager.get_array_length(name);
    };

    auto array_keys_reader = [this](const std::string& name) -> std::string {
        return variable_manager.get_array_keys(name);
    };

    auto word_expander = [this](const std::string& word) -> std::string {
        std::string expanded = expand_all_substitutions(word);
        std::string value;
        size_t start = 0;
        bool single = false;
        for (size_t i = 0; i <= expanded.size(); ++i) {
            if (i != expanded.size() && (expanded[i] != '\'' || is_char_escaped(expanded, i))) {
                continue;
            }
            std::string part = expanded.substr(start, i - start);
            if (!single) {
                parser->expand_env_vars_selective(part);
            }
            value += part;
            if (i < expanded.size()) {
                value += '\'';
            }
            single = !single;
            start = i + 1;
        }
        expanded = std::move(value);
        (void)strip_subst_literal_markers(expanded);
        expanded = strip_noenv_sentinels(expanded).first;

        if (!word.empty() && word[0] == '~' && (word.size() == 1 || word[1] == '/')) {
            std::string home = get_variable_value("HOME");
            if (!home.empty()) {
                expanded = home + expanded.substr(1);
            }
        }
        return expanded;
    };

    auto value_word_expander = [this, quoted, &word_expander,
                                &operand_expander](const std::string& word) {
        if (operand_expander) {
            return operand_expander(word);
        }
        if (!config::is_posix_mode() || !quoted) {
            return word_expander(word);
        }
        std::string source = expand_all_substitutions(word);
        std::string value;
        std::string part;
        char quote = '\0';
        auto flush = [&] {
            if (quote != '\'') {
                parser->expand_env_vars_selective(part);
            }
            (void)strip_subst_literal_markers(part);
            value += strip_noenv_sentinels(part).first;
            part.clear();
        };
        for (size_t i = 0; i < source.size(); ++i) {
            const bool substitution =
                source.compare(i, subst_literal_start().size(), subst_literal_start()) == 0;
            const auto& begin_marker = substitution ? subst_literal_start() : noenv_start();
            const auto& end_marker = substitution ? subst_literal_end() : noenv_end();
            if (source.compare(i, begin_marker.size(), begin_marker) == 0) {
                const size_t end = source.find(end_marker, i + begin_marker.size());
                if (end != std::string::npos) {
                    flush();
                    std::string content =
                        strip_noenv_sentinels(
                            source.substr(i + begin_marker.size(), end - i - begin_marker.size()))
                            .first;
                    if (quote == '"') {
                        std::string decoded;
                        for (size_t j = 0; j < content.size(); ++j) {
                            if (content[j] == '\\' && j + 1 < content.size() &&
                                (content[j + 1] == '\\' || content[j + 1] == '"')) {
                                ++j;
                            }
                            decoded += content[j];
                        }
                        content = std::move(decoded);
                    }
                    value += content;
                    i = end + end_marker.size() - 1;
                    continue;
                }
            }
            char ch = source[i];
            if (ch == '\\' && quote != '\'' && i + 1 < source.size()) {
                char next = source[++i];
                if (next == '$') {
                    part += '\\';
                }
                if (quote == '"' && std::string("$`\"\\\n").find(next) == std::string::npos) {
                    part += '\\';
                }
                if (next != '\n') {
                    part += next;
                }
                continue;
            }
            if ((ch == '\'' || ch == '"') && (quote == '\0' || quote == ch)) {
                flush();
                quote = quote == '\0' ? ch : '\0';
            } else {
                part += ch;
            }
        }
        flush();
        return value;
    };

    auto indirect_reader = [this](const std::string& name) -> std::string {
        return variable_manager.get_indirect_value(name);
    };

    ParameterExpansionEvaluator evaluator(
        var_reader, var_writer, var_checker, pattern_match_fn, array_length_reader,
        array_keys_reader, value_word_expander, indirect_reader,
        [this](const std::string& text, const std::string& pattern, bool longest) {
            return pattern_matcher.match_end_positions(text, pattern, longest);
        },
        pattern_expander ? pattern_expander : word_expander);
    return evaluator.expand(param_expr, name_end);
}

std::string ShellScriptInterpreter::get_variable_value(const std::string& var_name) {
    return variable_manager.get_variable_value(var_name);
}

bool ShellScriptInterpreter::variable_is_set(const std::string& var_name) {
    return variable_manager.variable_is_set(var_name);
}

bool ShellScriptInterpreter::has_function(const std::string& name) const {
    return function_evaluator::has_function(functions, name);
}

bool ShellScriptInterpreter::unset_function(const std::string& name) {
    if (readonly_function_manager_is(name)) {
        print_error({ErrorType::INVALID_ARGUMENT, "unset", name + ": readonly function", {}});
        return false;
    }
    functions.erase(name);
    return true;
}

std::vector<std::string> ShellScriptInterpreter::get_function_names() const {
    return function_evaluator::get_function_names(functions);
}

void ShellScriptInterpreter::push_function_scope() {
    variable_manager.push_scope();
}

void ShellScriptInterpreter::pop_function_scope() {
    variable_manager.pop_scope();
}

void ShellScriptInterpreter::set_local_variable(const std::string& name, const std::string& value) {
    variable_manager.set_local_variable(name, value);
}

bool ShellScriptInterpreter::is_local_variable(const std::string& name) const {
    return variable_manager.is_local_variable(name);
}

bool ShellScriptInterpreter::unset_local_variable(const std::string& name) {
    return variable_manager.unset_local_variable(name);
}

void ShellScriptInterpreter::mark_local_as_exported(const std::string& name) {
    variable_manager.mark_local_as_exported(name);
}

bool ShellScriptInterpreter::in_function_scope() const {
    return variable_manager.in_function_scope();
}

void ShellScriptInterpreter::push_source_scope() {
    ++source_depth;
}

void ShellScriptInterpreter::pop_source_scope() {
    if (source_depth > 0) {
        --source_depth;
    }
}

bool ShellScriptInterpreter::in_source_scope() const {
    return source_depth > 0;
}

// expand command substitutions before arithmetic and parameter expressions, while
// preserving quote/protection markers needed by later parser expansion. remember
// substitution status separately for a surrounding assignment-only command.
std::string ShellScriptInterpreter::expand_all_substitutions(const std::string& input, bool command_context) {
    auto substitution_executor = [&](const std::string& command) {
        if (shell && shell->get_shell_option(ShellOption::Errtrace)) {
            return shell->execute(command);
        }
        return execute_source(command);
    };
    CommandSubstitutionEvaluator cmd_subst_evaluator(
        CommandSubstitutionEvaluator::create_command_executor(substitution_executor));

    auto expansion_result = cmd_subst_evaluator.expand_substitutions(input);
    if (!expansion_result.exit_codes.empty()) {
        last_substitution_exit_status = expansion_result.exit_codes.back();
        pending_assignment_exit_status = last_substitution_exit_status;
    } else {
        last_substitution_exit_status.reset();
    }
    std::string result = expansion_result.text;

    std::string out;
    out.reserve(result.size());

    bool in_quotes = false;
    char q = '\0';
    bool escaped = false;

    auto append_protected_substitution_output = [&](size_t& index, const std::string& start_marker,
                                                    const std::string& end_marker) {
        if (result.compare(index, start_marker.size(), start_marker) != 0) {
            return false;
        }

        size_t end = result.find(end_marker, index + start_marker.size());
        if (end == std::string::npos) {
            return false;
        }

        size_t end_after_marker = end + end_marker.size();
        (void)out.append(result, index, end_after_marker - index);
        index = end_after_marker - 1;
        return true;
    };

    for (size_t i = 0; i < result.size(); ++i) {
        // long expansion scans need signal safe points too. unwind through the
        // internal status exception because this function returns text, not a status.
        if ((i & 255U) == 0U) {
            check_expansion_signals();
        }

        // output already protected by substitution is data, not fresh shell syntax.
        // copy it intact rather than evaluating embedded dollar expressions again.
        if (append_protected_substitution_output(i, noenv_start(), noenv_end()) ||
            append_protected_substitution_output(i, subst_literal_start(), subst_literal_end())) {
            continue;
        }

        char c = result[i];

        if (escaped) {
            out += '\\';
            out += c;
            escaped = false;
            continue;
        }

        if (c == '\\' && (!in_quotes || q != '\'')) {
            escaped = true;
            continue;
        }

        if ((c == '"' || c == '\'') && (!in_quotes)) {
            in_quotes = true;
            q = c;
            out += c;
            continue;
        }
        if (in_quotes && c == q) {
            in_quotes = false;
            q = '\0';
            out += c;
            continue;
        }

        if (!in_quotes || q == '"') {
            if (c == '$' && i + 2 < result.size() && result[i + 1] == '(' && result[i + 2] == '(') {
                size_t inner_start = i + 3;
                int depth = 1;
                size_t j = inner_start;
                bool found = false;

                for (; j < result.size(); ++j) {
                    if (j + 1 < result.size() && result[j] == '(' && result[j - 1] != '\\') {
                        depth++;
                    } else if (result[j] == ')' && (j == 0 || result[j - 1] != '\\')) {
                        depth--;
                        if (depth == 0 && j + 1 < result.size() && result[j + 1] == ')') {
                            found = true;
                            break;
                        }
                    }
                }

                if (found) {
                    size_t expr_len = (j > inner_start) ? (j - inner_start) : 0;
                    std::string expr = result.substr(inner_start, expr_len);

                    std::string expanded_expr;
                    for (size_t k = 0; k < expr.size(); ++k) {
                        if (expr[k] == '$' && k + 1 < expr.size()) {
                            if (isdigit(expr[k + 1])) {
                                std::string param_name(1, expr[k + 1]);
                                expanded_expr += get_variable_value(param_name);
                                k++;
                            } else if (isalpha(expr[k + 1]) || expr[k + 1] == '_') {
                                size_t var_start = k + 1;
                                size_t var_end = var_start;
                                while (var_end < expr.size() &&
                                       (isalnum(expr[var_end]) || expr[var_end] == '_')) {
                                    var_end++;
                                }
                                std::string var_name = expr.substr(var_start, var_end - var_start);
                                expanded_expr += get_variable_value(var_name);
                                k = var_end - 1;
                            } else if (expr[k + 1] == '{') {
                                size_t close_brace = expr.find('}', k + 2);
                                if (close_brace != std::string::npos) {
                                    std::string var_name =
                                        expr.substr(k + 2, close_brace - (k + 2));
                                    expanded_expr += get_variable_value(var_name);
                                    k = close_brace;
                                } else {
                                    expanded_expr += expr[k];
                                }
                            } else if (expr[k + 1] == '(' && k + 2 < expr.size() &&
                                       expr[k + 2] == '(') {
                                int nested_depth = 1;
                                size_t nested_start = k + 3;
                                size_t nested_end = nested_start;
                                for (; nested_end < expr.size(); ++nested_end) {
                                    if (expr[nested_end] == '(' &&
                                        (nested_end == 0 || expr[nested_end - 1] != '\\')) {
                                        nested_depth++;
                                    } else if (expr[nested_end] == ')' &&
                                               (nested_end == 0 || expr[nested_end - 1] != '\\')) {
                                        nested_depth--;
                                        if (nested_depth == 0 && nested_end + 1 < expr.size() &&
                                            expr[nested_end + 1] == ')') {
                                            std::string nested_expr = expr.substr(
                                                nested_start, nested_end - nested_start);
                                            try {
                                                expanded_expr += std::to_string(
                                                    evaluate_arithmetic_expression(nested_expr));
                                            } catch (...) {
                                                expanded_expr += '0';
                                            }
                                            k = nested_end + 1;
                                            break;
                                        }
                                    }
                                }
                            } else {
                                expanded_expr += expr[k];
                            }
                        } else {
                            expanded_expr += expr[k];
                        }
                    }

                    try {
                        const std::string value =
                            std::to_string(evaluate_arithmetic_expression(expanded_expr));
                        const bool posix = config::is_posix_mode();
                        // A standalone scalar assignment skips field splitting.
                        const bool scalar_assignment =
                            posix && command_context && !in_quotes && j + 2 == result.size() &&
                            !out.empty() && out.back() == '=' &&
                            is_valid_identifier(out.substr(0, out.size() - 1));
                        if (posix && !scalar_assignment) {
                            CommandSubstitutionEvaluator::append_substitution_result(
                                value, in_quotes, out);
                        } else {
                            out += value;
                        }
                    } catch (const std::runtime_error& e) {
                        throw std::runtime_error(std::string(e.what()) + " while evaluating $((" +
                                                 expr + "))");
                    }
                    i = j + 1;
                    continue;
                }
            }

            if (c == '$' && i + 1 < result.size() && result[i + 1] == '{') {
                size_t j = 0;
                const bool found = parser_find_matching_parameter_expansion_end(result, i + 1, j);

                if (found) {
                    std::string param_expr = result.substr(i + 2, j - (i + 2));
                    std::string expanded_result =
                        expand_parameter_expression(param_expr, in_quotes);

                    const size_t operator_pos = posix_parameter_name_end(param_expr);
                    const bool quoted_default =
                        operator_pos != std::string::npos && operator_pos < param_expr.size() &&
                        std::string(":-+=?").find(param_expr[operator_pos]) != std::string::npos &&
                        param_expr.find_first_of("\"'") != std::string::npos;
                    if (config::is_posix_mode() && (in_quotes || !quoted_default)) {
                        CommandSubstitutionEvaluator::append_substitution_result(expanded_result,
                                                                                 in_quotes, out);
                    } else {
                        out += in_quotes ? expanded_result
                                         : escape_unquoted_operators(expanded_result);
                    }
                    i = j;
                    continue;
                } else {
                    throw std::runtime_error("syntax error near unexpected token '{'");
                }
            }
        }

        out += c;
    }

    return out;
}
