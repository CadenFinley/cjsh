/*
  enable_command.cpp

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

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "bash_commands.h"
#include "builtin.h"
#include "builtin_help.h"
#include "error_out.h"

int enable_command(const std::vector<std::string>& args, Built_ins* builtins) {
    if (builtin_handle_help(
            args, {"Usage: enable [-anps] [NAME ...]", "Enable and disable shell builtins.",
                   "  -a  Print a list of builtins showing enabled status",
                   "  -n  Disable each NAME or display disabled builtins",
                   "  -p  Print a list of shell builtins in reusable format",
                   "  -s  Restrict output to POSIX special builtins"})) {
        return 0;
    }

    if (builtins == nullptr) {
        return 1;
    }

    bool list_all = false;
    bool disable_flag = false;
    bool print_flag = false;
    bool special_only = false;

    size_t i = 1;
    for (; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            break;
        }
        for (size_t j = 1; j < arg.size(); ++j) {
            switch (arg[j]) {
                case 'a':
                    list_all = true;
                    break;
                case 'n':
                    disable_flag = true;
                    break;
                case 'p':
                    print_flag = true;
                    break;
                case 's':
                    special_only = true;
                    break;
                case 'd':
                case 'f':
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "enable",
                                 "dynamic loading of builtins is not supported",
                                 {}});
                    return 1;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "enable",
                                 std::string("invalid option: -") + arg[j],
                                 {}});
                    return 2;
            }
        }
    }

    const bool has_names = i < args.size();
    if (!has_names || print_flag) {
        auto entries = builtins->list_builtins_with_status(special_only);
        for (const auto& [name, enabled] : entries) {
            if (list_all) {
                std::cout << "enable " << (enabled ? "" : "-n ") << name << '\n';
            } else if (disable_flag) {
                if (!enabled) {
                    std::cout << "enable -n " << name << '\n';
                }
            } else if (enabled) {
                std::cout << "enable " << name << '\n';
            }
        }
        if (!has_names) {
            return 0;
        }
    }

    int status = 0;
    for (; i < args.size(); ++i) {
        const std::string& name = args[i];
        if (!builtins->has_builtin_entry(name)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "enable", name + ": not a shell builtin", {}});
            status = 1;
            continue;
        }
        if (disable_flag) {
            builtins->disable_builtin(name);
        } else {
            builtins->enable_builtin(name);
        }
    }
    return status;
}
