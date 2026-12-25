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

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <iostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "builtin_help.h"
#include "cd_command.h"
#include "error_out.h"
#include "shell.h"
#include "shell_env.h"

int dirs_command(const std::vector<std::string>& args, const std::string& current_directory,
                 Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: dirs [-clpv] [+N] [-N]", "Display or manage the directory stack.",
                   "  -c  clear the directory stack", "  -l  do not abbreviate HOME with ~",
                   "  -p  print one entry per line", "  -v  print one numbered entry per line",
                   "  +N  display the Nth entry from the left (zero-based)",
                   "  -N  display the Nth entry from the right (zero-based)"})) {
        return 0;
    }

    bool clear_stack = false;
    bool long_format = false;
    bool one_per_line = false;
    bool numbered_lines = false;
    bool has_index = false;
    bool from_right = false;
    size_t requested_index = 0;

    bool parsing_options = true;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (parsing_options && arg == "--") {
            parsing_options = false;
            continue;
        }
        if (arg.size() >= 2 && (arg[0] == '+' || arg[0] == '-') &&
            std::all_of(arg.begin() + 1, arg.end(),
                        [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
            if (has_index) {
                ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                                   "dirs",
                                   "too many arguments",
                                   {"Usage: dirs [-clpv] [+N] [-N]"}};
                print_error(error);
                return 2;
            }
            try {
                requested_index = std::stoull(arg.substr(1));
            } catch (...) {
                ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                                   "dirs",
                                   arg + ": directory stack index out of range",
                                   {}};
                print_error(error);
                return 1;
            }
            has_index = true;
            from_right = (arg[0] == '-');
            continue;
        }
        if (parsing_options && arg.size() >= 2 && arg[0] == '-') {
            for (size_t j = 1; j < arg.size(); ++j) {
                switch (arg[j]) {
                    case 'c':
                        clear_stack = true;
                        break;
                    case 'l':
                        long_format = true;
                        break;
                    case 'p':
                        one_per_line = true;
                        break;
                    case 'v':
                        numbered_lines = true;
                        one_per_line = true;
                        break;
                    default: {
                        ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                                           "dirs",
                                           std::string("invalid option: -") + arg[j],
                                           {"Usage: dirs [-clpv] [+N] [-N]"}};
                        print_error(error);
                        return 2;
                    }
                }
            }
            continue;
        }
        ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                           "dirs",
                           "invalid argument: " + arg,
                           {"Usage: dirs [-clpv] [+N] [-N]"}};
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

    if (has_index) {
        if (requested_index >= entries.size()) {
            const std::string spec =
                std::string(1, from_right ? '-' : '+') + std::to_string(requested_index);
            ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                               "dirs",
                               spec + ": directory stack index out of range",
                               {}};
            print_error(error);
            return 1;
        }
        const size_t idx = from_right ? (entries.size() - 1 - requested_index) : requested_index;
        if (numbered_lines) {
            std::cout << ' ' << idx << "  ";
        }
        std::cout << format_dir(entries[idx]) << '\n';
        return 0;
    }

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
        std::cout << format_dir(entries[i]);
    }
    std::cout << '\n';
    return 0;
}

