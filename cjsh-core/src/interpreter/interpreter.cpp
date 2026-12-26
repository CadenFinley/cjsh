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

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "arithmetic_evaluator.h"
#include "builtin.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "exec.h"
#include "flags.h"
#include "function_evaluator.h"
#include "function_ref.h"
#include "interpreter_utils.h"
#include "numeric_utils.h"
#include "parameter_expansion_evaluator.h"
#include "parameter_utils.h"
#include "parser.h"
#include "parser_utils.h"
#include "pipeline_status_utils.h"
#include "read_command.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "syntax_printer.h"
#include "trap_command.h"
#include "variable_manager.h"
#include "wait_status_utils.h"

using shell_script_interpreter::detail::collect_pending_signal_exit_code;
using shell_script_interpreter::detail::is_terminating_signal_exit_code;

// coordinate evaluation rather than treating parsing as a single up-front pass.
// structured evaluators choose which bodies run; command expansion and dispatch
// happen in that execution context, with Shell and Exec owning command launch.
// internal control-flow results must reach their enclosing function or loop.
namespace {

// distinguish fatal parameter expansion from an ordinary nonzero command result.
// The interpreter runs only on the main thread, so plain statics avoid thread_local overhead.
bool g_parameter_expansion_fatal_error = false;
// Level one runs a command from a script, a command string, or standard input.
int g_block_depth = 0;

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

