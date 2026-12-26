/*
  compspec.cpp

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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compspec.h"
#include "error_out.h"
#include "parser_utils.h"

namespace bash_completion {

namespace {

std::string action_for_short_flag(char opt) {
    for (const auto& [name, flag] : kActions) {
        if (flag == opt) {
            return name;
        }
    }
    return {};
}

}  // namespace

ProgrammableCompletionRegistry& completion_registry() {
    static ProgrammableCompletionRegistry registry;
    return registry;
}

ActiveCompletionOptions*& active_completion_options() {
    static ActiveCompletionOptions* current = nullptr;
    return current;
}

bool is_valid_compopt_name(std::string_view opt) {
    return std::find(kCompOptNames.begin(), kCompOptNames.end(), opt) != kCompOptNames.end();
}

std::string shell_quote_arg(const std::string& value) {
    std::string out = "'";
    for (char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
}

// Quote a command name only when the shell would not read it back as one word.
std::string quote_operand(const std::string& name) {
    return name.find_first_of(" \t\n'\"\\|&;()<>!{}*[]?^$`") == std::string::npos &&
                   name.find_first_of("~#") != 0
               ? name
               : shell_quote_arg(name);
}

bool add_unique_item(std::vector<std::string>& items, const std::string& value) {
    if (std::find(items.begin(), items.end(), value) == items.end()) {
        items.push_back(value);
        return true;
    }
    return false;
}

bool spec_has_option(const CompSpec& spec, std::string_view opt) {
    return std::find(spec.options.begin(), spec.options.end(), opt) != spec.options.end();
}

// As in Bash, -D wins over -E, and -E wins over -I. Each of them replaces the names.
void keep_first_special_flag(bool default_flag, bool& empty_flag, bool& initial_flag) {
    empty_flag = empty_flag && !default_flag;
    initial_flag = initial_flag && !default_flag && !empty_flag;
}

bool parse_comp_args(const std::vector<std::string>& args, bool is_complete, const char* cmd_name,
                     ParsedCompArgs& out) {
    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            break;
        }

        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            auto consume_value = [&](std::string& dest) -> bool {
                if (j + 1 < arg.size()) {
                    dest = arg.substr(j + 1);
                    j = arg.size();
                    return true;
                }
                if (i + 1 >= args.size()) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 cmd_name,
                                 std::string("-") + opt + ": option requires an argument",
                                 {}});
                    return false;
                }
                dest = args[++i];
                j = arg.size();
                return true;
            };

            std::string short_action = action_for_short_flag(opt);
            if (!short_action.empty()) {
                (void)add_unique_item(out.spec.actions, short_action);
                out.has_spec_flags = true;
                continue;
            }

            if (is_complete) {
                if (opt == 'p') {
                    out.print_mode = true;
                    continue;
                }
                if (opt == 'r') {
                    out.remove_mode = true;
                    continue;
                }
                if (opt == 'D') {
                    out.default_flag = true;
                    continue;
                }
                if (opt == 'E') {
                    out.empty_flag = true;
                    continue;
                }
                if (opt == 'I') {
                    out.initial_flag = true;
                    continue;
                }
            }

            if (!is_complete && opt == 'V') {
                if (!consume_value(out.array_name)) {
                    return false;
                }
                if (!is_valid_identifier(out.array_name)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 cmd_name,
                                 "`" + out.array_name + "': not a valid identifier",
                                 {}});
                    return false;
                }
                continue;
            }

            std::string value;
            switch (opt) {
                case 'F':
                    if (!consume_value(value)) {
                        return false;
                    }
                    if (value.find_first_of("()<>;&| \t\n") != std::string::npos) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     cmd_name,
                                     "`" + value + "': not a valid identifier",
                                     {}});
                        return false;
                    }
                    out.spec.function_name = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'W':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.wordlist = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'C':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.command_string = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'G':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.glob_pattern = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'P':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.prefix = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'S':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.suffix = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'X':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.filter_pattern = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'A':
                    if (!consume_value(value)) {
                        return false;
                    }
                    if (std::none_of(kActions.begin(), kActions.end(),
                                     [&](const auto& action) { return value == action.first; })) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     cmd_name,
                                     value + ": invalid action name",
                                     {}});
                        return false;
                    }
                    (void)add_unique_item(out.spec.actions, value);
                    out.has_spec_flags = true;
                    break;
                case 'o':
                    if (!consume_value(value)) {
                        return false;
                    }
                    if (!is_valid_compopt_name(value)) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     cmd_name,
                                     value + ": invalid option name",
                                     {}});
                        return false;
                    }
                    (void)add_unique_item(out.spec.options, value);
                    out.has_spec_flags = true;
                    break;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 cmd_name,
                                 std::string("invalid option: -") + opt,
                                 {}});
                    return false;
            }
        }
        ++i;
    }

    keep_first_special_flag(out.default_flag, out.empty_flag, out.initial_flag);
    if (!out.default_flag && !out.empty_flag && !out.initial_flag) {
        out.operands.assign(args.begin() + static_cast<std::ptrdiff_t>(i), args.end());
    }
    return true;
}

}  // namespace bash_completion
