/*
  signal_handler.h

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

#ifndef CJSH_CORE_SRC_EXECUTION_SIGNAL_HANDLER_H
#define CJSH_CORE_SRC_EXECUTION_SIGNAL_HANDLER_H

#include <pthread.h>  // IWYU pragma: keep
#include <signal.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class Exec;

struct SignalProcessingResult {
    bool sigint = false;
    bool sighup = false;
    bool sigterm = false;
    std::vector<int> trapped_signals;
};

class SignalMask {
   private:
    sigset_t old_mask{};
    bool active;

   public:
    explicit SignalMask(int signum);

    explicit SignalMask(const std::vector<int>& signals);

    ~SignalMask();
    const sigset_t* previous_mask() const {
        return active ? &old_mask : nullptr;
    }

    SignalMask(const SignalMask&) = delete;
    SignalMask& operator=(const SignalMask&) = delete;
};
enum class SignalDisposition : std::uint8_t {
    DEFAULT,
    IGNORE,
    TRAPPED,
    SYSTEM
};

struct SignalInfo {
    int signal;
    const char* name;
    const char* description;
    bool can_trap;
};

struct SignalState {
    SignalDisposition disposition = SignalDisposition::DEFAULT;
};

class SignalHandler {
   public:
    SignalHandler();
    ~SignalHandler();

    void setup_signal_handlers();
    void setup_interactive_handlers();

    SignalProcessingResult process_pending_signals(Exec* executor, bool reap_children = true);
    static bool has_pending_signals() {
        return s_signal_pending.load(std::memory_order_acquire);
    }
    static void reap_pending_children(Exec* executor, bool managed_jobs_only = false);
    static bool has_pending_termination_signal();
    static int pending_exit_signal();
    // Wait as waitpid does. Fail with EINTR also when an untrapped SIGHUP or SIGTERM
    // arrived before the wait began.
    static pid_t wait_for_foreground_child(pid_t target, int* status, int options);
    static void prepare_substitution_child();
    static bool has_controlling_terminal();
    static pid_t fork_substitution_member(bool background = false);
#if defined(__APPLE__) || defined(__linux__)
    static sigset_t child_default_signals();
#endif
    static bool in_substitution() {
        return s_substitution_pid != 0;
    }
    static bool owns_substitution_group();
    [[noreturn]] static void terminate_by_signal(int signum);
    static void prepare_nested_substitution_child();
    static bool take_pending_sigint();
    static void note_startup_interrupt();
    static bool has_startup_interrupt_flag() {
        return s_startup_interrupt_received != 0;
    }
    static bool startup_interrupted();
    static int termination_signal();
    static void begin_shutdown();
    static bool shutting_down();
    static bool executing_trap() {
        return s_executing_trap;
    }
    // True when the CHLD action must still run for a child process that ended.
    static bool child_trap_pending();
    // Run that CHLD action now.
    static void run_pending_child_trap();
    // A wait call collected a child process while SIGCHLD was blocked. macOS then drops the
    // signal, so the caller reports the child here.
    static void note_child_ended();
    static void finish_shutdown();
    static SignalHandler* instance();
    static const std::vector<SignalInfo>& available_signals();

    static int name_to_signal(const std::string& name);
    static int parse_trap_signal_token(const std::string& token);
    static std::string signal_to_name(int signum, bool strip_sig_prefix = false);
    static std::vector<std::pair<int, std::string>> trap_signal_names();
    static bool is_valid_signal(int signum);
    static bool is_forked_child();
    static void enter_subshell();

    static void set_signal_disposition(int signum, SignalDisposition disp);
    static void ignore_signal(int signum);
    static void restore_signal_disposition(int signum, const struct sigaction& action);
    static bool inherited_ignored(int signum);
    static bool child_ignored(int signum);

    static bool interrupt_pending() {
        return s_sigint_received != 0;
    }

   private:
    void signal_unblock_all();
    friend void reset_child_signals();
    static void observe_signal(int signum);
    static void unobserve_signal(int signum);
    static bool is_signal_observed(int signum);
    static void signal_handler(int signum);

    static std::atomic<SignalHandler*> s_instance;

    static volatile sig_atomic_t s_sigint_received;
    static volatile sig_atomic_t s_startup_interrupt_received;
    static volatile sig_atomic_t s_sigchld_received;
    // A SIGCHLD arrived while a CHLD trap was set, and its action did not run yet.
    static volatile sig_atomic_t s_sigchld_trap;
    static volatile sig_atomic_t s_sighup_received;
    static volatile sig_atomic_t s_sigterm_received;
    static volatile sig_atomic_t s_sigquit_received;
    static volatile sig_atomic_t s_sigtstp_received;
    static volatile sig_atomic_t s_sigusr1_received;
    static volatile sig_atomic_t s_sigusr2_received;
    static volatile sig_atomic_t s_sigabrt_received;
    static volatile sig_atomic_t s_sigalrm_received;
    static volatile sig_atomic_t s_sigwinch_received;
    static volatile sig_atomic_t s_sigpipe_received;
    static volatile sig_atomic_t s_sigttin_received;
    static volatile sig_atomic_t s_sigttou_received;
    static volatile sig_atomic_t s_sigcont_received;
    static volatile sig_atomic_t s_other_received[NSIG];

    static std::atomic<bool> s_signal_pending;
    static bool has_direct_pending_signal();
    static const std::vector<SignalInfo>& signal_table();
    static pid_t s_main_pid;
    static pid_t s_handler_pid;
    static volatile sig_atomic_t s_substitution_pid;
    static volatile sig_atomic_t s_termination_signal;
    static volatile sig_atomic_t s_shutting_down;
    static bool s_executing_trap;
    static std::atomic<int> s_foreground_waits;
    static std::unordered_map<int, struct sigaction> s_inherited_actions;

    static std::unordered_map<int, SignalState> s_signal_states;
    static volatile sig_atomic_t s_observed_signals[NSIG];
    static bool s_child_policy_cache_valid;
    static std::array<bool, NSIG> s_child_ignored_cache;
    static std::array<bool, NSIG> s_signal_modified;
#if defined(__APPLE__) || defined(__linux__)
    static sigset_t s_child_default_signals;
#endif
    static void rebuild_child_policy_cache();
    static void invalidate_child_policy_cache();
    static void mark_signal_modified(int signum);

    void restore_original_handlers();
    static void install_signal_handler(int signum, struct sigaction* old_action,
                                       bool restart = true, bool override_ignored = false);
    static void process_trapped_signal(int signum);
    static bool sigint_ends_shell();

    friend class ForegroundWait;
};

// Decision D6: while a non-interactive shell waits for a foreground child, it holds
// an untrapped SIGINT. After the wait, the shell exits by SIGINT only if the child
// also died from SIGINT. A child that handles SIGINT lets the script continue.
// POSIX mode exits by SIGINT after the wait in each case.
class ForegroundWait {
   public:
    ForegroundWait();
    ~ForegroundWait();
    ForegroundWait(const ForegroundWait&) = delete;
    ForegroundWait& operator=(const ForegroundWait&) = delete;

    static void child_finished(int status);
};

void reset_child_signals();

// A signal check in the middle of a command holds one. Trap actions then wait for the
// check at the end of the command, where the status of the command is current.
class TrapHold {
   public:
    TrapHold();
    ~TrapHold();
    TrapHold(const TrapHold&) = delete;
    TrapHold& operator=(const TrapHold&) = delete;
};

// Restore the running shell's handlers and mask if exec returns with an error.
class ExecSignalGuard {
   public:
    ExecSignalGuard();
    ~ExecSignalGuard();
    ExecSignalGuard(const ExecSignalGuard&) = delete;
    ExecSignalGuard& operator=(const ExecSignalGuard&) = delete;

   private:
    std::vector<std::pair<int, struct sigaction>> actions;
    sigset_t mask{};
};

// Call start with every signal blocked on this thread. A thread that start creates
// inherits that mask, so the shell's signal handlers run only on the main thread.
template <typename Start>
decltype(auto) with_signals_blocked(Start&& start) {
    sigset_t all_signals;
    sigset_t previous;
    (void)sigfillset(&all_signals);
    (void)pthread_sigmask(SIG_BLOCK, &all_signals, &previous);
    struct RestoreMask {
        sigset_t mask;
        ~RestoreMask() {
            (void)pthread_sigmask(SIG_SETMASK, &mask, nullptr);
        }
    } restore{previous};
    return std::forward<Start>(start)();
}

#endif  // CJSH_CORE_SRC_EXECUTION_SIGNAL_HANDLER_H
