/*
  exec_capture.cpp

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

#include "exec.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#if defined(__APPLE__)
#include <sys/spawn.h>  // POSIX_SPAWN_* flags on macOS
#endif
#include <sys/ioctl.h>  // IWYU pragma: keep
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "builtin.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "exec_internal.h"
#include "job_control.h"
#include "parser.h"
#include "read_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"

// run commands with captured output for substitutions, builtins, and helper programs.

#if !defined(__GLIBC__) || !defined(_GNU_SOURCE)
extern "C" char** environ;
#endif

using exec_internal::exec_external_child;
using exec_internal::extract_exit_code;
using exec_internal::flush_standard_streams_before_fork;
using exec_internal::signal_substitutions;

namespace exec_utils {

namespace detail {
pid_t g_capture_child = 0;
}  // namespace detail

namespace {

// The capture child and its parent, set in the child after fork. A later fork
// from the capture child has another pid, so the check does not apply to it.
pid_t g_capture_parent = 0;

// A child that shares the group of the shell gets a pending exit signal one time. The shell
// then waits a short time and leaves a child that ignores the signal, as a forked worker does.
pid_t wait_for_substitution(pid_t pid, int* status, bool owns_group = true) {
    ForegroundWait foreground_wait;
    SignalMask mask({SIGCHLD, SIGHUP, SIGTERM});
    int forwarded = 0;
    long wait_ns = 100'000;
    std::optional<std::chrono::steady_clock::time_point> give_up;
    for (;;) {
        if (const int signum = SignalHandler::pending_exit_signal();
            signum && signum != forwarded) {
            if (owns_group) {
                signal_substitutions({pid}, signum);
            } else {
                (void)kill(pid, signum);
                give_up = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
            }
            forwarded = signum;
        }
        const pid_t waited = waitpid(pid, status, WNOHANG);
        if (waited == pid) {
            ForegroundWait::child_finished(*status);
            return waited;
        }
        if (waited < 0 && errno != EINTR) {
            return waited;
        }
        if (give_up && std::chrono::steady_clock::now() >= *give_up) {
            return -1;
        }
        // Unblock signals atomically with the wait. A child can close stdout before it exits.
        // Some forked shells use the default SIGCHLD disposition and need the timeout.
        const timespec interval{0, wait_ns};
        (void)pselect(0, nullptr, nullptr, nullptr, &interval, mask.previous_mask());
        wait_ns = std::min(wait_ns * 2, 10'000'000L);
    }
}

// capture a private child independently of interactive job tables. drain output
// while the child runs so pipe capacity cannot block completion; polling additionally
// supports progress, separate stderr, and interactive startup cancellation.
CommandOutput execute_with_stdout_capture_impl(const std::function<int()>& child_executor,
                                               bool suppress_stderr,
                                               const std::function<void()>& progress_callback,
                                               unsigned int progress_interval_ms,
                                               const std::function<bool()>& cancellation_callback,
                                               bool separate_stderr = false) {
    if (shell) {
        shell->mark_terminal_dirty();
    }
    CommandOutput result{"", -1, false};
    const auto report_failure = [&](const std::string& message) {
        if (!suppress_stderr) {
            print_error({ErrorType::RUNTIME_ERROR, "command substitution", message, {}});
        }
    };

    int pipefd[2];
    auto pipe_result = cjsh_filesystem::create_pipe_cloexec(pipefd);
    if (pipe_result.is_error()) {
        report_failure(pipe_result.error());
        return result;
    }
    int stderr_pipefd[2] = {-1, -1};
    if (separate_stderr && cjsh_filesystem::create_pipe_cloexec(stderr_pipefd).is_error()) {
        cjsh_filesystem::close_pipe(pipefd);
        return result;
    }

    flush_standard_streams_before_fork();

    // without job control, $(...) stays in the shell's group so a group SIGINT reaches it.
    const bool private_group = (shell && shell->monitor_groups_substitutions()) ||
                               static_cast<bool>(cancellation_callback);
    const pid_t parent_pid = getpid();
    pid_t pid = SignalHandler::fork_substitution_member();
    if (pid == -1) {
        report_failure("failed to fork process: " + std::string(std::strerror(errno)));
        cjsh_filesystem::close_pipe(pipefd);
        cjsh_filesystem::close_pipe(stderr_pipefd);
        return result;
    }

    if (pid == 0) {
        detail::g_capture_child = getpid();
        g_capture_parent = parent_pid;
        cjsh_filesystem::safe_close(pipefd[0]);
        cjsh_filesystem::safe_close(stderr_pipefd[0]);
        if (private_group) {
            (void)setpgid(0, 0);
        }
        if (shell) {
            // captured commands must keep descendants in this private group so
            // cancellation reaches them even in an interactive parent shell.
            shell->suspend_job_control();
        }

        // a closed stdout or stderr in the parent can make a pipe end use that number.
        auto dup_result = cjsh_filesystem::move_fd(pipefd[1], STDOUT_FILENO);
        if (dup_result.is_error()) {
            report_failure(dup_result.error());
            _exit(127);
        }

        if (separate_stderr) {
            auto stderr_dup_result = cjsh_filesystem::move_fd(stderr_pipefd[1], STDERR_FILENO);
            if (stderr_dup_result.is_error()) {
                _exit(127);
            }
        } else if (suppress_stderr) {
            auto devnull_result = cjsh_filesystem::safe_open("/dev/null", O_WRONLY);
            if (devnull_result.is_ok()) {
                (void)cjsh_filesystem::move_fd(devnull_result.value(), STDERR_FILENO);
            }
        }

        int exit_code = 0;
        try {
            exit_code = child_executor();
            if (shell) {
                exit_code = shell->run_exit_trap(exit_code);
            }
        } catch (...) {
            exit_child_after_exception();
        }
        read_command_flush_buffer();
        // A signal that ended the body is the status that the parent reads.
        if (const int signum = SignalHandler::termination_signal()) {
            SignalHandler::terminate_by_signal(signum);
        }
        _exit(exit_code);
    }

    // keep the executor and any descendants in a private process group so a
    // cancellation cannot leave grandchildren holding the capture pipe open.
    if (private_group) {
        (void)setpgid(pid, pid);
    }
    cjsh_filesystem::safe_close(pipefd[1]);
    cjsh_filesystem::safe_close(stderr_pipefd[1]);

    int status = 0;
    const bool startup_cancellable = config::interactive_mode && cjsh_env::startup_active() &&
                                     !SignalHandler::is_forked_child() &&
                                     !SignalHandler::executing_trap();
    if (!progress_callback && !startup_cancellable && !separate_stderr) {
        char buffer[4096];
        pollfd input{pipefd[0], POLLIN, 0};
        bool writers_closed = false;
        while (SignalHandler::pending_exit_signal() == 0) {
            if (!writers_closed) {
                const int ready = poll(&input, 1, 100);
                if (ready == 0 || (ready < 0 && errno == EINTR)) {
                    continue;
                }
                if (ready < 0) {
                    break;
                }
                writers_closed = (input.revents & POLLHUP) != 0;
            }
            const ssize_t bytes_read = read(pipefd[0], buffer, sizeof(buffer));
            if (bytes_read == 0) {
                break;
            }
            if (bytes_read > 0) {
                result.output.append(buffer, static_cast<size_t>(bytes_read));
            } else if (errno != EINTR || SignalHandler::pending_exit_signal() != 0) {
                break;
            }
        }
        cjsh_filesystem::safe_close(pipefd[0]);
        if (wait_for_substitution(pid, &status) == -1) {
            return result;
        }
    } else {
        const int interval_ms =
            progress_callback
                ? static_cast<int>(std::max(1U, std::min(progress_interval_ms, 60000U)))
                : 20;
        auto last_progress = std::chrono::steady_clock::now();
        const short events = POLLIN | POLLHUP | POLLERR;
        std::array<pollfd, 2> descriptors{{{pipefd[0], events, 0}, {stderr_pipefd[0], events, 0}}};
        bool child_exited = false;
        bool io_failed = false;
        bool cancellation_requested = false;
        bool termination_forwarded = false;

        // child exit and pipe EOF are separate events: descendants may still hold
        // writers open, and buffered output can remain after the direct child exits.
        while (descriptors[0].fd >= 0 || descriptors[1].fd >= 0 || !child_exited) {
            if (const int signum = SignalHandler::pending_exit_signal();
                signum && !termination_forwarded) {
                signal_substitutions({pid}, signum);
                termination_forwarded = true;
            }
            // Descendants can hold the pipes after the executor exits, so read Ctrl-C until then.
            if (((!child_exited || !cancellation_requested) && cancellation_callback &&
                 cancellation_callback()) ||
                (!cancellation_requested && startup_cancellable &&
                 SignalHandler::startup_interrupted())) {
                cancellation_requested = true;
                if (kill(-pid, SIGINT) < 0 && !child_exited) {
                    (void)kill(pid, SIGINT);
                }
            }
            // A descendant can ignore or miss the interrupt and keep the pipes open.
            // The direct child is not reaped yet, so its group ID is still reserved. Repeat the
            // signal until the pipes close, because one signal can miss a new process.
            if (cancellation_requested && child_exited && private_group) {
                (void)kill(-pid, SIGKILL);
            }

            int poll_result =
                poll(descriptors.data(), descriptors.size(), std::min(interval_ms, 100));
            if (poll_result < 0 && errno != EINTR) {
                io_failed = true;
                break;
            }
            for (size_t index = 0; index < descriptors.size() && poll_result > 0; ++index) {
                auto& descriptor = descriptors[index];
                if (descriptor.fd < 0) {
                    continue;
                }
                if ((descriptor.revents & POLLNVAL) != 0) {
                    io_failed = true;
                    break;
                }
                if ((descriptor.revents & events) == 0) {
                    continue;
                }
                char buffer[4096];
                ssize_t bytes_read = read(descriptor.fd, buffer, sizeof(buffer));
                if (bytes_read > 0) {
                    std::string& destination = index == 0 ? result.output : result.error_output;
                    destination.append(buffer, static_cast<size_t>(bytes_read));
                } else if (bytes_read == 0) {
                    cjsh_filesystem::safe_close(descriptor.fd);
                    descriptor.fd = -1;
                } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                    io_failed = true;
                    break;
                }
            }
            if (io_failed) {
                break;
            }

            if (!child_exited) {
                siginfo_t ended{};
                const int waited =
                    waitid(P_PID, static_cast<id_t>(pid), &ended, WEXITED | WNOHANG | WNOWAIT);
                if (waited == 0 && ended.si_pid == pid) {
                    child_exited = true;
                } else if (waited < 0 && errno != EINTR) {
                    io_failed = true;
                    break;
                }
            }

            auto now = std::chrono::steady_clock::now();
            if (!child_exited &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_progress)
                        .count() >= interval_ms) {
                if (!cancellation_requested && progress_callback) {
                    progress_callback();
                }
                last_progress = now;
            }
        }

        for (const auto& descriptor : descriptors) {
            cjsh_filesystem::safe_close(descriptor.fd);
        }
        if (wait_for_substitution(pid, &status) < 0) {
            io_failed = true;
        }
        if (io_failed) {
            return result;
        }
    }

    result.exit_code = extract_exit_code(status);
    result.success = (result.exit_code == 0);
    return result;
}

CommandOutput execute_args_for_output_impl(const std::vector<std::string>& args,
                                           const std::function<void()>& progress_callback,
                                           unsigned int progress_interval_ms,
                                           const std::function<bool()>& cancellation_callback = {},
                                           bool separate_stderr = false) {
    if (args.empty()) {
        return {"", -1, false};
    }

    std::string cached_exec_path = cjsh_filesystem::resolve_executable_for_execution(args[0]);
    return execute_with_stdout_capture_impl(
        [&]() -> int {
            const char* exec_override =
                cached_exec_path.empty() ? nullptr : cached_exec_path.c_str();
            exec_external_child(args, exec_override);
        },
        true, progress_callback, progress_interval_ms, cancellation_callback, separate_stderr);
}

}  // namespace

bool is_capture_child() {
    return detail::g_capture_child != 0 && getpid() == detail::g_capture_child;
}

void exit_if_capture_parent_gone() {
    if (is_capture_child() && getppid() != g_capture_parent) {
        _exit(128 + SIGHUP);
    }
}

int exception_exit_status() noexcept {
    if (SignalHandler::termination_signal() != 0) {
        return 128 + SignalHandler::termination_signal();
    }
    int status = config::is_posix_mode() ? 2 : 1;
    try {
        if (cjsh_env::exit_requested()) {
            const std::optional<int> code = cjsh_env::get_exit_code();
            if (code.has_value() && *code > 0 && *code < 256) {
                status = *code;
            }
        }
    } catch (...) {
    }
    return status;
}

void exit_child_after_exception() noexcept {
    const int status = exception_exit_status();
    try {
        (void)std::cout.flush();
        (void)std::cerr.flush();
        (void)std::clog.flush();
    } catch (...) {
    }
    (void)std::fflush(nullptr);
    read_command_flush_buffer();
    _exit(status);
}

pid_t wait_for_child(pid_t pid, int* status) {
    if (SignalHandler::in_substitution()) {
        return wait_for_substitution(pid, status);
    }
    ForegroundWait foreground_wait;
    for (;;) {
        const pid_t waited = SignalHandler::wait_for_foreground_child(pid, status, 0);
        if (waited >= 0) {
            ForegroundWait::child_finished(*status);
            return waited;
        }
        if (errno != EINTR || SignalHandler::pending_exit_signal() != 0) {
            return waited;
        }
    }
}

std::optional<CommandOutput> run_builtin_with_stdout_capture(const std::vector<std::string>& args) {
    Built_ins* builtins = shell ? shell->get_builtins() : nullptr;
    if (builtins == nullptr || args.empty()) {
        return std::nullopt;
    }
    int pipefd[2];
    if (cjsh_filesystem::create_pipe_cloexec(pipefd).is_error()) {
        return std::nullopt;
    }
    const int saved_stdout = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 10);
    if (saved_stdout < 0) {
        cjsh_filesystem::close_pipe(pipefd);
        return std::nullopt;
    }
    flush_standard_streams_before_fork();
    if (dup2(pipefd[1], STDOUT_FILENO) < 0) {
        cjsh_filesystem::safe_close(saved_stdout);
        cjsh_filesystem::close_pipe(pipefd);
        return std::nullopt;
    }
    cjsh_filesystem::safe_close(pipefd[1]);

    const auto restore_stdout = [&] {
        flush_standard_streams_before_fork();
        (void)dup2(saved_stdout, STDOUT_FILENO);
        cjsh_filesystem::safe_close(saved_stdout);
    };
    int status = 1;
    try {
        status = builtins->builtin_command(args);
    } catch (...) {
        restore_stdout();
        cjsh_filesystem::safe_close(pipefd[0]);
        throw;
    }
    restore_stdout();

    // every write end is closed now, so the read ends at end of file.
    CommandOutput result{"", status, true, ""};
    char buffer[4096];
    for (;;) {
        const ssize_t bytes_read = read(pipefd[0], buffer, sizeof(buffer));
        if (bytes_read > 0) {
            result.output.append(buffer, static_cast<size_t>(bytes_read));
        } else if (bytes_read == 0 || errno != EINTR) {
            break;
        }
    }
    cjsh_filesystem::safe_close(pipefd[0]);
    return result;
}

std::optional<CommandOutput> spawn_external_with_stdout_capture(
    const std::vector<std::string>& args, const std::string& exec_path,
    const std::vector<CommandRedirection>& redirections) {
#if defined(__APPLE__) || defined(__linux__)
    if (args.empty() || exec_path.empty() || SignalHandler::owns_substitution_group()) {
        return std::nullopt;
    }
    const bool startup_cancellable = config::interactive_mode && cjsh_env::startup_active() &&
                                     !SignalHandler::is_forked_child() &&
                                     !SignalHandler::executing_trap();
    if (startup_cancellable) {
        return std::nullopt;
    }

    int pipefd[2];
    if (cjsh_filesystem::create_pipe_cloexec(pipefd).is_error()) {
        return std::nullopt;
    }
    // Keep capture pipe ends above stdio slots so redirections cannot collide with them.
    for (int& fd : pipefd) {
        if (fd <= STDERR_FILENO) {
            const int moved = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (moved < 0) {
                cjsh_filesystem::close_pipe(pipefd);
                return std::nullopt;
            }
            cjsh_filesystem::safe_close(fd);
            fd = moved;
        }
    }

    const std::vector<std::array<int, 2>> forbidden_pipes{{{pipefd[0], pipefd[1]}}};
    const bool private_group = shell && shell->monitor_groups_substitutions();
    const pid_t pid = exec_internal::spawn_external_command_with_actions(
        args, exec_path, -1, pipefd[1], redirections, &forbidden_pipes, private_group);
    cjsh_filesystem::safe_close(pipefd[1]);
    if (pid < 0) {
        cjsh_filesystem::safe_close(pipefd[0]);
        return std::nullopt;
    }

    if (shell) {
        shell->mark_terminal_dirty();
    }

    CommandOutput result{"", -1, false, ""};
    char buffer[4096];
    pollfd input{pipefd[0], POLLIN, 0};
    bool writers_closed = false;
    while (SignalHandler::pending_exit_signal() == 0) {
        if (!writers_closed) {
            const int ready = poll(&input, 1, 100);
            if (ready == 0 || (ready < 0 && errno == EINTR)) {
                continue;
            }
            if (ready < 0) {
                break;
            }
            writers_closed = (input.revents & POLLHUP) != 0;
        }
        const ssize_t bytes_read = read(pipefd[0], buffer, sizeof(buffer));
        if (bytes_read == 0) {
            break;
        }
        if (bytes_read > 0) {
            result.output.append(buffer, static_cast<size_t>(bytes_read));
        } else if (errno != EINTR || SignalHandler::pending_exit_signal() != 0) {
            break;
        }
    }
    cjsh_filesystem::safe_close(pipefd[0]);

    int status = 0;
    if (wait_for_substitution(pid, &status, private_group) == -1) {
        return result;
    }
    result.exit_code = extract_exit_code(status);
    result.success = (result.exit_code == 0);
    return result;
#else
    (void)args;
    (void)exec_path;
    (void)redirections;
    return std::nullopt;
#endif
}

CommandOutput execute_with_stdout_capture(const std::function<int()>& child_executor,
                                          bool suppress_stderr) {
    if (!child_executor) {
        return {"", -1, false};
    }
    return execute_with_stdout_capture_impl(
        [&] {
            if (shell) {
                SignalHandler::prepare_substitution_child();
            }
            return child_executor();
        },
        suppress_stderr, {}, 0, {});
}

CommandOutput execute_command_vector_for_output_with_progress(
    const std::vector<std::string>& args, const std::function<void()>& progress_callback,
    unsigned int progress_interval_ms, const std::function<bool()>& cancellation_callback) {
    return execute_args_for_output_impl(args, progress_callback, progress_interval_ms,
                                        cancellation_callback, true);
}

std::vector<std::string> environment_snapshot() {
    std::vector<std::string> result;
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        result.emplace_back(*entry);
    }
    return result;
}

SpawnedOutput spawn_output_reader(const std::vector<std::string>& args,
                                  const std::vector<std::string>& environment,
                                  bool separate_process_group) {
    if (args.empty() || args.front().empty()) {
        return {};
    }
    std::string program = args.front();
    if (program.find('/') == std::string::npos) {
        std::string path_value = "/usr/bin:/bin";
        for (const auto& entry : environment) {
            if (entry.rfind("PATH=", 0) == 0) {
                path_value = entry.substr(5);
                break;
            }
        }
        program.clear();
        for (size_t start = 0; start <= path_value.size();) {
            size_t end = path_value.find(':', start);
            if (end == std::string::npos) {
                end = path_value.size();
            }
            const std::string directory =
                end == start ? std::string(".") : path_value.substr(start, end - start);
            const std::string candidate = directory + "/" + args.front();
            if (access(candidate.c_str(), X_OK) == 0) {
                program = candidate;
                break;
            }
            start = end + 1;
        }
        if (program.empty()) {
            return {};
        }
    }

    int pipefd[2];
    if (cjsh_filesystem::create_pipe_cloexec(pipefd).is_error()) {
        return {};
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& arg : args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    std::vector<char*> envp;
    envp.reserve(environment.size() + 1);
    for (const auto& entry : environment) {
        envp.push_back(const_cast<char*>(entry.c_str()));
    }
    envp.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    (void)posix_spawn_file_actions_init(&actions);
    (void)posix_spawnattr_init(&attributes);
    (void)posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
    (void)posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    (void)posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    // the calling thread may block signals and the shell may ignore some. reset both.
    sigset_t no_signals;
    sigset_t all_signals;
    (void)sigemptyset(&no_signals);
    (void)sigfillset(&all_signals);
    (void)posix_spawnattr_setsigmask(&attributes, &no_signals);
    (void)posix_spawnattr_setsigdefault(&attributes, &all_signals);
    const short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    if (separate_process_group) {
        (void)posix_spawnattr_setpgroup(&attributes, 0);
    }
    (void)posix_spawnattr_setflags(&attributes,
                                   separate_process_group ? flags | POSIX_SPAWN_SETPGROUP : flags);
    pid_t pid = -1;
    const int spawn_error =
        posix_spawn(&pid, program.c_str(), &actions, &attributes, argv.data(), envp.data());
    (void)posix_spawn_file_actions_destroy(&actions);
    (void)posix_spawnattr_destroy(&attributes);
    cjsh_filesystem::safe_close(pipefd[1]);
    if (spawn_error != 0) {
        cjsh_filesystem::safe_close(pipefd[0]);
        return {};
    }

    return {pid, pipefd[0]};
}

CommandOutput capture_spawned_output(const std::vector<std::string>& args,
                                     const std::vector<std::string>& environment) {
    CommandOutput result{{}, -1, false, {}};
    const auto child = spawn_output_reader(args, environment, false);
    if (child.pid < 0) {
        return result;
    }
    char buffer[4096];
    for (;;) {
        const ssize_t count = read(child.fd, buffer, sizeof(buffer));
        if (count > 0) {
            result.output.append(buffer, static_cast<size_t>(count));
        } else if (count == 0 || errno != EINTR) {
            break;
        }
    }
    cjsh_filesystem::safe_close(child.fd);
    int status = 0;
    pid_t waited = -1;
    do {
        waited = waitpid(child.pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited == child.pid) {
        result.exit_code = extract_exit_code(status);
        result.success = result.exit_code == 0;
    }
    return result;
}

}  // namespace exec_utils
