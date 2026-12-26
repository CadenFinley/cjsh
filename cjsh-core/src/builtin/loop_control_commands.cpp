/*
  loop_control_commands.cpp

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

#include "loop_control_commands.h"

#include "builtin.h"
#include "builtin_help.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <string>
#include <vector>
#include "control_flow.h"
#include "error_out.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "trap_command.h"

namespace {

int set_loop_control_level(const std::vector<std::string>& args, const std::string& command,
                           ControlFlowKind kind) {
    auto* interpreter = shell ? shell->get_interpreter() : nullptr;
    // leave every enclosing loop, so a bad count cannot repeat the loop forever.
    auto leave_loops = [&] {
        if (interpreter && interpreter->enclosing_loop_count() > 0) {
            interpreter->control_flow_state().request_loop(ControlFlowKind::Break,
                                                           interpreter->enclosing_loop_count(), 1);
        }
    };
    const bool outside_loop = !interpreter || interpreter->enclosing_loop_count() == 0;
    if (outside_loop && !config::is_posix_mode()) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command,
                     "only meaningful in a `for', `while', `until', or `select' loop",
                     {}});
        return 0;
    }
    const size_t first = !config::is_posix_mode() && args.size() > 1 && args[1] == "--" ? 2 : 1;
    // In POSIX mode, the command prefix removes the exit after a bad count. The loops then
    // continue, as in dash, ksh, yash, and zsh.
    const bool through_command = config::is_posix_mode() && !special_builtin_error_is_fatal();
    int level = 1;
    if (args.size() > first) {
        const std::string& operand = args[first];
        long value = 0;
        if (!numeric_utils::parse_long_strict(operand, value)) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         command,
                         operand + ": numeric argument required",
                         {}});
            if (through_command) {
                return 1;
            }
            leave_loops();
            // bash exits with status 2. the Oils ratchet case loop#251 expects 1 in POSIX mode.
            return cjsh_env::script_error_exit(config::is_posix_mode() ? 1 : 2);
        }
        if (value < 1) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, command, operand + ": loop count out of range", {}});
            if (through_command) {
                return 2;
            }
            leave_loops();
            // dash ends the script. bash leaves the loops with status 1.
            return config::is_posix_mode() ? cjsh_env::script_error_exit(2) : 1;
        }
        level = static_cast<int>(std::min<long>(value, INT_MAX));
        if (args.size() > first + 1 && !config::is_posix_mode()) {
            print_error({ErrorType::INVALID_ARGUMENT, command, "too many arguments", {}});
            interpreter->drop_line();
            return 1;
        }
    }

    if (outside_loop) {
        return 0;
    }
    interpreter->control_flow_state().request_loop(
        kind, std::min(level, interpreter->enclosing_loop_count()));
    return 0;
}

}  // namespace

int break_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(
            args, {"Usage: break [N]", "Exit N levels of enclosing loops (default 1)."})) {
        return 0;
    }
    return set_loop_control_level(args, "break", ControlFlowKind::Break);
}

int continue_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(
            args, {"Usage: continue [N]",
                   "Skip to the next iteration of the current loop or Nth enclosing loop."})) {
        return 0;
    }
    return set_loop_control_level(args, "continue", ControlFlowKind::Continue);
}

int return_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(
            args, {"Usage: return [--] [N]",
                   "Exit a function with status N (default uses last command status)."})) {
        return 0;
    }
    auto* interpreter = shell ? shell->get_interpreter() : nullptr;
    int exit_code = numeric_utils::parse_exit_status_or(cjsh_env::get_shell_variable_value("?"), 0);
    if (interpreter != nullptr) {
        if (auto trap_status = trap_manager_active_return_status(
                interpreter->function_scope_depth(), interpreter->source_scope_depth())) {
            exit_code = *trap_status;
        }
    }
    const bool can_return =
        interpreter && (interpreter->in_function_scope() || interpreter->in_source_scope());
    if (!can_return && !config::is_posix_mode()) {
        print_error({ErrorType::UNKNOWN_ERROR,
                     "return",
                     "can only `return' from a function or sourced script",
                     {}});
        return 2;
    }
    const std::size_t first = (args.size() > 1 && args[1] == "--") ? 2 : 1;
    if (args.size() > first) {
        const auto& value = args[first];
        const size_t digits = !value.empty() && (value[0] == '+' || value[0] == '-') ? 1 : 0;
        long parsed_status = 0;
        if (digits == value.size() ||
            value.find_first_not_of("0123456789", digits) != std::string::npos ||
            !numeric_utils::parse_long_strict(value, parsed_status)) {
            print_error({ErrorType::INVALID_ARGUMENT, "return", "invalid exit code: " + value, {}});
            if (!config::is_posix_mode()) {
                interpreter->control_flow_state().request_return(2);
            }
            return posix_special_builtin_error(2);
        }
        if (args.size() > first + 1 && !config::is_posix_mode()) {
            print_error({ErrorType::INVALID_ARGUMENT, "return", "too many arguments", {}});
            if (interpreter != nullptr) {
                interpreter->drop_line();
            }
            return 1;
        }
        exit_code = static_cast<int>(static_cast<unsigned long>(parsed_status) & 0xffUL);
    }

    if (!can_return) {
        // dash ends the script with this status.
        if (!config::interactive_mode) {
            cjsh_env::set_exit_code(exit_code);
            cjsh_env::request_exit();
        }
        return exit_code;
    }
    interpreter->control_flow_state().request_return(exit_code);
    return exit_code;
}
