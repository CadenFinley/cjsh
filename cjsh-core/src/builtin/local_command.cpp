/*
  local_command.cpp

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

#include "local_command.h"
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "builtin_help.h"
#include "declare_command.h"

#include "error_out.h"
#include "interpreter.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

int local_command(const std::vector<std::string>& args, Shell* shell) {
    if (config::is_posix_mode()) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "local",
                     "'local' is disabled in POSIX mode",
                     {"Declare variables without 'local'"}});
        return 1;
    }

    if (builtin_handle_help(args,
                            {"Usage: local [-aAnrx] NAME[=VALUE] ...",
                             "Define local variables within a function scope.",
                             "Attributes: -a indexed array, -A associative array, -n nameref,",
                             "            -r readonly, -x exported."})) {
        return 0;
    }

    auto* interpreter = shell->get_interpreter();
    if (interpreter == nullptr || !interpreter->in_function_scope()) {
        print_error({ErrorType::RUNTIME_ERROR, "local", "not available outside of functions", {}});
        return 1;
    }

    auto print_current_locals = [&]() -> int {
        auto& vm = interpreter->get_variable_manager();
        const auto locals = vm.get_current_local_variables();
        for (const auto& [name, value] : locals) {
            if (!value.has_value()) {
                continue;
            }
            if (config::is_bash_mode()) {
                const std::uint8_t attrs = vm.get_variable_attributes(name);
                std::string flags;
                if ((attrs & VariableManager::AttrInteger) != 0) {
                    flags.push_back('i');
                }
                if ((attrs & VariableManager::AttrLowercase) != 0) {
                    flags.push_back('l');
                }
                if ((attrs & VariableManager::AttrUppercase) != 0) {
                    flags.push_back('u');
                }
                if (readonly_manager_is_declared(name)) {
                    flags.push_back('r');
                }
                std::string escaped;
                escaped.reserve(value->size() + 2);
                for (char ch : *value) {
                    if (ch == '"' || ch == '\\' || ch == '$' || ch == '`') {
                        escaped.push_back('\\');
                    }
                    escaped.push_back(ch);
                }
                std::cout << "declare " << (flags.empty() ? "--" : ("-" + flags)) << ' ' << name
                          << "=\"" << escaped << "\"\n";
            } else {
                std::cout << name << '=' << *value << '\n';
            }
        }
        return 0;
    };

    if (args.size() == 1) {
        return print_current_locals();
    }

    if (args[1].size() > 1 && (args[1].front() == '-' || args[1].front() == '+') &&
        args[1] != "--") {
        std::vector<std::string> declare_args = args;
        declare_args[0] = "declare";
        return declare_command(declare_args, shell);
    }

    size_t start_index = (args[1] == "--") ? 2 : 1;
    if (start_index >= args.size()) {
        return print_current_locals();
    }

    bool all_successful = true;

    for (size_t i = start_index; i < args.size();) {
        const std::string& arg = args[i];

        AssignmentOperand operand;
        (void)parse_assignment_operand(arg, operand, false);

        if (operand.name.empty()) {
            print_error({ErrorType::INVALID_ARGUMENT, "local", "invalid variable name", {}});
            all_successful = false;
            ++i;
            continue;
        }

        // a function cannot shadow a readonly variable.
        bool unused_append = false;
        const std::string readonly_name = assignment_target_base_name(
            normalize_assignment_target(trim_whitespace(operand.name), unused_append));
        if (readonly_manager_is_declared(readonly_name)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "local", readonly_name + ": readonly variable", {}});
            all_successful = false;
            const size_t close_index = (operand.has_assignment && operand.value.empty() &&
                                        i + 1 < args.size() && args[i + 1] == "(")
                                           ? find_closing_parenthesis_token(args, i + 1)
                                           : std::string::npos;
            i = (close_index == std::string::npos) ? i + 1 : close_index + 1;
            continue;
        }

        if (operand.has_assignment && operand.value.empty() && i + 1 < args.size() &&
            args[i + 1] == "(") {
            bool append = false;
            std::string target_name =
                normalize_assignment_target(trim_whitespace(operand.name), append);

            if (!is_valid_identifier(target_name)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "local",
                             "invalid variable name: " + target_name,
                             {}});
                all_successful = false;
                ++i;
                continue;
            }

            size_t close_index = find_closing_parenthesis_token(args, i + 1);

            if (close_index == std::string::npos) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "local",
                             "unclosed array assignment for " + target_name,
                             {}});
                all_successful = false;
                ++i;
                continue;
            }

            if (!interpreter->get_variable_manager().is_current_local_variable(target_name)) {
                interpreter->set_local_variable(target_name, "");
            }

            std::vector<std::string> words(args.begin() + (i + 2), args.begin() + close_index);
            if (!interpreter->get_variable_manager().assign_array_literal(target_name, words,
                                                                          append)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "local",
                             "invalid array assignment for " + target_name,
                             {}});
                all_successful = false;
            }

            i = close_index + 1;
            continue;
        }

        if (operand.has_assignment) {
            bool append = false;
            std::string target_name =
                normalize_assignment_target(trim_whitespace(operand.name), append);

            std::string base_name = assignment_target_base_name(target_name);
            if (!is_valid_identifier(base_name)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "local",
                             "invalid variable name: " + target_name,
                             {}});
                all_successful = false;
                ++i;
                continue;
            }

            if (append) {
                if (!interpreter->get_variable_manager().is_current_local_variable(base_name)) {
                    interpreter->set_local_variable(base_name, "");
                }
                std::string current_value = interpreter->get_variable_value(target_name);
                interpreter->set_local_variable(target_name, current_value + operand.value);
            } else {
                interpreter->set_local_variable(target_name, operand.value);
            }

            ++i;
            continue;
        }

        std::string base_name = assignment_target_base_name(operand.name);
        if (!is_valid_identifier(base_name)) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "local",
                         "invalid variable name: " + operand.name,
                         {}});
            all_successful = false;
            ++i;
            continue;
        }

        interpreter->get_variable_manager().declare_local_unset(base_name);
        ++i;
    }

    return all_successful ? 0 : 1;
}
