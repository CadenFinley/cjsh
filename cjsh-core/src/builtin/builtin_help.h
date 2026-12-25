/*
  builtin_help.h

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

#ifndef CJSH_CORE_SRC_BUILTIN_BUILTIN_HELP_H
#define CJSH_CORE_SRC_BUILTIN_BUILTIN_HELP_H

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

enum class BuiltinHelpScanMode : std::uint8_t {
    FirstArgument,
    AnyArgument
};

bool builtin_handle_help(const std::vector<std::string>& args,
                         const std::vector<std::string>& help_lines,
                         BuiltinHelpScanMode scan_mode = BuiltinHelpScanMode::FirstArgument);

// Inline help text needs no owning strings when help was not requested.
bool builtin_handle_help(const std::vector<std::string>& args,
                         std::initializer_list<std::string_view> help_lines,
                         BuiltinHelpScanMode scan_mode = BuiltinHelpScanMode::FirstArgument);

bool builtin_handle_help_with_startup_guard(
    const std::vector<std::string>& args, const std::vector<std::string>& help_lines,
    BuiltinHelpScanMode scan_mode = BuiltinHelpScanMode::FirstArgument);

bool builtin_handle_help_with_startup_guard(
    const std::vector<std::string>& args, std::initializer_list<std::string_view> help_lines,
    BuiltinHelpScanMode scan_mode = BuiltinHelpScanMode::FirstArgument);

// While an instance exists, builtins print their help for --help in every dialect.
// The help builtin uses it so that help NAME prints the usage and does not run NAME.
class ScopedBuiltinHelpRequest {
   public:
    ScopedBuiltinHelpRequest();
    ~ScopedBuiltinHelpRequest();
    ScopedBuiltinHelpRequest(const ScopedBuiltinHelpRequest&) = delete;
    ScopedBuiltinHelpRequest& operator=(const ScopedBuiltinHelpRequest&) = delete;

   private:
    bool previous;
};

#endif  // CJSH_CORE_SRC_BUILTIN_BUILTIN_HELP_H
