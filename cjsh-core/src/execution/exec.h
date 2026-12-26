/*
  exec.h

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

#ifndef CJSH_CORE_SRC_EXECUTION_EXEC_H
#define CJSH_CORE_SRC_EXECUTION_EXEC_H

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <sys/types.h>

#include "error_out.h"
#include "job_state.h"  // IWYU pragma: export

struct Command;
struct CommandRedirection;
namespace cjsh_env {
struct PreparedCommand;
}

class Exec {
   private:
    // Process substitutions replace their text in the arguments of cmd, which the action reads.
    int run_with_command_redirections(Command& cmd, const std::function<int()>& action,
                                      const std::string& command_name, bool persist_fd_changes,
                                      bool* action_invoked = nullptr,
                                      bool preserve_action_fds = true);
    int add_job(const std::shared_ptr<Job>& job);
    void remove_job(int job_id);
    void put_job_in_foreground(int job_id);
    // True when this shell gives the terminal to a foreground job before the job runs.
    bool gives_terminal_to_jobs() const;
    void put_job_in_background(int job_id);
    void wait_for_job(int job_id);
    void set_error(const ErrorInfo& error);
    void set_error(ErrorType type, const std::string& command = "", const std::string& message = "",
                   const std::vector<std::string>& suggestions = {});
    void print_last_error();

    std::mutex error_mutex;
    std::mutex jobs_mutex;
    std::map<int, std::shared_ptr<Job>> jobs;
    int next_job_id = 1;
    pid_t shell_pgid;
    int shell_terminal;
    bool owns_shell_terminal = false;
    bool shell_is_interactive;
    int last_exit_code = 0;
    bool last_foreground_sigint = false;
    std::vector<int> last_pipeline_statuses;
    std::uint64_t pipeline_status_seq = 0;
    ErrorInfo last_error;
    bool last_error_reported = false;

    bool handle_empty_args(const std::vector<std::string>& args);
    std::optional<int> handle_prepared_assignments(const cjsh_env::PreparedCommand& command);
    std::optional<int> run_command_not_found_handler(
        const std::vector<std::string>& args,
        const std::vector<std::pair<std::string, std::string>>& assignments, bool is_builtin,
        const std::string& cached_exec_path);
    bool requires_fork(const Command& cmd) const;
    bool can_execute_in_process(const Command& cmd) const;
    int execute_builtin_with_redirections(Command cmd);
    void set_error_from_wait_status(const std::string& command, int status);
    void warn_parent_setpgid_failure();

    Job* find_job_locked(int job_id);
    Job* find_job_and_set_output_forwarding_locked(int job_id, bool forward);
    void resume_job(Job& job);
    void report_missing_job(int job_id);

   public:
    Exec();
    ~Exec();

    int execute_prepared_command_sync(cjsh_env::PreparedCommand command);
    // Do the redirections of CMD and run ACTION with them. CMD then names the descriptors that
    // result, so each file opens one time. The caller closes the descriptors in KEPT after the
    // command starts. INVOKED is false when a redirection failed.
    int pin_command_redirections(Command& cmd, const std::function<int()>& action,
                                 std::vector<int>& kept, bool& invoked);
    int execute_pipeline(const std::vector<Command>& commands);
    std::shared_ptr<Job> find_job_by_pid(pid_t pid);
    std::map<int, std::shared_ptr<Job>> get_jobs();
    void terminate_all_child_process(int signal = SIGTERM);
    void abandon_all_child_processes();
    void remove_job_by_pgid(pid_t pgid);

    void print_error_if_needed(int exit_code);
    void set_last_single_pipeline_status(int status);
    void set_last_pipeline_statuses(std::vector<int> statuses);
    const std::vector<int>& get_last_pipeline_statuses() const;
    std::uint64_t get_pipeline_status_seq() const {
        return pipeline_status_seq;
    }
    void clear_foreground_interrupt() {
        last_foreground_sigint = false;
    }

    // True when SIGINT killed the last foreground job of this command line.
    bool foreground_job_interrupted() const {
        return last_foreground_sigint;
    }

    // Record how a foreground job ended. SIGINT for the job can end a script too.
    void note_foreground_job_end(const Job& job);
};

namespace exec_utils {

// The exit status for a command that exec did not start. POSIX gives 127 to a command that the
// shell does not find, and 126 to a command that it finds but cannot start. A path that the
// system cannot resolve counts as "not found", as in dash and zsh.
inline int exec_failure_exit_code(int exec_errno) {
    switch (exec_errno) {
        case ENOENT:
        case ENOTDIR:
        case ELOOP:
        case ENAMETOOLONG:
            return 127;
        default:
            return 126;
    }
}

namespace detail {
extern pid_t g_capture_child;
}  // namespace detail

inline bool has_capture_child() {
    return detail::g_capture_child != 0;
}

struct CommandOutput {
    std::string output;
    int exit_code;
    bool success;
    std::string error_output;
};

// Run one builtin in this process with stdout captured, instead of in a forked child.
// The caller must know that the builtin writes only a small, bounded amount of output
// and changes no shell state. Returns nullopt, with nothing run, when capture fails.
std::optional<CommandOutput> run_builtin_with_stdout_capture(const std::vector<std::string>& args);

// Spawn one external command directly with stdout captured into a pipe.
// Returns nullopt without running the command when the fork path is needed.
std::optional<CommandOutput> spawn_external_with_stdout_capture(
    const std::vector<std::string>& args, const std::string& exec_path,
    const std::vector<CommandRedirection>& redirections = {});

CommandOutput execute_with_stdout_capture(const std::function<int()>& child_executor,
                                          bool suppress_stderr = true);

// End this process when it is a capture child whose parent shell is gone. A killed
// parent cannot read the output, so the child must not run on. Call at safe points.
void exit_if_capture_parent_gone();
bool is_capture_child();

// Wait for a child of a foreground command. Retry after a signal, but return -1 with
// errno EINTR when an untrapped signal ends the shell.
pid_t wait_for_child(pid_t pid, int* status);
// Return the exit status for a shell error that stopped a forked child: 128 plus
// the terminating signal, else the status that the error requested, else 2 in
// POSIX mode and 1 in the native dialect.
int exception_exit_status() noexcept;

// End a forked child after an exception. The exception must not unwind into the
// child's copy of the parent's stack. Flush the output and exit with
// exception_exit_status().
[[noreturn]] void exit_child_after_exception() noexcept;

// The process environment as NAME=value strings. Take it on the main thread.
std::vector<std::string> environment_snapshot();

struct SpawnedOutput {
    pid_t pid = -1;
    int fd = -1;
};

// The caller owns the descriptor and must reap the child.
SpawnedOutput spawn_output_reader(const std::vector<std::string>& args,
                                  const std::vector<std::string>& environment,
                                  bool separate_process_group);

// Run a program with posix_spawn and capture its stdout. It uses no shell state, so a
// worker thread can call it. A name without '/' is searched in the PATH of environment.
// stdin and stderr are /dev/null.
CommandOutput capture_spawned_output(const std::vector<std::string>& args,
                                     const std::vector<std::string>& environment);

// Capture stderr separately so diagnostics do not become part of the stdout protocol.
CommandOutput execute_command_vector_for_output_with_progress(
    const std::vector<std::string>& args, const std::function<void()>& progress_callback,
    unsigned int progress_interval_ms = 250,
    const std::function<bool()>& cancellation_callback = {});

}  // namespace exec_utils

#endif  // CJSH_CORE_SRC_EXECUTION_EXEC_H
