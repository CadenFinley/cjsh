/*
  interpreter_utils.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_INTERPRETER_UTILS_H
#define CJSH_CORE_SRC_INTERPRETER_INTERPRETER_UTILS_H

#include <cstddef>  // IWYU pragma: keep
#include <optional>
#include <string>

#include "exec.h"
#include "shell_env.h"
#include "signal_handler.h"

namespace shell_script_interpreter::detail {

std::string trim(const std::string& s);
std::string strip_inline_comment(const std::string& s);
std::string process_line_for_validation(const std::string& line);
bool is_readable_file(const std::string& path);

void run_err_trap(int exit_code);
int pending_signal_exit_code(const SignalProcessingResult& result);
std::optional<int> collect_pending_signal_exit_code_slow();
// Dispatch pending signals at an evaluation boundary. A value means that evaluation
// stops with that status.
inline std::optional<int> collect_pending_signal_exit_code() {
    if (!SignalHandler::has_pending_signals() && !SignalHandler::has_startup_interrupt_flag() &&
        !SignalHandler::in_substitution() && !exec_utils::has_capture_child() &&
        !cjsh_env::exit_requested()) {
        return std::nullopt;
    }
    return collect_pending_signal_exit_code_slow();
}
// The check for the middle of a command. Trap actions wait for the end of the command.
inline std::optional<int> collect_expansion_signal_exit_code() {
    const TrapHold hold;
    return collect_pending_signal_exit_code();
}
bool is_terminating_signal_exit_code(int exit_code);
void clear_shell_interrupt();
bool should_skip_line(const std::string& line);
}  // namespace shell_script_interpreter::detail

#endif  // CJSH_CORE_SRC_INTERPRETER_INTERPRETER_UTILS_H
