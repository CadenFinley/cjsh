/*
  compopt_command.cpp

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

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bash_commands.h"
#include "builtin_help.h"
#include "compspec.h"
#include "error_out.h"

namespace {

void remove_item(std::vector<std::string>& items, std::string_view value) {
    items.erase(std::remove(items.begin(), items.end(), value), items.end());
}

void print_compopt_line(const std::vector<std::string>& options, const std::string& target,
                        const char* special_flag = nullptr) {
    std::cout << "compopt";
    for (const char* name : bash_completion::kCompOptNames) {
        const bool enabled = std::find(options.begin(), options.end(), name) != options.end();
        std::cout << (enabled ? " -o " : " +o ") << name;
    }
    if (special_flag != nullptr) {
        std::cout << ' ' << special_flag;
    } else if (!target.empty()) {
        std::cout << ' ' << bash_completion::quote_operand(target);
    }
    std::cout << '\n';
}

}  // namespace

int compopt_command(const std::vector<std::string>& args, Shell*) {
    if (builtin_handle_help(args, {"Usage: compopt [-o|+o option] [-DEI] [name ...]",
                                   "Modify or display completion options."})) {
        return 0;
    }

    std::vector<std::pair<bool, std::string>> changes;
    bool default_flag = false;
    bool empty_flag = false;
    bool initial_flag = false;
    std::vector<std::string> operands;

    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            while (i < args.size()) {
                operands.push_back(args[i]);
                ++i;
            }
            break;
        }
        if (arg.size() < 2 || (arg[0] != '-' && arg[0] != '+')) {
            operands.push_back(arg);
            ++i;
            continue;
        }

        const bool enable = (arg[0] == '-');
        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            if (opt == 'o') {
                std::string value;
                if (j + 1 < arg.size()) {
                    value = arg.substr(j + 1);
                    j = arg.size();
                } else if (i + 1 < args.size()) {
                    value = args[++i];
                    j = arg.size();
                } else {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "compopt",
                                 std::string(1, arg[0]) + "o: option requires an argument",
                                 {}});
                    return 2;
                }
                if (!bash_completion::is_valid_compopt_name(value)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "compopt",
                                 value + ": invalid option name",
                                 {}});
                    return 2;
                }
                changes.emplace_back(enable, std::move(value));
                continue;
            }
            if (enable && opt == 'D') {
                default_flag = true;
                continue;
            }
            if (enable && opt == 'E') {
                empty_flag = true;
                continue;
            }
            if (enable && opt == 'I') {
                initial_flag = true;
                continue;
            }
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         std::string("invalid option: ") + arg[0] + opt,
                         {}});
            return 2;
        }
        ++i;
    }

    bash_completion::keep_first_special_flag(default_flag, empty_flag, initial_flag);
    if (default_flag || empty_flag || initial_flag) {
        operands.clear();
    }

    auto apply_changes = [&](std::vector<std::string>& opts) {
        for (const auto& [enable, name] : changes) {
            if (enable) {
                (void)bash_completion::add_unique_item(opts, name);
            } else {
                remove_item(opts, name);
            }
        }
    };

    if (!default_flag && !empty_flag && !initial_flag && operands.empty()) {
        auto* active = bash_completion::active_completion_options();
        if (active == nullptr || active->options == nullptr) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         "not currently executing completion function",
                         {}});
            return 1;
        }
        if (changes.empty()) {
            print_compopt_line(*active->options, {});
        } else {
            apply_changes(*active->options);
        }
        return 0;
    }

    auto& reg = bash_completion::completion_registry();
    int status = 0;

    auto handle_special = [&](std::optional<bash_completion::CompSpec>& slot, const char* flag) {
        if (!slot.has_value()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         std::string(flag) + ": no completion specification",
                         {}});
            status = 1;
            return;
        }
        if (changes.empty()) {
            print_compopt_line(slot->options, {}, flag);
        } else {
            apply_changes(slot->options);
        }
    };

    if (default_flag) {
        handle_special(reg.default_spec, "-D");
    }
    if (empty_flag) {
        handle_special(reg.empty_spec, "-E");
    }
    if (initial_flag) {
        handle_special(reg.initial_spec, "-I");
    }

    for (const auto& name : operands) {
        auto it = reg.commands.find(name);
        if (it == reg.commands.end()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         name + ": no completion specification",
                         {}});
            status = 1;
            continue;
        }
        if (changes.empty()) {
            print_compopt_line(it->second.options, name);
        } else {
            apply_changes(it->second.options);
        }
    }

    return status;
}
