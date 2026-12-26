/*
  let_command.cpp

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
#include <string>
#include <vector>

#include "arithmetic_evaluator.h"
#include "bash_commands.h"
#include "builtin_help.h"
#include "error_out.h"
#include "interpreter.h"
#include "shell.h"

int let_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: let ARG [ARG ...]", "Evaluate arithmetic expressions.",
                   "Returns 0 if the last expression evaluates to non-zero, otherwise 1."})) {
        return 0;
    }

    size_t start = 1;
    if (start < args.size() && args[start] == "--") {
        ++start;
    }
    if (start >= args.size()) {
        print_error({ErrorType::INVALID_ARGUMENT, "let", "expression expected", {}});
        return 1;
    }

    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        print_error({ErrorType::RUNTIME_ERROR, "let", "shell interpreter not available", {}});
        return 1;
    }

    auto* interpreter = shell->get_interpreter();
    long long last_value = 0;
    for (size_t i = start; i < args.size(); ++i) {
        try {
            last_value = interpreter->evaluate_arithmetic_expression(args[i]);
        } catch (const ArithmeticError& e) {
            print_error({ErrorType::INVALID_ARGUMENT, "let", std::string(e.what()), {}});
            return 1;
        }
    }
    return last_value == 0 ? 1 : 0;
}
