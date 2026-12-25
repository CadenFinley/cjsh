/*
  exec_internal.h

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

#ifndef CJSH_CORE_SRC_EXECUTION_EXEC_INTERNAL_H
#define CJSH_CORE_SRC_EXECUTION_EXEC_INTERNAL_H

#include <sys/types.h>

#include <array>
#include <string>
#include <vector>

struct CommandRedirection;

// Helpers that exec.cpp shares with other shell core files. They are not part of the Exec
// interface.
namespace exec_internal {

int extract_exit_code(int status);

// Flush a command's output. Report a failed write and return the command's final status.
int flush_command_output(const std::string& command_name, int status);

// Flush the C++ and C output streams so a forked child cannot repeat pending text.
void flush_standard_streams_before_fork();

#if defined(__APPLE__) || defined(__linux__)
// Spawn an external command with optional pipe endpoints and simple redirections.
// Returns -1 without starting a child if a redirection needs the fork path or spawn fails.
pid_t spawn_external_command_with_actions(
    const std::vector<std::string>& args, const std::string& path, int stdin_fd, int stdout_fd,
    const std::vector<CommandRedirection>& redirections,
    const std::vector<std::array<int, 2>>* forbidden_dup_pipes = nullptr,
    bool separate_process_group = false);
#endif

// Replace this process with the command, or report the failure and exit.
[[noreturn]] void exec_external_child(const std::vector<std::string>& args,
                                      const char* cached_path);

// Signal process substitution children and their groups. Kill any that remain after a short wait.
void signal_substitutions(const std::vector<pid_t>& pids, int signum);

}  // namespace exec_internal

#endif  // CJSH_CORE_SRC_EXECUTION_EXEC_INTERNAL_H
