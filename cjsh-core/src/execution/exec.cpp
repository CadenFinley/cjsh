/*
  exec.cpp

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
#if defined(__GLIBC__)
#include <stdio_ext.h>
#endif
#if defined(__APPLE__)
#include <sys/spawn.h>  // POSIX_SPAWN_* flags on macOS
#endif
#include <paths.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sysexits.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "builtin.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "exec_internal.h"
#include "interpreter.h"
#include "job_control.h"
#include "parser.h"
#include "read_command.h"
#include "script_dispatch.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "suggestion_utils.h"
#include "trap_command.h"
#include "wait_status_utils.h"

// execute prepared commands and pipelines in the appropriate process context.
// this layer owns launch-time descriptors, child setup, and redirection scopes.
// exec_capture.cpp owns output capture. exec_jobs.cpp owns foreground waiting and
// execution-side job transitions after launch. parser expansion must not be
// repeated from display text.

#if !defined(__GLIBC__) || !defined(_GNU_SOURCE)
extern "C" char** environ;
#endif

using exec_internal::exec_external_child;
using exec_internal::extract_exit_code;
using exec_internal::flush_standard_streams_before_fork;
using exec_internal::signal_substitutions;

namespace {

// Copy FD with close-on-exec to the highest free descriptor below 256, as bash does.
// A command can then open any lower descriptor, such as with exec 4<file, without
// replacing the copy.
int save_fd_high(int fd) {
    int top = 256;
    struct rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < static_cast<rlim_t>(top)) {
        top = static_cast<int>(limit.rlim_cur);
    }
    for (int candidate = top - 1; candidate >= 10; --candidate) {
        if (fcntl(candidate, F_GETFD) == -1 && errno == EBADF) {
            const int copy = fcntl(fd, F_DUPFD_CLOEXEC, candidate);
            if (copy != -1) {
                return copy;
            }
            break;
        }
    }
    return fcntl(fd, F_DUPFD_CLOEXEC, 10);
}

// Flush the C++ and C standard streams. When a write failed, as to a closed stdout,
// drop the unwritten bytes and clear the error state, so later output still works.
// Return the errno of the failure, or 0.
int flush_output_streams() {
    int error = 0;
    (void)std::cout.flush();
    (void)std::cerr.flush();
    (void)std::clog.flush();
    for (FILE* stream : {stdout, stderr}) {
        errno = 0;
        if (fflush(stream) != 0 || ferror(stream) != 0) {
            if (error == 0) {
                error = errno != 0 ? errno : EIO;
            }
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
            (void)fpurge(stream);
#elif defined(__GLIBC__)
            __fpurge(stream);
#endif
            clearerr(stream);
        }
    }
    for (std::ostream* stream : {&std::cout, &std::cerr, &std::clog}) {
        if (stream->fail()) {
            if (error == 0) {
                error = EIO;
            }
            stream->clear();
        }
    }
    return error;
}

// Report a failed write of a command's output and return the command's final status.
int report_write_error(const std::string& command_name, int write_error, int status) {
    if (write_error == 0) {
        return status;
    }
    print_error({ErrorType::RUNTIME_ERROR,
                 command_name,
                 std::string("write error: ") + std::strerror(write_error),
                 {}});
    return status == 0 ? EXIT_FAILURE : status;
}

// True when stdout holds no unwritten byte and no error. The check takes no stream lock,
// because it runs after each builtin.
bool stdout_is_clean() {
#if defined(__APPLE__)
    return stdout->_p == stdout->_bf._base && ferror_unlocked(stdout) == 0;
#elif defined(__GLIBC__)
    return __fpending(stdout) == 0 && ferror_unlocked(stdout) == 0;
#else
    return false;
#endif
}

pid_t fork_command_child(bool background = false) {
    // a signal can arrive before fork finishes restoring the child's runtime.
    // keep it pending until reset_child_signals installs the command's defaults;
    // inherited handlers (including raise on macOS) are not safe in that window.
    sigset_t blocked_signals{};
    sigset_t previous_mask{};
    sigfillset(&blocked_signals);
    if (sigprocmask(SIG_BLOCK, &blocked_signals, &previous_mask) < 0) {
        return -1;
    }

    const pid_t pid = SignalHandler::fork_substitution_member(background);
    const int fork_errno = errno;
    if (pid != 0) {
        (void)sigprocmask(SIG_SETMASK, &previous_mask, nullptr);
    }
    errno = fork_errno;
    return pid;
}

#if defined(__APPLE__) || defined(__linux__)
pid_t spawn_external_command(const std::vector<std::string>& args, const std::string& path) {
    return exec_internal::spawn_external_command_with_actions(args, path, -1, -1, {});
}
#endif

bool can_tail_exec_external(bool monitor_mode, const std::string& cached_exec_path,
                            const std::vector<std::pair<std::string, std::string>>& env_assignments,
                            bool has_output_pty, bool has_proc_subs) {
    if (monitor_mode || config::interactive_mode || config::force_interactive ||
        cached_exec_path.empty() || has_output_pty || has_proc_subs ||
        SignalHandler::owns_substitution_group() ||
        SignalHandler::has_pending_termination_signal() ||
        (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) ||
        shell == nullptr || shell->has_active_exit_handlers() ||
        trap_manager_has_active_err_trap()) {
        return false;
    }
    return std::all_of(env_assignments.begin(), env_assignments.end(),
                       [](const auto& assignment) { return assignment.first != "PATH"; });
}

bool is_simple_echo_option(std::string_view option) {
    if (option.size() <= 1 || option[0] != '-') {
        return false;
    }
    for (size_t i = 1; i < option.size(); ++i) {
        const char flag = option[i];
        if (flag != 'n' && flag != 'e' && flag != 'E') {
            return false;
        }
    }
    return true;
}

bool try_format_inline_pipeline_echo(const std::vector<std::string>& args, std::string& payload) {
    constexpr size_t kMaxInlinePipeBytes = 4096;
    if (args.empty() || args[0] != "echo") {
        return false;
    }
    static const std::string kPosixlyCorrect = "POSIXLY_CORRECT";
    if (cjsh_env::shell_variable_is_set(kPosixlyCorrect)) {
        return false;
    }
    if (args.size() == 2 && (args[1] == "--help" || args[1] == "-h")) {
        return false;
    }

    bool append_newline = true;
    bool interpret_escapes = false;
    size_t arg_idx = 1;
    while (arg_idx < args.size() && is_simple_echo_option(args[arg_idx])) {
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
    if (interpret_escapes) {
        return false;
    }

    size_t total = append_newline ? 1 : 0;
    for (size_t i = arg_idx; i < args.size(); ++i) {
        if (i > arg_idx) {
            ++total;
        }
        total += args[i].size();
        if (total > kMaxInlinePipeBytes) {
            return false;
        }
    }

    payload.clear();
    payload.reserve(total);
    for (size_t i = arg_idx; i < args.size(); ++i) {
        if (i > arg_idx) {
            payload.push_back(' ');
        }
        payload.append(args[i]);
    }
    if (append_newline) {
        payload.push_back('\n');
    }
    return true;
}

bool try_write_inline_pipe_stage(int write_fd, std::string_view payload) {
    if (write_fd < 0) {
        return false;
    }
    if (payload.empty()) {
        return true;
    }
    const int original_flags = fcntl(write_fd, F_GETFL);
    if (original_flags < 0 || fcntl(write_fd, F_SETFL, original_flags | O_NONBLOCK) < 0) {
        return false;
    }
    size_t written = 0;
    bool ok = true;
    while (written < payload.size()) {
        const ssize_t count = write(write_fd, payload.data() + written, payload.size() - written);
        if (count > 0) {
            written += static_cast<size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        ok = false;
        break;
    }
    if (!ok) {
        (void)fcntl(write_fd, F_SETFL, original_flags);
        if (written == 0) {
            return false;
        }
        // Finish writing remaining bytes if part of the payload already entered the pipe.
        return cjsh_filesystem::write_all(write_fd, payload.substr(written)).is_ok();
    }
    return true;
}

int set_process_group(pid_t pid, pid_t pgid) {
    // parent and child both establish the job's group. on macOS their concurrent
    // calls can report EPERM before or after the requested group is in place, so
    // check the group and try once more before reporting the failure.
    const pid_t target_pgid = pgid == 0 ? (pid == 0 ? getpid() : pid) : pgid;
    for (int attempt = 0;; ++attempt) {
        if (setpgid(pid, pgid) == 0) {
            return 0;
        }
        const int saved_errno = errno;
        if (saved_errno == EPERM && getpgid(pid) == target_pgid) {
            return 0;
        }
        if (saved_errno != EPERM || attempt > 0) {
            errno = saved_errno;
            return -1;
        }
    }
}

std::string join_arguments(const std::vector<std::string>& args) {
    return string_utils::join_strings(args, " ");
}

struct PtyPair {
    int master_fd{-1};
    int slave_fd{-1};
};

// preserve terminal-like output for silent auto-background jobs without giving
// the relay a controlling terminal. copy presentation settings when available.
std::optional<PtyPair> create_output_pty(int terminal_fd) {
    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    if (master_fd < 0) {
        return std::nullopt;
    }
    if (grantpt(master_fd) < 0 || unlockpt(master_fd) < 0) {
        cjsh_filesystem::safe_close(master_fd);
        return std::nullopt;
    }
    char* slave_name = ptsname(master_fd);
    if (slave_name == nullptr) {
        cjsh_filesystem::safe_close(master_fd);
        return std::nullopt;
    }

    int slave_fd = open(slave_name, O_RDWR | O_NOCTTY);
    if (slave_fd < 0) {
        cjsh_filesystem::safe_close(master_fd);
        return std::nullopt;
    }

    struct termios term_state{};
    if (tcgetattr(terminal_fd, &term_state) == 0) {
        (void)tcsetattr(slave_fd, TCSANOW, &term_state);
    }

    struct winsize ws{};
    if (ioctl(terminal_fd, TIOCGWINSZ, &ws) == 0) {
        (void)ioctl(slave_fd, TIOCSWINSZ, &ws);
    }

    (void)cjsh_filesystem::set_close_on_exec(master_fd);

    return PtyPair{master_fd, slave_fd};
}

// the detached worker owns the pty master until EOF/error. keep draining even
// when forwarding is disabled so a silenced background child cannot fill the pty;
// discarded output is not buffered for a later foreground transition.
std::shared_ptr<OutputRelayState> start_output_relay(int master_fd, bool forward) {
    try {
        auto relay = std::make_shared<OutputRelayState>();
        relay->master_fd = master_fd;
        relay->forward.store(forward);
        std::thread t = with_signals_blocked([&] {
            return std::thread([relay] {
                char buffer[4096];
                while (true) {
                    ssize_t bytes_read = read(relay->master_fd, buffer, sizeof(buffer));
                    if (bytes_read == 0) {
                        break;
                    }
                    if (bytes_read < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        break;
                    }
                    if (relay->forward.load()) {
                        (void)cjsh_filesystem::write_all(
                            STDOUT_FILENO,
                            std::string_view(buffer, static_cast<size_t>(bytes_read)));
                    }
                }
                cjsh_filesystem::safe_close(relay->master_fd);
            });
        });
        t.detach();
        return relay;
    } catch (...) {
        cjsh_filesystem::safe_close(master_fd);
        throw;
    }
}

struct CommandExecutionPlan {
    bool is_builtin{false};
    std::string cached_exec_path;
};

int execute_builtin_or_special_command(const std::vector<std::string>& cmd_args) {
    Built_ins* builtins = shell ? shell->get_builtins() : nullptr;
    if (builtins != nullptr) {
        return builtins->builtin_or_runtime_command(cmd_args);
    }

    return 1;
}

bool is_builtin_or_special_command(const std::vector<std::string>& cmd_args) {
    if (cmd_args.empty() || !shell) {
        return false;
    }

    Built_ins* builtins = shell->get_builtins();
    return builtins != nullptr && (builtins->is_builtin_or_runtime_command(cmd_args[0]) != 0);
}

std::optional<std::string_view> find_path_assignment_override(
    const std::vector<std::pair<std::string, std::string>>& env_assignments) {
    std::optional<std::string_view> override_path;
    for (const auto& [name, value] : env_assignments) {
        if (name == "PATH") {
            override_path = value;
        }
    }
    return override_path;
}

CommandExecutionPlan resolve_command_exec_plan(
    const std::vector<std::string>& cmd_args, std::optional<bool> known_builtin = std::nullopt,
    bool default_path = false, std::optional<std::string_view> path_override = std::nullopt) {
    CommandExecutionPlan plan;
    plan.is_builtin = known_builtin ? *known_builtin : is_builtin_or_special_command(cmd_args);

    if (!cmd_args.empty() && !plan.is_builtin) {
        if (default_path) {
            plan.cached_exec_path = cjsh_filesystem::find_executable_in_default_path(cmd_args[0]);
        } else if (path_override.has_value()) {
            plan.cached_exec_path =
                cjsh_filesystem::find_executable_in_path_string(cmd_args[0], *path_override);
        } else {
            plan.cached_exec_path = cjsh_filesystem::resolve_executable_for_execution(cmd_args[0]);
        }
    }

    return plan;
}

// The redirections of the command stay in effect for the EXIT trap of the child, as in Bash.
// A copy of the replaced descriptors would keep a pipe of the parent open while the child runs.
[[noreturn]] void finish_shell_child(int status) {
    if (cjsh_env::exit_requested()) {
        status = read_exit_code_or(status);
    }
    if (shell && trap_manager_has_active_exit_trap_for_current_pid()) {
        status = shell->run_exit_trap(status);
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    read_command_flush_buffer();
    _exit(status);
}

[[noreturn]] void exec_builtin_or_external_child(const std::vector<std::string>& cmd_args,
                                                 bool is_builtin,
                                                 const std::string& cached_exec_path) {
    if (is_builtin) {
        int exit_code = 0;
        try {
            exit_code = execute_builtin_or_special_command(cmd_args);
        } catch (...) {
            exec_utils::exit_child_after_exception();
        }
        finish_shell_child(exit_code);
    }

    const char* exec_override = cached_exec_path.empty() ? nullptr : cached_exec_path.c_str();
    exec_external_child(cmd_args, exec_override);
}

void attach_output_relay_to_job(Job& job, const std::optional<PtyPair>& output_pty,
                                std::shared_ptr<OutputRelayState>& output_relay) {
    if (!output_pty.has_value()) {
        return;
    }

    cjsh_filesystem::safe_close(output_pty->slave_fd);
    output_relay = start_output_relay(output_pty->master_fd, !job.background);
    job.output_relay = output_relay;
}

bool command_has_stdout_redirection(const Command& cmd) {
    return cmd.redirects_fd(STDOUT_FILENO);
}

bool command_has_stderr_redirection(const Command& cmd) {
    return cmd.redirects_fd(STDERR_FILENO);
}

void apply_assignments_to_shell_env(
    const std::vector<std::pair<std::string, std::string>>& assignments) {
    if (!shell || assignments.empty()) {
        return;
    }

    auto& env_vars = cjsh_env::env_vars();
    for (const auto& env : assignments) {
        env_vars[env.first] = env.second;
        cjsh_env::mirror_set_to_process_env(env.first, env.second);
        if (env.first == "PATH") {
            cjsh_filesystem::reset_path_hash();
        }
    }
}

std::shared_ptr<Job> make_single_process_job(pid_t pid, const std::string& command, bool background,
                                             bool auto_background_on_stop,
                                             bool auto_background_on_stop_silent,
                                             bool process_group = true) {
    auto job =
        std::make_shared<Job>(0, pid, std::vector<pid_t>{pid}, command, background, process_group);
    job->auto_background_on_stop = auto_background_on_stop;
    job->auto_background_on_stop_silent = auto_background_on_stop_silent;
    return job;
}

// a background command word runs as a one-stage job on the general fork path. that
// path applies redirections in the child and also runs functions and builtins there.
bool is_background_command_job(const Command& cmd) {
    std::vector<std::pair<std::string, std::string>> assignments;
    return cmd.background && (cmd.tree_action || cmd.prepare_in_child ||
                              cmd.collect_env_assignments(assignments) < cmd.args.size());
}

std::string job_display_text(const Command& cmd) {
    if (!cmd.job_text.empty()) {
        return cmd.job_text;
    }
    return cmd.tree_action || cmd.prepare_in_child ? cmd.original_text : join_arguments(cmd.args);
}

bool prints_job_notices() {
    return config::interactive_mode || config::force_interactive;
}

struct RunningSubstitution {
    pid_t pid{-1};
    bool is_input{false};  // true for <( ), false for >( )
    bool is_argument{false};
    int descriptor{-1};  // the end of the pipe that the command uses, or -1 with a FIFO
    std::string fifo_path;
    int readiness_read_fd{-1};
};

struct ProcessSubstitutionResources {
    std::string directory_path;
    std::vector<RunningSubstitution> children;

    // Only the command itself may inherit the descriptors of its arguments.
    void pass_argument_descriptors() const {
        for (const auto& child : children) {
            if (child.is_argument && child.descriptor >= 0) {
                (void)fcntl(child.descriptor, F_SETFD, 0);
            }
        }
    }

    void close_descriptors(bool keep_arguments = false) {
        for (auto& child : children) {
            if (!keep_arguments || !child.is_argument) {
                cjsh_filesystem::safe_close(std::exchange(child.descriptor, -1));
            }
        }
    }
};

bool open_pipeline_pipe(std::array<int, 2>& ends) {
    if (pipe(ends.data()) == -1) {
        return false;
    }
    // Closing the original pipe ends must leave the stage's standard descriptors intact.
    // Mark pipe ends close-on-exec so posix_spawn stages inherit only dup2 targets.
    for (int& fd : ends) {
        if (fd <= STDERR_FILENO) {
            const int moved = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (moved == -1) {
                return false;
            }
            cjsh_filesystem::safe_close(std::exchange(fd, moved));
        } else if (cjsh_filesystem::set_close_on_exec(fd).is_error()) {
            return false;
        }
    }
    return true;
}

struct PipelineDescriptors {
    const std::vector<std::array<int, 2>>& pipes;
    const std::array<int, 2>& launch_barrier;
    const std::optional<PtyPair>& output_pty;

    void close_pipes() const {
        for (const auto& ends : pipes) {
            cjsh_filesystem::safe_close(ends[0]);
            cjsh_filesystem::safe_close(ends[1]);
        }
    }
};

void cleanup_process_substitutions(ProcessSubstitutionResources& resources,
                                   bool terminate_children = false);

// isolate named FIFOs in a private directory rather than predictable shared paths.
// callers remove the directory only after substitution children have been handled.
std::string create_process_substitution_directory() {
    const char* configured_temp_dir = std::getenv("TMPDIR");
    std::string temp_dir = configured_temp_dir != nullptr && configured_temp_dir[0] != '\0'
                               ? configured_temp_dir
                               : "/tmp";
    while (temp_dir.size() > 1 && temp_dir.back() == '/') {
        temp_dir.pop_back();
    }

    std::string directory_template = temp_dir + "/cjsh_procsub_XXXXXX";
    std::vector<char> directory_buffer(directory_template.begin(), directory_template.end());
    directory_buffer.push_back('\0');

    char* created_directory = mkdtemp(directory_buffer.data());
    if (created_directory == nullptr) {
        throw std::runtime_error("cjsh: failed to create private process substitution directory: " +
                                 std::string(strerror(errno)));
    }

    if (chmod(created_directory, S_IRWXU) == -1) {
        int saved_errno = errno;
        (void)rmdir(created_directory);
        throw std::runtime_error("cjsh: failed to secure process substitution directory: " +
                                 std::string(strerror(saved_errno)));
    }

    return created_directory;
}

[[noreturn]] void child_exit_with_error(ErrorType type, const std::string& command,
                                        const std::string& message) {
    ErrorInfo info{type, ErrorSeverity::ERROR, command, message, {}};
    print_error(info);
    _exit(EXIT_FAILURE);
}

std::array<int, 2> make_launch_barrier(bool foreground_job_control, int shell_terminal) {
    std::array<int, 2> barrier{-1, -1};
    if (foreground_job_control && isatty(shell_terminal) != 0) {
        (void)pipe(barrier.data());
    }
    return barrier;
}

// POSIX: without job control, an asynchronous list ignores SIGINT and SIGQUIT.
void ignore_interrupts_in_async_list() {
    // Record the dispositions so that the commands in the list also ignore these signals.
    SignalHandler::ignore_signal(SIGINT);
    SignalHandler::ignore_signal(SIGQUIT);
}

void wait_for_launch_and_reset_signals(const std::array<int, 2>& barrier) {
    if (barrier[0] >= 0) {
        (void)close(barrier[1]);
        char ready = 0;
        while (read(barrier[0], &ready, 1) < 0 && errno == EINTR) {
        }
        (void)close(barrier[0]);
    }
    reset_child_signals();
}

void close_output_pty(const std::optional<PtyPair>& output_pty) {
    if (output_pty.has_value()) {
        cjsh_filesystem::safe_close(output_pty->master_fd);
        cjsh_filesystem::safe_close(output_pty->slave_fd);
    }
}

void prepare_single_command_child(bool monitor_mode, const std::array<int, 2>& launch_barrier,
                                  const std::optional<PtyPair>& output_pty,
                                  std::string_view command_name) {
    const pid_t child_pid = getpid();
    if (monitor_mode && set_process_group(child_pid, child_pid) < 0) {
        child_exit_with_error(
            ErrorType::RUNTIME_ERROR, std::string(command_name),
            std::string("setpgid: failed to set process group ID in child: ") + strerror(errno));
    }

    wait_for_launch_and_reset_signals(launch_barrier);

    if (output_pty.has_value()) {
        if (dup2(output_pty->slave_fd, STDOUT_FILENO) == -1) {
            child_exit_with_error(
                ErrorType::RUNTIME_ERROR, std::string(command_name),
                std::string("dup2: failed to attach output relay stdout: ") + strerror(errno));
        }
        if (dup2(output_pty->slave_fd, STDERR_FILENO) == -1) {
            child_exit_with_error(
                ErrorType::RUNTIME_ERROR, std::string(command_name),
                std::string("dup2: failed to attach output relay stderr: ") + strerror(errno));
        }
        close_output_pty(output_pty);
    }
}

std::atomic<int> g_command_not_found_handler_depth{0};

bool special_handlers_enabled() {
    return !config::minimal_mode && !config::secure_mode && !config::is_posix_mode();
}

std::vector<std::string> build_command_not_found_suggestions(const std::string& command_name) {
    return suggestion_utils::generate_command_suggestions_if_enabled(command_name);
}

bool handler_defers_to_default_command_not_found_output(
    const std::optional<int>& handler_exit_code) {
    return handler_exit_code.has_value() &&
           handler_exit_code.value() == ShellScriptInterpreter::exit_command_not_found;
}

// native command-not-found hooks may themselves launch missing commands. guard
// recursive invocation and retain depth for suppressing helper-job notifications.
std::optional<int> maybe_invoke_command_not_found_handler(const std::vector<std::string>& args) {
    if (!special_handlers_enabled() || args.empty() || !shell) {
        return std::nullopt;
    }

    ShellScriptInterpreter* interpreter = shell->get_interpreter();
    if (interpreter == nullptr || !interpreter->has_function("command_not_found_handler")) {
        return std::nullopt;
    }

    static thread_local bool handler_active = false;
    if (handler_active) {
        return std::nullopt;
    }

    std::vector<std::string> handler_args;
    handler_args.reserve(args.size() + 1);
    (void)handler_args.emplace_back("command_not_found_handler");
    (void)handler_args.insert(handler_args.end(), args.begin(), args.end());

    handler_active = true;
    (void)g_command_not_found_handler_depth.fetch_add(1, std::memory_order_relaxed);
    int handler_exit_code = ShellScriptInterpreter::exit_command_not_found;
    try {
        handler_exit_code = interpreter->invoke_function(handler_args);
    } catch (...) {
        (void)g_command_not_found_handler_depth.fetch_sub(1, std::memory_order_relaxed);
        handler_active = false;
        return std::nullopt;
    }

    (void)g_command_not_found_handler_depth.fetch_sub(1, std::memory_order_relaxed);
    handler_active = false;
    return handler_exit_code;
}

bool should_try_command_not_found_handler(const std::vector<std::string>& args, bool is_builtin,
                                          const std::string& cached_exec_path) {
    if (!special_handlers_enabled() || args.empty() || is_builtin || !cached_exec_path.empty()) {
        return false;
    }

    return args[0].find('/') == std::string::npos;
}

// True when a directory of PATH holds NAME as a file that is not a directory. Without PATH,
// execvp searches the default path.
bool path_holds_file(const std::string& name) {
    const char* path = getenv("PATH");
    std::string_view rest = path != nullptr ? path : _PATH_DEFPATH;
    for (;;) {
        const size_t colon = rest.find(':');
        const std::string_view directory = rest.substr(0, colon);
        const std::string candidate =
            directory.empty() ? name : std::string(directory).append("/").append(name);
        struct stat info{};
        if (stat(candidate.c_str(), &info) == 0 && !S_ISDIR(info.st_mode)) {
            return true;
        }
        if (colon == std::string_view::npos) {
            return false;
        }
        rest.remove_prefix(colon + 1);
    }
}

// classify exec failure in the child using errno captured before diagnostics.
// explicit missing paths are file errors; bare names may use the native handler.
// all paths terminate here instead of returning into parent-side launch logic.
[[noreturn]] void report_exec_failure(const std::vector<std::string>& args, int saved_errno) {
    const std::string command_name = args.empty() ? std::string{} : args[0];

    // A directory of PATH with the name of the command is not a command. The search gives
    // "not found" for it, as in dash, Bash, and yash.
    if ((saved_errno == EACCES || saved_errno == EISDIR) &&
        command_name.find('/') == std::string::npos && !path_holds_file(command_name)) {
        saved_errno = ENOENT;
    }

    if (saved_errno == ENOENT) {
        const bool has_explicit_path = command_name.find('/') != std::string::npos;
        if (has_explicit_path) {
            const char* err_detail = strerror(saved_errno);
            std::string message_detail = err_detail ? err_detail : "no such file or directory";
            print_error({ErrorType::FILE_NOT_FOUND,
                         ErrorSeverity::ERROR,
                         command_name,
                         message_detail,
                         {"try checking the file path or creating the file."}});
            _exit(ShellScriptInterpreter::exit_command_not_found);
        }

        std::vector<std::string> suggestions;
        suggestions = build_command_not_found_suggestions(command_name);

        auto handler_exit_code = maybe_invoke_command_not_found_handler(args);
        if (handler_exit_code.has_value() &&
            !handler_defers_to_default_command_not_found_output(handler_exit_code)) {
            _exit(handler_exit_code.value());
        }

        print_error(
            {ErrorType::COMMAND_NOT_FOUND, ErrorSeverity::ERROR, command_name, "", suggestions});
        _exit(ShellScriptInterpreter::exit_command_not_found);
    }

    const bool permission_error = (saved_errno == EACCES || saved_errno == EISDIR);
    const bool exec_format_error = (saved_errno == ENOEXEC);
    const int exit_code = (permission_error || exec_format_error) ? 126 : 127;

    std::string detail = permission_error    ? "permission denied"
                         : exec_format_error ? "exec format error"
                                             : "execution failed";

    std::string message_detail;
    if (exec_format_error) {
        message_detail = "exec format error";
    } else if (!permission_error) {
        message_detail = detail;
        if (saved_errno != 0) {
            message_detail += ": ";
            message_detail += strerror(saved_errno);
        }
    }

    ErrorType error_type = permission_error    ? ErrorType::PERMISSION_DENIED
                           : exec_format_error ? ErrorType::UNKNOWN_ERROR
                                               : ErrorType::RUNTIME_ERROR;

    std::vector<std::string> suggestions;
    if (config::error_suggestions_enabled && !message_detail.empty()) {
        suggestions.push_back("Detail: " + message_detail);
    }

    print_error({error_type, ErrorSeverity::ERROR, command_name, message_detail, suggestions});
    _exit(exit_code);
}

bool strip_temporary_env_assignments(
    Command& cmd, size_t cmd_start_idx, size_t original_arg_count,
    const std::vector<std::pair<std::string, std::string>>& assignments) {
    const bool has_temporary_env = cmd_start_idx > 0 && cmd_start_idx < original_arg_count;
    if (has_temporary_env) {
        auto erase_end = cmd.args.begin() +
                         static_cast<std::vector<std::string>::difference_type>(cmd_start_idx);
        (void)cmd.args.erase(cmd.args.begin(), erase_end);
        cmd.assignment_word_count = 0;
        for (auto& location : cmd.process_substitutions) {
            if (location.destination == ProcessSubstitutionDestination::Argument &&
                location.index >= cmd_start_idx) {
                location.index -= cmd_start_idx;
            }
        }
    }
    return has_temporary_env;
}

using cjsh_env::TemporaryEnvAssignmentScope;

// Connect a substitution by a pipe, and give the command its /dev/fd path. macOS can lose the
// end-of-file of a FIFO, and the reader then waits forever. A >( ) argument keeps a FIFO: a
// background process of the command would hold the pipe open. The cleanup handles its end-of-file.
bool substitution_uses_pipe(const ProcessSubstitution& substitution) {
    return (substitution.spelling.front() == '<' ||
            substitution.destination == ProcessSubstitutionDestination::Redirection) &&
           access("/dev/fd", X_OK) == 0;
}

// Keep the descriptor away from the numbers that scripts use.
int move_to_high_descriptor(int fd) {
    int moved = fcntl(fd, F_DUPFD_CLOEXEC, 63);
    if (moved < 0) {
        moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    }
    const int saved_errno = errno;
    cjsh_filesystem::safe_close(fd);
    errno = saved_errno;
    return moved;
}

// replace process-substitution syntax with /dev/fd or private FIFO paths and launch producers
// or consumers in forked shell contexts. update argv and redirection records alike;
// callers must retain these resources until the command no longer needs the paths.
ProcessSubstitutionResources setup_process_substitutions(
    Command& cmd, const PipelineDescriptors* pipeline_descriptors = nullptr) {
    ProcessSubstitutionResources resources;

    if (!shell || cmd.process_substitutions.empty()) {
        return resources;
    }

    try {
        std::vector<std::string> paths;
        resources.children.reserve(cmd.process_substitutions.size());
        for (size_t i = 0; i < cmd.process_substitutions.size(); ++i) {
            const auto& substitution = cmd.process_substitutions[i];
            const std::string& proc_sub = substitution.spelling;
            RunningSubstitution running;
            running.is_input = proc_sub.front() == '<';
            running.is_argument =
                substitution.destination == ProcessSubstitutionDestination::Argument;

            int child_descriptor = -1;
            int readiness_pipe[2]{-1, -1};
            if (substitution_uses_pipe(substitution)) {
                int ends[2]{-1, -1};
                auto pipe_result = cjsh_filesystem::create_pipe_cloexec(ends);
                if (pipe_result.is_error()) {
                    throw std::runtime_error(
                        "cjsh: failed to create pipe for process substitution '" + proc_sub +
                        "': " + pipe_result.error());
                }
                child_descriptor = ends[running.is_input ? 1 : 0];
                running.descriptor = move_to_high_descriptor(ends[running.is_input ? 0 : 1]);
                if (running.descriptor < 0) {
                    const int move_error = errno;
                    cjsh_filesystem::safe_close(child_descriptor);
                    throw std::runtime_error(
                        "cjsh: failed to create pipe for process substitution '" + proc_sub +
                        "': " + std::string(strerror(move_error)));
                }
                paths.push_back("/dev/fd/" + std::to_string(running.descriptor));
            } else {
                if (resources.directory_path.empty()) {
                    resources.directory_path = create_process_substitution_directory();
                }
                running.fifo_path = resources.directory_path + "/fifo_" + std::to_string(i);
                if (mkfifo(running.fifo_path.c_str(), 0600) == -1) {
                    throw std::runtime_error(
                        "cjsh: failed to create FIFO for process substitution '" + proc_sub +
                        "': " + std::string(strerror(errno)));
                }
                if (!running.is_input) {
                    auto pipe_result = cjsh_filesystem::create_pipe_cloexec(readiness_pipe);
                    if (pipe_result.is_error()) {
                        (void)unlink(running.fifo_path.c_str());
                        throw std::runtime_error(
                            "cjsh: failed to create process-substitution readiness pipe: " +
                            pipe_result.error());
                    }
                }
                paths.push_back(running.fifo_path);
            }

            pid_t pid = fork_command_child();
            if (pid == -1) {
                const int fork_error = errno;
                cjsh_filesystem::safe_close(readiness_pipe[0]);
                cjsh_filesystem::safe_close(readiness_pipe[1]);
                cjsh_filesystem::safe_close(child_descriptor);
                cjsh_filesystem::safe_close(running.descriptor);
                if (!running.fifo_path.empty()) {
                    (void)unlink(running.fifo_path.c_str());
                }
                throw std::runtime_error("cjsh: failed to fork for process substitution '" +
                                         proc_sub + "': " + std::string(strerror(fork_error)));
            }

            if (pid == 0) {
                if (pipeline_descriptors != nullptr) {
                    pipeline_descriptors->close_pipes();
                    cjsh_filesystem::safe_close(pipeline_descriptors->launch_barrier[0]);
                    cjsh_filesystem::safe_close(pipeline_descriptors->launch_barrier[1]);
                    close_output_pty(pipeline_descriptors->output_pty);
                }
                resources.close_descriptors();
                for (const auto& sibling : resources.children) {
                    cjsh_filesystem::safe_close(sibling.readiness_read_fd);
                }
                cjsh_filesystem::safe_close(running.descriptor);
                cjsh_filesystem::safe_close(readiness_pipe[0]);
                reset_child_signals();
                auto exit_with_error = [&](ErrorType type, const std::string& message) {
                    child_exit_with_error(type, proc_sub, message);
                };

                if (child_descriptor < 0) {
                    auto fifo_result = cjsh_filesystem::safe_open(
                        running.fifo_path, running.is_input ? O_WRONLY : O_RDONLY);
                    if (fifo_result.is_error()) {
                        exit_with_error(ErrorType::FILE_NOT_FOUND,
                                        "open: failed to open FIFO: " + fifo_result.error());
                    }
                    child_descriptor = fifo_result.value();
                }
                auto dup_result = cjsh_filesystem::move_fd(
                    child_descriptor, running.is_input ? STDOUT_FILENO : STDIN_FILENO);
                if (dup_result.is_error()) {
                    exit_with_error(
                        ErrorType::RUNTIME_ERROR,
                        "dup2: failed to connect process substitution: " + dup_result.error());
                }

                if (readiness_pipe[1] >= 0) {
                    cjsh_filesystem::safe_close(readiness_pipe[1]);
                }

                int result = 0;
                try {
                    shell->suspend_job_control();
                    SignalHandler::prepare_substitution_child();
                    result = shell->run_exit_trap(read_exit_code_or(substitution.execute()));
                } catch (...) {
                    exec_utils::exit_child_after_exception();
                }
                read_command_flush_buffer();
                _exit(result);
            }

            cjsh_filesystem::safe_close(readiness_pipe[1]);
            cjsh_filesystem::safe_close(child_descriptor);
            running.pid = pid;
            running.readiness_read_fd = readiness_pipe[0];
            resources.children.push_back(std::move(running));
        }
        // Replace each field from right to left to preserve its original byte offsets.
        std::vector<size_t> order;
        order.reserve(cmd.process_substitutions.size());
        for (size_t i = 0; i < cmd.process_substitutions.size(); ++i) {
            order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&](size_t left, size_t right) {
            return cmd.process_substitutions[left].byte_offset >
                   cmd.process_substitutions[right].byte_offset;
        });
        for (const size_t i : order) {
            const auto& slot = cmd.process_substitutions[i];
            auto& field = slot.destination == ProcessSubstitutionDestination::Argument
                              ? cmd.args.at(slot.index)
                              : cmd.redirection_order.at(slot.index).value;
            if (slot.byte_offset > field.size() ||
                field.compare(slot.byte_offset, slot.spelling.size(), slot.spelling) != 0) {
                throw std::runtime_error("cjsh: invalid process substitution destination");
            }
            field.replace(slot.byte_offset, slot.spelling.size(), paths[i]);
        }
        // The trace shows the path that the command gets, as in Bash.
        if (!cmd.args.empty() && !cmd.tree_action) {
            shell->trace_command(cmd.args, cmd.assignment_word_count);
        }
    } catch (...) {
        // roll back helpers already launched before propagating a partial setup
        // failure; otherwise a child may remain waiting for a FIFO peer forever.
        cleanup_process_substitutions(resources, true);
        throw;
    }

    return resources;
}

// Keep the worker waitable while checking its group. Its PID reserves the group ID.
bool signal_substitution_member(pid_t pid, int signum) {
    siginfo_t status{};
    int result;
    do {
        result = waitid(P_PID, static_cast<id_t>(pid), &status, WEXITED | WNOHANG | WNOWAIT);
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        return false;
    }
    const bool group_exists = kill(-pid, signum) == 0 || errno != ESRCH;
    if (signum != 0 && status.si_pid == 0 &&
        (signum == SIGKILL || !group_exists || getpgid(pid) != pid)) {
        (void)kill(pid, signum);
    }
    return group_exists || status.si_pid == 0;
}

void stop_substitution_child(pid_t pid) {
    if (pid <= 0) {
        return;
    }

    auto has_exited = [&] {
        int status = 0;
        while (true) {
            const pid_t waited = waitpid(pid, &status, WNOHANG);
            if (waited == pid || (waited < 0 && errno == ECHILD)) {
                return true;
            }
            if (waited < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
    };

    if (has_exited()) {
        return;
    }

    (void)kill(pid, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (std::chrono::steady_clock::now() < deadline) {
        if (has_exited()) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!has_exited()) {
        (void)kill(pid, SIGKILL);
    }
}

bool open_unused_output_substitution_fifo(const std::string& path, int readiness_fd) {
    const auto unopened_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    bool helper_finished_opening = false;
    while (true) {
        const int fd = open(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            (void)close(fd);
            return true;
        }

        const int open_error = errno;
        if ((open_error != ENXIO && open_error != EINTR) ||
            SignalHandler::pending_exit_signal() != 0) {
            return false;
        }

        if (helper_finished_opening) {
            if (open_error == ENXIO) {
                return true;
            }
            continue;
        }

        // The readiness pipe reports a helper that opened the FIFO or exited, however late.
        // Only without that pipe is a time limit necessary.
        if (readiness_fd < 0 && std::chrono::steady_clock::now() >= unopened_deadline) {
            return false;
        }

        if (readiness_fd >= 0) {
            struct pollfd readiness_poll{};
            readiness_poll.fd = readiness_fd;
            readiness_poll.events = POLLHUP;
            const int poll_result = poll(&readiness_poll, 1, 5);
            if (poll_result < 0 && errno != EINTR) {
                return false;
            }
            if (poll_result > 0 && (readiness_poll.revents & (POLLHUP | POLLERR)) != 0) {
                // A pipe hangup confirms the helper opened the FIFO or exited.
                helper_finished_opening = true;
            }
        } else {
            (void)poll(nullptr, 0, 5);
        }
    }
}

void cleanup_process_substitutions(ProcessSubstitutionResources& resources,
                                   bool terminate_children) {
    // The reader of a >( ) pipe sees the end of its input when the last writer closes it.
    resources.close_descriptors();
    std::vector<pid_t> child_pids;
    child_pids.reserve(resources.children.size());
    for (const auto& child : resources.children) {
        child_pids.push_back(child.pid);
    }
    bool cancelled = false;
    const auto cancel_if_pending = [&] {
        if (!cancelled) {
            const int pending = SignalHandler::pending_exit_signal();
            const int signum = pending ? pending : SignalHandler::termination_signal();
            if (signum == SIGHUP || signum == SIGTERM) {
                signal_substitutions(child_pids, signum);
                cancelled = true;
            }
        }
        return cancelled;
    };

    for (const auto& child : resources.children) {
        if (cancel_if_pending()) {
            break;
        }
        // A peer may never have opened the FIFO. Release the writer or supply EOF to the reader.
        if (!terminate_children && !child.is_input &&
            (child.fifo_path.empty() ||
             open_unused_output_substitution_fifo(child.fifo_path, child.readiness_read_fd))) {
            continue;
        }
        stop_substitution_child(child.pid);
    }

    SignalMask mask({SIGCHLD, SIGHUP, SIGTERM});
    for (const auto& child : resources.children) {
        int status = 0;
        while (child.pid > 0) {
            (void)cancel_if_pending();
            const pid_t waited = waitpid(child.pid, &status, WNOHANG);
            if (waited == child.pid) {
                SignalHandler::note_child_ended();
            }
            if (waited == child.pid || (waited < 0 && errno != EINTR)) {
                break;
            }
            // macOS can lose the end-of-file of a FIFO, and the consumer then blocks in
            // read forever. Each open and close of the write end supplies it again.
            if (!child.is_input && !child.fifo_path.empty()) {
                const int fd = open(child.fifo_path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
                if (fd >= 0) {
                    (void)close(fd);
                }
            }
            const timespec interval{0, 10'000'000};
            (void)pselect(0, nullptr, nullptr, nullptr, &interval, mask.previous_mask());
        }
    }

    for (const auto& child : resources.children) {
        if (!child.fifo_path.empty()) {
            (void)unlink(child.fifo_path.c_str());
        }
        cjsh_filesystem::safe_close(child.readiness_read_fd);
    }
    resources.children.clear();
    if (!resources.directory_path.empty()) {
        (void)rmdir(resources.directory_path.c_str());
        resources.directory_path.clear();
    }
}

// Descriptors that stay open after "exec" keep their substitutions running, as in bash.
void detach_redirected_substitutions(ProcessSubstitutionResources& resources) {
    auto& children = resources.children;
    for (const auto& child : children) {
        if (!child.is_argument) {
            cjsh_filesystem::safe_close(child.descriptor);
            cjsh_filesystem::safe_close(child.readiness_read_fd);
            if (!child.fifo_path.empty()) {
                (void)unlink(child.fifo_path.c_str());
            }
        }
    }
    children.erase(std::remove_if(children.begin(), children.end(),
                                  [](const auto& child) { return !child.is_argument; }),
                   children.end());
}

// apply operations left to right, including repeated targets and descriptor closes.
// descriptor duplication observes the source as it exists at that point, so summary
// fields cannot replace this sequence. callers decide how to report or unwind errors.
template <typename ErrorHandler>
bool apply_ordered_redirections(const Command& cmd, ErrorHandler&& on_error) {
    auto fail = [&](ErrorType type, const std::string& message) {
        on_error(type, message);
        return false;
    };

    auto redirect_file = [&](const std::string& path, int fd, int flags, bool force_overwrite) {
        if ((flags & O_WRONLY) != 0 && (flags & O_TRUNC) != 0 &&
            cjsh_filesystem::should_noclobber_prevent_overwrite(path, force_overwrite)) {
            return fail(ErrorType::PERMISSION_DENIED,
                        path + ": cannot overwrite existing file (noclobber is set)");
        }

        auto redirect_result = cjsh_filesystem::redirect_fd(path, fd, flags, force_overwrite);
        if (redirect_result.is_error()) {
            return fail(ErrorType::UNKNOWN_ERROR, redirect_result.error());
        }
        return true;
    };

    for (size_t i = 0; i < cmd.redirection_order.size(); ++i) {
        // A sibling can exit while this open waits for its FIFO peer.
        std::optional<SignalMask> fifo_mask;
        for (const auto& substitution : cmd.process_substitutions) {
            if (substitution.destination == ProcessSubstitutionDestination::Redirection &&
                substitution.index == i) {
                fifo_mask.emplace(SIGCHLD);
                break;
            }
        }
        const auto& redirection = cmd.redirection_order[i];
        switch (redirection.type) {
            case CommandRedirectionType::ReadWrite:
                if (!redirect_file(redirection.value, redirection.fd, O_RDWR | O_CREAT, true)) {
                    return false;
                }
                break;
            case CommandRedirectionType::Input:
                if (!redirect_file(redirection.value, STDIN_FILENO, O_RDONLY, false)) {
                    return false;
                }
                break;
            case CommandRedirectionType::Output:
                if (!redirect_file(redirection.value, STDOUT_FILENO, O_WRONLY | O_CREAT | O_TRUNC,
                                   false)) {
                    return false;
                }
                break;
            case CommandRedirectionType::Append:
                if (!redirect_file(redirection.value,
                                   redirection.fd >= 0 ? redirection.fd : STDOUT_FILENO,
                                   O_WRONLY | O_CREAT | O_APPEND, true)) {
                    return false;
                }
                break;
            case CommandRedirectionType::ForceOutput:
                if (!redirect_file(redirection.value,
                                   redirection.fd >= 0 ? redirection.fd : STDOUT_FILENO,
                                   O_WRONLY | O_CREAT | O_TRUNC, true)) {
                    return false;
                }
                break;
            case CommandRedirectionType::StderrOutput:
                if (!redirect_file(redirection.value, STDERR_FILENO, O_WRONLY | O_CREAT | O_TRUNC,
                                   false)) {
                    return false;
                }
                break;
            case CommandRedirectionType::Duplicate: {
                // A descriptor onto itself needs no call. Bash and dash accept a closed one.
                if (redirection.target_fd == redirection.fd) {
                    break;
                }
                auto dup_result = cjsh_filesystem::safe_dup2(redirection.target_fd, redirection.fd);
                if (dup_result.is_error()) {
                    return fail(ErrorType::RUNTIME_ERROR,
                                "dup2 failed for " + std::to_string(redirection.fd) + ">&" +
                                    std::to_string(redirection.target_fd) + ": " +
                                    dup_result.error());
                }
                break;
            }
            case CommandRedirectionType::Close:
                cjsh_filesystem::safe_close(redirection.fd);
                break;
            case CommandRedirectionType::BothOutput: {
                if (!redirect_file(redirection.value, STDOUT_FILENO, O_WRONLY | O_CREAT | O_TRUNC,
                                   false)) {
                    return false;
                }
                auto dup_result = cjsh_filesystem::safe_dup2(STDOUT_FILENO, STDERR_FILENO);
                if (dup_result.is_error()) {
                    return fail(ErrorType::RUNTIME_ERROR,
                                "dup2 failed for stderr in &> redirection: " + dup_result.error());
                }
                break;
            }
            case CommandRedirectionType::HereDoc:
            case CommandRedirectionType::HereString: {
                const bool is_document = redirection.type == CommandRedirectionType::HereDoc;
                const int target_fd = redirection.fd >= 0 ? redirection.fd : STDIN_FILENO;
                auto result =
                    is_document
                        ? cjsh_filesystem::setup_here_document_stdin(redirection.value, target_fd)
                        : cjsh_filesystem::setup_here_string_stdin(redirection.value, target_fd);
                if (result.is_error()) {
                    const char* input = is_document ? "here document" : "here string";
                    return fail(ErrorType::RUNTIME_ERROR,
                                "Cannot redirect " + std::string(input) + ": " + result.error());
                }
                break;
            }
            case CommandRedirectionType::FdInput:
                if (!redirect_file(redirection.value, redirection.fd, O_RDONLY, false)) {
                    return false;
                }
                break;
            case CommandRedirectionType::FdOutput:
                if (!redirect_file(redirection.value, redirection.fd, O_WRONLY | O_CREAT | O_TRUNC,
                                   false)) {
                    return false;
                }
                break;
        }
    }

    return true;
}

void apply_child_redirections(const Command& command) {
    (void)apply_ordered_redirections(command, [](ErrorType type, const std::string& message) {
        child_exit_with_error(type, "", message);
    });
}

}  // namespace

namespace exec_internal {

#if defined(__APPLE__) || defined(__linux__)
pid_t spawn_external_command_with_actions(
    const std::vector<std::string>& args, const std::string& path, int stdin_fd, int stdout_fd,
    const std::vector<CommandRedirection>& redirections,
    const std::vector<std::array<int, 2>>* forbidden_dup_pipes, bool separate_process_group) {
    const bool noclobber = shell && shell->get_shell_option(ShellOption::Noclobber);
    std::vector<std::pair<int, bool>> fd_state;
    const auto set_fd_state = [&](int fd, bool open_state) {
        for (auto& entry : fd_state) {
            if (entry.first == fd) {
                entry.second = open_state;
                return;
            }
        }
        fd_state.emplace_back(fd, open_state);
    };
    const auto find_fd_state = [&](int fd) -> std::optional<bool> {
        for (const auto& entry : fd_state) {
            if (entry.first == fd) {
                return entry.second;
            }
        }
        return std::nullopt;
    };
    const auto is_forbidden_pipe_fd = [&](int fd) -> bool {
        if (forbidden_dup_pipes == nullptr || find_fd_state(fd).has_value()) {
            return false;
        }
        return std::any_of(
            forbidden_dup_pipes->begin(), forbidden_dup_pipes->end(),
            [fd](const auto& pipe_ends) { return fd == pipe_ends[0] || fd == pipe_ends[1]; });
    };
    const auto is_fd_open_now = [&](int fd) -> bool {
        if (const auto tracked = find_fd_state(fd)) {
            return *tracked;
        }
        return fcntl(fd, F_GETFD) >= 0;
    };

    if (stdin_fd >= 0) {
        set_fd_state(STDIN_FILENO, true);
    }
    if (stdout_fd >= 0) {
        set_fd_state(STDOUT_FILENO, true);
    }

    struct PlannedAction {
        enum class Kind : std::uint8_t {
            Open,
            Dup2,
            Close
        };
        Kind kind = Kind::Open;
        int fd = -1;
        int target_fd = -1;
        int open_flags = 0;
        const char* path = nullptr;
    };
    std::vector<PlannedAction> planned;
    if (!redirections.empty()) {
        planned.reserve(redirections.size() + 1);
    }
    for (const auto& redirection : redirections) {
        switch (redirection.type) {
            case CommandRedirectionType::Input:
                if (redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, STDIN_FILENO, -1, O_RDONLY,
                                   redirection.value.c_str()});
                set_fd_state(STDIN_FILENO, true);
                break;
            case CommandRedirectionType::FdInput:
                if (redirection.fd < 0 || redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, redirection.fd, -1, O_RDONLY,
                                   redirection.value.c_str()});
                set_fd_state(redirection.fd, true);
                break;
            case CommandRedirectionType::Output:
                if (noclobber || redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, STDOUT_FILENO, -1,
                                   O_WRONLY | O_CREAT | O_TRUNC, redirection.value.c_str()});
                set_fd_state(STDOUT_FILENO, true);
                break;
            case CommandRedirectionType::StderrOutput:
                if (noclobber || redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, STDERR_FILENO, -1,
                                   O_WRONLY | O_CREAT | O_TRUNC, redirection.value.c_str()});
                set_fd_state(STDERR_FILENO, true);
                break;
            case CommandRedirectionType::FdOutput:
                if (noclobber || redirection.fd < 0 || redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, redirection.fd, -1,
                                   O_WRONLY | O_CREAT | O_TRUNC, redirection.value.c_str()});
                set_fd_state(redirection.fd, true);
                break;
            case CommandRedirectionType::ForceOutput: {
                if (redirection.value.empty()) {
                    return -1;
                }
                const int target_fd = redirection.fd >= 0 ? redirection.fd : STDOUT_FILENO;
                planned.push_back({PlannedAction::Kind::Open, target_fd, -1,
                                   O_WRONLY | O_CREAT | O_TRUNC, redirection.value.c_str()});
                set_fd_state(target_fd, true);
                break;
            }
            case CommandRedirectionType::Append: {
                if (redirection.value.empty()) {
                    return -1;
                }
                const int target_fd = redirection.fd >= 0 ? redirection.fd : STDOUT_FILENO;
                planned.push_back({PlannedAction::Kind::Open, target_fd, -1,
                                   O_WRONLY | O_CREAT | O_APPEND, redirection.value.c_str()});
                set_fd_state(target_fd, true);
                break;
            }
            case CommandRedirectionType::ReadWrite:
                if (redirection.fd < 0 || redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, redirection.fd, -1, O_RDWR | O_CREAT,
                                   redirection.value.c_str()});
                set_fd_state(redirection.fd, true);
                break;
            case CommandRedirectionType::BothOutput:
                if (noclobber || redirection.value.empty()) {
                    return -1;
                }
                planned.push_back({PlannedAction::Kind::Open, STDOUT_FILENO, -1,
                                   O_WRONLY | O_CREAT | O_TRUNC, redirection.value.c_str()});
                planned.push_back(
                    {PlannedAction::Kind::Dup2, STDERR_FILENO, STDOUT_FILENO, 0, nullptr});
                set_fd_state(STDOUT_FILENO, true);
                set_fd_state(STDERR_FILENO, true);
                break;
            case CommandRedirectionType::Duplicate:
                if (redirection.fd < 0 || redirection.target_fd < 0 ||
                    redirection.fd == redirection.target_fd ||
                    is_forbidden_pipe_fd(redirection.target_fd) ||
                    !is_fd_open_now(redirection.target_fd)) {
                    return -1;
                }
                planned.push_back(
                    {PlannedAction::Kind::Dup2, redirection.fd, redirection.target_fd, 0, nullptr});
                set_fd_state(redirection.fd, true);
                break;
            case CommandRedirectionType::Close:
                if (redirection.fd < 0) {
                    return -1;
                }
                if (is_fd_open_now(redirection.fd) && !is_forbidden_pipe_fd(redirection.fd)) {
                    planned.push_back({PlannedAction::Kind::Close, redirection.fd, -1, 0, nullptr});
                }
                set_fd_state(redirection.fd, false);
                break;
            case CommandRedirectionType::HereDoc:
            case CommandRedirectionType::HereString:
                return -1;
        }
    }

    read_command_flush_buffer();
    auto argv = cjsh_env::build_exec_argv(args);
    posix_spawnattr_t attributes;
    if (posix_spawnattr_init(&attributes) != 0) {
        return -1;
    }
    posix_spawn_file_actions_t file_actions;
    const bool use_file_actions = (stdin_fd >= 0 || stdout_fd >= 0 || !planned.empty());
    if (use_file_actions && posix_spawn_file_actions_init(&file_actions) != 0) {
        (void)posix_spawnattr_destroy(&attributes);
        return -1;
    }

    bool actions_ok = true;
    if (use_file_actions) {
        if (stdin_fd >= 0 &&
            posix_spawn_file_actions_adddup2(&file_actions, stdin_fd, STDIN_FILENO) != 0) {
            actions_ok = false;
        }
        if (actions_ok && stdout_fd >= 0 &&
            posix_spawn_file_actions_adddup2(&file_actions, stdout_fd, STDOUT_FILENO) != 0) {
            actions_ok = false;
        }
        for (const auto& action : planned) {
            if (!actions_ok) {
                break;
            }
            if (action.kind == PlannedAction::Kind::Open) {
                actions_ok = posix_spawn_file_actions_addopen(&file_actions, action.fd, action.path,
                                                              action.open_flags, 0666) == 0;
            } else if (action.kind == PlannedAction::Kind::Dup2) {
                actions_ok = posix_spawn_file_actions_adddup2(&file_actions, action.target_fd,
                                                              action.fd) == 0;
            } else {
                actions_ok = posix_spawn_file_actions_addclose(&file_actions, action.fd) == 0;
            }
        }
    }

    sigset_t mask;
    (void)sigemptyset(&mask);
    const auto defaults = SignalHandler::child_default_signals();
    short spawn_flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    if (separate_process_group) {
        spawn_flags |= POSIX_SPAWN_SETPGROUP;
        if (posix_spawnattr_setpgroup(&attributes, 0) != 0) {
            actions_ok = false;
        }
    }
    pid_t pid = -1;
    // macOS and glibc 2.24 or later report exec errors to the caller, and musl does too.
    // On an error, the fork path handles script fallback and diagnostics.
    if (!actions_ok || posix_spawnattr_setsigmask(&attributes, &mask) != 0 ||
        posix_spawnattr_setsigdefault(&attributes, &defaults) != 0 ||
        posix_spawnattr_setflags(&attributes, spawn_flags) != 0 ||
        posix_spawn(&pid, path.c_str(), use_file_actions ? &file_actions : nullptr, &attributes,
                    argv.data(), environ) != 0) {
        pid = -1;
    }
    if (use_file_actions) {
        (void)posix_spawn_file_actions_destroy(&file_actions);
    }
    (void)posix_spawnattr_destroy(&attributes);
    return pid;
}
#endif

int extract_exit_code(int status) {
    return wait_status_utils::to_exit_code(status, 1);
}

int flush_command_output(const std::string& command_name, int status) {
    // Most builtins write nothing.
    if (stdout_is_clean() && !std::cout.fail()) {
        return status;
    }
    // stderr has no buffer, so only stdout can hold output.
    errno = 0;
    if (fflush(stdout) == 0 && ferror(stdout) == 0 && !std::cout.fail()) {
        return status;
    }
    const int flush_error = errno;
    const int stream_error = flush_output_streams();
    return report_write_error(command_name, flush_error != 0 ? flush_error : stream_error, status);
}

// captured children inherit stdio buffers as well as descriptors. drain parent
// output before fork so a child's later flush cannot duplicate already pending text.
void flush_standard_streams_before_fork() {
    read_command_flush_buffer();
    (void)std::cout.flush();
    (void)std::cerr.flush();
    (void)std::clog.flush();
    (void)std::fflush(nullptr);
}

// native extension dispatch can select an interpreter before ordinary exec. use
// the cached executable path when supplied, otherwise defer search to execvp;
// any failed attempt reports and exits rather than returning to the shell caller.
[[noreturn]] void exec_external_child(const std::vector<std::string>& args,
                                      const char* cached_path) {
    if (auto interpreter_args =
            script_dispatch::build_extension_interpreter_args(args, cached_path)) {
        auto c_interp_args = cjsh_env::build_exec_argv(*interpreter_args);
        (void)execvp((*interpreter_args)[0].c_str(), c_interp_args.data());
        int saved_errno = errno;
        report_exec_failure(*interpreter_args, saved_errno);
    }
    script_dispatch::exec_command_file(args, cached_path);
    int saved_errno = errno;
    report_exec_failure(args, saved_errno);
}

void signal_substitutions(const std::vector<pid_t>& pids, int signum) {
    for (pid_t pid : pids) {
        (void)signal_substitution_member(pid, signum);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (std::any_of(pids.begin(), pids.end(),
                       [](pid_t pid) { return signal_substitution_member(pid, 0); })) {
        if (std::chrono::steady_clock::now() >= deadline) {
            for (pid_t pid : pids) {
                (void)signal_substitution_member(pid, SIGKILL);
            }
            return;
        }
        (void)poll(nullptr, 0, 2);
    }
}

}  // namespace exec_internal

// retain a terminal descriptor separate from redirected stdin where possible.
// Shell still decides whether this process has authority to manage that terminal.
Exec::Exec() : shell_pgid(getpid()), shell_terminal(STDIN_FILENO), shell_is_interactive(false) {
    bool requested_interactive = config::interactive_mode || config::force_interactive;
    shell_is_interactive = requested_interactive;

#ifdef O_CLOEXEC
    int tty_fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
#else
    int tty_fd = open("/dev/tty", O_RDWR);
#endif
    // keep the terminal above 0-9, which scripts use for their own redirections.
    if (tty_fd >= 0 && tty_fd < 10) {
        const int high = fcntl(tty_fd, F_DUPFD_CLOEXEC, 10);
        if (high >= 0) {
            (void)close(tty_fd);
            tty_fd = high;
        }
    }
    if (tty_fd >= 0) {
        shell_terminal = tty_fd;
        owns_shell_terminal = true;
    }
}

Exec::~Exec() {
    int attempts = 0;
    const int max_cleanup_iterations = 50;
    for (; attempts < max_cleanup_iterations; ++attempts) {
        const pid_t reaped = waitpid(-1, nullptr, WNOHANG);
        if (reaped == 0 || (reaped < 0 && errno != EINTR)) {
            break;
        }
    }

    if (attempts == max_cleanup_iterations) {
        print_error({ErrorType::RUNTIME_ERROR,
                     ErrorSeverity::WARNING,
                     "exec",
                     "destructor hit maximum cleanup iterations, some zombies may remain",
                     {}});
    }

    if (owns_shell_terminal && shell_terminal >= 0) {
        (void)close(shell_terminal);
        shell_terminal = STDIN_FILENO;
        owns_shell_terminal = false;
    }
}

bool Exec::handle_empty_args(const std::vector<std::string>& args) {
    if (!args.empty()) {
        return false;
    }

    set_error(ErrorType::INVALID_ARGUMENT, "",
              "cannot execute empty command - no arguments provided");
    last_exit_code = EX_DATAERR;
    return true;
}

std::optional<int> Exec::handle_prepared_assignments(const cjsh_env::PreparedCommand& command) {
    if (handle_empty_args(command.original_args())) {
        set_last_pipeline_statuses({last_exit_code});
        return last_exit_code;
    }
    if (!command.args.empty()) {
        return std::nullopt;
    }
    apply_assignments_to_shell_env(command.assignments);
    last_exit_code = 0;
    set_last_pipeline_statuses({0});
    return 0;
}

// run a parent-context missing-command handler under the command's assignment
// prefix. status 127 requests default diagnostics; other results belong to the hook.
std::optional<int> Exec::run_command_not_found_handler(
    const std::vector<std::string>& args,
    const std::vector<std::pair<std::string, std::string>>& assignments, bool is_builtin,
    const std::string& cached_exec_path) {
    if (!should_try_command_not_found_handler(args, is_builtin, cached_exec_path)) {
        return std::nullopt;
    }

    TemporaryEnvAssignmentScope temp_scope(shell.get(), assignments);
    const auto handler_exit_code = maybe_invoke_command_not_found_handler(args);
    if (!handler_exit_code.has_value()) {
        return std::nullopt;
    }

    const std::string command_name = args.empty() ? std::string{} : args[0];
    std::vector<std::string> suggestions = build_command_not_found_suggestions(command_name);
    const bool use_default_output =
        handler_defers_to_default_command_not_found_output(handler_exit_code);
    if (use_default_output) {
        print_error(
            {ErrorType::COMMAND_NOT_FOUND, ErrorSeverity::ERROR, command_name, "", suggestions});
    }
    set_error(ErrorType::COMMAND_NOT_FOUND, command_name, "", suggestions);
    return use_default_output ? ShellScriptInterpreter::exit_command_not_found
                              : handler_exit_code.value();
}

// flag commands that need more than direct builtin dispatch. this predicate also
// selects scoped-redirection paths for functions/builtins; true does not by itself
// guarantee that the caller will fork and discard parent-shell state.
bool Exec::requires_fork(const Command& cmd) const {
    return cmd.background || !cmd.process_substitutions.empty() || !cmd.redirection_order.empty();
}

bool Exec::can_execute_in_process(const Command& cmd) const {
    if (cmd.args.empty()) {
        return false;
    }

    if (is_builtin_or_special_command(cmd.args)) {
        return !requires_fork(cmd);
    }

    return false;
}

// The index of the name that a sequence of "command" words runs.
static size_t command_name_index(const std::vector<std::string>& args) {
    size_t i = 0;
    while (i < args.size() && args[i] == "command") {
        ++i;
        // Only -p can precede a command that changes the shell descriptors.
        while (i < args.size() && args[i].size() > 1 && args[i].front() == '-' &&
               args[i].find_first_not_of('p', 1) == std::string::npos) {
            ++i;
        }
        if (i < args.size() && args[i] == "--") {
            ++i;
        }
    }
    return i;
}

static bool exec_keeps_redirections(const std::vector<std::string>& args) {
    const size_t i = command_name_index(args);
    return i < args.size() && args[i] == "exec" &&
           (i + 1 == args.size() || (i + 2 == args.size() && args.back() == "--"));
}

// preserve parent-shell builtin effects while temporarily changing descriptors.
// bare exec is the exception: its redirections are requested as persistent state.
int Exec::execute_builtin_with_redirections(Command cmd) {
    if (!shell || (shell->get_builtins() == nullptr)) {
        set_error(ErrorType::FATAL_ERROR, "builtin",
                  "no shell context available for builtin execution");
        last_exit_code = EX_SOFTWARE;
        return EX_SOFTWARE;
    }

    const bool persist_fd_changes = exec_keeps_redirections(cmd.args);
    std::string command_name = cmd.args.empty() ? "builtin" : cmd.args[0];

    auto action = [&]() -> int { return execute_builtin_or_special_command(cmd.args); };

    bool action_invoked = false;
    // only leaf builtins can omit untouched standard descriptors. other
    // builtins may run hooks, traps, or nested code that changes descriptors.
    const bool preserve_action_fds =
        !(command_name == ":" || command_name == "true" || command_name == "false" ||
          command_name == "echo" || command_name == "printf" || command_name == "test" ||
          command_name == "[" || command_name == "read");
    int exit_code = run_with_command_redirections(cmd, action, command_name, persist_fd_changes,
                                                  &action_invoked, preserve_action_fds);

    if (!action_invoked) {
        last_exit_code = exit_code;
        if (is_posix_special_builtin(command_name)) {
            (void)cjsh_env::posix_error_exit(exit_code);
        }
        return exit_code;
    }

    auto exit_result = job_utils::make_exit_error_result(command_name, exit_code,
                                                         "builtin command completed successfully",
                                                         "builtin command failed with exit code ");
    set_error(exit_result.type, command_name, exit_result.message);
    last_exit_code = exit_code;
    return exit_code;
}

int Exec::pin_command_redirections(Command& cmd, const std::function<int()>& action,
                                   std::vector<int>& kept, bool& invoked) {
    std::vector<int> changed;
    for (const auto& redirection : cmd.redirection_order) {
        changed.push_back(redirection.destination_fd());
        if (redirection.type == CommandRedirectionType::BothOutput) {
            changed.push_back(STDERR_FILENO);
        }
    }
    std::sort(changed.begin(), changed.end());
    changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
    // A copy must not take the number of a descriptor that the command names.
    const int first_copy = std::max(changed.empty() ? 0 : changed.back(), 9) + 1;
    std::vector<CommandRedirection> pinned;
    const auto pin_and_run = [&]() -> int {
        for (const int fd : changed) {
            if (fd < 0) {
                continue;
            }
            const int copy = fcntl(fd, F_DUPFD_CLOEXEC, first_copy);
            if (copy >= 0) {
                kept.push_back(copy);
                pinned.push_back({CommandRedirectionType::Duplicate, fd, copy, {}});
            } else if (errno == EBADF) {
                pinned.push_back({CommandRedirectionType::Close, fd, -1, {}});
            } else {
                throw std::runtime_error(std::string("cannot keep file descriptor: ") +
                                         std::strerror(errno));
            }
        }
        return action();
    };
    const std::string command_name = cmd.args.empty() ? std::string() : cmd.args.front();
    const int status =
        run_with_command_redirections(cmd, pin_and_run, command_name, false, &invoked);
    if (!invoked) {
        last_exit_code = status;
        if (is_posix_special_builtin(command_name)) {
            (void)cjsh_env::posix_error_exit(status);
        }
        return status;
    }
    cmd.redirection_order = std::move(pinned);
    return status;
}

void Exec::warn_parent_setpgid_failure() {
    if (errno != EACCES && errno != ESRCH) {
        set_error(ErrorType::RUNTIME_ERROR, "setpgid",
                  "failed to set process group ID in parent: " + std::string(strerror(errno)));
    }
}

void Exec::set_last_pipeline_statuses(std::vector<int> statuses) {
    if (last_pipeline_statuses != statuses) {
        last_pipeline_statuses = std::move(statuses);
        ++pipeline_status_seq;
    }
}

void Exec::set_last_single_pipeline_status(int status) {
    last_exit_code = status;
    if (last_pipeline_statuses.size() == 1 && last_pipeline_statuses[0] == status) {
        return;
    }
    last_pipeline_statuses.assign(1, status);
    ++pipeline_status_seq;
}

int Exec::execute_prepared_command_sync(cjsh_env::PreparedCommand command) {
    const auto& args = command.original_args();
    if (shell) {
        shell->mark_terminal_dirty();
    }
    const bool monitor_mode = shell && shell->is_job_control_enabled();
    if (auto status = handle_prepared_assignments(command)) {
        return *status;
    }
    const auto& env_assignments = command.assignments;
    auto& cmd_args_value = command.args;

    const auto path_override = find_path_assignment_override(env_assignments);
    auto [is_builtin, cached_exec_path] = resolve_command_exec_plan(
        cmd_args_value, command.is_builtin, command.default_path, path_override);

    if (auto handler_exit_code = run_command_not_found_handler(cmd_args_value, env_assignments,
                                                               is_builtin, cached_exec_path)) {
        last_exit_code = *handler_exit_code;
        set_last_pipeline_statuses({*handler_exit_code});
        return *handler_exit_code;
    }

    if (command.tail_exec && !is_builtin &&
        can_tail_exec_external(monitor_mode, cached_exec_path, env_assignments, false, false)) {
        flush_standard_streams_before_fork();
        cjsh_env::apply_env_assignments(env_assignments);
        reset_child_signals();
        exec_external_child(cmd_args_value, cached_exec_path.c_str());
    }

    auto launch_barrier =
        make_launch_barrier(monitor_mode && gives_terminal_to_jobs(), shell_terminal);

    pid_t pid = -1;
#if defined(__APPLE__) || defined(__linux__)
    // Substitutions use the fork path to manage process groups and relay signals.
    if (!monitor_mode && !shell_is_interactive && !is_builtin && env_assignments.empty() &&
        !cached_exec_path.empty() && !SignalHandler::in_substitution() &&
        !script_dispatch::build_extension_interpreter_args(cmd_args_value, cached_exec_path.c_str())
             .has_value()) {
        pid = spawn_external_command(cmd_args_value, cached_exec_path);
    }
#endif
    if (pid < 0) {
        pid = fork_command_child();
    }

    if (pid == -1) {
        set_error(ErrorType::RUNTIME_ERROR, cmd_args_value.empty() ? "unknown" : cmd_args_value[0],
                  "failed to fork process: " + std::string(strerror(errno)), {});
        cjsh_filesystem::safe_close(launch_barrier[0]);
        cjsh_filesystem::safe_close(launch_barrier[1]);
        last_exit_code = EX_OSERR;
        set_last_pipeline_statuses({EX_OSERR});
        return EX_OSERR;
    }

    if (pid == 0) {
        cjsh_env::apply_env_assignments(env_assignments);

        prepare_single_command_child(
            monitor_mode, launch_barrier, std::nullopt,
            cmd_args_value.empty() ? "command" : std::string_view(cmd_args_value[0]));

        // The default or overridden path does not hold the command. execvp must not search PATH.
        if ((command.default_path || path_override.has_value()) && !is_builtin &&
            cached_exec_path.empty()) {
            report_exec_failure(cmd_args_value, ENOENT);
        }
        exec_builtin_or_external_child(cmd_args_value, is_builtin, cached_exec_path);
    }

    cjsh_filesystem::safe_close(launch_barrier[0]);
    const bool is_interactive =
        shell_is_interactive || config::interactive_mode || config::force_interactive;
    if (!monitor_mode && !is_interactive) {
        ForegroundWait foreground_wait;
        cjsh_filesystem::safe_close(launch_barrier[1]);
        last_foreground_sigint = false;
        const int foreground_job_id = -pid;
        auto fg_job = make_single_process_job(pid, args[0], false, false, false, false);
        {
            std::lock_guard<std::mutex> lock(jobs_mutex);
            jobs.emplace(foreground_job_id, fg_job);
        }
        const auto process_wait_signals = [&] {
            if (shell) {
                (void)shell->process_pending_signals(false);
            } else if (auto* signal_handler = SignalHandler::instance()) {
                (void)signal_handler->process_pending_signals(this, false);
            }
        };
        const auto interrupted_exit = [&] {
            const int code = SignalHandler::termination_signal() != 0
                                 ? 128 + SignalHandler::termination_signal()
                                 : 0;
            last_exit_code = code;
            set_last_pipeline_statuses({code});
            return code;
        };
        process_wait_signals();
        if (cjsh_env::exit_requested()) {
            return interrupted_exit();
        }
        int status = 0;
        pid_t wpid = 0;
        const auto check_reaped = [&]() -> bool {
            std::lock_guard<std::mutex> lock(jobs_mutex);
            if (!fg_job->completed()) {
                return false;
            }
            status = fg_job->last_status;
            wpid = pid;
            return true;
        };
        if (!check_reaped()) {
            wpid = SignalHandler::wait_for_foreground_child(pid, &status, 0);
            while (wpid == -1 && errno == EINTR) {
                process_wait_signals();
                if (cjsh_env::exit_requested()) {
                    return interrupted_exit();
                }
                if (check_reaped()) {
                    break;
                }
                wpid = SignalHandler::wait_for_foreground_child(pid, &status, 0);
            }
            if (wpid == -1 && errno == ECHILD) {
                (void)check_reaped();
            }
        }
        remove_job(foreground_job_id);
        if (wpid > 0) {
            if (WIFSIGNALED(status) && WTERMSIG(status) == SIGINT) {
                SignalHandler::note_startup_interrupt();
            }
            ForegroundWait::child_finished(status);
            last_foreground_sigint = WIFSIGNALED(status) && WTERMSIG(status) == SIGINT;
        }
        const int exit_code = (wpid == -1) ? EX_OSERR : extract_exit_code(status);
        if (wpid == -1) {
            set_error(ErrorType::RUNTIME_ERROR, "waitpid",
                      "failed to wait for child process: " + std::string(strerror(errno)));
        } else {
            set_error_from_wait_status(args[0], status);
        }
        last_exit_code = exit_code;
        set_last_pipeline_statuses({exit_code});
        return exit_code;
    }

    if (monitor_mode && set_process_group(pid, pid) < 0) {
        warn_parent_setpgid_failure();
    }

    // parent and child both establish grouping to tolerate either scheduling order.
    // retain the barrier writer with the job until foreground handoff releases it.
    auto job = make_single_process_job(pid, args[0], false, false, false, monitor_mode);
    job->launch_barrier_fd = launch_barrier[1];

    int job_id = add_job(job);

    std::string full_command =
        command.job_text.empty() ? join_arguments(args) : std::move(command.job_text);
    int new_job_id = JobManager::instance().add_job(job, full_command);

    put_job_in_foreground(job_id);

    std::lock_guard<std::mutex> lock(jobs_mutex);
    auto it = jobs.find(job_id);
    int exit_code = last_exit_code;
    std::optional<int> completed_status;

    if (it != jobs.end() && it->second->completed()) {
        completed_status = it->second->status;
        exit_code = extract_exit_code(*completed_status);
        JobManager::instance().remove_job(new_job_id);
        (void)jobs.erase(it);
    } else if (it != jobs.end() && it->second->stopped()) {
        if (WIFSTOPPED(it->second->status)) {
            exit_code = 128 + WSTOPSIG(it->second->status);
        }
    }

    if (completed_status.has_value()) {
        set_error_from_wait_status(args[0], *completed_status);
    } else {
        auto exit_result = job_utils::make_exit_error_result(
            args[0], exit_code, "command completed successfully", "command failed with exit code ");
        set_error(exit_result.type, args[0], exit_result.message);
    }
    last_exit_code = exit_code;
    set_last_pipeline_statuses({exit_code});

    return exit_code;
}

// execute parsed stages while keeping per-stage statuses separate from the final
// shell result. a single foreground builtin/function can stay in the current
// process; multi-stage pipelines run members in children connected by pipes.
int Exec::execute_pipeline(const std::vector<Command>& input_commands) {
    const auto& commands = input_commands;
    ActiveLineScope single_command_line(commands.size() == 1 && commands[0].source_line > 0
                                            ? commands[0].source_line
                                            : ActiveLineScope::current_line());
    const bool pipeline_negated = (!commands.empty() && commands[0].negate_pipeline);
    if (shell) {
        shell->mark_terminal_dirty();
    }
    const bool monitor_mode = shell && shell->is_job_control_enabled();

    // pipefail selects the rightmost failing stage in launch order, not the last
    // child to exit. leading ! inverts that aggregate afterward, not PIPESTATUS.
    auto apply_pipefail = [&](int exit_code, const std::vector<int>& statuses) -> int {
        if (!shell || !shell->get_shell_option(ShellOption::Pipefail)) {
            return exit_code;
        }
        if (statuses.empty()) {
            return exit_code;
        }
        int pipefail_exit = 0;
        for (int status : statuses) {
            if (status > 0) {
                pipefail_exit = status;
            }
        }
        return pipefail_exit;
    };

    auto finalize_exit = [&](int exit_code) -> int {
        int effective = exit_code;
        // An error that stops the line keeps its status, as in dash and Bash.
        const ShellScriptInterpreter* interpreter = shell ? shell->get_interpreter() : nullptr;
        if (pipeline_negated && (interpreter == nullptr || !interpreter->line_stopped())) {
            effective = (exit_code == 0) ? 1 : 0;
        }
        last_exit_code = effective;
        return effective;
    };

    if (commands.empty()) {
        set_error(ErrorType::INVALID_ARGUMENT, "",
                  "cannot execute empty pipeline - no commands provided", {});
        set_last_pipeline_statuses({EX_USAGE});
        return finalize_exit(EX_USAGE);
    }

    if (shell && shell->get_shell_option(ShellOption::Noexec)) {
        const bool is_background = commands.back().background;
        if (!is_background) {
            set_last_pipeline_statuses(std::vector<int>(commands.size(), 0));
        }
        return finalize_exit(0);
    }

    if (commands.size() == 1 && !commands[0].subshell_job &&
        !is_background_command_job(commands[0])) {
        Command cmd = commands[0];
        if (cmd.tree_action) {
            const int status =
                requires_fork(cmd)
                    ? run_with_command_redirections(cmd, cmd.tree_action, cmd.original_text, false)
                    : cmd.tree_action();
            set_last_single_pipeline_status(status);
            return finalize_exit(status);
        }
        std::vector<std::pair<std::string, std::string>> env_assignments;
        size_t cmd_start_idx = cmd.collect_env_assignments(env_assignments);
        const size_t original_arg_count = cmd.args.size();

        if (!cjsh_env::remove_readonly_assignments(env_assignments,
                                                   cmd_start_idx < original_arg_count)) {
            return finalize_exit(cjsh_env::readonly_assignment_exit());
        }
        if (cmd_start_idx >= original_arg_count) {
            apply_assignments_to_shell_env(env_assignments);
            const int empty_status = cmd.empty_command_status;
            if (!cmd.redirection_order.empty() || !cmd.process_substitutions.empty()) {
                const int status = run_with_command_redirections(
                    cmd, [empty_status] { return empty_status; }, "assignment", false);
                set_last_pipeline_statuses({status});
                return finalize_exit(status);
            }
            set_last_pipeline_statuses({empty_status});
            return finalize_exit(empty_status);
        }

        const bool has_temporary_env = strip_temporary_env_assignments(
            cmd, cmd_start_idx, original_arg_count, env_assignments);
        ShellScriptInterpreter* interpreter = shell ? shell->get_interpreter() : nullptr;
        const bool runs_function =
            interpreter && !cmd.args.empty() && interpreter->resolves_to_function(cmd.args[0]);
        const bool assignments_persist = has_temporary_env && !cmd.background && !runs_function &&
                                         !cmd.args.empty() && !config::is_bash_mode() &&
                                         is_posix_special_builtin(cmd.args[0]);

        if (assignments_persist) {
            apply_assignments_to_shell_env(env_assignments);
        }

        if (!runs_function && can_execute_in_process(cmd)) {
            int exit_code = 0;
            if (assignments_persist) {
                exit_code = execute_builtin_or_special_command(cmd.args);
            } else {
                TemporaryEnvAssignmentScope temp_scope(shell.get(), env_assignments);
                exit_code = execute_builtin_or_special_command(cmd.args);
            }
            set_last_pipeline_statuses({exit_code});
            return finalize_exit(exit_code);
        }

        if (runs_function) {
            auto invoke_function = [&] { return interpreter->invoke_function(cmd.args); };
            int function_exit = 0;
            if (requires_fork(cmd)) {
                bool action_invoked = false;
                TemporaryEnvAssignmentScope temp_scope(shell.get(), env_assignments);
                function_exit = run_with_command_redirections(cmd, invoke_function, cmd.args[0],
                                                              false, &action_invoked);
            } else {
                TemporaryEnvAssignmentScope temp_scope(shell.get(), env_assignments);
                function_exit = invoke_function();
            }
            set_last_pipeline_statuses({function_exit});
            return finalize_exit(function_exit);
        }

        if (is_builtin_or_special_command(cmd.args)) {
            int builtin_exit = 0;
            if (assignments_persist) {
                builtin_exit = execute_builtin_with_redirections(cmd);
            } else {
                TemporaryEnvAssignmentScope temp_scope(shell.get(), env_assignments);
                builtin_exit = execute_builtin_with_redirections(cmd);
            }
            set_last_pipeline_statuses({builtin_exit});
            return finalize_exit(builtin_exit);
        }

        ProcessSubstitutionResources proc_resources;
        try {
            proc_resources = setup_process_substitutions(cmd);
        } catch (const std::exception& e) {
            set_error(ErrorType::RUNTIME_ERROR, cmd.args.empty() ? "command" : cmd.args[0],
                      std::string(e.what()));
            set_last_pipeline_statuses({EX_OSERR});
            return finalize_exit(EX_OSERR);
        }

        const auto path_override =
            has_temporary_env ? find_path_assignment_override(env_assignments) : std::nullopt;
        std::string cached_exec_path;
        if (!cmd.args.empty()) {
            cached_exec_path =
                path_override.has_value()
                    ? cjsh_filesystem::find_executable_in_path_string(cmd.args[0], *path_override)
                    : cjsh_filesystem::resolve_executable_for_execution(cmd.args[0]);
        }

        if (auto handler_exit_code =
                run_command_not_found_handler(cmd.args, env_assignments, false, cached_exec_path)) {
            cleanup_process_substitutions(proc_resources, true);
            set_last_pipeline_statuses({*handler_exit_code});
            return finalize_exit(*handler_exit_code);
        }

        std::optional<PtyPair> output_pty;
        std::shared_ptr<OutputRelayState> output_relay;
        const bool wants_output_relay = shell_is_interactive && cmd.auto_background_on_stop_silent;
        const bool can_capture_output = wants_output_relay &&
                                        !command_has_stdout_redirection(cmd) &&
                                        !command_has_stderr_redirection(cmd);
        if (can_capture_output) {
            output_pty = create_output_pty(shell_terminal);
        }

        if (cmd.tail_exec && !pipeline_negated && !commands.back().background &&
            !cmd.auto_background_on_stop &&
            can_tail_exec_external(monitor_mode, cached_exec_path, env_assignments,
                                   output_pty.has_value(), !cmd.process_substitutions.empty())) {
            flush_standard_streams_before_fork();
            if (has_temporary_env) {
                cjsh_env::apply_env_assignments(env_assignments);
            }
            apply_child_redirections(cmd);
            reset_child_signals();
            exec_external_child(cmd.args, cached_exec_path.c_str());
        }

        auto launch_barrier =
            make_launch_barrier(monitor_mode && gives_terminal_to_jobs(), shell_terminal);

        pid_t pid = -1;
#if defined(__APPLE__) || defined(__linux__)
        if (!monitor_mode && !shell_is_interactive && !commands.back().background &&
            !has_temporary_env && cmd.process_substitutions.empty() && !output_pty.has_value() &&
            !cached_exec_path.empty() && !SignalHandler::in_substitution() &&
            !script_dispatch::build_extension_interpreter_args(cmd.args, cached_exec_path.c_str())
                 .has_value()) {
            pid = exec_internal::spawn_external_command_with_actions(cmd.args, cached_exec_path, -1,
                                                                     -1, cmd.redirection_order);
        }
#endif
        if (pid < 0) {
            pid = fork_command_child(commands.back().background);
        }

        if (pid == -1) {
            cleanup_process_substitutions(proc_resources, true);
            set_error(ErrorType::RUNTIME_ERROR, cmd.args.empty() ? "unknown" : cmd.args[0],
                      "failed to fork process: " + std::string(strerror(errno)));
            close_output_pty(output_pty);
            cjsh_filesystem::safe_close(launch_barrier[0]);
            cjsh_filesystem::safe_close(launch_barrier[1]);
            set_last_pipeline_statuses({EX_OSERR});
            return finalize_exit(EX_OSERR);
        }

        if (pid == 0) {
            const std::string command_name = cmd.args.empty() ? "command" : cmd.args[0];

            if (has_temporary_env) {
                cjsh_env::apply_env_assignments(env_assignments);
            }
            prepare_single_command_child(monitor_mode, launch_barrier, output_pty, command_name);

            apply_child_redirections(cmd);
            proc_resources.pass_argument_descriptors();

            if (path_override.has_value() && cached_exec_path.empty()) {
                report_exec_failure(cmd.args, ENOENT);
            }
            const char* exec_override =
                cached_exec_path.empty() ? nullptr : cached_exec_path.c_str();
            exec_external_child(cmd.args, exec_override);
        }

        cjsh_filesystem::safe_close(launch_barrier[0]);
        if (cmd.rollback_named_fds) {
            cmd.rollback_named_fds();  // the descriptors belong to the child
        }
        proc_resources.close_descriptors();

        if (!monitor_mode) {
            ForegroundWait foreground_wait;
            cjsh_filesystem::safe_close(launch_barrier[1]);
            // non-monitor foreground children still need to participate in
            // signal cleanup, without signaling the caller's process group.
            // negative keys keep this private record out of background job numbering.
            const int foreground_job_id = -pid;
            auto fg_job =
                make_single_process_job(pid, cmd.args[0], false, cmd.auto_background_on_stop,
                                        cmd.auto_background_on_stop_silent, false);
            {
                std::lock_guard<std::mutex> lock(jobs_mutex);
                jobs.emplace(foreground_job_id, fg_job);
            }
            const auto process_wait_signals = [&] {
                if (shell) {
                    (void)shell->process_pending_signals(false);
                } else if (auto* signal_handler = SignalHandler::instance()) {
                    (void)signal_handler->process_pending_signals(this, false);
                }
            };
            process_wait_signals();
            const auto interrupted_exit = [&] {
                cleanup_process_substitutions(proc_resources, false);
                const int code = SignalHandler::termination_signal() != 0
                                     ? 128 + SignalHandler::termination_signal()
                                     : 0;
                set_last_pipeline_statuses({code});
                return finalize_exit(code);
            };
            if (cjsh_env::exit_requested()) {
                return interrupted_exit();
            }
            int status = 0;
            const int wait_options = cmd.auto_background_on_stop ? WUNTRACED : 0;
            pid_t wpid = 0;
            const auto check_reaped = [&]() -> bool {
                std::lock_guard<std::mutex> lock(jobs_mutex);
                if (!fg_job->completed()) {
                    return false;
                }
                status = fg_job->last_status;
                wpid = pid;
                return true;
            };
            if (!check_reaped()) {
                wpid = SignalHandler::wait_for_foreground_child(pid, &status, wait_options);
                while (wpid == -1 && errno == EINTR) {
                    process_wait_signals();
                    if (cjsh_env::exit_requested()) {
                        return interrupted_exit();
                    }
                    if (check_reaped()) {
                        break;
                    }
                    wpid = SignalHandler::wait_for_foreground_child(pid, &status, wait_options);
                }
                if (wpid == -1 && errno == ECHILD) {
                    (void)check_reaped();
                }
            }
            remove_job(foreground_job_id);
            const bool child_stopped = wpid > 0 && WIFSTOPPED(status);
            if (wpid > 0 && !child_stopped) {
                ForegroundWait::child_finished(status);
            }

            if (child_stopped && cmd.auto_background_on_stop && WSTOPSIG(status) == SIGTSTP) {
                (void)kill(pid, SIGCONT);

                auto job =
                    make_single_process_job(pid, cmd.args[0], true, cmd.auto_background_on_stop,
                                            cmd.auto_background_on_stop_silent, false);
                int job_id = add_job(job);

                std::string full_command = job_display_text(cmd);
                (void)JobManager::instance().add_job(job, full_command);
                JobManager::instance().set_last_background_pid(pid);

                std::cerr << "[" << job_id << "] " << pid << " " << full_command << '\n';

                cleanup_process_substitutions(proc_resources, false);
                set_last_pipeline_statuses({0});
                return finalize_exit(0);
            }

            int exit_code = (wpid == -1) ? EX_OSERR : extract_exit_code(status);
            if (wpid == -1) {
                set_error(ErrorType::RUNTIME_ERROR, "waitpid",
                          "failed to wait for child process: " + std::string(strerror(errno)));
            } else {
                set_error_from_wait_status(cmd.args[0], status);
            }
            cleanup_process_substitutions(proc_resources, false);
            set_last_pipeline_statuses({exit_code});
            return finalize_exit(exit_code);
        }

        if (set_process_group(pid, pid) < 0) {
            warn_parent_setpgid_failure();
        }
        auto job = make_single_process_job(pid, cmd.args[0], false, cmd.auto_background_on_stop,
                                           cmd.auto_background_on_stop_silent, true);
        job->launch_barrier_fd = launch_barrier[1];
        attach_output_relay_to_job(*job, output_pty, output_relay);

        int job_id = add_job(job);
        std::string full_command = job_display_text(cmd);
        int managed_job_id = JobManager::instance().add_job(job, full_command);
        job->defer_stop_notification = cmd.auto_background_on_stop;
        put_job_in_foreground(job_id);

        const bool has_file_output =
            std::any_of(cmd.redirection_order.begin(), cmd.redirection_order.end(),
                        [](const CommandRedirection& redirection) {
                            return redirection.type == CommandRedirectionType::Output ||
                                   redirection.type == CommandRedirectionType::ForceOutput ||
                                   redirection.type == CommandRedirectionType::Append ||
                                   redirection.type == CommandRedirectionType::StderrOutput;
                        });
        if (has_file_output && cjsh_env::shell_variable_is_set("CJSH_FORCE_SYNC")) {
            sync();
        }

        int raw_exit = last_exit_code;
        cleanup_process_substitutions(proc_resources, false);
        {
            std::lock_guard<std::mutex> lock(jobs_mutex);
            auto it = jobs.find(job_id);
            if (it != jobs.end()) {
                set_last_pipeline_statuses(it->second->pipeline_statuses);
                if (it->second->completed()) {
                    JobManager::instance().remove_job(managed_job_id);
                    (void)jobs.erase(it);
                }
            } else {
                set_last_pipeline_statuses({raw_exit});
            }
        }
        return finalize_exit(raw_exit);
    }
    std::vector<pid_t> pids;
    std::vector<pid_t> stage_pids(commands.size(), -1);
    std::vector<int> stage_statuses(commands.size(), 0);
    pid_t pgid = 0;

    // allocate the whole pipe topology before forking stages. every child inherits
    // these endpoints and must close all originals once its stdin/stdout are wired.
    std::vector<std::array<int, 2>> pipes(commands.size() - 1, {-1, -1});
    std::vector<ProcessSubstitutionResources> stage_substitutions;
    auto cleanup_stage_substitutions = [&](bool terminate_children) {
        for (auto& substitutions : stage_substitutions) {
            cleanup_process_substitutions(substitutions, terminate_children);
        }
    };

    std::optional<PtyPair> output_pty;
    std::shared_ptr<OutputRelayState> output_relay;
    const bool wants_output_relay =
        shell_is_interactive && commands.back().auto_background_on_stop_silent;
    if (wants_output_relay) {
        bool can_capture_output = !command_has_stdout_redirection(commands.back());
        if (!can_capture_output) {
            for (const auto& cmd : commands) {
                if (!command_has_stderr_redirection(cmd)) {
                    can_capture_output = true;
                    break;
                }
            }
        }
        if (can_capture_output) {
            output_pty = create_output_pty(shell_terminal);
        }
    }

    auto launch_barrier = make_launch_barrier(
        monitor_mode && !commands.back().background && gives_terminal_to_jobs(), shell_terminal);
    const PipelineDescriptors pipeline_descriptors{pipes, launch_barrier, output_pty};
    const bool is_interactive =
        shell_is_interactive || config::interactive_mode || config::force_interactive;
    const bool direct_nonmonitor_pipeline =
        !monitor_mode && !is_interactive && !commands.back().background &&
        !commands.back().auto_background_on_stop && !output_pty.has_value();

    const auto fail_pipeline = [&](int status) {
        pipeline_descriptors.close_pipes();
        close_output_pty(output_pty);
        cjsh_filesystem::safe_close(launch_barrier[0]);
        cjsh_filesystem::safe_close(launch_barrier[1]);
        for (pid_t child : pids) {
            (void)kill(child, SIGTERM);
        }
        cleanup_stage_substitutions(true);
        set_last_pipeline_statuses({status});
        return finalize_exit(status);
    };

    const bool run_lastpipe_in_shell = direct_nonmonitor_pipeline && !shell_is_interactive &&
                                       commands.size() >= 2 && !commands.back().background &&
                                       !output_pty.has_value() && shell != nullptr &&
                                       shell->get_shell_option(ShellOption::Lastpipe);
    int lastpipe_stdin_fd = -1;
    std::optional<Command> lastpipe_command;

    try {
        stage_substitutions.reserve(commands.size());
        for (size_t i = 0; i < commands.size() - 1; i++) {
            if (!open_pipeline_pipe(pipes[i])) {
                set_error(ErrorType::RUNTIME_ERROR, "",
                          "failed to create pipe " + std::to_string(i + 1) +
                              " for pipeline: " + std::string(strerror(errno)));
                return fail_pipeline(EX_OSERR);
            }
        }

        for (size_t i = 0; i < commands.size(); i++) {
            Command cmd = commands[i];
            ActiveLineScope stage_line(cmd.source_line > 0 ? cmd.source_line
                                                           : ActiveLineScope::current_line());
            ProcessSubstitutionResources* substitutions = nullptr;
            if (!cmd.process_substitutions.empty()) {
                stage_substitutions.push_back(
                    setup_process_substitutions(cmd, &pipeline_descriptors));
                substitutions = &stage_substitutions.back();
                cmd.process_substitutions.clear();
            }

            if (run_lastpipe_in_shell && i + 1 == commands.size()) {
                if (substitutions != nullptr) {
                    substitutions->pass_argument_descriptors();
                }
                lastpipe_stdin_fd = std::exchange(pipes[i - 1][0], -1);
                lastpipe_command = std::move(cmd);
                break;
            }

            if (direct_nonmonitor_pipeline && !shell_is_interactive && i == 0 &&
                commands.size() >= 2 && !cmd.prepare_in_child && !cmd.tree_action &&
                cmd.redirection_order.empty() && cmd.process_substitutions.empty() &&
                cmd.assignment_word_count == 0 && !cmd.args.empty() && cmd.args[0] == "echo" &&
                !SignalHandler::in_substitution() &&
                (!shell || !shell->get_shell_option(ShellOption::Xtrace))) {
                ShellScriptInterpreter* interpreter = shell ? shell->get_interpreter() : nullptr;
                const bool is_function =
                    interpreter != nullptr && interpreter->resolves_to_function("echo");
                std::string payload;
                if (!is_function && try_format_inline_pipeline_echo(cmd.args, payload) &&
                    try_write_inline_pipe_stage(pipes[0][1], payload)) {
                    cjsh_filesystem::safe_close(std::exchange(pipes[0][1], -1));
                    stage_statuses[0] = 0;
                    continue;
                }
            }

            pid_t pid = -1;
#if defined(__APPLE__) || defined(__linux__)
            if (!monitor_mode && !shell_is_interactive && !commands.back().background &&
                !output_pty.has_value() && !cmd.prepare_in_child && !cmd.tree_action &&
                !cmd.args.empty() && cmd.assignment_word_count == 0 && substitutions == nullptr &&
                !SignalHandler::in_substitution()) {
                ShellScriptInterpreter* interpreter = shell ? shell->get_interpreter() : nullptr;
                const bool is_function =
                    interpreter != nullptr && interpreter->resolves_to_function(cmd.args[0]);
                if (!is_function) {
                    const auto plan = resolve_command_exec_plan(cmd.args);
                    if (!plan.is_builtin && !plan.cached_exec_path.empty() &&
                        !script_dispatch::build_extension_interpreter_args(
                             cmd.args, plan.cached_exec_path.c_str())
                             .has_value()) {
                        const int stage_stdin = (i > 0) ? pipes[i - 1][0] : -1;
                        const int stage_stdout = (i + 1 < commands.size()) ? pipes[i][1] : -1;
                        pid = exec_internal::spawn_external_command_with_actions(
                            cmd.args, plan.cached_exec_path, stage_stdin, stage_stdout,
                            cmd.redirection_order, &pipes);
                    }
                }
            }
#endif
            if (pid < 0) {
                pid = fork_command_child(commands.back().background);
            }

            if (pid == -1) {
                std::string cmd_name = cmd.args.empty() ? "unknown" : cmd.args[0];
                set_error(ErrorType::RUNTIME_ERROR, cmd_name,
                          "failed to create process (command " + std::to_string(i + 1) +
                              " in pipeline): " + std::string(strerror(errno)));
                return fail_pipeline(EX_OSERR);
            }

            if (pid == 0) {
                const std::string command_name = cmd.args.empty() ? "exec" : cmd.args[0];
                const auto child_error = [&](ErrorType type, const std::string& message) {
                    child_exit_with_error(type, command_name, message);
                };

                if (monitor_mode && i == 0) {
                    pgid = getpid();
                }

                if (monitor_mode && set_process_group(0, pgid) < 0) {
                    const int saved_errno = errno;
                    child_error(ErrorType::RUNTIME_ERROR, "failed to set process group in child: " +
                                                              std::string(strerror(saved_errno)));
                }

                wait_for_launch_and_reset_signals(launch_barrier);
                if (!monitor_mode && commands.back().background) {
                    ignore_interrupts_in_async_list();
                }
                // POSIX assigns the null input before the redirections, so <&0 reads it too.
                if (!monitor_mode && commands.back().background && i == 0 &&
                    (config::is_posix_mode() || job_utils::command_consumes_terminal_stdin(cmd))) {
                    int null_fd = open("/dev/null", O_RDONLY);
                    if (null_fd >= 0) {
                        (void)dup2(null_fd, STDIN_FILENO);
                        (void)close(null_fd);
                    }
                }
                if (i > 0 && dup2(pipes[i - 1][0], STDIN_FILENO) == -1) {
                    const int saved_errno = errno;
                    child_error(ErrorType::RUNTIME_ERROR,
                                std::string("dup2 pipe input failed: ") + strerror(saved_errno));
                }

                if (i + 1 < commands.size() && dup2(pipes[i][1], STDOUT_FILENO) == -1) {
                    const int saved_errno = errno;
                    child_error(ErrorType::RUNTIME_ERROR,
                                std::string("dup2 pipe output failed: ") + strerror(saved_errno));
                }

                // inherited unused writers would keep downstream readers from
                // seeing EOF even after the actual producing stage exits. close them
                // before the redirections, which may reuse the same descriptor numbers.
                pipeline_descriptors.close_pipes();
                if (substitutions != nullptr) {
                    substitutions->pass_argument_descriptors();
                }

                try {
                    if (cmd.prepare_in_child || cmd.tree_action) {
                        SignalHandler::enter_subshell();
                        trap_manager_enter_subshell();
                    }
                    if (cmd.prepare_in_child) {
                        Command expanded;
                        expanded.source_line = cmd.source_line;
                        const int status = cmd.prepare_in_child(expanded);
                        if (status != 0) {
                            finish_shell_child(status);
                        }
                        cmd = std::move(expanded);
                        shell->inherit_job_process_group();
                    }

                    if ((output_pty.has_value() && i == commands.size() - 1 &&
                         !command_has_stdout_redirection(cmd)) &&
                        (dup2(output_pty->slave_fd, STDOUT_FILENO) == -1)) {
                        const int saved_errno = errno;
                        child_error(ErrorType::RUNTIME_ERROR,
                                    std::string("dup2 output relay stdout failed: ") +
                                        strerror(saved_errno));
                    }

                    if ((output_pty.has_value() && !command_has_stderr_redirection(cmd)) &&
                        (dup2(output_pty->slave_fd, STDERR_FILENO) == -1)) {
                        const int saved_errno = errno;
                        child_error(ErrorType::RUNTIME_ERROR,
                                    std::string("dup2 output relay stderr failed: ") +
                                        strerror(saved_errno));
                    }

                    close_output_pty(output_pty);

                    if (!cmd.process_substitutions.empty()) {
                        // Keep a shell process to remove the FIFOs after the stage exits.
                        cmd.subshell_job = true;
                        const int result = execute_pipeline({std::move(cmd)});
                        print_error_if_needed(result);
                        finish_shell_child(result);
                    }
                    std::vector<std::pair<std::string, std::string>> env_assignments;
                    const size_t prefix = cmd.collect_env_assignments(env_assignments);
                    const bool has_temporary_env = strip_temporary_env_assignments(
                        cmd, prefix, cmd.args.size(), env_assignments);
                    if (cmd.args.empty() && !cmd.tree_action) {
                        child_exit_with_error(
                            ErrorType::INVALID_ARGUMENT, "",
                            "command " + std::to_string(i + 1) + " in pipeline is empty");
                    }
                    if (!cjsh_env::remove_readonly_assignments(env_assignments, true)) {
                        _exit(1);
                    }
                    if (has_temporary_env) {
                        cjsh_env::apply_env_assignments(env_assignments);
                    }
                    ShellScriptInterpreter* interpreter =
                        shell ? shell->get_interpreter() : nullptr;
                    // POSIX: the redirections of trap end with the command. The EXIT trap action
                    // then writes to the descriptors of the subshell, as in dash and yash. trap
                    // starts no command, so the copies cannot keep a pipe of a caller open.
                    if (config::is_posix_mode() && !cmd.tree_action &&
                        !cmd.redirection_order.empty()) {
                        const size_t name = command_name_index(cmd.args);
                        if (name < cmd.args.size() && cmd.args[name] == "trap" &&
                            (name > 0 ||
                             !(interpreter && interpreter->resolves_to_function("trap")))) {
                            SignalHandler::enter_subshell();
                            trap_manager_enter_subshell();
                            finish_shell_child(execute_builtin_with_redirections(std::move(cmd)));
                        }
                    }
                    // explicit redirections override pipeline wiring in source order.
                    // a stage can intentionally read from a file instead of its upstream pipe.
                    apply_child_redirections(cmd);

                    if (cmd.tree_action) {
                        if (cmd.subshell_stage && interpreter) {
                            interpreter->run_next_subshell_in_place();
                        }
                        finish_shell_child(cmd.tree_action());
                    }
                    if (interpreter && interpreter->resolves_to_function(cmd.args[0])) {
                        SignalHandler::enter_subshell();
                        trap_manager_enter_subshell();
                        finish_shell_child(interpreter->invoke_function(cmd.args));
                    }
                    const auto path_override = has_temporary_env
                                                   ? find_path_assignment_override(env_assignments)
                                                   : std::nullopt;
                    const auto plan =
                        resolve_command_exec_plan(cmd.args, std::nullopt, false, path_override);
                    if (plan.is_builtin) {
                        SignalHandler::enter_subshell();
                        trap_manager_enter_subshell();
                    } else if (path_override.has_value() && plan.cached_exec_path.empty()) {
                        report_exec_failure(cmd.args, ENOENT);
                    }
                    exec_builtin_or_external_child(cmd.args, plan.is_builtin,
                                                   plan.cached_exec_path);
                } catch (...) {
                    exec_utils::exit_child_after_exception();
                }
            }

            if (pgid == 0) {
                pgid = pid;
            }

            if (monitor_mode && set_process_group(pid, pgid) < 0) {
                if (errno != EACCES && errno != EPERM) {
                    set_error(ErrorType::RUNTIME_ERROR, "setpgid",
                              "failed to set process group ID in pipeline parent: " +
                                  std::string(strerror(errno)));
                }
            }

            pids.push_back(pid);
            stage_pids[i] = pid;
            if (substitutions != nullptr) {
                substitutions->close_descriptors();
            }
        }

        pipeline_descriptors.close_pipes();
        pipes.clear();
        cjsh_filesystem::safe_close(std::exchange(launch_barrier[0], -1));

        if (output_pty.has_value()) {
            cjsh_filesystem::safe_close(std::exchange(output_pty->slave_fd, -1));
            output_relay = start_output_relay(std::exchange(output_pty->master_fd, -1),
                                              !commands.back().background);
        }

    } catch (const std::exception& e) {
        cjsh_filesystem::safe_close(std::exchange(lastpipe_stdin_fd, -1));
        set_error(ErrorType::RUNTIME_ERROR, "pipeline",
                  "Error executing pipeline: " + std::string(e.what()));
        print_last_error();
        return fail_pipeline(1);
    }

    if (direct_nonmonitor_pipeline) {
        cjsh_filesystem::safe_close(std::exchange(launch_barrier[1], -1));
        const std::string job_name =
            commands[0].args.empty() ? commands[0].original_text : commands[0].args.front();
        // Register the job before the last stage runs in this process. A wait in that
        // stage can reap these children, and the job then keeps their statuses.
        const int foreground_job_id = pids.empty() ? 0 : -pids.back();
        std::shared_ptr<Job> fg_job;
        if (!pids.empty()) {
            fg_job = std::make_shared<Job>(0, pgid, pids, job_name, false, false);
            std::lock_guard<std::mutex> lock(jobs_mutex);
            jobs.emplace(foreground_job_id, fg_job);
        }
        if (lastpipe_command.has_value()) {
            const int saved_stdin = save_fd_high(STDIN_FILENO);
            const auto restore_stdin = [&] {
                if (saved_stdin >= 0) {
                    (void)dup2(saved_stdin, STDIN_FILENO);
                    cjsh_filesystem::safe_close(saved_stdin);
                } else {
                    (void)close(STDIN_FILENO);
                }
            };
            if (lastpipe_stdin_fd >= 0) {
                (void)dup2(lastpipe_stdin_fd, STDIN_FILENO);
                cjsh_filesystem::safe_close(std::exchange(lastpipe_stdin_fd, -1));
            }
            int last_status = 0;
            try {
                Command stage = std::move(*lastpipe_command);
                lastpipe_command.reset();
                bool ready = true;
                if (stage.prepare_in_child) {
                    Command expanded;
                    expanded.source_line = stage.source_line;
                    const int prep_status = stage.prepare_in_child(expanded);
                    if (prep_status != 0) {
                        last_status = prep_status;
                        ready = false;
                    } else {
                        stage = std::move(expanded);
                    }
                }
                if (ready) {
                    stage.negate_pipeline = false;
                    const auto last_argument = stage.tree_action || stage.args.empty()
                                                   ? std::nullopt
                                                   : std::optional<std::string>(stage.args.back());
                    last_status = execute_pipeline({std::move(stage)});
                    if (last_argument) {
                        cjsh_env::set_underscore_variable(*last_argument);
                    }
                }
            } catch (...) {
                restore_stdin();
                if (fg_job) {
                    remove_job(foreground_job_id);
                }
                throw;
            }
            restore_stdin();
            stage_statuses.back() = last_status;
        }
        last_foreground_sigint = false;
        int last_stage_wait_status = 0;
        bool has_last_stage_wait_status = false;

        if (!pids.empty()) {
            ForegroundWait foreground_wait;
            const auto process_wait_signals = [&] {
                if (shell) {
                    (void)shell->process_pending_signals(false);
                } else if (auto* signal_handler = SignalHandler::instance()) {
                    (void)signal_handler->process_pending_signals(this, false);
                }
            };
            const auto interrupted_exit = [&] {
                cleanup_stage_substitutions(false);
                const int code = SignalHandler::termination_signal() != 0
                                     ? 128 + SignalHandler::termination_signal()
                                     : 0;
                set_last_pipeline_statuses({code});
                return finalize_exit(code);
            };
            process_wait_signals();
            if (cjsh_env::exit_requested()) {
                return interrupted_exit();
            }

            size_t pid_idx = 0;
            for (size_t idx = 0; idx < stage_pids.size(); ++idx) {
                const pid_t child_pid = stage_pids[idx];
                if (child_pid <= 0) {
                    continue;
                }
                const size_t current_pid_idx = pid_idx++;
                const auto check_reaped_stage = [&]() -> bool {
                    std::lock_guard<std::mutex> lock(jobs_mutex);
                    if (fg_job->remaining_pids.count(child_pid) != 0) {
                        return false;
                    }
                    stage_statuses[idx] = fg_job->pipeline_statuses[current_pid_idx];
                    if (idx + 1 == stage_pids.size()) {
                        last_stage_wait_status = fg_job->last_status;
                        has_last_stage_wait_status = true;
                    }
                    return true;
                };
                if (check_reaped_stage()) {
                    continue;
                }
                int status = 0;
                bool reaped_by_trap = false;
                pid_t wpid = SignalHandler::wait_for_foreground_child(child_pid, &status, 0);
                while (wpid == -1 && errno == EINTR) {
                    process_wait_signals();
                    if (cjsh_env::exit_requested()) {
                        return interrupted_exit();
                    }
                    if (check_reaped_stage()) {
                        reaped_by_trap = true;
                        break;
                    }
                    wpid = SignalHandler::wait_for_foreground_child(child_pid, &status, 0);
                }
                if (reaped_by_trap) {
                    continue;
                }
                if (wpid == child_pid) {
                    {
                        std::lock_guard<std::mutex> lock(jobs_mutex);
                        (void)fg_job->remaining_pids.erase(child_pid);
                    }
                    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGINT) {
                        SignalHandler::note_startup_interrupt();
                    }
                    stage_statuses[idx] = extract_exit_code(status);
                    if (idx + 1 == stage_pids.size()) {
                        last_stage_wait_status = status;
                        has_last_stage_wait_status = true;
                    }
                } else if (errno == ECHILD && check_reaped_stage()) {
                    continue;
                } else {
                    if (errno != ECHILD) {
                        set_error(
                            ErrorType::RUNTIME_ERROR, "waitpid",
                            "failed to wait for child process: " + std::string(strerror(errno)));
                    }
                    stage_statuses[idx] = EX_OSERR;
                }
            }
            remove_job(foreground_job_id);
            if (has_last_stage_wait_status) {
                ForegroundWait::child_finished(last_stage_wait_status);
                last_foreground_sigint = WIFSIGNALED(last_stage_wait_status) &&
                                         WTERMSIG(last_stage_wait_status) == SIGINT;
                const Command& last = commands.back();
                set_error_from_wait_status(
                    last.args.empty() ? last.original_text : last.args.front(),
                    last_stage_wait_status);
            }
        }

        cleanup_stage_substitutions(false);
        set_last_pipeline_statuses(stage_statuses);
        int raw_exit = stage_statuses.back();
        raw_exit = apply_pipefail(raw_exit, stage_statuses);
        return finalize_exit(raw_exit);
    }

    const std::string job_name =
        commands[0].args.empty() ? commands[0].original_text : commands[0].args.front();
    auto job =
        std::make_shared<Job>(0, pgid, pids, job_name + (commands.size() > 1 ? " | ..." : ""),
                              commands.back().background, monitor_mode);
    job->suppress_notifications =
        g_command_not_found_handler_depth.load(std::memory_order_relaxed) > 0;
    job->auto_background_on_stop = commands.back().auto_background_on_stop;
    job->auto_background_on_stop_silent = commands.back().auto_background_on_stop_silent;
    job->output_relay = output_relay;
    job->launch_barrier_fd = launch_barrier[1];

    int job_id = add_job(job);

    std::string pipeline_command;
    for (size_t i = 0; i < commands.size(); ++i) {
        if (i > 0) {
            pipeline_command += " | ";
        }
        pipeline_command += job_display_text(commands[i]);
    }
    int new_job_id = JobManager::instance().add_job(job, pipeline_command);
    job->defer_stop_notification = commands.back().auto_background_on_stop;

    if (job->background) {
        JobManager::instance().set_last_background_pid(pids.empty() ? -1 : pids.back());
    }

    int raw_exit = last_exit_code;

    if (job->background) {
        put_job_in_background(job_id);
        if (!job->suppress_notifications && prints_job_notices()) {
            if (config::is_posix_mode() || config::is_bash_mode()) {
                // POSIX: the format is "[%d] %d\n". Like Bash, the process ID is the value of $!.
                std::cerr << "[" << new_job_id << "] " << (pids.empty() ? pgid : pids.back())
                          << '\n';
            } else {
                std::cerr << "[" << new_job_id << "] " << pgid << " " << job->command_name << '\n';
            }
        }
        raw_exit = 0;
    } else {
        put_job_in_foreground(job_id);
        // Only a foreground pipeline ends its process substitutions here. A background pipeline
        // keeps them, as bash does, and their FIFO directory stays until the children exit.
        for (auto& substitutions : stage_substitutions) {
            cleanup_process_substitutions(substitutions, false);
        }

        std::lock_guard<std::mutex> lock(jobs_mutex);
        auto it = jobs.find(job_id);
        if (it != jobs.end()) {
            if (it->second->completed()) {
                JobManager::instance().remove_job(new_job_id);
                raw_exit = extract_exit_code(it->second->last_status);
                set_last_pipeline_statuses(it->second->pipeline_statuses);
                raw_exit = apply_pipefail(raw_exit, it->second->pipeline_statuses);
                (void)jobs.erase(it);
            } else {
                raw_exit = last_exit_code;
            }
        } else {
            set_last_pipeline_statuses({raw_exit});
        }
    }

    return finalize_exit(raw_exit);
}

// run an action with parent-process redirections, restoring descriptors on normal
// return or caught failure unless persistence was requested. action_invoked reports
// that the action returned, distinguishing setup failure from its numeric status.
int Exec::run_with_command_redirections(Command& cmd, const std::function<int()>& action,
                                        const std::string& command_name, bool persist_fd_changes,
                                        bool* action_invoked, bool preserve_action_fds) {
    if (action_invoked) {
        *action_invoked = false;
    }

    std::vector<int> redirected_fds;
    redirected_fds.reserve(cmd.redirection_order.size() + (preserve_action_fds ? 3U : 1U));
    if (preserve_action_fds) {
        redirected_fds = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
    }
    int highest_fd = 9;
    auto record_fd = [&](int fd, bool redirected) {
        if (fd >= 0) {
            highest_fd = std::max(highest_fd, fd);
            if (redirected && std::find(redirected_fds.begin(), redirected_fds.end(), fd) ==
                                  redirected_fds.end()) {
                redirected_fds.push_back(fd);
            }
        }
    };
    // Bash leaves the descriptor of {name}>file open unless varredir_close is set.
    const bool close_named =
        shell != nullptr && shell->get_shell_option(ShellOption::VarredirClose);
    for (const auto& redirection : cmd.redirection_order) {
        const int fd = redirection.destination_fd();
        const bool keep = !close_named && std::find(cmd.named_fds.begin(), cmd.named_fds.end(),
                                                    fd) != cmd.named_fds.end();
        record_fd(fd, !keep);
        record_fd(redirection.target_fd, false);
        if (redirection.type == CommandRedirectionType::BothOutput) {
            record_fd(STDERR_FILENO, true);
        }
    }
    std::sort(redirected_fds.begin(), redirected_fds.end());
    if (highest_fd == std::numeric_limits<int>::max()) {
        set_error(ErrorType::RUNTIME_ERROR, command_name, "file descriptor is too large", {});
        return EX_OSERR;
    }

    // backups must not occupy any descriptor named by the command, including duplication
    // sources: otherwise saving stdout could make an invalid `1>&10` unexpectedly succeed.
    auto duplicate_fd = [&](int fd) {
        const int min_fd = highest_fd + 1;
        int dup_fd = -1;
#ifdef F_DUPFD_CLOEXEC
        dup_fd = fcntl(fd, F_DUPFD_CLOEXEC, min_fd);
        if (dup_fd != -1) {
            return dup_fd;
        }
#endif
        dup_fd = fcntl(fd, F_DUPFD, min_fd);
        if ((dup_fd != -1) && (fcntl(dup_fd, F_SETFD, FD_CLOEXEC) == -1)) {
            cjsh_filesystem::safe_close(dup_fd);
            return -1;
        }

        return dup_fd;
    };

    // a loop or function can launch foreground jobs while its redirections are active.
    // keep the owned terminal handle usable even when the command redirects or closes it,
    // including persistent `exec` redirections.
    if (owns_shell_terminal &&
        std::binary_search(redirected_fds.begin(), redirected_fds.end(), shell_terminal)) {
        const int terminal_copy = duplicate_fd(shell_terminal);
        if (terminal_copy == -1) {
            set_error(ErrorType::RUNTIME_ERROR, command_name,
                      "failed to preserve the controlling terminal", {});
            return EX_OSERR;
        }
        cjsh_filesystem::safe_close(shell_terminal);
        shell_terminal = terminal_copy;
    }

    struct SavedDescriptor {
        int fd;
        int backup;
        int flags;
    };
    std::vector<SavedDescriptor> saved_descriptors;
    saved_descriptors.reserve(redirected_fds.size());
    auto close_backups = [&] {
        for (const auto& saved : saved_descriptors) {
            cjsh_filesystem::safe_close(saved.backup);
        }
    };
    for (int fd : redirected_fds) {
        const int flags = fcntl(fd, F_GETFD);
        // originally closed descriptors must become closed again, not copies of
        // stdin or some arbitrary backup. retain flags for descriptors that were open.
        if (flags == -1 && errno == EBADF) {
            saved_descriptors.push_back({fd, -1, -1});
            continue;
        }
        const int backup = flags == -1 ? -1 : duplicate_fd(fd);
        if (backup == -1) {
            close_backups();
            set_error(ErrorType::RUNTIME_ERROR, command_name,
                      "failed to save original file descriptors", {});
            return EXIT_FAILURE;
        }
        saved_descriptors.push_back({fd, backup, flags});
    }

    ProcessSubstitutionResources proc_resources;
    // The descriptors close before the wait, so a >( ) reader sees the end of its input.
    auto restore_descriptors = [&](bool terminate_process_subs) {
        read_command_flush_buffer();
        if (terminate_process_subs) {
            for (const int fd : cmd.named_fds) {
                cjsh_filesystem::safe_close(fd);
            }
        }
        if (!persist_fd_changes) {
            for (const auto& saved : saved_descriptors) {
                if (saved.backup == -1) {
                    cjsh_filesystem::safe_close(saved.fd);
                } else {
                    (void)cjsh_filesystem::safe_dup2(saved.backup, saved.fd);
                    // dup2 clears FD_CLOEXEC, so only a set flag needs restoring.
                    if (saved.flags != 0) {
                        (void)fcntl(saved.fd, F_SETFD, saved.flags);
                    }
                }
            }
        }
        close_backups();
        if (persist_fd_changes && !terminate_process_subs) {
            detach_redirected_substitutions(proc_resources);
        }
        cleanup_process_substitutions(proc_resources, terminate_process_subs);
    };

    try {
        // earlier output belongs to the current descriptors, not to the redirections.
        read_command_flush_buffer();
        (void)flush_output_streams();
        proc_resources = setup_process_substitutions(cmd);

        ErrorInfo redirection_error;
        if (!apply_ordered_redirections(cmd, [&](ErrorType type, const std::string& message) {
                redirection_error = {type, "", message, {}};
            })) {
            // Report the error while the earlier redirections of the command apply, as Bash
            // and dash do. A negated pipeline gives status 0, and no later step prints the
            // error of a status 0.
            set_error(redirection_error);
            print_last_error();
            restore_descriptors(true);
            if (cmd.rollback_named_fds) {
                cmd.rollback_named_fds();
            }
            return EXIT_FAILURE;  // a failed redirection is status 1, as in bash
        }
        proc_resources.close_descriptors(true);
        proc_resources.pass_argument_descriptors();

        int exit_code = 0;
        try {
            exit_code = action();
        } catch (const std::runtime_error& error) {
            auto* interpreter = shell ? shell->get_interpreter() : nullptr;
            if (interpreter == nullptr) {
                throw;
            }
            // Report the error here, so the redirections of the command apply to it.
            exit_code = interpreter->handle_runtime_exception(error);
        }
        if (action_invoked) {
            *action_invoked = true;
        }

        // flush the action's output before returning descriptors to their caller;
        // buffered bytes must not leak to the restored destination afterward.
        read_command_flush_buffer();
        exit_code = report_write_error(command_name, flush_output_streams(), exit_code);

        restore_descriptors(false);
        return exit_code;
    } catch (const std::exception& e) {
        restore_descriptors(true);
        if (cmd.rollback_named_fds) {
            cmd.rollback_named_fds();
        }
        set_error(ErrorType::RUNTIME_ERROR, command_name, std::string(e.what()));
        return EX_OSERR;
    }
}
