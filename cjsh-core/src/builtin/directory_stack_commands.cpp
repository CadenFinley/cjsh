/*
  directory_stack_commands.cpp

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

#include "directory_stack_commands.h"

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "cd_command.h"
#include "error_out.h"
#include "shell.h"
#include "shell_env.h"

int dirs_command(const std::vector<std::string>& args, const std::string& current_directory,
                 Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: dirs [-clpv]", "Display or manage the directory stack.",
                   "  -c  clear the directory stack", "  -l  do not abbreviate HOME with ~",
                   "  -p  print one entry per line", "  -v  print one numbered entry per line"})) {
        return 0;
    }

    bool clear_stack = false;
    bool long_format = false;
    bool one_per_line = false;
    bool numbered_lines = false;
    size_t start_index = 1;
    const bool options_ok =
        builtin_parse_short_options(args, start_index, "dirs", [&](char option) {
            switch (option) {
                case 'c':
                    clear_stack = true;
                    return true;
                case 'l':
                    long_format = true;
                    return true;
                case 'p':
                    one_per_line = true;
                    return true;
                case 'v':
                    numbered_lines = true;
                    one_per_line = true;
                    return true;
                default:
                    return false;
            }
        });
    if (!options_ok) {
        return 2;
    }

    if (start_index < args.size()) {
        ErrorInfo error = {
            ErrorType::INVALID_ARGUMENT, "dirs", "too many arguments", {"Usage: dirs [-clpv]"}};
        print_error(error);
        return 2;
    }

    if (!shell) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "dirs", "directory stack unavailable", {}};
        print_error(error);
        return 1;
    }

    auto& stack = shell->get_directory_stack();
    if (clear_stack) {
        stack.clear();
        return 0;
    }

    std::vector<std::string> entries;
    entries.reserve(stack.size() + 1);
    entries.push_back(current_directory);
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
        entries.push_back(*it);
    }

    const std::string home = (!long_format && cjsh_env::shell_variable_is_set("HOME"))
                                 ? cjsh_env::get_shell_variable_value("HOME")
                                 : std::string{};
    const auto format_dir = [&](const std::string& dir) -> std::string {
        if (!long_format && !home.empty() && dir.rfind(home, 0) == 0 &&
            (dir.size() == home.size() || dir[home.size()] == '/')) {
            return "~" + dir.substr(home.size());
        }
        return dir;
    };

    if (one_per_line) {
        for (size_t i = 0; i < entries.size(); ++i) {
            if (numbered_lines) {
                std::cout << ' ' << i << "  ";
            }
            std::cout << format_dir(entries[i]) << '\n';
        }
        return 0;
    }

    for (size_t i = 0; i < entries.size(); ++i) {
        if (i > 0) {
            std::cout << ' ';
        }
        std::cout << (long_format ? entries[i] : entries[i]);
    }
    std::cout << '\n';
    return 0;
}

int pushd_command(const std::vector<std::string>& args, std::string& current_directory,
                  std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(args,
                            {"Usage: pushd [DIR]", "Push the current directory on a stack.",
                             "With no arguments, swap the current directory with the top of the "
                             "stack."})) {
        return 0;
    }

    if (args.size() > 2) {
        ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                           "pushd",
                           "too many arguments",
                           {"Usage: pushd [directory]"}};
        print_error(error);
        return 2;
    }

    if (!shell) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "pushd", "directory stack unavailable", {}};
        print_error(error);
        return 1;
    }

    auto& stack = shell->get_directory_stack();

    if (args.size() == 1) {
        if (stack.empty()) {
            ErrorInfo error = {ErrorType::RUNTIME_ERROR, "pushd", "directory stack empty", {}};
            print_error(error);
            return 1;
        }

        std::string target = stack.back();
        stack.back() = current_directory;
        int status = change_directory(target, current_directory, previous_directory, shell);
        if (status != 0) {
            stack.back() = target;
        }
        return status;
    }

    const std::string& target = args[1];
    stack.push_back(current_directory);
    int status = change_directory(target, current_directory, previous_directory, shell);
    if (status != 0) {
        stack.pop_back();
    }
    return status;
}

int popd_command(const std::vector<std::string>& args, std::string& current_directory,
                 std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: popd", "Pop the top entry from the directory stack."})) {
        return 0;
    }

    if (args.size() > 1) {
        ErrorInfo error = {
            ErrorType::INVALID_ARGUMENT, "popd", "too many arguments", {"Usage: popd"}};
        print_error(error);
        return 2;
    }

    if (!shell) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "popd", "directory stack unavailable", {}};
        print_error(error);
        return 1;
    }

    auto& stack = shell->get_directory_stack();
    if (stack.empty()) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "popd", "directory stack empty", {}};
        print_error(error);
        return 1;
    }

    std::string target = stack.back();
    stack.pop_back();
    int status = change_directory(target, current_directory, previous_directory, shell);
    if (status != 0) {
        stack.push_back(target);
    }
    return status;
}
