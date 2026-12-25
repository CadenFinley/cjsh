/*
  signal_handler.cpp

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

#include "signal_handler.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "error_out.h"
#include "exec.h"
#include "isocline.h"
#include "job_control.h"
#include "numeric_utils.h"
#include "pipeline_status_utils.h"
#include "read_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "trap_command.h"

// separate asynchronous signal receipt from shell work at execution safe points.
// foreground waiters can dispatch traps without surrendering child wait statuses;
// shutdown coordination stays live until cjsh.cpp has released shell resources.

// restore the caller's exact mask on scope exit, including signals that were
// already blocked. a failed block operation must not trigger a later restoration.
SignalMask::SignalMask(int signum) : active(false) {
    sigset_t mask{};
    sigemptyset(&mask);
    sigaddset(&mask, signum);
    if (sigprocmask(SIG_BLOCK, &mask, &old_mask) == 0) {
        active = true;
    }
}

SignalMask::SignalMask(const std::vector<int>& signals) : active(false) {
    if (signals.empty()) {
        return;
    }
    sigset_t mask{};
    sigemptyset(&mask);
    for (int sig : signals) {
        sigaddset(&mask, sig);
    }
    if (sigprocmask(SIG_BLOCK, &mask, &old_mask) == 0) {
        active = true;
    }
}

SignalMask::~SignalMask() {
    if (active) {
        (void)sigprocmask(SIG_SETMASK, &old_mask, nullptr);
    }
}

std::atomic<SignalHandler*> SignalHandler::s_instance(nullptr);

SignalHandler* SignalHandler::instance() {
    return s_instance.load(std::memory_order_acquire);
}

// these flags coalesce receipt rather than counting deliveries. direct flags also
// keep work visible when a consumer clears the shared pending hint but leaves a
// specific action, such as child reaping, for its owning waiter.
namespace {
volatile sig_atomic_t substitution_owner = 0;
}  // namespace

volatile sig_atomic_t SignalHandler::s_substitution_pid = 0;

volatile sig_atomic_t SignalHandler::s_sigint_received = 0;
volatile sig_atomic_t SignalHandler::s_startup_interrupt_received = 0;
volatile sig_atomic_t SignalHandler::s_sigchld_received = 0;
volatile sig_atomic_t SignalHandler::s_sighup_received = 0;
volatile sig_atomic_t SignalHandler::s_sigterm_received = 0;
volatile sig_atomic_t SignalHandler::s_sigquit_received = 0;
volatile sig_atomic_t SignalHandler::s_sigtstp_received = 0;
volatile sig_atomic_t SignalHandler::s_sigusr1_received = 0;
volatile sig_atomic_t SignalHandler::s_sigusr2_received = 0;
volatile sig_atomic_t SignalHandler::s_sigabrt_received = 0;
volatile sig_atomic_t SignalHandler::s_sigalrm_received = 0;
volatile sig_atomic_t SignalHandler::s_sigwinch_received = 0;
volatile sig_atomic_t SignalHandler::s_sigpipe_received = 0;
volatile sig_atomic_t SignalHandler::s_sigttin_received = 0;
volatile sig_atomic_t SignalHandler::s_sigttou_received = 0;
volatile sig_atomic_t SignalHandler::s_sigcont_received = 0;

std::atomic<bool> SignalHandler::s_signal_pending(false);
pid_t SignalHandler::s_main_pid = 0;
pid_t SignalHandler::s_handler_pid = 0;
volatile sig_atomic_t SignalHandler::s_termination_signal = 0;
volatile sig_atomic_t SignalHandler::s_shutting_down = 0;
bool SignalHandler::s_executing_trap = false;
std::atomic<int> SignalHandler::s_foreground_waits{0};
std::unordered_map<int, struct sigaction> SignalHandler::s_inherited_actions;
volatile sig_atomic_t SignalHandler::s_observed_signals[NSIG] = {};
volatile sig_atomic_t SignalHandler::s_other_received[NSIG] = {};
std::unordered_map<int, SignalState> SignalHandler::s_signal_states;
bool SignalHandler::s_child_policy_cache_valid = false;
std::array<bool, NSIG> SignalHandler::s_child_ignored_cache = {};
std::array<bool, NSIG> SignalHandler::s_signal_modified = {};
#if defined(__APPLE__) || defined(__linux__)
sigset_t SignalHandler::s_child_default_signals{};
#endif

// share platform-supported names and capabilities with trap and job builtins.
// pseudo-traps are added separately; they are not operating-system signals.
const std::vector<SignalInfo>& SignalHandler::signal_table() {
    static const std::vector<SignalInfo> kSignalTable = {
#ifdef SIGHUP
        {SIGHUP, "SIGHUP", "Terminal hung up", true},
#endif
#ifdef SIGINT
        {SIGINT, "SIGINT", "Interrupt (Ctrl+C)", true},
#endif
#ifdef SIGQUIT
        {SIGQUIT, "SIGQUIT", "Quit with core dump (Ctrl+\\)", true},
#endif
#ifdef SIGILL
        {SIGILL, "SIGILL", "Illegal instruction", true},
#endif
#ifdef SIGTRAP
        {SIGTRAP, "SIGTRAP", "Trace/breakpoint trap", true},
#endif
#ifdef SIGABRT
        {SIGABRT, "SIGABRT", "Abort", true},
#endif
#ifdef SIGBUS
        {SIGBUS, "SIGBUS", "Bus error (misaligned address)", true},
#endif
#ifdef SIGFPE
        {SIGFPE, "SIGFPE", "Floating point exception", true},
#endif
#ifdef SIGKILL
        {SIGKILL, "SIGKILL", "Kill (cannot be caught or ignored)", false},
#endif
#ifdef SIGUSR1
        {SIGUSR1, "SIGUSR1", "User-defined signal 1", true},
#endif
#ifdef SIGUSR2
        {SIGUSR2, "SIGUSR2", "User-defined signal 2", true},
#endif
#ifdef SIGSEGV
        {SIGSEGV, "SIGSEGV", "Segmentation violation", true},
#endif
#ifdef SIGPIPE
        {SIGPIPE, "SIGPIPE", "Broken pipe", true},
#endif
#ifdef SIGALRM
        {SIGALRM, "SIGALRM", "Alarm clock", true},
#endif
#ifdef SIGTERM
        {SIGTERM, "SIGTERM", "Termination", true},
#endif
#ifdef SIGCHLD
        {SIGCHLD, "SIGCHLD", "Child status changed", true},
#endif
#ifdef SIGCONT
        {SIGCONT, "SIGCONT", "Continue executing if stopped", true},
#endif
#ifdef SIGSTOP
        {SIGSTOP, "SIGSTOP", "Stop executing (cannot be caught or ignored)", false},
#endif
#ifdef SIGTSTP
        {SIGTSTP, "SIGTSTP", "Terminal stop (Ctrl+Z)", true},
#endif
#ifdef SIGTTIN
        {SIGTTIN, "SIGTTIN", "Background process trying to read from TTY", true},
#endif
#ifdef SIGTTOU
        {SIGTTOU, "SIGTTOU", "Background process trying to write to TTY", true},
#endif
#ifdef SIGURG
        {SIGURG, "SIGURG", "Urgent condition on socket", true},
#endif
#ifdef SIGXCPU
        {SIGXCPU, "SIGXCPU", "CPU time limit exceeded", true},
#endif
#ifdef SIGXFSZ
        {SIGXFSZ, "SIGXFSZ", "File size limit exceeded", true},
#endif
#ifdef SIGVTALRM
        {SIGVTALRM, "SIGVTALRM", "Virtual timer expired", true},
#endif
#ifdef SIGPROF
        {SIGPROF, "SIGPROF", "Profiling timer expired", true},
#endif
#ifdef SIGWINCH
        {SIGWINCH, "SIGWINCH", "Window size change", true},
#endif
#ifdef SIGIO
        {SIGIO, "SIGIO", "I/O now possible", true},
#endif
#ifdef SIGPWR
        {SIGPWR, "SIGPWR", "Power failure restart", true},
#endif
#ifdef SIGSYS
        {SIGSYS, "SIGSYS", "Bad system call", true},
#endif
#ifdef SIGINFO
        {SIGINFO, "SIGINFO", "Information request", true},
#endif
    };

    return kSignalTable;
}

const std::vector<SignalInfo>& SignalHandler::available_signals() {
    return signal_table();
}

SignalHandler::SignalHandler() {
    // children can receive signals before exec resets their handlers. record
    // the owning shell now, before any fork, so those signals keep child defaults.
    s_main_pid = getpid();
    s_handler_pid = s_main_pid;
    s_startup_interrupt_received = 0;
    s_inherited_actions.clear();
    s_signal_states.clear();
    s_signal_modified.fill(false);
    invalidate_child_policy_cache();
    for (auto& observed : s_observed_signals) {
        observed = 0;
    }
    // capture inherited dispositions before installing shell policy. inherited
    // ignores must remain distinguishable from ignores used only by the shell.
    for (const auto& info : signal_table()) {
        struct sigaction action{};
        if (sigaction(info.signal, nullptr, &action) == 0) {
            s_inherited_actions[info.signal] = action;
            if (action.sa_handler != SIG_DFL && action.sa_handler != SIG_IGN) {
                mark_signal_modified(info.signal);
            }
        }
    }
    rebuild_child_policy_cache();
    signal_unblock_all();
    s_instance.store(this);
}

void SignalHandler::invalidate_child_policy_cache() {
    s_child_policy_cache_valid = false;
}

void SignalHandler::mark_signal_modified(int signum) {
    if (signum > 0 && signum < NSIG) {
        s_signal_modified[static_cast<size_t>(signum)] = true;
    }
}

void SignalHandler::rebuild_child_policy_cache() {
    s_child_ignored_cache.fill(false);
#if defined(__APPLE__) || defined(__linux__)
    (void)sigemptyset(&s_child_default_signals);
#endif
    for (const auto& info : available_signals()) {
        if (!info.can_trap) {
            continue;
        }
        const auto state_it = s_signal_states.find(info.signal);
        const bool ignored = inherited_ignored(info.signal) ||
                             (state_it != s_signal_states.end() &&
                              state_it->second.disposition == SignalDisposition::IGNORE);
        if (info.signal > 0 && info.signal < NSIG) {
            s_child_ignored_cache[static_cast<size_t>(info.signal)] = ignored;
#if defined(__APPLE__) || defined(__linux__)
            if (!ignored) {
                (void)sigaddset(&s_child_default_signals, info.signal);
            }
#endif
        }
    }
    s_child_policy_cache_valid = true;
}

bool SignalHandler::inherited_ignored(int signum) {
    auto it = s_inherited_actions.find(signum);
    return it != s_inherited_actions.end() && it->second.sa_handler == SIG_IGN;
}

// children retain inherited and user-requested ignores, but not shell-only SYSTEM
// dispositions such as ignoring SIGPIPE while a builtin writes to a closed pipe.
bool SignalHandler::child_ignored(int signum) {
    if (signum > 0 && signum < NSIG) {
        if (!s_child_policy_cache_valid) {
            rebuild_child_policy_cache();
        }
        return s_child_ignored_cache[static_cast<size_t>(signum)];
    }
    auto it = s_signal_states.find(signum);
    return inherited_ignored(signum) ||
           (it != s_signal_states.end() && it->second.disposition == SignalDisposition::IGNORE);
}

#if defined(__APPLE__) || defined(__linux__)
sigset_t SignalHandler::child_default_signals() {
    if (!s_child_policy_cache_valid) {
        rebuild_child_policy_cache();
    }
    return s_child_default_signals;
}
#endif

// prepare a child or exec replacement without carrying shell handlers or blocked
// launch signals into the new program. preserve ignores selected by child policy.
void reset_child_signals() {
    if (!SignalHandler::s_child_policy_cache_valid) {
        SignalHandler::rebuild_child_policy_cache();
    }
    for (const auto& info : SignalHandler::available_signals()) {
        if (!info.can_trap) {
            continue;
        }
        if (info.signal > 0 && info.signal < NSIG &&
            !SignalHandler::s_signal_modified[static_cast<size_t>(info.signal)]) {
            continue;
        }
        (void)signal(info.signal, SignalHandler::child_ignored(info.signal) ? SIG_IGN : SIG_DFL);
    }
    sigset_t set{};
    sigemptyset(&set);
    (void)sigprocmask(SIG_SETMASK, &set, nullptr);
}

// exec runs in the shell process, so save dispositions and the mask before using
// child policy. successful exec never returns; failure unwinds this guard instead.
ExecSignalGuard::ExecSignalGuard() {
    (void)sigprocmask(SIG_SETMASK, nullptr, &mask);
    for (const auto& info : SignalHandler::available_signals()) {
        struct sigaction action{};
        if (info.can_trap && sigaction(info.signal, nullptr, &action) == 0) {
            actions.emplace_back(info.signal, action);
        }
    }
    reset_child_signals();
}

ExecSignalGuard::~ExecSignalGuard() {
    for (const auto& [signum, action] : actions) {
        (void)sigaction(signum, &action, nullptr);
    }
    (void)sigprocmask(SIG_SETMASK, &mask, nullptr);
}

int SignalHandler::termination_signal() {
    return s_termination_signal;
}

// cjsh.cpp blocks terminating signals around the transition into shutdown. later
// untrapped termination is recorded without scheduling another cleanup sequence.
void SignalHandler::begin_shutdown() {
    s_shutting_down = 1;
}

bool SignalHandler::shutting_down() {
    return s_shutting_down != 0;
}

void SignalHandler::finish_shutdown() {
    // cleanup is complete. signals arriving after this point can take their
    // default action directly, without touching shell objects during teardown.
    for (int signum : {SIGHUP, SIGTERM}) {
        if (!child_ignored(signum) && !is_signal_observed(signum)) {
            (void)signal(signum, SIG_DFL);
        }
    }
    const int signum = s_termination_signal;
    if (signum == 0) {
        return;
    }
    // re-raise after cleanup so the parent can observe signal death rather than
    // only a numeric exit code. _exit is the fallback if delivery does not end us.
    (void)fflush(nullptr);
    terminate_by_signal(signum);
}

void SignalHandler::terminate_by_signal(int signum) {
    (void)signal(signum, SIG_DFL);
    sigset_t mask{};
    sigemptyset(&mask);
    sigaddset(&mask, signum);
    (void)sigprocmask(SIG_UNBLOCK, &mask, nullptr);
    (void)kill(getpid(), signum);
    _exit(128 + signum);
}

bool SignalHandler::has_direct_pending_signal() {
    return s_sigint_received != 0 || s_sigchld_received != 0 || s_sighup_received != 0 ||
           s_sigterm_received != 0 || s_sigttin_received != 0 || s_sigttou_received != 0 ||
           s_sigquit_received != 0 || s_sigtstp_received != 0 || s_sigusr1_received != 0 ||
           s_sigusr2_received != 0 || s_sigabrt_received != 0 || s_sigalrm_received != 0 ||
           s_sigcont_received != 0 || s_sigwinch_received != 0 || s_sigpipe_received != 0;
}

bool SignalHandler::has_pending_termination_signal() {
    return s_sighup_received != 0 || s_sigterm_received != 0 ||
           (s_sigint_received != 0 && sigint_ends_shell());
}

bool SignalHandler::sigint_ends_shell() {
    return !config::interactive_mode && !is_signal_observed(SIGINT);
}

ForegroundWait::ForegroundWait() {
    (void)SignalHandler::s_foreground_waits.fetch_add(1);
}

ForegroundWait::~ForegroundWait() {
    (void)SignalHandler::s_foreground_waits.fetch_sub(1);
}

void ForegroundWait::child_finished(int status) {
    if (SignalHandler::s_sigint_received == 0 || !SignalHandler::sigint_ends_shell()) {
        return;
    }
    SignalHandler::s_sigint_received = 0;
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGINT) {
        if (SignalHandler::s_termination_signal == 0) {
            SignalHandler::s_termination_signal = SIGINT;
        }
        cjsh_env::request_exit();
    }
}

// an untrapped hangup or termination ends the shell. a waiter stops for it, but
// keeps waiting after a trapped signal so the child's output and status stay whole.
int SignalHandler::pending_exit_signal() {
    if (s_sighup_received != 0 && !is_signal_observed(SIGHUP)) {
        return SIGHUP;
    }
    return s_sigterm_received != 0 && !is_signal_observed(SIGTERM) ? SIGTERM : 0;
}

pid_t SignalHandler::wait_for_foreground_child(pid_t target, int* status, int options) {
    pid_t waited = -1;
    int wait_error = EINTR;
    {
        // A signal between a check and a blocking waitpid would wait for the child to end.
        // Block the signals, and let pselect unblock them atomically.
        const SignalMask mask({SIGCHLD, SIGHUP, SIGTERM});
        // Without a handler, SIGCHLD does not end pselect. Some forked shells have none.
        struct sigaction child_action{};
        (void)sigaction(SIGCHLD, nullptr, &child_action);
        const bool needs_handler =
            child_action.sa_handler == SIG_DFL || child_action.sa_handler == SIG_IGN;
        if (needs_handler) {
            struct sigaction wake{};
            wake.sa_handler = [](int) {};
            (void)sigaction(SIGCHLD, &wake, nullptr);
        }
        if (pending_exit_signal() == 0) {
            waited = waitpid(target, status, options | WNOHANG);
            if (waited == 0) {
                (void)pselect(0, nullptr, nullptr, nullptr, nullptr, mask.previous_mask());
                waited = waitpid(target, status, options | WNOHANG);
            }
            if (waited < 0) {
                wait_error = errno;
            } else if (waited == 0) {
                waited = -1;
            }
        }
        if (needs_handler) {
            (void)sigaction(SIGCHLD, &child_action, nullptr);
        }
    }
    errno = wait_error;
    return waited;
}

bool SignalHandler::take_pending_sigint() {
    if (s_sigint_received == 0) {
        return false;
    }

    s_sigint_received = 0;
    return true;
}

SignalHandler::~SignalHandler() {
    restore_original_handlers();
    s_instance.store(nullptr);
}

int SignalHandler::name_to_signal(const std::string& name) {
    std::string search_name = name;
    for (char& c : search_name) {
        c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    }

    if (search_name.size() > 3 && search_name.compare(0, 3, "SIG") == 0) {
        search_name = search_name.substr(3);
    }

    for (const auto& signal : signal_table()) {
        std::string signal_name = signal.name;
        if (signal_name.size() > 3 && signal_name.substr(0, 3) == "SIG") {
            signal_name = signal_name.substr(3);
        }

        if (signal_name == search_name) {
            return signal.signal;
        }
    }

    int signal_number = 0;
    return numeric_utils::parse_int_strict(name, signal_number) ? signal_number : -1;
}

// reserve internal ids for shell events before validating real signal names.
// these pseudo-traps never pass through sigaction or the asynchronous handler.
int SignalHandler::parse_trap_signal_token(const std::string& token) {
    std::string search_name = token;
    for (char& c : search_name) {
        c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    }

    if (search_name == "EXIT" || token == "0") {
        return 0;
    }
    if (search_name == "ERR") {
        return -2;
    }
    if (search_name == "DEBUG") {
        return -3;
    }
    if (search_name == "RETURN") {
        return -4;
    }

    int signal = name_to_signal(search_name);
    if (signal <= 0 && token != "0") {
        return -1;
    }
    if (signal == 0) {
        return 0;
    }
    if (!is_valid_signal(signal)) {
        return -1;
    }
    return signal;
}

std::string SignalHandler::signal_to_name(int signum, bool strip_sig_prefix) {
    for (const auto& signal : signal_table()) {
        if (signal.signal != signum || signal.name == nullptr) {
            continue;
        }

        std::string name(signal.name);
        if (strip_sig_prefix && name.rfind("SIG", 0) == 0) {
            return name.substr(3);
        }
        return name;
    }

    return std::to_string(signum);
}

std::vector<std::pair<int, std::string>> SignalHandler::trap_signal_names() {
    std::vector<std::pair<int, std::string>> names;
    const auto& table = signal_table();
    names.reserve(table.size() + 4);
    for (const auto& signal : table) {
        if (signal.name == nullptr) {
            continue;
        }
        (void)names.emplace_back(signal.signal, signal_to_name(signal.signal, true));
    }

    (void)names.emplace_back(0, "EXIT");
    (void)names.emplace_back(-2, "ERR");
    (void)names.emplace_back(-3, "DEBUG");
    (void)names.emplace_back(-4, "RETURN");
    return names;
}

bool SignalHandler::is_valid_signal(int signum) {
    if (signum <= 0) {
        return false;
    }
    const auto& table = signal_table();
    return std::any_of(table.begin(), table.end(),
                       [signum](const auto& signal_info) { return signal_info.signal == signum; });
}

bool SignalHandler::is_forked_child() {
    pid_t current_pid = getpid();
    if (s_main_pid == 0) {
        s_main_pid = current_pid;
        s_handler_pid = current_pid;
        return false;
    }
    return current_pid != s_main_pid;
}

void SignalHandler::enter_subshell() {
    const pid_t pid = getpid();
    if (s_handler_pid == pid) {
        return;
    }
    sigset_t all_signals{};
    sigset_t previous_mask{};
    (void)sigfillset(&all_signals);
    const bool blocked = sigprocmask(SIG_BLOCK, &all_signals, &previous_mask) == 0;

    s_signal_pending.store(false, std::memory_order_relaxed);
    s_sigint_received = 0;
    s_startup_interrupt_received = 0;
    s_sigchld_received = 0;
    s_sighup_received = 0;
    s_sigterm_received = 0;
    s_sigquit_received = 0;
    s_sigtstp_received = 0;
    s_sigusr1_received = 0;
    s_sigusr2_received = 0;
    s_sigabrt_received = 0;
    s_sigalrm_received = 0;
    s_sigwinch_received = 0;
    s_sigpipe_received = 0;
    s_sigttin_received = 0;
    s_sigttou_received = 0;
    s_sigcont_received = 0;
    for (auto& received : s_other_received) {
        received = 0;
    }
    s_termination_signal = 0;
    s_shutting_down = 0;
    s_executing_trap = false;

    for (auto& [signum, state] : s_signal_states) {
        if (state.disposition == SignalDisposition::TRAPPED) {
            unobserve_signal(signum);
            if (!child_ignored(signum)) {
                struct sigaction current{};
                if (sigaction(signum, nullptr, &current) == 0 && current.sa_handler != SIG_IGN) {
                    struct sigaction dfl{};
                    dfl.sa_handler = SIG_DFL;
                    sigemptyset(&dfl.sa_mask);
                    (void)sigaction(signum, &dfl, nullptr);
                }
            }
            state.disposition = SignalDisposition::DEFAULT;
        }
    }
    for (auto& observed : s_observed_signals) {
        observed = 0;
    }

    s_handler_pid = pid;
    invalidate_child_policy_cache();
    if (blocked) {
        (void)sigprocmask(SIG_SETMASK, &previous_mask, nullptr);
    }
}

void SignalHandler::signal_unblock_all() {
    sigset_t iset{};
    sigemptyset(&iset);
    (void)sigprocmask(SIG_SETMASK, &iset, nullptr);
}

// Only interactive shells can trap signals they inherited as ignored.
void SignalHandler::set_signal_disposition(int signum, SignalDisposition disp) {
    if (!is_valid_signal(signum)) {
        return;
    }

    if (signum == SIGKILL || signum == SIGSTOP ||
        (inherited_ignored(signum) && !config::interactive_mode)) {
        return;
    }

    SignalState& state = s_signal_states[signum];
    struct sigaction sa{};
    sigemptyset(&sa.sa_mask);

    switch (disp) {
        case SignalDisposition::DEFAULT: {
            if (config::interactive_mode) {
                auto inherited_it = s_inherited_actions.find(signum);
                if (inherited_it != s_inherited_actions.end() &&
                    inherited_it->second.sa_handler == SIG_IGN) {
                    inherited_it->second.sa_handler = SIG_DFL;
                }
            }
            const bool interactive_job_control =
                config::interactive_mode && shell != nullptr && shell->is_job_control_enabled();
            const bool shell_system_ignore =
                config::interactive_mode &&
                (signum == SIGQUIT || signum == SIGTERM ||
                 (interactive_job_control &&
                  (signum == SIGTSTP || signum == SIGTTIN || signum == SIGTTOU)));
            if (config::interactive_mode && signum == SIGINT) {
                install_signal_handler(signum, nullptr, false, true);
                state.disposition = SignalDisposition::SYSTEM;
                invalidate_child_policy_cache();
                observe_signal(signum);
            } else if (shell_system_ignore) {
                sa.sa_handler = SIG_IGN;
                sa.sa_flags = 0;
                if (sigaction(signum, &sa, nullptr) == 0) {
                    state.disposition = SignalDisposition::SYSTEM;
                    mark_signal_modified(signum);
                    invalidate_child_policy_cache();
                    unobserve_signal(signum);
                }
            } else {
                sa.sa_handler = SIG_DFL;
                sa.sa_flags = 0;
                if (sigaction(signum, &sa, nullptr) == 0) {
                    state.disposition = SignalDisposition::DEFAULT;
                    mark_signal_modified(signum);
                    invalidate_child_policy_cache();
                    unobserve_signal(signum);
                }
            }
            break;
        }

        case SignalDisposition::IGNORE: {
            sa.sa_handler = SIG_IGN;
            sa.sa_flags = 0;
            if (sigaction(signum, &sa, nullptr) == 0) {
                state.disposition = SignalDisposition::IGNORE;
                mark_signal_modified(signum);
                invalidate_child_policy_cache();
                unobserve_signal(signum);
            }
            break;
        }

        case SignalDisposition::TRAPPED: {
            if (config::interactive_mode) {
                auto inherited_it = s_inherited_actions.find(signum);
                if (inherited_it != s_inherited_actions.end() &&
                    inherited_it->second.sa_handler == SIG_IGN) {
                    inherited_it->second.sa_handler = SIG_DFL;
                }
            }
            install_signal_handler(signum, nullptr, signum == SIGCHLD, config::interactive_mode);
            state.disposition = SignalDisposition::TRAPPED;
            invalidate_child_policy_cache();
            observe_signal(signum);

            break;
        }

        default:
            break;
    }
}

void SignalHandler::ignore_signal(int signum) {
    set_signal_disposition(signum, SignalDisposition::IGNORE);
}

void SignalHandler::restore_signal_disposition(int signum, const struct sigaction& action) {
    if (sigaction(signum, &action, nullptr) != 0) {
        return;
    }
    auto& state = s_signal_states[signum];
    state.disposition = action.sa_handler == SIG_IGN   ? SignalDisposition::SYSTEM
                        : action.sa_handler == SIG_DFL ? SignalDisposition::DEFAULT
                                                       : SignalDisposition::SYSTEM;
    mark_signal_modified(signum);
    invalidate_child_policy_cache();
    unobserve_signal(signum);
}

void SignalHandler::install_signal_handler(int signum, struct sigaction* old_action, bool restart,
                                           bool override_ignored) {
    if (!override_ignored && inherited_ignored(signum)) {
        if (old_action) {
            (void)sigaction(signum, nullptr, old_action);
        }
        return;
    }
    struct sigaction sa{};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sigfillset(&sa.sa_mask);

    sa.sa_flags = 0;

    // exit-causing and trapped signals must interrupt waitpid/read loops so deferred
    // dispatch can promptly reach managed jobs and wait can return. SIGCHLD and
    // cosmetic signals remain restartable.
    if (restart && signum != SIGINT && signum != SIGHUP && signum != SIGTERM) {
        sa.sa_flags |= SA_RESTART;
    }

    if (sigaction(signum, &sa, old_action) == 0) {
        mark_signal_modified(signum);
    }
}

// evaluate traps only from normal execution. prevent nested trap dispatch and
// restore the interrupted command's status rather than exposing the trap's result.
void SignalHandler::process_trapped_signal(int signum) {
    if (trap_manager_has_trap(signum) && !s_executing_trap) {
        const int saved_status =
            numeric_utils::parse_exit_status_or(cjsh_env::get_shell_variable_value("?"), 0);
        s_executing_trap = true;
        trap_manager_execute_trap(signum);
        s_executing_trap = false;
        pipeline_status_utils::set_last_status_env(saved_status);
    }
}

void SignalHandler::note_startup_interrupt() {
    // keep cancellation after a waiter or builtin consumes the pending SIGINT.
    // foreground children have their own process group, so their wait status can
    // be the only evidence of Ctrl-C available to the shell.
    if (config::interactive_mode && cjsh_env::startup_active() && !is_forked_child()) {
        s_startup_interrupt_received = 1;
    }
}

bool SignalHandler::startup_interrupted() {
    return s_startup_interrupt_received != 0 && cjsh_env::startup_active() && !is_forked_child();
}

void SignalHandler::prepare_substitution_child() {
    SignalMask mask({SIGHUP, SIGTERM});
    enter_subshell();
    trap_manager_enter_subshell();
    // The parent owns the jobs that existed before the fork.
    shell->executor->abandon_all_child_processes();
    s_substitution_pid = getpid();
    if (substitution_owner == 0) {
        substitution_owner = s_substitution_pid;
    }
    s_sighup_received = 0;
    s_sigterm_received = 0;
    for (const int signum : {SIGHUP, SIGTERM, SIGINT, SIGQUIT}) {
        if (!child_ignored(signum)) {
            unobserve_signal(signum);
            install_signal_handler(signum, nullptr);
        }
    }
}

bool SignalHandler::owns_substitution_group() {
    return substitution_owner != 0 && substitution_owner == getpid() &&
           getpgrp() != substitution_owner;
}

bool SignalHandler::has_controlling_terminal() {
    const int tty = open("/dev/tty", O_RDONLY | O_NOCTTY | O_CLOEXEC);
    if (tty < 0) {
        return false;
    }
    (void)close(tty);
    return true;
}

pid_t SignalHandler::fork_substitution_member(bool background) {
    read_command_flush_buffer();
    if (!owns_substitution_group()) {
        return fork();
    }
    // Keep foreground commands with other readers of the controlling terminal.
    if (!background && has_controlling_terminal()) {
        return fork();
    }
    const pid_t original_group = getpgrp();
    SignalMask mask({SIGINT, SIGQUIT, SIGHUP, SIGTERM});
    if (setpgid(0, 0) < 0) {
        return -1;
    }
    const pid_t pid = fork();
    const int fork_error = errno;
    if (pid != 0 && setpgid(0, original_group) < 0 && exec_utils::is_capture_child()) {
        // The original group vanished while its shell was exiting, so nothing reads the capture.
        // A process substitution of "exec" outlives its shell, and continues in its own group.
        (void)kill(-substitution_owner, SIGKILL);
        _exit(128 + SIGHUP);
    }
    errno = fork_error;
    return pid;
}

void SignalHandler::prepare_nested_substitution_child() {
    if (s_substitution_pid != 0 && s_substitution_pid != getpid()) {
        prepare_substitution_child();
    }
}

// asynchronous entry point: do not add allocation, ordinary diagnostics, or trap
// evaluation here. record work and wake readline where needed; child defaults and
// immediate non-interactive interrupt/quit exits are handled directly below.
void SignalHandler::signal_handler(int signum) {
    // the interrupted code may read errno after this handler returns.
    struct ErrnoGuard {
        int saved = errno;
        ~ErrnoGuard() {
            errno = saved;
        }
    } errno_guard;
    if ((signum == SIGINT || signum == SIGQUIT || signum == SIGCONT || signum == SIGTSTP) &&
        owns_substitution_group()) {
        (void)kill(-substitution_owner, signum);
    }
    // a child still carrying this handler must not mutate the parent's copied
    // shell state. restore the signal's default action and deliver it again,
    // unless this subshell explicitly trapped the signal.
    const bool handled_in_subshell = (getpid() == s_handler_pid) && is_signal_observed(signum);
    if (is_forked_child() && !handled_in_subshell &&
        ((signum != SIGHUP && signum != SIGTERM) || getpid() != s_substitution_pid)) {
        struct sigaction sa{};
        sa.sa_handler = SIG_DFL;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        (void)sigaction(signum, &sa, nullptr);
        (void)raise(signum);
        return;
    }

    bool is_observed = is_signal_observed(signum);
    if (signum == SIGTERM && !is_observed && config::interactive_mode && config::is_posix_mode() &&
        !is_forked_child()) {
        return;
    }
    if ((signum == SIGHUP || signum == SIGTERM) && shutting_down()) {
        if (!is_observed && s_termination_signal == 0) {
            s_termination_signal = signum;
        }
        return;
    }
    bool should_mark_pending = is_observed;

    switch (signum) {
        case SIGINT: {
            // record only. a non-interactive shell decides at a safe point (D6).
            s_sigint_received = 1;
            note_startup_interrupt();
            ic_notify_readline();
            should_mark_pending = true;
            break;
        }

        case SIGCHLD: {
            s_sigchld_received = 1;
            ic_notify_readline();
            should_mark_pending = true;
            break;
        }

        case SIGHUP: {
            s_sighup_received = 1;
            ic_notify_readline();
            should_mark_pending = true;
            break;
        }

        case SIGTERM: {
            s_sigterm_received = 1;
            // dispatch traps and cleanup outside the asynchronous handler.
            ic_notify_readline();
            should_mark_pending = true;
            break;
        }

        case SIGQUIT: {
            s_sigquit_received = 1;
            should_mark_pending = true;

            if ((!is_observed) && (!config::interactive_mode)) {
                _exit(128 + SIGQUIT);
            }

            break;
        }

        case SIGTSTP: {
            s_sigtstp_received = 1;
            should_mark_pending = true;
            break;
        }

#ifdef SIGUSR1
        case SIGUSR1: {
            s_sigusr1_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGUSR2
        case SIGUSR2: {
            s_sigusr2_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGABRT
        case SIGABRT: {
            s_sigabrt_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGCONT
        case SIGCONT: {
            s_sigcont_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGALRM
        case SIGALRM: {
            s_sigalrm_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGWINCH
        case SIGWINCH: {
            s_sigwinch_received = 1;
            should_mark_pending = true;
            // this is currently disabled as this lets isocline know about terminal resizing, which
            // is currently broken.

            break;
        }
#endif

#ifdef SIGPIPE
        case SIGPIPE: {
            if (!is_observed) {
                return;
            }
            s_sigpipe_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGTTIN
        case SIGTTIN: {
            s_sigttin_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

#ifdef SIGTTOU
        case SIGTTOU: {
            s_sigttou_received = 1;
            should_mark_pending = true;
            break;
        }
#endif

        default: {
            // signals without their own flag, such as SIGURG, reach a trap only from here.
            if (is_observed) {
                s_other_received[signum] = 1;
            }
            break;
        }
    }

    if (should_mark_pending) {
        s_signal_pending.store(true, std::memory_order_release);
    }
}

static struct sigaction ignore_signal_action() {
    struct sigaction action{};
    action.sa_handler = SIG_IGN;
    sigfillset(&action.sa_mask);
    return action;
}

// install shell process policy after its foreground startup handshake. ignored
// tty signals allow terminal handoff; child setup later restores child policy.
void SignalHandler::setup_signal_handlers() {
    if (config::interactive_mode) {
        const struct sigaction sa = ignore_signal_action();
        (void)sigaction(SIGPIPE, &sa, nullptr);
        mark_signal_modified(SIGPIPE);
        s_signal_states[SIGPIPE].disposition = SignalDisposition::SYSTEM;
        (void)sigaction(SIGTTOU, &sa, nullptr);
        mark_signal_modified(SIGTTOU);
        (void)sigaction(SIGTTIN, &sa, nullptr);
        mark_signal_modified(SIGTTIN);
    }

    install_signal_handler(SIGCHLD, nullptr);
    install_signal_handler(SIGINT, nullptr);
    install_signal_handler(SIGHUP, nullptr);
    install_signal_handler(SIGTERM, nullptr);

    s_signal_states[SIGCHLD].disposition = SignalDisposition::SYSTEM;
    s_signal_states[SIGHUP].disposition = SignalDisposition::SYSTEM;
    s_signal_states[SIGTERM].disposition = SignalDisposition::SYSTEM;

    s_signal_states[SIGINT].disposition = SignalDisposition::SYSTEM;
    invalidate_child_policy_cache();
}

// interactive shells survive terminal quit/stop keys themselves; foreground jobs
// receive those keys under their own dispositions after terminal handoff.
void SignalHandler::setup_interactive_handlers() {
    const struct sigaction sa = ignore_signal_action();

    (void)sigaction(SIGQUIT, &sa, nullptr);
    mark_signal_modified(SIGQUIT);
    (void)sigaction(SIGTSTP, &sa, nullptr);
    mark_signal_modified(SIGTSTP);

#ifdef SIGWINCH

    install_signal_handler(SIGWINCH, nullptr);
    s_signal_states[SIGWINCH].disposition = SignalDisposition::SYSTEM;
#endif
    invalidate_child_policy_cache();
}

// normal destruction can restore inherited policy, but shutdown deliberately
// leaves termination handling under finish_shutdown's control until cleanup ends.
void SignalHandler::restore_original_handlers() {
    if (shutting_down()) {
        return;
    }
    for (const auto& [signum, action] : s_inherited_actions) {
        (void)sigaction(signum, &action, nullptr);
    }
    s_signal_modified.fill(true);
    invalidate_child_policy_cache();
}

// one wait status must update both execution-side and user-facing job state.
// limit broad reaping per call so a burst of children does not monopolize dispatch.
void SignalHandler::reap_pending_children(Exec* executor, bool managed_jobs_only) {
    if (executor == nullptr || s_sigchld_received == 0) {
        return;
    }
    s_sigchld_received = 0;
    if (managed_jobs_only) {
        // prompt workers own their captured children. the editor must only poll shell jobs.
        JobManager::instance().update_job_statuses();
        return;
    }
    constexpr int max_reap_iterations = 100;
    for (int count = 0; count < max_reap_iterations;) {
        int status = 0;
        const pid_t pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED);
        if (pid < 0 && errno == EINTR) {
            continue;
        }
        if (pid <= 0) {
            return;
        }
        ++count;
        JobManager::instance().handle_child_status(pid, status, executor);
    }
    // leave work pending after a burst; never consume a status beyond the batch limit.
    s_sigchld_received = 1;
    s_signal_pending.store(true, std::memory_order_release);
}

// consume pending work at a shell safe point. reap_children=false lets a blocking
// foreground waiter remain the sole consumer of its children's wait statuses;
// the unconsumed SIGCHLD flag keeps that work visible for a later reaper.
SignalProcessingResult SignalHandler::process_pending_signals(Exec* executor, bool reap_children) {
    bool should_process = s_signal_pending.exchange(false, std::memory_order_acq_rel);
    if (!should_process && !has_direct_pending_signal()) {
        return {};
    }

    SignalProcessingResult result{};

    bool sigint_received = false;
    // a foreground waiter keeps an untrapped non-interactive SIGINT until its child ends.
    if (s_sigint_received != 0 && (s_foreground_waits.load() == 0 || !sigint_ends_shell())) {
        s_sigint_received = 0;
        sigint_received = true;

        bool is_observed = is_signal_observed(SIGINT);
        result.sigint = !is_observed;
        if (sigint_ends_shell()) {
            if (s_termination_signal == 0) {
                s_termination_signal = SIGINT;
            }
            cjsh_env::request_exit();
        }

        if (!is_observed && (executor != nullptr)) {
            auto jobs = executor->get_jobs();
            for (const auto& job_pair : jobs) {
                const auto& job = job_pair.second;
                if (!job->background && !job->completed() && !job->stopped()) {
                    if (kill(-job->pgid, SIGINT) < 0) {
                        print_error_errno({ErrorType::RUNTIME_ERROR,
                                           "signal",
                                           "kill SIGINT in process_pending_signals",
                                           {}});
                    }
                    break;
                }
            }
        }

        (void)fflush(stdout);
    }

    if (reap_children) {
        reap_pending_children(executor);
    }

    // a trap handles the signal without automatically exiting. untrapped hangup
    // or termination selects the first shutdown cause and requests orderly exit.
    const auto dispatch_termination = [&](int signum, bool& terminating) {
        if (is_signal_observed(signum)) {
            process_trapped_signal(signum);
            result.trapped_signals.push_back(signum);
        } else {
            terminating = true;
            if (executor != nullptr && s_substitution_pid == getpid()) {
                executor->terminate_all_child_process(signum);
            }
            if (s_termination_signal == 0) {
                s_termination_signal = signum;
            }
            cjsh_env::request_exit();
        }
    };
    if (s_sighup_received != 0) {
        s_sighup_received = 0;
        dispatch_termination(SIGHUP, result.sighup);
    }
    if (s_sigterm_received != 0) {
        s_sigterm_received = 0;
        dispatch_termination(SIGTERM, result.sigterm);
    }

    if (s_sigquit_received != 0) {
        s_sigquit_received = 0;
        if (is_signal_observed(SIGQUIT)) {
            process_trapped_signal(SIGQUIT);
            result.trapped_signals.push_back(SIGQUIT);
        }
    }

    if (s_sigtstp_received != 0) {
        s_sigtstp_received = 0;
        if (is_signal_observed(SIGTSTP)) {
            process_trapped_signal(SIGTSTP);
            result.trapped_signals.push_back(SIGTSTP);
        }
    }

#ifdef SIGUSR1
    if (s_sigusr1_received != 0) {
        s_sigusr1_received = 0;
        if (is_signal_observed(SIGUSR1)) {
            process_trapped_signal(SIGUSR1);
            result.trapped_signals.push_back(SIGUSR1);
        }
    }
#endif

#ifdef SIGUSR2
    if (s_sigusr2_received != 0) {
        s_sigusr2_received = 0;
        if (is_signal_observed(SIGUSR2)) {
            process_trapped_signal(SIGUSR2);
            result.trapped_signals.push_back(SIGUSR2);
        }
    }
#endif

#ifdef SIGABRT
    if (s_sigabrt_received != 0) {
        s_sigabrt_received = 0;
        if (is_signal_observed(SIGABRT)) {
            process_trapped_signal(SIGABRT);
            result.trapped_signals.push_back(SIGABRT);
        }
    }
#endif

#ifdef SIGCONT
    if (s_sigcont_received != 0) {
        s_sigcont_received = 0;

        if (is_signal_observed(SIGCONT)) {
            process_trapped_signal(SIGCONT);
            result.trapped_signals.push_back(SIGCONT);
        }
    }
#endif

#ifdef SIGALRM
    if (s_sigalrm_received != 0) {
        s_sigalrm_received = 0;
        if (is_signal_observed(SIGALRM)) {
            process_trapped_signal(SIGALRM);
            result.trapped_signals.push_back(SIGALRM);
        }
    }
#endif

#ifdef SIGWINCH
    if (s_sigwinch_received != 0) {
        s_sigwinch_received = 0;
        (void)cjsh_env::update_terminal_dimensions();
        if (is_signal_observed(SIGWINCH)) {
            process_trapped_signal(SIGWINCH);
            result.trapped_signals.push_back(SIGWINCH);
        }
    }
#endif

#ifdef SIGPIPE
    if (s_sigpipe_received != 0) {
        s_sigpipe_received = 0;
        if (is_signal_observed(SIGPIPE)) {
            process_trapped_signal(SIGPIPE);
            result.trapped_signals.push_back(SIGPIPE);
        }
    }
#endif

#ifdef SIGTTIN
    if (s_sigttin_received != 0) {
        s_sigttin_received = 0;
        if (is_signal_observed(SIGTTIN)) {
            process_trapped_signal(SIGTTIN);
            result.trapped_signals.push_back(SIGTTIN);
        }
    }
#endif

#ifdef SIGTTOU
    if (s_sigttou_received != 0) {
        s_sigttou_received = 0;
        if (is_signal_observed(SIGTTOU)) {
            process_trapped_signal(SIGTTOU);
            result.trapped_signals.push_back(SIGTTOU);
        }
    }
#endif

    for (int signum = 1; signum < NSIG; ++signum) {
        if (s_other_received[signum] != 0) {
            s_other_received[signum] = 0;
            if (is_signal_observed(signum)) {
                process_trapped_signal(signum);
                result.trapped_signals.push_back(signum);
            }
        }
    }

    if (sigint_received && is_signal_observed(SIGINT)) {
        process_trapped_signal(SIGINT);
        result.trapped_signals.push_back(SIGINT);
    }

    if (has_direct_pending_signal()) {
        s_signal_pending.store(true, std::memory_order_release);
    }

    return result;
}

void SignalHandler::observe_signal(int signum) {
    if (signum > 0 && signum < NSIG) {
        s_observed_signals[signum] = 1;
    }
}

void SignalHandler::unobserve_signal(int signum) {
    if (signum > 0 && signum < NSIG) {
        s_observed_signals[signum] = 0;
    }
}

bool SignalHandler::is_signal_observed(int signum) {
    // this lookup also runs in the asynchronous handler: no container traversal.
    return signum > 0 && signum < NSIG && s_observed_signals[signum] != 0;
}
