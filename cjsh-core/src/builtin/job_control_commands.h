/*
  job_control_commands.h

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

#ifndef CJSH_CORE_SRC_BUILTIN_JOB_CONTROL_COMMANDS_H
#define CJSH_CORE_SRC_BUILTIN_JOB_CONTROL_COMMANDS_H

#include <string>
#include <vector>

int bg_command(const std::vector<std::string>& args);
int disown_command(const std::vector<std::string>& args);
int fg_command(const std::vector<std::string>& args);
int suspend_command(const std::vector<std::string>& args);
int jobname_command(const std::vector<std::string>& args);
int jobs_command(const std::vector<std::string>& args);
int kill_command(const std::vector<std::string>& args);
// The numbered signal table of Bash, with five signals per line.
std::string kill_signal_table_text();
int wait_command(const std::vector<std::string>& args);

#endif  // CJSH_CORE_SRC_BUILTIN_JOB_CONTROL_COMMANDS_H
