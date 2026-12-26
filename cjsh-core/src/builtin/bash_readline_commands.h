/*
  bash_readline_commands.h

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

#ifndef CJSH_CORE_SRC_BUILTIN_BASH_READLINE_COMMANDS_H
#define CJSH_CORE_SRC_BUILTIN_BASH_READLINE_COMMANDS_H

#include <cstddef>
#include <string>
#include <vector>

using ic_keycode_t = unsigned int;

class Shell;

struct ProgrammableCompletionResult {
    bool handled = false;
    bool fallback_default = false;
    bool nospace = false;
    bool filenames = false;
    bool noquote = false;
    bool dirnames = false;
    bool plusdirs = false;
    bool nosort = false;
    size_t replace_len = 0;
    std::vector<std::string> candidates;
};

int bind_command(const std::vector<std::string>& args, Shell* shell);
int complete_command(const std::vector<std::string>& args, Shell* shell);
int compgen_command(const std::vector<std::string>& args, Shell* shell);
int compopt_command(const std::vector<std::string>& args, Shell* shell);

// The names in the file HOSTFILE, or in /etc/hosts, that start with WORD.
void collect_host_completions(const std::string& word, std::vector<std::string>& out);

bool bash_handle_readline_key(ic_keycode_t key, Shell* shell);

ProgrammableCompletionResult bash_try_programmable_completion(Shell* shell, const std::string& line,
                                                              size_t cursor_pos, bool is_empty_line,
                                                              bool is_command_pos);

#endif  // CJSH_CORE_SRC_BUILTIN_BASH_READLINE_COMMANDS_H
