/*
  exec_command.cpp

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

#include "exec_command.h"
#include <sys/types.h>
#include <sys/wait.h>  // IWYU pragma: keep
#include <unistd.h>

#include "builtin.h"
#include "builtin_help.h"
#include "builtin_option_parser.h"

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "cjsh_filesystem.h"
#include "completion_history.h"
#include "error_out.h"
#include "exec.h"
#include "read_command.h"
#include "script_dispatch.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"

#if !defined(__GLIBC__) || !defined(_GNU_SOURCE)
extern char** environ;
#endif

namespace {

void print_exec_runtime_error(const std::string& detail) {
    print_error({ErrorType::RUNTIME_ERROR, "exec", detail, {}});
}

struct ExecOptions {
    std::optional<std::string> name;
    bool login_name = false;
    bool empty_environment = false;
};

int try_exec(const std::vector<std::string>& launch_args, const ExecOptions& options) {
    cjsh_env::ReplacementShellLevel level;
    ExecSignalGuard signals;
    std::string name = options.name.value_or(launch_args.front());
    if (options.login_name) {
        name.insert(0, 1, '-');
    }
    std::string path;
    if (options.empty_environment && launch_args.front().find('/') == std::string::npos) {
        // Find the command before PATH leaves the environment.
        path = cjsh_filesystem::resolve_executable_for_execution(launch_args.front());
        if (path.empty()) {
            return ENOENT;
        }
    }
    const bool returned = shell && shell->return_terminal_to_original_group(true);
    char** const saved_environment = environ;
    char* no_variables[] = {nullptr};
    if (options.empty_environment) {
        environ = no_variables;
    }
    script_dispatch::exec_command_file(launch_args, path.c_str(), &name);
    const int error = errno;
    environ = saved_environment;
    if (returned) {
        shell->retake_terminal_after_failed_exec();
    }
    return error;
}

int try_substitution_exec(const std::vector<std::string>& launch_args, const ExecOptions& options) {
    // Keep the worker in the caller's group to relay terminal signals after exec.
    int result_pipe[2]{};
    if (cjsh_filesystem::create_pipe_cloexec(result_pipe).is_error()) {
        return errno;
    }
    int exec_error = 0;
    int status = 0;
    const pid_t pid = SignalHandler::fork_substitution_member();
    if (pid < 0) {
        const int error = errno;
        cjsh_filesystem::close_pipe(result_pipe);
        return error;
    }
    if (pid == 0) {
        (void)close(result_pipe[0]);
        const int error = try_exec(launch_args, options);
        while (write(result_pipe[1], &error, sizeof(error)) < 0 && errno == EINTR) {
        }
        _exit(exec_utils::exec_failure_exit_code(error));
    }
    (void)close(result_pipe[1]);
    ssize_t count;
    do {
        count = read(result_pipe[0], &exec_error, sizeof(exec_error));
    } while (count < 0 && errno == EINTR);
    if (count < 0) {
        exec_error = errno;
    }
    (void)close(result_pipe[0]);
    if (exec_utils::wait_for_child(pid, &status) < 0) {
        return errno;
    }
    if (exec_error != 0) {
        return exec_error;
    }
    if (WIFSIGNALED(status)) {
        SignalHandler::terminate_by_signal(WTERMSIG(status));
    }
    _exit(WEXITSTATUS(status));
}

int exec_replacing_shell(const std::vector<std::string>& exec_args, const ExecOptions& options) {
    read_command_flush_buffer();
    const auto interpreter_args = script_dispatch::build_extension_interpreter_args(exec_args);
    const auto& launch_args = interpreter_args ? *interpreter_args : exec_args;
    completion_history::apply_file_limit_at_exit();
    const int saved_errno = SignalHandler::owns_substitution_group()
                                ? try_substitution_exec(launch_args, options)
                                : try_exec(launch_args, options);
    // As in bash, a script whose interpreter does not exist is found but cannot start.
    const bool bad_interpreter =
        !config::is_posix_mode() && saved_errno == ENOENT &&
        access(cjsh_filesystem::resolve_executable_readonly(launch_args.front()).c_str(), F_OK) ==
            0;
    const int status = bad_interpreter ? 126 : exec_utils::exec_failure_exit_code(saved_errno);
    print_exec_runtime_error(launch_args[0] + ": " + std::strerror(saved_errno));
    if (!config::interactive_mode && (config::is_posix_mode() || config::is_bash_mode()) &&
        !shell->get_shell_option(ShellOption::Execfail)) {
        cjsh_env::request_exit();
        cjsh_env::set_exit_code(status);
    }
    return status;
}

}  // namespace

int exec_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(args, {"Usage: exec [-cl] [-a NAME] [COMMAND [ARG ...]]",
                                   "Replace the current shell with COMMAND.",
                                   "If COMMAND is omitted, apply redirections to the shell.",
                                   "  -a NAME  give NAME to COMMAND as its argument zero",
                                   "  -c       run COMMAND with an empty environment",
                                   "  -l       put a dash before the argument zero of COMMAND"})) {
        return 0;
    }

    ExecOptions options;
    size_t first = 1;
    std::vector<BuiltinParsedShortOption> parsed_options;
    if (!builtin_parse_short_options_ex(
            args, first, "exec",
            [](char option) {
                return !config::is_posix_mode() &&
                       (option == 'a' || option == 'c' || option == 'l');
            },
            [](char option) { return option == 'a'; }, parsed_options)) {
        return posix_special_builtin_error(2);
    }
    for (const auto& parsed : parsed_options) {
        if (parsed.option == 'a') {
            options.name = parsed.value;
        } else if (parsed.option == 'c') {
            options.empty_environment = true;
        } else {
            options.login_name = true;
        }
    }
    if (args.size() <= first) {
        return 0;
    }

    return exec_replacing_shell({args.begin() + static_cast<std::ptrdiff_t>(first), args.end()},
                                options);
}
