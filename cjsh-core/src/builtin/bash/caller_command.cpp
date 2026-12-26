/*
  caller_command.cpp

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

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "bash_commands.h"
#include "builtin_help.h"
#include "error_out.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "shell.h"

int caller_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: caller [EXPR]", "Return the context of the current subroutine call."})) {
        return 0;
    }

    size_t arg_index = 1;
    if (arg_index < args.size() && args[arg_index] == "--") {
        ++arg_index;
    }

    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        return 1;
    }

    const auto& stack = shell->get_interpreter()->get_call_stack();
    if (stack.empty()) {
        return 1;
    }

    bool with_expr = false;
    long frame_index = 0;
    if (arg_index < args.size()) {
        if (arg_index + 1 < args.size()) {
            print_error({ErrorType::INVALID_ARGUMENT, "caller", "too many arguments", {}});
            return 2;
        }
        with_expr = true;
        if (!numeric_utils::parse_long_strict(args[arg_index], frame_index) || frame_index < 0) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "caller", args[arg_index] + ": invalid number", {}});
            return 2;
        }
    }

    const size_t idx = static_cast<size_t>(frame_index);
    if (idx >= stack.size()) {
        return 1;
    }

    const auto& frame = stack[stack.size() - 1 - idx];
    if (with_expr) {
        // Match Bash: `caller N` prints "<lineno> <subroutine> <filename>".
        const std::string& caller_func =
            (idx + 1 < stack.size()) ? stack[stack.size() - 2 - idx].funcname : "main";
        std::cout << frame.call_line << ' ' << caller_func << ' ' << frame.source << '\n';
    } else {
        std::cout << frame.call_line << ' ' << frame.source << '\n';
    }
    return 0;
}
