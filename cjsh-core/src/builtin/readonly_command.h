/*
  readonly_command.h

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

#ifndef CJSH_CORE_SRC_BUILTIN_READONLY_COMMAND_H
#define CJSH_CORE_SRC_BUILTIN_READONLY_COMMAND_H

#include <string>
#include <vector>

void readonly_manager_set(const std::string& name);

bool readonly_manager_is(const std::string& name);

// only names marked by readonly, declare -r, or local -r; not shell-managed specials.
bool readonly_manager_is_declared(const std::string& name);

void readonly_manager_clear(const std::string& name);

bool readonly_manager_can_assign(const std::string& name, const std::string& command_name);

void readonly_function_manager_set(const std::string& name);

bool readonly_function_manager_is(const std::string& name);

void exported_function_manager_set(const std::string& name, const std::string& definition_text);

void exported_function_manager_clear(const std::string& name);

bool exported_function_manager_is(const std::string& name);

int readonly_command(const std::vector<std::string>& args);

#endif  // CJSH_CORE_SRC_BUILTIN_READONLY_COMMAND_H
