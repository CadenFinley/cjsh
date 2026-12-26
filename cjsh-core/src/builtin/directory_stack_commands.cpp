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
#include <cstddef>
#include <iostream>
#include <string>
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

namespace {

// The operands of pushd and popd, read the way Bash reads them.
struct StackOperands {
    bool no_cd = false;
    bool has_number = false;
    char direction = '+';
    size_t number = 0;
    // The index of the first operand after the options and the stack index.
    size_t next = 0;
    // Not zero after an operand error.
    int status = 0;
};

StackOperands read_stack_operands(const std::vector<std::string>& args, bool directory_allowed) {
    StackOperands operands;
    const auto usage_error = [&](const std::string& message) {
        print_error({ErrorType::INVALID_ARGUMENT, args[0], message, {}});
        operands.status = 2;
    };
    size_t i = 1;
    for (; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "-n") {
            operands.no_cd = true;
        } else if (arg == "--") {
            ++i;
            break;
        } else if (directory_allowed && arg == "-") {
            break;
        } else if (!arg.empty() && (arg[0] == '+' || arg[0] == '-')) {
            const bool digits = arg.size() > 1 && arg.size() <= 10 &&
                                std::all_of(arg.begin() + 1, arg.end(),
                                            [](unsigned char ch) { return std::isdigit(ch) != 0; });
            if (!digits) {
                usage_error(arg + ": invalid number");
                return operands;
            }
            operands.has_number = true;
            operands.direction = arg[0];
            operands.number = std::stoul(arg.substr(1));
        } else if (directory_allowed || arg.empty()) {
            break;
        } else {
            usage_error(arg + ": invalid argument");
            return operands;
        }
    }
    operands.next = i;
    return operands;
}

int stack_index_error(const std::string& command, bool empty) {
    print_error({ErrorType::RUNTIME_ERROR,
                 command,
                 empty ? "directory stack empty" : "directory stack index out of range",
                 {}});
    return 1;
}

}  // namespace

int pushd_command(const std::vector<std::string>& args, std::string& current_directory,
                  std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: pushd [-n] [DIR | +N | -N]", "Push the current directory on a stack.",
                   "  -n  change only the stack, not the current directory",
                   "  +N  turn the stack to put entry N from the left on top (zero-based)",
                   "  -N  turn the stack to put entry N from the right on top (zero-based)",
                   "With no arguments, swap the current directory with the top of the "
                   "stack.",
                   "After a change, print the stack."})) {
        return 0;
    }

    if (!shell) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "pushd", "directory stack unavailable", {}};
        print_error(error);
        return 1;
    }

    auto& stack = shell->get_directory_stack();
    const auto print_stack = [&] { return dirs_command({"dirs"}, current_directory, shell); };

    if (args.size() == 1) {
        if (stack.empty()) {
            ErrorInfo error = {ErrorType::RUNTIME_ERROR, "pushd", "no other directory", {}};
            print_error(error);
            return 1;
        }
        std::string target = stack.back();
        stack.back() = current_directory;
        const int status = change_directory(target, current_directory, previous_directory, shell);
        if (status != 0) {
            stack.back() = target;
            return status;
        }
        return print_stack();
    }

    const StackOperands operands = read_stack_operands(args, true);
    if (operands.status != 0) {
        return operands.status;
    }

    if (operands.has_number) {
        const size_t count = stack.size();
        if (operands.number > count) {
            return stack_index_error("pushd", count == 0);
        }
        const size_t shift = operands.direction == '+' ? operands.number : count - operands.number;
        // The current directory is entry zero of the list that turns.
        std::vector<std::string> entries{current_directory};
        (void)entries.insert(entries.end(), stack.rbegin(), stack.rend());
        (void)std::rotate(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(shift),
                          entries.end());
        const std::string target = entries.front();
        std::vector<std::string> turned(entries.rbegin(), entries.rend() - 1);
        if (operands.no_cd) {
            // Bash keeps the current directory and drops the entry that came to the top.
            stack = std::move(turned);
            return 0;
        }
        const std::vector<std::string> saved = std::exchange(stack, std::move(turned));
        const int status = change_directory(target, current_directory, previous_directory, shell);
        if (status != 0) {
            stack = saved;
            return status;
        }
        return print_stack();
    }

    if (operands.next >= args.size()) {
        return 0;
    }
    if (operands.next + 1 < args.size()) {
        ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                           "pushd",
                           "too many arguments",
                           {"Usage: pushd [-n] [DIR | +N | -N]"}};
        print_error(error);
        return 1;
    }

    const std::string& target = args[operands.next];
    if (operands.no_cd) {
        stack.push_back(target);
        return print_stack();
    }

    stack.push_back(current_directory);
    const int status = change_directory(target, current_directory, previous_directory, shell);
    if (status != 0) {
        stack.pop_back();
        return status;
    }
    return print_stack();
}

int popd_command(const std::vector<std::string>& args, std::string& current_directory,
                 std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: popd [-n] [+N | -N]", "Pop the top entry from the directory stack.",
                   "  -n  change only the stack, not the current directory",
                   "  +N  remove entry N from the left (zero-based)",
                   "  -N  remove entry N from the right (zero-based)",
                   "After a change, print the stack."})) {
        return 0;
    }

    const StackOperands operands = read_stack_operands(args, false);
    if (operands.status != 0) {
        return operands.status;
    }

    if (!shell) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "popd", "directory stack unavailable", {}};
        print_error(error);
        return 1;
    }

    auto& stack = shell->get_directory_stack();
    const size_t count = stack.size();
    if (operands.number > count || count == 0) {
        return stack_index_error("popd", count == 0);
    }

    const bool top = operands.direction == '+' ? operands.number == 0 : operands.number == count;
    if (!top) {
        const size_t index = operands.direction == '+' ? count - operands.number : operands.number;
        (void)stack.erase(stack.begin() + static_cast<std::ptrdiff_t>(index));
    } else if (operands.no_cd) {
        stack.pop_back();
    } else {
        std::string target = stack.back();
        stack.pop_back();
        const int status = change_directory(target, current_directory, previous_directory, shell);
        if (status != 0) {
            stack.push_back(target);
            return status;
        }
    }
    return dirs_command({"dirs"}, current_directory, shell);
}
