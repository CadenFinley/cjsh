/*
  internal_subshell_command.cpp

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

#include "internal_subshell_command.h"

#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#include <vector>

#include "error_out.h"
#include "exec.h"
#include "shell.h"
#include "wait_status_utils.h"

int internal_brace_group_command(const std::vector<std::string>& args, Shell* shell) {
    if (shell == nullptr) {
        return 1;
    }

    if (args.size() < 2) {
        return 0;
    }

    const std::string& group_content = args[1];
    if (group_content.empty()) {
        return 0;
    }

    return shell->execute(group_content);
}

int internal_subshell_command(const std::vector<std::string>& args, Shell* shell) {
    if (args.size() < 2) {
        return 1;
    }

    const std::string& subshell_content = args[1];

    pid_t pid = fork();
    if (pid == -1) {
        print_error_errno({ErrorType::RUNTIME_ERROR, "subshell", "fork failed", {}});
        return 1;
    }

    if (pid == 0) {
        int exit_code = 0;
        try {
            exit_code = shell->execute(subshell_content, true);
        } catch (...) {
            exec_utils::exit_child_after_exception();
        }
        _exit(exit_code);
    } else {
        int status;
        if (exec_utils::wait_for_child(pid, &status) == -1) {
            print_error_errno({ErrorType::RUNTIME_ERROR, "subshell", "waitpid failed", {}});
            return 1;
        }

        return wait_status_utils::to_exit_code(status, 1);
    }
}