int pushd_command(const std::vector<std::string>& args, std::string& current_directory,
                  std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: pushd [-n] [DIR | +N | -N]", "Push the current directory on a stack.",
                   "  -n  suppress the normal change of directory when adding entries",
                   "With no arguments, swap the current directory with the top of the "
                   "stack."})) {
        return 0;
    }

    bool no_cd = false;
    size_t arg_index = 1;
    if (arg_index < args.size() && args[arg_index] == "-n") {
        no_cd = true;
        ++arg_index;
    }
    if (arg_index < args.size() && args[arg_index] == "--") {
        ++arg_index;
    }

    if (args.size() > arg_index + 1) {
        ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                           "pushd",
                           "too many arguments",
                           {"Usage: pushd [-n] [DIR | +N | -N]"}};
        print_error(error);
        return 2;
    }

    if (!shell) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "pushd", "directory stack unavailable", {}};
        print_error(error);
        return 1;
    }

    auto& stack = shell->get_directory_stack();

    if (arg_index >= args.size()) {
        if (stack.empty()) {
            ErrorInfo error = {ErrorType::RUNTIME_ERROR, "pushd", "directory stack empty", {}};
            print_error(error);
            return 1;
        }
        if (no_cd) {
            return 0;
        }

        std::string target = stack.back();
        stack.back() = current_directory;
        int status = change_directory(target, current_directory, previous_directory, shell);
        if (status != 0) {
            stack.back() = target;
        }
        return status;
    }

    const std::string& target = args[arg_index];
    if (target.size() >= 2 && (target[0] == '+' || target[0] == '-') &&
        std::all_of(target.begin() + 1, target.end(),
                    [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
        // Entry 0 is the current directory, and the stack keeps the other entries in reverse.
        std::vector<std::string> entries = stack;
        entries.push_back(current_directory);
        size_t position = 0;
        const auto parsed =
            std::from_chars(target.data() + 1, target.data() + target.size(), position);
        if (parsed.ec != std::errc{} || position >= entries.size()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "pushd",
                         target + ": directory stack index out of range",
                         {}});
            return parsed.ec == std::errc{} ? 1 : 2;
        }
        const size_t top = target[0] == '+' ? entries.size() - position : position + 1;
        std::rotate(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(top),
                    entries.end());
        const std::string directory = entries.back();
        entries.pop_back();
        if (!no_cd) {
            const int status =
                change_directory(directory, current_directory, previous_directory, shell);
            if (status != 0) {
                return status;
            }
        }
        stack = std::move(entries);
        return 0;
    }
    if (no_cd) {
        stack.push_back(target);
        return 0;
    }

    stack.push_back(current_directory);
    int status = change_directory(target, current_directory, previous_directory, shell);
    if (status != 0) {
        stack.pop_back();
    }
    return status;
}

int popd_command(const std::vector<std::string>& args, std::string& current_directory,
                 std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: popd [-n] [+N | -N]", "Pop the top entry from the directory stack.",
                   "  -n  suppress the normal change of directory when removing entries"})) {
        return 0;
    }

    bool no_cd = false;
    size_t arg_index = 1;
    if (arg_index < args.size() && args[arg_index] == "-n") {
        no_cd = true;
        ++arg_index;
    }
    if (arg_index < args.size() && args[arg_index] == "--") {
        ++arg_index;
    }

    if (args.size() > arg_index + 1) {
        ErrorInfo error = {
            ErrorType::INVALID_ARGUMENT, "popd", "too many arguments", {"Usage: popd [-n]"}};
        print_error(error);
        return 2;
    }

    if (arg_index < args.size()) {
        const std::string& spec = args[arg_index];
        if (spec.size() < 2 || (spec[0] != '+' && spec[0] != '-') ||
            !std::all_of(spec.begin() + 1, spec.end(),
                         [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
            ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                               "popd",
                               "invalid argument: " + spec,
                               {"Usage: popd [-n] [+N | -N]"}};
            print_error(error);
            return 2;
        }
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

    if (arg_index < args.size()) {
        const std::string& spec = args[arg_index];
        size_t total = stack.size() + 1;
        size_t requested = 0;
        try {
            requested = std::stoull(spec.substr(1));
        } catch (...) {
            requested = total;
        }
        if (requested >= total) {
            ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                               "popd",
                               spec + ": directory stack index out of range",
                               {}};
            print_error(error);
            return 1;
        }
        const size_t entry_idx = (spec[0] == '-') ? (total - 1 - requested) : requested;
        if (entry_idx > 0) {
            const size_t vec_idx = stack.size() - entry_idx;
            stack.erase(stack.begin() + static_cast<std::ptrdiff_t>(vec_idx));
            return 0;
        }
    }

    std::string target = stack.back();
    stack.pop_back();
    if (no_cd) {
        return 0;
    }
    int status = change_directory(target, current_directory, previous_directory, shell);
    if (status != 0) {
        stack.push_back(target);
    }
    return status;
}
