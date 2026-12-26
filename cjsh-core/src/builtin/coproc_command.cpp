/*
  coproc_command.cpp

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

#include "coproc_command.h"
#include "exec.h"

#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "builtin_help.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "interpreter.h"
#include "job_control.h"
#include "read_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "signal_handler.h"
#include "trap_command.h"

namespace {

int coprocess_read_fd = -1;
int coprocess_write_fd = -1;

void close_fd(int& descriptor) {
    if (descriptor >= 0) {
        (void)close(descriptor);
        descriptor = -1;
    }
}

void close_pipe_pair(int descriptors[2]) {
    close_fd(descriptors[0]);
    close_fd(descriptors[1]);
}

void set_close_on_exec(int descriptor) {
    int flags = fcntl(descriptor, F_GETFD);
    if (flags >= 0) {
        (void)fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC);
    }
}

std::string display_command(const std::vector<std::string>& command) {
    std::string result = "coproc";
    for (const auto& argument : command) {
        result.push_back(' ');
        result += argument;
    }
    return result;
}

int launch_coprocess(const std::string& variable_name, const std::string& command_display,
                     Shell* shell, const std::function<int()>& run_child) {
    int input_pipe[2] = {-1, -1};
    int output_pipe[2] = {-1, -1};
    if (pipe(input_pipe) != 0 || pipe(output_pipe) != 0) {
        int saved_errno = errno;
        close_pipe_pair(input_pipe);
        close_pipe_pair(output_pipe);
        print_error({ErrorType::RUNTIME_ERROR,
                     "coproc",
                     "failed to create pipes: " + std::string(std::strerror(saved_errno)),
                     {}});
        return 1;
    }

    // buffered output must not reach the terminal twice, once from each process.
    read_command_flush_buffer();
    std::cout.flush();
    std::cerr.flush();
    (void)fflush(nullptr);
    pid_t child = fork();
    if (child < 0) {
        int saved_errno = errno;
        close_pipe_pair(input_pipe);
        close_pipe_pair(output_pipe);
        print_error({ErrorType::RUNTIME_ERROR,
                     "coproc",
                     "failed to fork: " + std::string(std::strerror(saved_errno)),
                     {}});
        return 1;
    }

    if (child == 0) {
        (void)setpgid(0, 0);
        reset_child_signals();
        SignalHandler::enter_subshell();
        trap_manager_enter_subshell();
        close_fd(input_pipe[1]);
        close_fd(output_pipe[0]);
        // a closed standard stream lets a pipe end take number 0 or 1. move both ends
        // above 2 first, so installing one cannot close the other.
        const int child_input = fcntl(input_pipe[0], F_DUPFD, 3);
        const int child_output = fcntl(output_pipe[1], F_DUPFD, 3);
        close_fd(input_pipe[0]);
        close_fd(output_pipe[1]);
        if (child_input < 0 || child_output < 0 ||
            cjsh_filesystem::move_fd(child_input, STDIN_FILENO).is_error() ||
            cjsh_filesystem::move_fd(child_output, STDOUT_FILENO).is_error()) {
            print_error({ErrorType::RUNTIME_ERROR,
                         "coproc",
                         "failed to connect pipes: " + std::string(std::strerror(errno)),
                         {}});
            _exit(1);
        }
        int status = 0;
        try {
            status = run_child();
        } catch (...) {
            exec_utils::exit_child_after_exception();
        }
        read_command_flush_buffer();
        std::cout.flush();
        std::cerr.flush();
        _exit(status & 0xff);
    }

    (void)setpgid(child, child);
    close_fd(input_pipe[0]);
    close_fd(output_pipe[1]);
    close_fd(coprocess_read_fd);
    close_fd(coprocess_write_fd);
    coprocess_read_fd = output_pipe[0];
    coprocess_write_fd = input_pipe[1];
    set_close_on_exec(coprocess_read_fd);
    set_close_on_exec(coprocess_write_fd);

    auto& variables = shell->get_interpreter()->get_variable_manager();
    (void)variables.set_indexed_array_elements(
        variable_name, {std::to_string(coprocess_read_fd), std::to_string(coprocess_write_fd)},
        true);
    (void)variables.assign_global_variable(variable_name + "_PID", std::to_string(child), false);

    auto& jobs = JobManager::instance();
    int job_id = jobs.add_job(child, {child}, command_display, true, false);
    if (auto job = jobs.get_job(job_id)) {
        job->suppress_notifications = true;
    }
    jobs.set_last_background_pid(child);
    return 0;
}

bool check_coprocess_support(Shell* shell) {
    if (config::is_posix_mode()) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "coproc",
                     "'coproc' is not available in POSIX mode",
                     {"Run without --posix to use coprocesses"}});
        return false;
    }
    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        print_error({ErrorType::RUNTIME_ERROR, "coproc", "shell interpreter not available", {}});
        return false;
    }
    return true;
}

}  // namespace

int run_coprocess(const std::string& name, const std::string& display, Shell* shell,
                  const std::function<int()>& child) {
    return check_coprocess_support(shell) ? launch_coprocess(name, display, shell, child) : 1;
}

int coproc_command(const std::vector<std::string>& args, Shell* shell) {
    if (!check_coprocess_support(shell)) {
        return 1;
    }
    if (builtin_handle_help(
            args, {"Usage: coproc COMMAND [ARG ...]", "       coproc [NAME] COMPOUND_COMMAND",
                   "Run a command asynchronously with a two-way pipe.",
                   "Descriptors are NAME[0]/NAME[1] and the process ID is NAME_PID.",
                   "The default NAME is COPROC."})) {
        return 0;
    }
    if (args.size() < 2) {
        print_error({ErrorType::INVALID_ARGUMENT, "coproc", "missing coprocess command", {}});
        return 2;
    }

    std::vector<std::string> command(args.begin() + 1, args.end());
    return launch_coprocess("COPROC", display_command(command), shell,
                            [shell, command] { return shell->execute_command(command); });
}
