/*
  script_dispatch.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_SCRIPT_DISPATCH_H
#define CJSH_CORE_SRC_INTERPRETER_SCRIPT_DISPATCH_H

#include <optional>
#include <string>
#include <vector>

namespace script_dispatch {

std::optional<std::vector<std::string>> build_extension_interpreter_args(
    const std::vector<std::string>& args, const char* cached_path = nullptr);

// Replace the process with the command in `args`. Use `cached_path` as the file when it is not
// empty. A text file that the kernel cannot execute (ENOEXEC) runs as a script of /bin/sh. A binary
// file does not run. Return only on failure, with errno set.
// `name` replaces the argument zero that the command gets.
void exec_command_file(const std::vector<std::string>& args, const char* cached_path = nullptr,
                       const std::string* name = nullptr);

}  // namespace script_dispatch

#endif  // CJSH_CORE_SRC_INTERPRETER_SCRIPT_DISPATCH_H