    int code = 0;
    if (!numeric_utils::parse_int_strict(message.substr(kSignalExitExceptionPrefix.size()), code)) {
        return std::nullopt;
    }
    return code;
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
    size_t equals_pos = std::string::npos;
    if (!token.empty() && is_valid_identifier_start(token[0])) {
        size_t i = 1;
        while (i < token.size() && is_valid_identifier_char(token[i])) {
            ++i;
        }
        if (i < token.size() && token[i] == '[') {
            int depth = 0;
            char quote = '\0';
            while (i < token.size()) {
                const char ch = token[i];
                if (ch == '\\' && quote != '\'' && i + 1 < token.size()) {
                    i += 2;
                    continue;
                }
                if (quote != '\0') {
                    if (ch == quote) {
                        quote = '\0';
                    }
                    ++i;
                    continue;
                }
                if (ch == '\'' || ch == '"') {
                    quote = ch;
                    ++i;
                    continue;
                }
                if (ch == '[') {
                    ++depth;
                } else if (ch == ']') {
                    --depth;
                    if (depth == 0) {
                        ++i;
                        break;
                    }
                }
                ++i;
            }
        }
        if (i < token.size() && token[i] == '+') {
            ++i;
        }
        if (i < token.size() && token[i] == '=') {
            equals_pos = i;
        }
    }
    std::string lhs;
    std::string rhs;
    if (equals_pos != std::string::npos) {
        lhs = token.substr(0, equals_pos);
        rhs = token.substr(equals_pos + 1);
    } else if (!split_on_first_equals(token, lhs, rhs, true)) {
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

}  // namespace

void ShellScriptInterpreter::check_expansion_signals() {
    if (auto signal = shell_script_interpreter::detail::collect_expansion_signal_exit_code()) {
        throw make_signal_exit_exception(*signal);
    }
    if (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) {
        throw make_signal_exit_exception(128 + SIGINT);
    }
}

// Translate expansion and evaluation failures into shell diagnostics and statuses.
// preserve signal-unwind results before classifying ordinary runtime messages.
int ShellScriptInterpreter::handle_runtime_exception(const std::runtime_error& e) {
    const std::string raw_message = e.what() ? std::string(e.what()) : "runtime error";

    if (auto signal_exit = parse_signal_exit_exception(raw_message)) {
        return *signal_exit;
    }

    std::string message = strip_cjsh_prefix(raw_message);
    const auto ends_with = [&message](std::string_view suffix) {
        return message.size() >= suffix.size() &&
               message.compare(message.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    arithmetic_abort_ = dynamic_cast<const ArithmeticError*>(&e) != nullptr ||
                        dynamic_cast<const SubscriptError*>(&e) != nullptr;
    int status = 2;
    // too deep a nesting aborts the whole command, as in bash and zsh.
    if (message.find("parameter expansion error:") != std::string::npos ||
        message.find(": maximum nesting depth exceeded") != std::string::npos ||
        (shell && shell->get_shell_option(ShellOption::Nounset) &&
         message.find(": parameter not set") != std::string::npos)) {
        status = cjsh_env::parameter_error_exit();
        abandon_line();
    } else if (ends_with(": ambiguous redirect") || ends_with(": cannot assign file descriptor")) {
        status = 1;
    } else if (!config::is_posix_mode() && ends_with(": bad substitution")) {
        status = 1;
        list_abort_ = true;
    } else if (!config::is_posix_mode() &&
               (ends_with(": invalid indirect expansion") || ends_with(": invalid variable name") ||
                ends_with(": bad array subscript") || ends_with(": cannot assign in this way") ||
                ends_with(": cannot assign to non-numeric index") ||
                ends_with(": cannot assign list to array member") ||
                ends_with(": must use subscript when assigning associative array") ||
                ends_with(": array declaration failed") || ends_with(": readonly variable") ||
                ends_with(": a subscript from a value cannot run a command"))) {
        status = 1;
        list_abort_ = true;
    } else if (message.rfind("no match:", 0) == 0) {
        status = 1;
        if (config::is_bash_mode()) {
            list_abort_ = true;
        }
    } else if (!config::is_posix_mode() && arithmetic_abort_) {
        status = 1;
        list_abort_ = true;
    } else if (config::is_posix_mode()) {
        (void)cjsh_env::posix_line_error_exit(2);
    }

    print_error({ErrorType::RUNTIME_ERROR, ErrorSeverity::ERROR, "", message, {}});
    pipeline_status_utils::set_last_status_env(status);
    return status;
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

void ShellScriptInterpreter::abandon_line() {
    if (config::interactive_mode && config::execute_command) {
        list_abort_ = true;  // -i -c continues at the next line, as an interactive shell does
    } else {
        g_parameter_expansion_fatal_error = true;
    }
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

ShellScriptInterpreter::SyntaxError::SyntaxError(size_t line_num, const std::string& msg)
    : position({line_num, 0, 0}),
      severity(ErrorSeverity::ERROR),
      error_code("SYN001"),
      message(msg) {
}

ShellScriptInterpreter::SyntaxError::SyntaxError(ErrorPosition pos, ErrorSeverity sev,
                                                 const std::string& code, const std::string& msg,
                                                 const std::string& suggestion)
    : position(pos), severity(sev), error_code(code), message(msg), suggestion(suggestion) {
}

VariableManager& ShellScriptInterpreter::get_variable_manager() {
    return variable_manager;
}

int ShellScriptInterpreter::execute_subshell_body(cjsh::FunctionRef<int()> body, bool job_child,
                                                  std::string_view text) {
    // Read the request also for a job child. If it stays set, the first subshell in the body
    // runs in this process, and its exit ends the body.
    const bool in_place = std::exchange(run_next_subshell_in_place_, false);
    if (job_child || in_place) {
        shell->inherit_job_process_group();
    } else {
        const pid_t pid = SignalHandler::fork_substitution_member();
        if (pid < 0) {
            print_error({ErrorType::RUNTIME_ERROR,
                         ErrorSeverity::ERROR,
                         "subshell",
                         "failed to fork for subshell execution",
                         {"Check system process limits."}});
            return 1;
        }
        if (pid > 0) {
            int status = 0;
            if (exec_utils::wait_for_child(pid, &status) < 0) {
                return set_last_status(1);
            }
            // The executor prints the same message for each other foreground command.
            if (const std::string message = wait_status_utils::signal_message(status);
                !message.empty()) {
                print_error({ErrorType::UNKNOWN_ERROR, std::string(text), message, {}});
            }
            return set_last_status(wait_status_utils::to_exit_code(status, 1));
        }
    }
    SignalHandler::enter_subshell();
    trap_manager_enter_subshell();
    if (!config::is_posix_mode()) {
        // Bash ignores break here. dash leaves the subshell.
        loop_depth = 0;
    }
    int exit_code = 0;
    subshell_tail_exec_allowed_ = true;
    try {
        exit_code = body();
    } catch (...) {
        // Run the EXIT trap below, as bash and dash do after an error.
        exit_code = exec_utils::exception_exit_status();
    }
    subshell_tail_exec_allowed_ = false;
    // A signal that ended the body is the status, also when the body ran in a capture child.
    // An EXIT trap cannot replace that status.
    const auto signal_status = [](int status) {
        const int signum = SignalHandler::termination_signal();
        return signum != 0 ? 128 + signum : status;
    };
    exit_code = signal_status(read_exit_code_or(exit_code));

    pid_t reaped;
    do {
        reaped = waitpid(-1, nullptr, WNOHANG);
    } while (reaped > 0 || (reaped < 0 && errno == EINTR));

    // exit() destroys function-local statics (including JobManager) before
    // the inherited shell cleanup callback, which then accesses freed state.
    // run shell hooks explicitly and leave C++ teardown to the parent.
    try {
        shell->run_exit_handlers(exit_code);
    } catch (...) {
        exec_utils::exit_child_after_exception();
    }
    exit_code = signal_status(read_exit_code_or(exit_code));
    (void)std::cout.flush();
    (void)std::cerr.flush();
    (void)std::clog.flush();
    (void)std::fflush(nullptr);
    read_command_flush_buffer();
    _exit(exit_code);
}

// invoke already expanded arguments with temporary positional parameters and a
// function-local variable scope. return is consumed here rather than escaping as
// an unwind request to the function's caller.
int ShellScriptInterpreter::execute_function_call(
    function_evaluator::FunctionMap::const_iterator function, std::vector<std::string> parameters) {
    // stop runaway recursion before it overflows the stack, as zsh's FUNCNEST does.
    if (cjsh_env::stack_nearly_exhausted()) {
        throw std::runtime_error(function->first + ": maximum nesting depth exceeded");
    }

    // keep the active definition alive if the body unsets or redefines itself.
    const auto function_definition = function->second;
    const bool saved_tail_exec = std::exchange(subshell_tail_exec_allowed_, false);
    // A loop of the caller does not enclose the body.
    struct RestoreLoopDepth {
        int& depth;
        int saved;
        ~RestoreLoopDepth() {
            depth = saved;
        }
    } restore_loop_depth{loop_depth, std::exchange(loop_depth, 0)};

    variable_manager.push_scope();
    const size_t active_func_depth = variable_manager.function_scope_depth();
    const std::string call_source =
        !function_definition->defined_source.empty()
            ? function_definition->defined_source
            : (!error_source.empty() ? error_source : variable_manager.get_variable_value("0"));
    push_call_frame(function->first, call_source, ActiveLineScope::current_line());
    struct PopCallFrame {
        ShellScriptInterpreter& interp;
        ~PopCallFrame() {
            interp.pop_call_frame();
        }
    } pop_call_frame_guard{*this};

    int exit_code;
    {
        flags::ScopedPositionalParameters positional_params(std::move(parameters));
        exit_code =
            execute_tree_list(*function_definition->tree_list, *function_definition->tree_source, 0,
                              function_definition->tree_line);

        if (auto returned = control_flow.consume_return()) {
            exit_code = *returned;
        }
        (void)set_last_status(exit_code);
        // As in Bash, the action reads the parameters and local variables of the function.
        if (trap_manager_has_active_return_trap()) {
            trap_manager_execute_return_trap(exit_code, false, active_func_depth);
        }
    }

    variable_manager.pop_scope();
    subshell_tail_exec_allowed_ = saved_tail_exec;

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

    return execute_function_call(it, {args.begin() + 1, args.end()});
}

int ShellScriptInterpreter::assign_array_values(
    const std::string& name, const std::vector<VariableManager::ArrayElement>& elements,
    bool append) {
    const int status = pending_assignment_exit_status.value_or(0);
    pending_assignment_exit_status.reset();
    if (!readonly_manager_can_assign(name, "assignment")) {
        list_abort_ = list_abort_ || config::is_bash_mode();
        return 1;
    }
    if (!is_valid_identifier(name)) {
        throw std::runtime_error(name + ": cannot assign list to array member");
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

// Apply assignment words from the syntax tree. Return -1 for an invalid assignment word.
int ShellScriptInterpreter::handle_env_assignment(const std::vector<std::string>& expanded_args,
                                                  int default_status) {
    if (expanded_args.empty()) {
        return -1;
    }

    auto assignment_success_status = [this, default_status] {
        int status = pending_assignment_exit_status.value_or(default_status);
        pending_assignment_exit_status.reset();
        return status;
    };

    auto clear_assignment_status = [this] { pending_assignment_exit_status.reset(); };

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

        std::string base_name = variable_manager.write_target_name(parsed.lhs);
        if (!readonly_manager_can_assign(base_name, "assignment")) {
            clear_assignment_status();
            return cjsh_env::readonly_assignment_exit();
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

int ShellScriptInterpreter::dispatch_arguments(Command command) {
    auto& args = command.args;
    if (args.empty()) {
        return set_last_status(command.empty_command_status);
    }
    if (command.assignment_word_count == args.size()) {
        const int status = handle_env_assignment(args, command.empty_command_status);
        if (status >= 0) {
            return set_last_status(status);
        }
    }

    cjsh_env::PreparedCommand prepared;
    const size_t first = command.collect_env_assignments(prepared.assignments);
    if (!cjsh_env::remove_readonly_assignments(prepared.assignments, first < args.size())) {
        return set_last_status(cjsh_env::readonly_assignment_exit());
    }
    if (first < args.size()) {
        const std::string& program = args[first];
        if (first == 0 && should_interpret_as_cjsh_script(program)) {
            auto executable = cjsh_filesystem::resolve_cjsh_executable_path();
            if (executable.empty()) {
                executable = "cjsh";
            }
            args.insert(args.begin(), {std::move(executable), "--"});
            if (config::is_posix_mode()) {
                args.insert(args.begin() + 1, "--posix");
            }
            return set_last_status(shell->execute_command(std::move(args)));
        }
        if (const auto function = resolve_function(program); function != functions.end()) {
            shell->trace_command(args, first);
            if (first != 0) {
                return run_pipeline({std::move(command)});
            }
            args.erase(args.begin());
            return execute_function_call(function, std::move(args));
        }
    }

    prepared.set_args(std::move(args), first);
    prepared.tail_exec = command.tail_exec;
    prepared.job_text = std::move(command.job_text);
    return set_last_status(shell->execute_prepared_command(std::move(prepared)));
}

int ShellScriptInterpreter::with_tree_command(size_t line, cjsh::FunctionRef<int()> action) {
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
    if (shell) {
        shell->mark_terminal_dirty();
    }
    if (!skip_validation_mode) {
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

    return action();
}

bool ShellScriptInterpreter::should_interpret_as_cjsh_script(const std::string& path) const {
    if (path.empty()) {
        return false;
    }

    // like other shells, never run a file from the current directory without a '/'.
    const size_t last_slash = path.rfind('/');
    if (last_slash == std::string::npos) {
        return false;
    }

    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }

    const std::string_view base = std::string_view(path).substr(last_slash + 1);
    const bool is_cjsh_ext = base.size() > 5 && base[base.size() - 5] == '.' &&
                             (base[base.size() - 4] == 'c' || base[base.size() - 4] == 'C') &&
                             (base[base.size() - 3] == 'j' || base[base.size() - 3] == 'J') &&
                             (base[base.size() - 2] == 's' || base[base.size() - 2] == 'S') &&
                             (base[base.size() - 1] == 'h' || base[base.size() - 1] == 'H');
    if (is_cjsh_ext) {
        return access(path.c_str(), R_OK) == 0;
    }

    if (st.st_size < 2) {
        return false;
    }

#if defined(__APPLE__)
    const auto mtime_sec = st.st_mtimespec.tv_sec;
    const auto mtime_nsec = st.st_mtimespec.tv_nsec;
    const auto ctime_sec = st.st_ctimespec.tv_sec;
    const auto ctime_nsec = st.st_ctimespec.tv_nsec;
#else
    const auto mtime_sec = st.st_mtim.tv_sec;
    const auto mtime_nsec = st.st_mtim.tv_nsec;
    const auto ctime_sec = st.st_ctim.tv_sec;
    const auto ctime_nsec = st.st_ctim.tv_nsec;
#endif

    // Cache recent shebang inspections keyed by stat identity to avoid re-reading binaries.
    struct ShebangCacheEntry {
        std::string path;
        dev_t dev = 0;
        ino_t ino = 0;
        off_t size = 0;
        time_t mtime_s = 0;
        long mtime_ns = 0;
        time_t ctime_s = 0;
        long ctime_ns = 0;
        bool is_cjsh = false;
    };
    static constexpr size_t kCacheSize = 8;
    static std::array<ShebangCacheEntry, kCacheSize> cache;
    static size_t next_slot = 0;

    for (const auto& entry : cache) {
        if (entry.dev == st.st_dev && entry.ino == st.st_ino && entry.size == st.st_size &&
            entry.mtime_s == mtime_sec && entry.mtime_ns == mtime_nsec &&
            entry.ctime_s == ctime_sec && entry.ctime_ns == ctime_nsec && entry.path == path) {
            return entry.is_cjsh ? (access(path.c_str(), R_OK) == 0) : false;
        }
    }

    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char header[512];
    ssize_t nread = 0;
    do {
        nread = read(fd, header, sizeof(header));
    } while (nread < 0 && errno == EINTR);

    bool is_cjsh = false;
    if (nread >= 2 && header[0] == '#' && header[1] == '!') {
        std::string_view line(header + 2, static_cast<size_t>(nread - 2));
        std::string long_line;
        size_t newline = line.find('\n');
        if (newline != std::string_view::npos) {
            line = line.substr(0, newline);
        } else if (static_cast<size_t>(nread) == sizeof(header)) {
            long_line.assign(line);
            char chunk[512];
            for (;;) {
                ssize_t more = 0;
                do {
                    more = read(fd, chunk, sizeof(chunk));
                } while (more < 0 && errno == EINTR);
                if (more <= 0) {
                    break;
                }
                const std::string_view piece(chunk, static_cast<size_t>(more));
                newline = piece.find('\n');
                if (newline != std::string_view::npos) {
                    long_line.append(piece.substr(0, newline));
                    break;
                }
                long_line.append(piece);
            }
            line = long_line;
        }
        cjsh_filesystem::safe_close(fd);
        auto next_word = [&](size_t& pos) -> std::string_view {
            while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])) != 0) {
                ++pos;
            }
            const size_t start = pos;
            while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])) == 0) {
                ++pos;
            }
            return line.substr(start, pos - start);
        };
        auto basename_of = [](std::string_view token) -> std::string_view {
            const size_t slash = token.rfind('/');
            return slash == std::string_view::npos ? token : token.substr(slash + 1);
        };
        size_t pos = 0;
        std::string_view interpreter = next_word(pos);
        if (basename_of(interpreter) == "env") {
            while (true) {
                const std::string_view candidate = next_word(pos);
                if (candidate.empty()) {
                    interpreter = {};
                    break;
                }
                if (candidate.front() != '-') {
                    interpreter = candidate;
                    break;
                }
            }
        }
        is_cjsh = basename_of(interpreter) == "cjsh";
    } else {
        cjsh_filesystem::safe_close(fd);
    }

    cache[next_slot] = ShebangCacheEntry{path,       st.st_dev, st.st_ino,  st.st_size, mtime_sec,
                                         mtime_nsec, ctime_sec, ctime_nsec, is_cjsh};
    next_slot = (next_slot + 1) % kCacheSize;
    return is_cjsh;
}

// wire arithmetic reads and writes to live variable scope. assignments update an
// existing local binding first; POSIX readonly failures become expansion errors.
long long ShellScriptInterpreter::evaluate_arithmetic_expression(std::string_view expr) {
    // A variable's value is itself an expression, as in bash: x=1+2; $((x*2)) is 6.
    auto read_var = [](void* context, std::string_view name_view) -> long long {
        auto* self = static_cast<ShellScriptInterpreter*>(context);
        const std::string name(name_view);
        std::string_view var_value;
        bool known_set = false;
        // ArithmeticEvaluator only forwards identifiers or ident[subscript].
        if (!name_view.empty() && name_view.back() != ']') {
            const auto lookup = self->variable_manager.find_plain_scalar_ptr(name);
            if (lookup.resolved) {
                if (lookup.value == nullptr) {
                    if (shell && shell->get_shell_option(ShellOption::Nounset)) {
                        throw std::runtime_error(name + ": parameter not set");
                    }
                    return 0;
                }
                var_value = *lookup.value;
                known_set = true;
            }
        }
        if (known_set) {
            if (var_value.empty()) {
                return 0;
            }
            const size_t len = var_value.size();
            const char first = var_value[0];
            if (len == 1 && first >= '0' && first <= '9') {
                return first - '0';
            }
            if (len <= 18 && first >= '1' && first <= '9') {
                long long value = first - '0';
                bool all_digits = true;
                for (size_t i = 1; i < len; ++i) {
                    const char ch = var_value[i];
                    if (ch < '0' || ch > '9') {
                        all_digits = false;
                        break;
                    }
                    value = value * 10 + (ch - '0');
                }
                if (all_digits) {
                    return value;
                }
            } else if (len >= 2 && len <= 19 && first == '-' && var_value[1] >= '1' &&
                       var_value[1] <= '9') {
                long long value = var_value[1] - '0';
                bool all_digits = true;
                for (size_t i = 2; i < len; ++i) {
                    const char ch = var_value[i];
                    if (ch < '0' || ch > '9') {
                        all_digits = false;
                        break;
                    }
                    value = value * 10 + (ch - '0');
                }
                if (all_digits) {
                    return -value;
                }
            }
        }
        std::string value_storage;
        if (!known_set) {
            value_storage = self->variable_manager.get_variable_value(name);
            var_value = value_storage;
            if (var_value.empty()) {
                // Bash accepts a missing element of an array that has a value.
                const std::string base = name.substr(0, name.find('['));
                if (shell && shell->get_shell_option(ShellOption::Nounset) &&
                    !self->variable_manager.variable_is_set(name) &&
                    (base == name || !self->variable_manager.variable_is_set(base + "[@]"))) {
                    throw std::runtime_error(base + ": parameter not set");
                }
                return 0;
            }
            if (var_value.size() == 1 && var_value[0] == '0') {
                return 0;
            }
        }
        if (var_value[0] >= '1' && var_value[0] <= '9') {
            long long value = 0;
            const char* begin = var_value.data();
            const char* end = begin + var_value.size();
            const auto parsed = std::from_chars(begin, end, value);
            if (parsed.ec == std::errc{} && parsed.ptr == end) {
                return value;
            }
        }
        // The expression syntax accepts blanks and newlines. dash accepts each C space character
        // around a value.
        const std::string_view spaces = config::is_posix_mode() ? " \t\n\v\f\r" : " \t\n";
        const size_t value_begin = var_value.find_first_not_of(spaces);
        if (value_begin == std::string_view::npos) {
            return 0;
        }
        var_value =
            var_value.substr(value_begin, var_value.find_last_not_of(spaces) + 1 - value_begin);
        if (self->arithmetic_recursion_depth_ >= 1024) {
            throw ArithmeticError(name + ": expression recursion level exceeded");
        }
        struct DepthScope {
            int& value;
            ~DepthScope() {
                --value;
            }
        } scope{++self->arithmetic_recursion_depth_};
        return self->evaluate_arithmetic_expression(var_value);
    };

    auto write_var = [](void* context, std::string_view name_view, long long value) {
        auto* self = static_cast<ShellScriptInterpreter*>(context);
        const std::string name(name_view);
        if (readonly_manager_is(name)) {
            if (config::is_posix_mode()) {
                throw std::runtime_error("parameter expansion error: " + name +
                                         ": readonly variable");
            }
            throw ArithmeticError(name + ": readonly variable");
        }
        (void)self->variable_manager.assign_numeric_variable(name, value);
    };

    auto resolve_target = [](void* context, std::string_view name_view) -> std::string {
        const size_t bracket = name_view.find('[');
        if (bracket == std::string_view::npos || name_view.back() != ']' ||
            bracket + 2 >= name_view.size()) {
            return {};
        }
        auto* self = static_cast<ShellScriptInterpreter*>(context);
        const std::string base(name_view.substr(0, bracket));
        const std::string resolved_base = self->variable_manager.write_target_name(base);
        if (self->variable_manager.is_associative_array(resolved_base)) {
            return {};
        }
        const std::string_view subscript_expr =
            name_view.substr(bracket + 1, name_view.size() - bracket - 2);
        if (subscript_expr == "@" || subscript_expr == "*") {
            return {};
        }
        const long long index = self->evaluate_value_subscript(subscript_expr);
        return base + "[" + std::to_string(index) + "]";
    };

    ArithmeticEvaluator evaluator(this, read_var, write_var, resolve_target);
    return evaluator.evaluate(expr);
}

long long ShellScriptInterpreter::evaluate_subscript(std::string_view expr) {
    try {
        // Double quotes in a subscript only group text. Single quotes stay, as in Bash.
        if (expr.find('"') != std::string_view::npos) {
            std::string text(expr);
            (void)text.erase(std::remove(text.begin(), text.end(), '"'), text.end());
            return evaluate_arithmetic_expression(text);
        }
        return evaluate_arithmetic_expression(expr);
    } catch (const ArithmeticError& error) {
        throw SubscriptError(error.what());
    }
}

// The executor expands the subscripts of a command. A subscript that a value holds, as in
// printf -v 'a[$((i))]' or let 'x=a[$i]', still needs its expansions.
long long ShellScriptInterpreter::evaluate_value_subscript(std::string_view expr) {
    return evaluate_subscript(expr.find_first_of("$`") == std::string_view::npos
                                  ? std::string(expr)
                                  : expand_subscript(expr, true));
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
    const std::string& param_expr,
    const std::function<std::string(const std::string&)>& operand_expander, size_t name_end,
    const std::function<std::string(const std::string&)>& pattern_expander,
    std::vector<std::string>* elements) {
    if (elements == nullptr && is_valid_identifier(param_expr) &&
        (!shell || !shell->get_shell_option(ShellOption::Nounset))) {
        return variable_manager.get_variable_value(param_expr);
    }
    if (!param_evaluator_) {
        auto var_reader = [this](const std::string& name) -> std::string {
            if (active_param_context_ != nullptr && active_param_context_->element != nullptr) {
                return *active_param_context_->element;
            }
            return variable_manager.get_variable_value(name);
        };
        auto var_writer = [this](const std::string& name, const std::string& value) {
            if (readonly_manager_is(name)) {
                throw std::runtime_error(name + ": readonly variable");
            }

            (void)variable_manager.assign_variable(name, value, false);
        };
        auto var_checker = [this](const std::string& name) -> bool {
            if (active_param_context_ != nullptr && active_param_context_->element != nullptr) {
                return true;
            }
            return !name.empty() && variable_manager.variable_is_set(name);
        };
        auto pattern_match_fn = [this](const std::string& text,
                                       const std::string& pattern) -> bool {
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
        auto value_word_expander = [this](const std::string& word) -> std::string {
            auto* ctx = active_param_context_;
            if (ctx == nullptr || ctx->operand_expander == nullptr || !(*ctx->operand_expander)) {
                return word;
            }
            if (!ctx->cache_operands) {
                return (*ctx->operand_expander)(word);
            }
            if (!(*ctx->operand_cache)) {
                *ctx->operand_cache = (*ctx->operand_expander)(word);
            }
            return **ctx->operand_cache;
        };
        auto pattern_word_expander = [this](const std::string& word) -> std::string {
            auto* ctx = active_param_context_;
            if (ctx == nullptr || ctx->pattern_expander == nullptr || !(*ctx->pattern_expander)) {
                return word;
            }
            if (!ctx->cache_operands) {
                return (*ctx->pattern_expander)(word);
            }
            if (!(*ctx->pattern_cache)) {
                *ctx->pattern_cache = (*ctx->pattern_expander)(word);
            }
            return **ctx->pattern_cache;
        };
        auto indirect_reader = [this](const std::string& name) -> std::string {
            return variable_manager.get_indirect_value(name);
        };
        param_evaluator_ = std::make_unique<ParameterExpansionEvaluator>(
            std::move(var_reader), std::move(var_writer), std::move(var_checker),
            std::move(pattern_match_fn), std::move(array_length_reader),
            std::move(array_keys_reader), std::move(value_word_expander),
            std::move(indirect_reader),
            [this](const std::string& text, const std::string& pattern, bool longest) {
                return pattern_matcher.match_end_positions(text, pattern, longest);
            },
            std::move(pattern_word_expander));
    }

    std::optional<std::string> operand_cache;
    std::optional<std::string> pattern_cache;
    ParamExpandContext context{nullptr,        &operand_expander, &pattern_expander,
                               &operand_cache, &pattern_cache,    elements != nullptr};
    struct ContextScope {
        ParamExpandContext*& slot;
        ParamExpandContext* previous;
        ContextScope(ParamExpandContext*& target, ParamExpandContext* next)
            : slot(target), previous(target) {
            slot = next;
        }
        ~ContextScope() {
            slot = previous;
        }
        ContextScope(const ContextScope&) = delete;
        ContextScope& operator=(const ContextScope&) = delete;
    } scope(active_param_context_, &context);

    if (elements != nullptr) {
        for (auto& value : *elements) {
            context.element = &value;
            value = param_evaluator_->expand(param_expr, name_end);
        }
        return {};
    }
    return param_evaluator_->expand(param_expr, name_end);
}

std::string ShellScriptInterpreter::get_variable_value(const std::string& var_name) {
    return variable_manager.get_variable_value(var_name);
}

bool ShellScriptInterpreter::variable_is_set(const std::string& var_name) {
    return variable_manager.variable_is_set(var_name);
}

std::string ShellScriptInterpreter::function_location(const std::string& name) const {
    const auto it = functions.find(name);
    return it == functions.end()
               ? std::string()
               : std::to_string(it->second->tree_line + 1) + ' ' + it->second->defined_source;
}

bool ShellScriptInterpreter::has_function(const std::string& name) const {
    return function_evaluator::has_function(functions, name);
}

function_evaluator::FunctionMap::const_iterator ShellScriptInterpreter::resolve_function(
    const std::string& name) const {
    const auto it = functions.find(name);
    if (it != functions.end() && config::is_posix_mode() && is_posix_special_builtin(name)) {
        return functions.end();
    }
    return it;
}

bool ShellScriptInterpreter::resolves_to_function(const std::string& name) const {
    return resolve_function(name) != functions.end();
}

bool ShellScriptInterpreter::unset_function(const std::string& name) {
    if (readonly_function_manager_is(name)) {
        print_error({ErrorType::INVALID_ARGUMENT, "unset", name + ": readonly function", {}});
        return false;
    }
    exported_function_manager_clear(name);
    functions.erase(name);
    return true;
}

std::vector<std::string> ShellScriptInterpreter::get_function_names() const {
    return function_evaluator::get_function_names(functions);
}

std::optional<std::string> ShellScriptInterpreter::get_function_definition_text(
    const std::string& name) const {
    const auto it = functions.find(name);
    if (it == functions.end() || !it->second || !it->second->tree_source) {
        return std::nullopt;
    }
    const auto& body = it->second->tree_list->items.front().and_or.pipelines.front().commands;
    return syntax::print_function(name, body.front(), *it->second->tree_source);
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
