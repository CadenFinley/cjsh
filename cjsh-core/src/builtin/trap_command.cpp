/*
  trap_command.cpp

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

#include "trap_command.h"
#include <signal.h>
#include <unistd.h>

#include "builtin_help.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "builtin.h"
#include "control_flow.h"
#include "error_out.h"
#include "interpreter.h"
#include "job_control_commands.h"
#include "numeric_utils.h"
#include "pipeline_status_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"

namespace {

struct ActiveTrapFrame {
    int entry_status = 0;
    size_t function_depth = 0;
    size_t source_depth = 0;
};

struct TrapManagerState {
    std::unordered_map<int, std::string> traps;
    std::unordered_map<int, std::string> inherited_traps_for_display;
    std::unordered_map<int, struct sigaction> original_actions;
    std::vector<ActiveTrapFrame> active_trap_frames;
    Shell* shell = nullptr;
    bool exit_trap_executed = false;
    bool has_exit_trap = false;
    std::string exit_trap_command;
    pid_t err_trap_pid = 0;
    pid_t exit_trap_pid = 0;
    pid_t debug_trap_pid = 0;
    size_t debug_trap_func_depth = 0;
    pid_t return_trap_pid = 0;
    size_t return_trap_func_depth = 0;
    pid_t subshell_reset_pid = 0;
    bool executing_err_trap = false;
    bool executing_debug_trap = false;
    bool executing_return_trap = false;
    bool debug_trap_suppressed = false;
};

std::atomic<bool> g_has_debug_trap{false};
std::atomic<bool> g_has_return_trap{false};

TrapManagerState& trap_manager_state() {
    static TrapManagerState* state = new TrapManagerState();
    return *state;
}

int read_current_shell_status() {
    const std::string last_status = cjsh_env::get_shell_variable_value("?");
    return last_status.empty() ? 0 : numeric_utils::parse_exit_status_or(last_status, 0);
}

int execute_trap_body(Shell& owner, std::string_view command, int entry_status,
                      size_t first_line = 0) {
    auto* interpreter = owner.get_interpreter();
    if (!interpreter) {
        return 0;
    }
    // Copy command text so subshell reset or re-trapping cannot free active source text.
    const std::string owned_command(command);
    auto& state = trap_manager_state();
    state.active_trap_frames.push_back(
        {entry_status, interpreter->function_scope_depth(), interpreter->source_scope_depth()});
    struct PopTrapFrame {
        std::vector<ActiveTrapFrame>& frames;
        ~PopTrapFrame() {
            if (!frames.empty()) {
                frames.pop_back();
            }
        }
    } pop_frame{state.active_trap_frames};

    auto& control = interpreter->control_flow_state();
    struct RestoreControlFlow {
        ControlFlowState& current;
        ControlFlowState saved;
        ~RestoreControlFlow() {
            if (saved.pending()) {
                current = saved;
            }
        }
    } restore{control, std::exchange(control, {})};
    // A trap may run between a return/break and its enclosing boundary. Give
    // the trap a fresh context, then preserve that interrupted unwind request.
    return owner.execute(owned_command, false, first_line);
}

}  // namespace

void trap_manager_initialize() {
    (void)trap_manager_state();
}

void trap_manager_enter_subshell() {
    auto& state = trap_manager_state();
    const pid_t pid = getpid();
    if (state.subshell_reset_pid == pid) {
        return;
    }
    state.subshell_reset_pid = pid;
    if (state.shell != nullptr && state.shell->get_interpreter() != nullptr) {
        state.shell->get_interpreter()->get_variable_manager().enter_subshell();
    }

    // POSIX: a subshell's first trap query lists the parent's traps until a trap changes.
    if (state.inherited_traps_for_display.empty() && !state.traps.empty()) {
        state.inherited_traps_for_display = state.traps;
    }

    const bool keep_err_trap = !config::is_posix_mode() && state.shell != nullptr &&
                               state.shell->get_shell_option(ShellOption::Errtrace);
    for (auto it = state.traps.begin(); it != state.traps.end();) {
        const int signum = it->first;
        const bool ignored_signal = signum > 0 && (it->second.empty() || it->second == "-");
        const bool inherited_err = signum == -2 && keep_err_trap;
        if (ignored_signal || inherited_err) {
            ++it;
        } else {
            (void)state.original_actions.erase(signum);
            it = state.traps.erase(it);
        }
    }

    state.has_exit_trap = false;
    state.exit_trap_executed = false;
    state.exit_trap_command.clear();
    state.executing_err_trap = false;
    state.executing_debug_trap = false;
    state.executing_return_trap = false;
    state.debug_trap_suppressed = false;
    state.active_trap_frames.clear();
    g_has_debug_trap.store(false, std::memory_order_relaxed);
    g_has_return_trap.store(false, std::memory_order_relaxed);
}

namespace {
void trap_manager_set_trap(int signal, const std::string& command) {
    if (signal == SIGKILL || signal == SIGSTOP) {
        return;
    }

    auto& state = trap_manager_state();
    state.inherited_traps_for_display.clear();

    if (signal > 0 && state.traps.find(signal) == state.traps.end()) {
        struct sigaction action{};
        if (sigaction(signal, nullptr, &action) == 0) {
            state.original_actions[signal] = action;
        }
    }
    state.traps[signal] = command;
    if (signal == -2) {
        state.err_trap_pid = getpid();
    } else if (signal == -3) {
        state.debug_trap_pid = getpid();
        auto* interpreter = state.shell != nullptr ? state.shell->get_interpreter() : nullptr;
        state.debug_trap_func_depth =
            interpreter != nullptr ? interpreter->function_scope_depth() : 0;
        g_has_debug_trap.store(!command.empty() && command != "-", std::memory_order_relaxed);
    } else if (signal == -4) {
        state.return_trap_pid = getpid();
        auto* interpreter = state.shell != nullptr ? state.shell->get_interpreter() : nullptr;
        state.return_trap_func_depth =
            interpreter != nullptr ? interpreter->function_scope_depth() : 0;
        g_has_return_trap.store(!command.empty() && command != "-", std::memory_order_relaxed);
    }

    if (signal == 0) {
        state.has_exit_trap = true;
        state.exit_trap_command = command;
        state.exit_trap_pid = getpid();
        return;
    }

    if (signal == -2 || signal == -3 || signal == -4) {
        return;
    }

    if (command.empty() || command == "-") {
        SignalHandler::ignore_signal(signal);
    } else {
        SignalHandler::set_signal_disposition(signal, SignalDisposition::TRAPPED);
    }
}

void trap_manager_remove_trap(int signal) {
    auto& state = trap_manager_state();
    state.inherited_traps_for_display.clear();
    (void)state.traps.erase(signal);
    auto original = state.original_actions.find(signal);
    if (original != state.original_actions.end()) {
        if (signal > 0 && config::interactive_mode && original->second.sa_handler == SIG_IGN) {
            SignalHandler::set_signal_disposition(signal, SignalDisposition::DEFAULT);
        } else {
            SignalHandler::restore_signal_disposition(signal, original->second);
        }
        state.original_actions.erase(original);
    } else if (signal > 0 && config::interactive_mode && SignalHandler::inherited_ignored(signal)) {
        SignalHandler::set_signal_disposition(signal, SignalDisposition::DEFAULT);
    } else if (signal > 0 && !SignalHandler::inherited_ignored(signal) &&
               SignalHandler::child_ignored(signal)) {
        // An asynchronous list ignores this signal without a trap.
        struct sigaction action{};
        action.sa_handler = SIG_DFL;
        sigemptyset(&action.sa_mask);
        SignalHandler::restore_signal_disposition(signal, action);
    }

    if (signal == 0) {
        state.has_exit_trap = false;
        state.exit_trap_command.clear();
    } else if (signal == -3) {
        g_has_debug_trap.store(false, std::memory_order_relaxed);
    } else if (signal == -4) {
        g_has_return_trap.store(false, std::memory_order_relaxed);
    }
}
}  // namespace

void trap_manager_execute_trap(int signal) {
    auto& state = trap_manager_state();
    auto it = state.traps.find(signal);
    if (it != state.traps.end() && (state.shell != nullptr)) {
        const int entry_status = read_current_shell_status();
        execute_trap_body(*state.shell, it->second, entry_status);  // the lines start at 1
        auto* interpreter = state.shell->get_interpreter();
        if (!cjsh_env::exit_requested() &&
            (interpreter == nullptr || !interpreter->control_flow_state().pending())) {
            pipeline_status_utils::set_last_status_env(entry_status);
        }
    }
}

namespace {
std::vector<std::pair<int, std::string>> trap_manager_list_traps() {
    auto& state = trap_manager_state();
    const auto& source = !state.inherited_traps_for_display.empty()
                             ? state.inherited_traps_for_display
                             : state.traps;
    std::vector<std::pair<int, std::string>> result;
    result.reserve(source.size());
    for (const auto& pair : source) {
        result.push_back(pair);
    }
    // List EXIT first, then the signals by number, then DEBUG, ERR, and RETURN.
    const auto rank = [](int condition) {
        switch (condition) {
            case -3:
                return NSIG;
            case -2:
                return NSIG + 1;
            case -4:
                return NSIG + 2;
            default:
                return condition;
        }
    };
    std::sort(result.begin(), result.end(), [&rank](const auto& left, const auto& right) {
        return rank(left.first) < rank(right.first);
    });
    return result;
}
}  // namespace

bool trap_manager_has_trap(int signal) {
    auto& state = trap_manager_state();
    return state.traps.find(signal) != state.traps.end();
}

bool trap_manager_has_active_exit_trap_for_current_pid() {
    auto& state = trap_manager_state();
    return state.has_exit_trap && !state.exit_trap_executed && state.shell != nullptr &&
           getpid() == state.exit_trap_pid;
}

bool trap_manager_has_active_traps_for_current_pid() {
    if (trap_manager_has_active_exit_trap_for_current_pid() || trap_manager_has_active_err_trap() ||
        trap_manager_has_active_debug_trap() || trap_manager_has_active_return_trap()) {
        return true;
    }
    const auto& state = trap_manager_state();
    return std::any_of(state.traps.begin(), state.traps.end(), [](const auto& entry) {
        return entry.first > 0 && !entry.second.empty() && entry.second != "-";
    });
}

bool trap_manager_has_active_err_trap() {
    if (config::is_posix_mode()) {
        return false;
    }
    auto& state = trap_manager_state();
    auto it = state.traps.find(-2);
    if (it == state.traps.end() || it->second.empty() || it->second == "-" ||
        state.shell == nullptr || state.executing_err_trap) {
        return false;
    }
    auto* interpreter = state.shell->get_interpreter();
    return state.shell->get_shell_option(ShellOption::Errtrace) ||
           ((interpreter == nullptr || !interpreter->in_function_scope()) &&
            getpid() == state.err_trap_pid);
}

std::optional<int> trap_manager_active_exit_status() {
    const auto& frames = trap_manager_state().active_trap_frames;
    if (frames.empty()) {
        return std::nullopt;
    }
    return frames.back().entry_status;
}

std::optional<int> trap_manager_active_return_status(size_t current_func_depth,
                                                     size_t current_source_depth) {
    const auto& frames = trap_manager_state().active_trap_frames;
    if (frames.empty()) {
        return std::nullopt;
    }
    const auto& frame = frames.back();
    if (frame.function_depth == current_func_depth && frame.source_depth == current_source_depth) {
        return frame.entry_status;
    }
    return std::nullopt;
}

void trap_manager_set_shell(Shell* shell) {
    trap_manager_state().shell = shell;
}

bool trap_manager_action_running() {
    return !trap_manager_state().active_trap_frames.empty();
}

void trap_manager_execute_exit_trap() {
    auto& state = trap_manager_state();
    if (state.exit_trap_executed) {
        return;
    }
    state.exit_trap_executed = true;

    // a subshell lists the parent's EXIT trap but does not run it (POSIX). it runs
    // only an EXIT trap that it set itself.
    if (state.has_exit_trap && (state.shell != nullptr) && getpid() == state.exit_trap_pid) {
        const int entry_status = read_current_shell_status();
        execute_trap_body(*state.shell, state.exit_trap_command, entry_status);
    }
}

ScopedDebugTrapSuppression::ScopedDebugTrapSuppression() {
    auto& state = trap_manager_state();
    previous = state.debug_trap_suppressed;
    state.debug_trap_suppressed = true;
}

ScopedDebugTrapSuppression::~ScopedDebugTrapSuppression() {
    trap_manager_state().debug_trap_suppressed = previous;
}

bool trap_manager_has_active_debug_trap() {
    if (!g_has_debug_trap.load(std::memory_order_relaxed) || config::is_posix_mode()) {
        return false;
    }
    auto& state = trap_manager_state();
    auto it = state.traps.find(-3);
    if (it == state.traps.end() || it->second.empty() || it->second == "-" ||
        state.shell == nullptr || state.executing_debug_trap || state.debug_trap_suppressed ||
        getpid() != state.debug_trap_pid) {
        return false;
    }
    if (!state.shell->get_shell_option(ShellOption::Functrace)) {
        auto* interpreter = state.shell->get_interpreter();
        const size_t current_depth =
            interpreter != nullptr ? interpreter->function_scope_depth() : 0;
        if (current_depth > state.debug_trap_func_depth) {
            return false;
        }
    }
    return true;
}

bool trap_manager_has_active_return_trap() {
    if (!g_has_return_trap.load(std::memory_order_relaxed) || config::is_posix_mode()) {
        return false;
    }
    auto& state = trap_manager_state();
    auto it = state.traps.find(-4);
    return it != state.traps.end() && !it->second.empty() && it->second != "-" &&
           state.shell != nullptr && !state.executing_return_trap &&
           getpid() == state.return_trap_pid;
}

int trap_manager_execute_debug_trap() {
    if (!trap_manager_has_active_debug_trap()) {
        return 0;
    }
    auto& state = trap_manager_state();
    auto it = state.traps.find(-3);
    if (it == state.traps.end() || state.shell == nullptr) {
        return 0;
    }
    const int entry_status = read_current_shell_status();
    const pipeline_status_utils::ScopedStatus saved_status;
    const size_t active_line = ActiveLineScope::current_line();
    const size_t trap_first_line = active_line > 0 ? active_line - 1 : 0;
    state.executing_debug_trap = true;
    struct ResetDebugFlag {
        bool& flag;
        ~ResetDebugFlag() {
            flag = false;
        }
    } reset_debug{state.executing_debug_trap};
    return execute_trap_body(*state.shell, it->second, entry_status, trap_first_line);
}

void trap_manager_execute_return_trap(int status, bool from_source, size_t finished_func_depth) {
    if (!trap_manager_has_active_return_trap()) {
        return;
    }
    auto& state = trap_manager_state();
    const bool functrace =
        state.shell != nullptr && state.shell->get_shell_option(ShellOption::Functrace);
    if (!from_source && !functrace &&
        (state.return_trap_func_depth == 0 ||
         state.return_trap_func_depth != finished_func_depth)) {
        return;
    }
    auto it = state.traps.find(-4);
    if (it == state.traps.end() || state.shell == nullptr) {
        return;
    }
    const size_t active_line = ActiveLineScope::current_line();
    const size_t trap_first_line = active_line > 0 ? active_line - 1 : 0;
    const pipeline_status_utils::ScopedStatus saved_status;
    state.executing_return_trap = true;
    struct ResetReturnFlag {
        bool& flag;
        ~ResetReturnFlag() {
            flag = false;
        }
    } reset_return{state.executing_return_trap};
    pipeline_status_utils::set_last_status_env(status);
    execute_trap_body(*state.shell, it->second, status, trap_first_line);
    if (!from_source && state.return_trap_func_depth == finished_func_depth &&
        finished_func_depth > 0) {
        // The caller of the function that set the trap also runs it, but later functions do not.
        state.return_trap_func_depth = finished_func_depth - 1;
    }
}

// run the ERR trap after a failed command. without errtrace, functions and child
// processes such as subshells and command substitutions do not inherit it.
void trap_manager_execute_err_trap(int status) {
    if (config::is_posix_mode()) {
        return;
    }
    auto& state = trap_manager_state();
    auto it = state.traps.find(-2);
    if (it == state.traps.end() || it->second.empty() || it->second == "-" ||
        state.shell == nullptr || state.executing_err_trap) {
        return;
    }
    auto* interpreter = state.shell->get_interpreter();
    if (!state.shell->get_shell_option(ShellOption::Errtrace) &&
        ((interpreter != nullptr && interpreter->in_function_scope()) ||
         getpid() != state.err_trap_pid)) {
        return;
    }
    const size_t active_line = ActiveLineScope::current_line();
    const size_t trap_first_line = active_line > 0 ? active_line - 1 : 0;
    state.executing_err_trap = true;
    pipeline_status_utils::set_last_status_env(status);
    execute_trap_body(*state.shell, it->second, status, trap_first_line);
    pipeline_status_utils::set_last_status_env(status);
    state.executing_err_trap = false;
}

namespace {
int signal_name_to_number(const std::string& signal_name) {
    return SignalHandler::parse_trap_signal_token(signal_name);
}

std::string signal_number_to_name(int signal_number) {
    switch (signal_number) {
        case 0:
            return "EXIT";
        case -2:
            return "ERR";
        case -3:
            return "DEBUG";
        case -4:
            return "RETURN";
        default:
            break;
    }

    std::string name = SignalHandler::signal_to_name(signal_number, true);
    if (config::is_bash_mode() && signal_number > 0 && !name.empty() && name.rfind("SIG", 0) != 0) {
        return "SIG" + name;
    }
    return name;
}

void print_trap_list(const std::vector<std::pair<int, std::string>>& traps) {
    for (const auto& pair : traps) {
        std::cout << "trap -- " << cjsh_env::quote_shell_value(pair.second) << " "
                  << signal_number_to_name(pair.first) << '\n';
    }
}
}  // namespace

int trap_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> help_lines = {
        "Usage: trap [ARG] [SIGNAL ...]", "       trap -l", "       trap -p",
        "Set a command to execute when SIGNAL is received.",
        "With no arguments or with -p, list active traps. -l lists available signals."};
    if (builtin_handle_help(args, help_lines)) {
        return 0;
    }
    if (args.size() == 1) {
        auto traps = trap_manager_list_traps();
        if (traps.empty()) {
            return 0;
        }
        print_trap_list(traps);
        return 0;
    }

    if (args.size() >= 2 && args[1] == "-l") {
        if (args.size() != 2) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "trap", "-l accepts no operands", help_lines});
            return 2;
        }
        std::cout << kill_signal_table_text();
        return 0;
    }

    size_t operand = 1;
    const bool print = args[operand] == "-p";
    if (print) {
        ++operand;
    }
    if (operand < args.size() && args[operand] == "--") {
        ++operand;
    } else if (!print && operand < args.size() && args[operand].size() > 1 &&
               args[operand][0] == '-') {
        print_error(
            {ErrorType::INVALID_ARGUMENT, "trap", "invalid option: " + args[operand], help_lines});
        // A usage error ends a POSIX shell, as in dash, Bash, and yash.
        return posix_special_builtin_error(2);
    }

    const auto active = trap_manager_list_traps();
    auto print_condition = [&](int condition) {
        const auto it = std::find_if(active.begin(), active.end(), [condition](const auto& trap) {
            return trap.first == condition;
        });
        if (it != active.end()) {
            print_trap_list({*it});
        } else if (!config::is_bash_mode()) {
            std::cout << "trap -- - " << signal_number_to_name(condition) << '\n';
        }
    };
    if (print) {
        if (operand == args.size()) {
            if (config::is_posix_mode()) {
                print_condition(0);
                for (const auto& signal : SignalHandler::trap_signal_names()) {
                    if (signal.first <= 0) {
                        continue;
                    }
                    print_condition(signal.first);
                }
            } else {
                print_trap_list(active);
            }
        } else {
            for (; operand < args.size(); ++operand) {
                const int condition = signal_name_to_number(args[operand]);
                if (config::is_posix_mode() &&
                    (condition == -2 || condition == -3 || condition == -4)) {
                    print_error(
                        {ErrorType::INVALID_ARGUMENT, "trap", args[operand] + ": bad trap", {}});
                    return 1;
                }
                if (condition == -1) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "trap",
                                 args[operand] + ": invalid signal specification",
                                 {}});
                    return 1;
                }
                print_condition(condition);
            }
        }
        return 0;
    }
    if (operand == args.size()) {
        print_trap_list(active);
        return 0;
    }
    const bool numeric_reset =
        !args[operand].empty() && std::all_of(args[operand].begin(), args[operand].end(),
                                              [](unsigned char c) { return std::isdigit(c) != 0; });
    const bool single_name_reset = !config::is_posix_mode() && (operand + 1 == args.size()) &&
                                   signal_name_to_number(args[operand]) != -1;
    const std::string command = (numeric_reset || single_name_reset) ? "-" : args[operand++];
    if (operand == args.size()) {
        print_error({ErrorType::INVALID_ARGUMENT, "trap", "missing signal operand", help_lines});
        return 2;
    }

    for (size_t i = operand; i < args.size(); ++i) {
        int signal_num = signal_name_to_number(args[i]);
        // POSIX has no ERR, DEBUG, or RETURN pseudo-signals.
        if ((signal_num == -2 || signal_num == -3 || signal_num == -4) && config::is_posix_mode()) {
            print_error({ErrorType::INVALID_ARGUMENT, "trap", args[i] + ": bad trap", {}});
            return 1;
        }
        if (signal_num == -1) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "trap",
                         args[i] + ": invalid signal specification",
                         {}});
            return 1;
        }

        if (command == "-") {
            trap_manager_remove_trap(signal_num);
        } else {
            trap_manager_set_trap(signal_num, command);
        }
    }

    return 0;
}
