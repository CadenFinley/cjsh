/*
  command_substitution_evaluator.cpp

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

#include "command_substitution_evaluator.h"

#include "error_out.h"
#include "exec.h"
#include "function_ref.h"
#include "shell.h"
#include "string_utils.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iostream>
#include <string>
#include <utility>

namespace {

std::pair<std::string, int> execute_command_for_substitution(
    const std::string& command, const std::function<int(const std::string&)>& executor) {
    auto output = exec_utils::execute_with_stdout_capture(
        [&]() -> int {
            (void)std::cout.flush();
            (void)fflush(nullptr);

            if (shell) {
                shell->set_shell_option(ShellOption::Verbose, false);
            }
            int exit_code = read_exit_code_or(executor(command));
            (void)std::cout.flush();
            (void)std::cerr.flush();
            (void)std::clog.flush();
            (void)fflush(nullptr);
            return exit_code;
        },
        false, false);

    // A shell string cannot hold a NUL byte. bash drops each one with a warning.
    const auto nul = std::remove(output.output.begin(), output.output.end(), '\0');
    if (nul != output.output.end()) {
        output.output.erase(nul, output.output.end());
        print_error({ErrorType::UNKNOWN_ERROR,
                     ErrorSeverity::WARNING,
                     "warning",
                     "command substitution: ignored null byte in input",
                     {}});
    }
    std::string result = string_utils::trim_trailing_line_endings_copy(std::move(output.output));
    if (output.exit_code < 0) {
        return {"", 1};
    }
    return {result, output.exit_code};
}

}  // namespace

CommandSubstitutionEvaluator::CommandSubstitutionEvaluator(CommandExecutor executor)
    : command_executor_(std::move(executor)) {
}

std::pair<std::string, int> CommandSubstitutionEvaluator::capture_command_output(
    const std::string& command) {
    return command_executor_(command);
}

CommandSubstitutionEvaluator::CommandExecutor CommandSubstitutionEvaluator::create_command_executor(
    cjsh::FunctionRef<int(const std::string&)> executor) {
    return [executor](const std::string& command) -> std::pair<std::string, int> {
        return execute_command_for_substitution(command, executor);
    };
}
