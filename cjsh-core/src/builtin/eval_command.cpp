/*
  eval_command.cpp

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

#include "eval_command.h"
#include <cstddef>
#include <string>
#include <vector>

#include "builtin_help.h"

#include "error_out.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "string_utils.h"

int eval_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: eval STRING [STRING ...]",
                   "Join STRING operands with spaces and evaluate them in the current shell."})) {
        return 0;
    }
    // POSIX: eval accepts "--", and eval with no operands succeeds.
    const size_t first = (args.size() > 1 && args[1] == "--") ? 2 : 1;
    if (args.size() <= first) {
        return 0;
    }
    // Bash takes a first operand that starts with a dash as an option. It has none.
    if (first == 1 && !config::is_posix_mode() && args[1].size() > 1 && args[1][0] == '-') {
        print_error({ErrorType::INVALID_ARGUMENT, "eval", args[1] + ": invalid option", {}});
        return 2;
    }

    std::string command_to_eval = string_utils::join_strings(args, " ", first);
    if (shell) {
        return shell->get_interpreter()->execute_eval(command_to_eval);
    } else {
        print_error({ErrorType::FATAL_ERROR, "eval", "shell not initialized properly", {}});
        return 1;
    }
}
