/*
  local_command.cpp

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

#include "local_command.h"
#include <string>
#include <vector>

#include "builtin_help.h"
#include "declare_command.h"

#include "error_out.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"

int local_command(const std::vector<std::string>& args, Shell* shell) {
    if (config::is_posix_mode() && args.size() > 1 && !args[1].empty() &&
        (args[1][0] == '-' || args[1][0] == '+')) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "local",
                     "'local' options are disabled in POSIX mode",
                     {"Use 'local NAME' or 'local NAME=VALUE'"}});
        return 1;
    }

    if (builtin_handle_help(args,
                            {"Usage: local [-aAIilnprux] NAME[=VALUE] ...",
                             "Define local variables within a function scope.",
                             "Attributes: -a indexed array, -A associative array, -n nameref,",
                             "            -i integer, -l lowercase, -u uppercase,",
                             "            -r readonly, -x exported.",
                             "-I inherits the value and attributes from the previous scope.",
                             "-p prints local variables."})) {
        return 0;
    }

    auto* interpreter = shell->get_interpreter();
    if (interpreter == nullptr || !interpreter->in_function_scope()) {
        print_error({ErrorType::RUNTIME_ERROR, "local", "not available outside of functions", {}});
        return 1;
    }

    return declare_command(args, shell);
}
