/*
  export_command.cpp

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

#include "export_command.h"
#include <stdlib.h>

#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "declare_command.h"

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "error_out.h"
#include "interpreter.h"
#include "parameter_utils.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

bool validate_export_name(const std::string& name, bool& is_readonly) {
    is_readonly = false;
    if (name.empty()) {
        return false;
    }

    if (name[0] == '$') {
        if (parameter_utils::is_special_parameter_reference(name)) {
            is_readonly = true;
        }
        return false;
    }

    if (!is_valid_identifier(name)) {
        return false;
    }

    if (readonly_manager_is(name)) {
        is_readonly = true;
        return false;
    }

    return true;
}

bool parse_unset_target(const std::string& text, std::string& base_name, bool& has_index) {
    has_index = false;
    base_name.clear();

    if (text.empty()) {
        return false;
    }

    size_t left_bracket = text.find('[');
    if (left_bracket == std::string::npos) {
        if (!is_valid_identifier(text)) {
            return false;
        }
        base_name = text;
        return true;
    }

    if (text.back() != ']') {
        return false;
    }

    std::string name = text.substr(0, left_bracket);
    if (!is_valid_identifier(name)) {
        return false;
    }

    std::string index = text.substr(left_bracket + 1, text.length() - left_bracket - 2);
    if (index.empty()) {
        return false;
    }

    base_name = std::move(name);
    has_index = true;
    return true;
}

}  // namespace

int export_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: export [-fnp] [NAME[=VALUE] ...]",
                                   "Set environment variables for the shell and subprocesses.",
                                   "Without operands, list exported variables.",
                                   "-f exports functions, or lists them without operands.",
                                   "-n removes the export attribute from each NAME.",
                                   "-p prints exported variables in reusable form."})) {
        return 0;
    }
    bool unexport_mode = false;
    bool functions = false;
    size_t start_index = 1;
    const bool options_ok =
        builtin_parse_short_options(args, start_index, "export", [&](char option) {
            if (option == 'p') {
                return true;
            }
            if (option == 'n' && !config::is_posix_mode()) {
                unexport_mode = true;
                return true;
            }
            if (option == 'f' && !config::is_posix_mode()) {
                functions = true;
                return true;
            }
            return false;
        });
    if (!options_ok) {
        return 2;
    }

    if (functions) {
        std::vector<std::string> declaration = {"declare", unexport_mode ? "+x" : "-x", "-f", "--"};
        declaration.insert(declaration.end(), args.begin() + static_cast<ptrdiff_t>(start_index),
                           args.end());
        return declare_command(declaration, shell);
    }
    if (start_index >= args.size() && config::is_bash_mode()) {
        return declare_command({"declare", "-x"}, shell);
    }
    if (start_index >= args.size()) {
        for (const auto& name : cjsh_env::exported_variable_names()) {
            if (!cjsh_env::is_valid_env_name(name)) {
                continue;
            }
            std::cout << "export " << name;
            if (cjsh_env::shell_variable_is_set(name)) {
                std::cout << '='
                          << cjsh_env::quote_shell_value(cjsh_env::get_shell_variable_value(name));
            }
            std::cout << '\n';
        }
        return 0;
    }

    bool all_successful = true;
    auto& env_vars = cjsh_env::env_vars();

    for (size_t i = start_index; i < args.size(); ++i) {
        AssignmentOperand operand;
        (void)parse_assignment_operand(args[i], operand);

        bool append = false;
        std::string name = operand.name;
        if (!config::is_posix_mode() && operand.has_assignment && !name.empty() &&
            name.back() == '+') {
            append = true;
            name.pop_back();
        }

        bool is_readonly = false;
        // export RO without a value exports a readonly variable, as POSIX allows.
        const bool export_readonly =
            !operand.has_assignment && !name.empty() && name[0] != '$' && readonly_manager_is(name);
        if (!validate_export_name(name, is_readonly) && !export_readonly) {
            const std::string message =
                is_readonly ? name + ": readonly variable" : name + ": invalid identifier";
            print_error({ErrorType::INVALID_ARGUMENT, "export", message, {}});
            all_successful = false;
            continue;
        }

        auto* interpreter = shell->get_interpreter();
        if (unexport_mode) {
            if (operand.has_assignment) {
                std::string value = operand.value;
                if (append) {
                    std::string current = interpreter != nullptr
                                              ? interpreter->get_variable_value(name)
                                              : cjsh_env::get_shell_variable_value(name);
                    current.append(value);
                    value = std::move(current);
                }
                if (interpreter != nullptr && interpreter->is_local_variable(name)) {
                    (void)interpreter->get_variable_manager().assign_variable(name, value, false);
                } else {
                    env_vars[name] = value;
                }
            } else if (!cjsh_env::shell_variable_is_set(name)) {
                if (const char* inherited = getenv(name.c_str()); inherited != nullptr) {
                    env_vars[name] = inherited;
                }
            }
            if (interpreter != nullptr) {
                interpreter->get_variable_manager().clear_export(name);
            } else {
                cjsh_env::unmark_exported(name);
            }
            continue;
        }
        if (cjsh_env::TemporaryEnvAssignmentScope::keep(
                name,
                operand.has_assignment ? std::optional<std::string>(operand.value) : std::nullopt,
                false)) {
            continue;
        }
        if (interpreter == nullptr || !interpreter->is_local_variable(name)) {
            cjsh_env::mark_exported(name);
        }
        if (interpreter != nullptr) {
            auto& variables = interpreter->get_variable_manager();
            // The process environment holds scalars only.
            if (variables.is_indexed_array(name) || variables.is_associative_array(name)) {
                interpreter->mark_local_as_exported(name);
                if (operand.has_assignment) {
                    (void)variables.assign_variable(name, operand.value, append);
                }
                continue;
            }
        }
        if (!operand.has_assignment && !cjsh_env::shell_variable_is_set(name)) {
            if (!config::is_posix_mode() && interpreter != nullptr) {
                interpreter->get_variable_manager().declare_global_unset(name);
            }
            continue;
        }
        if (operand.has_assignment) {
            std::string value = operand.value;
            if (append) {
                std::string current = interpreter != nullptr
                                          ? interpreter->get_variable_value(name)
                                          : cjsh_env::get_shell_variable_value(name);
                current.append(value);
                value = std::move(current);
            }
            if (interpreter != nullptr && interpreter->is_local_variable(name)) {
                (void)interpreter->get_variable_manager().assign_variable(name, value, false);
                interpreter->mark_local_as_exported(name);
            } else {
                env_vars[name] = value;
            }

            (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
            cjsh_env::variable_changed(name);
        } else {
            std::string var_value;
            bool is_local = false;

            if (interpreter != nullptr && interpreter->is_local_variable(name)) {
                var_value = interpreter->get_variable_value(name);
                is_local = true;

                interpreter->mark_local_as_exported(name);
            } else {
                var_value = cjsh_env::get_shell_variable_value(name);
            }

            if (!is_local) {
                env_vars[name] = var_value;
            }
            (void)cjsh_env::set_process_env(name.c_str(), var_value.c_str(), 1);
        }
    }

    return all_successful ? 0 : 1;
}

int unset_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: unset [-n|-v|-f] NAME [NAME ...]",
                                   "Remove variables from the environment and shell state.",
                                   "-n unsets the nameref attribute; -v selects variables."})) {
        return 0;
    }
    if (args.size() < 2) {
        return 0;  // POSIX: unset with no operands succeeds
    }

    bool success = true;
    auto& env_vars = cjsh_env::env_vars();
    auto* interpreter = shell->get_interpreter();
    bool nameref_only = false;
    bool functions_only = false;
    bool variables_only = false;
    bool both_kinds = false;
    size_t operand_start = 1;
    const bool options_ok =
        builtin_parse_short_options(args, operand_start, "unset", [&](char option) {
            switch (option) {
                case 'n':
                    nameref_only = true;
                    return true;
                case 'f':
                case 'v':
                    // With -f and -v, dash, ksh, and yash use the last option.
                    both_kinds = both_kinds || (option == 'f' ? variables_only : functions_only);
                    functions_only = option == 'f';
                    variables_only = option == 'v';
                    return true;
                default:
                    return false;
            }
        });
    if (!options_ok) {
        return 2;
    }
    if (both_kinds && !config::is_posix_mode()) {
        // Bash does not accept the two options together.
        print_error({ErrorType::INVALID_ARGUMENT,
                     "unset",
                     "cannot simultaneously unset a function and a variable",
                     {}});
        return 1;
    }

    for (size_t i = operand_start; i < args.size(); ++i) {
        const std::string& name = args[i];
        if (functions_only) {
            // A function name can have characters that a variable name cannot have. A name
            // that no function has is not an error, as POSIX requires.
            if (interpreter && !interpreter->unset_function(name)) {
                success = false;
            }
            continue;
        }
        std::string base_name;
        bool has_index = false;

        if (!parse_unset_target(name, base_name, has_index)) {
            if (config::is_bash_mode() && !variables_only) {
                continue;  // The operand can name a function, so Bash reports nothing.
            }
            print_error({ErrorType::INVALID_ARGUMENT, "unset", "invalid name: " + name, {}});
            success = false;
            continue;
        }

        if (!readonly_manager_can_assign(base_name, "unset")) {
            success = false;
            continue;
        }

        bool removed = false;
        if (interpreter != nullptr) {
            if (nameref_only) {
                (void)interpreter->get_variable_manager().unset_nameref(base_name);
                continue;
            }
            if (!has_index && !config::is_posix_mode() &&
                !interpreter->get_variable_manager().is_local_variable(base_name) &&
                cjsh_env::TemporaryEnvAssignmentScope::remove(base_name)) {
                continue;
            }
            bool invalid_subscript = false;
            removed = interpreter->get_variable_manager().unset_variable(name, &invalid_subscript);
            if (invalid_subscript) {
                success = false;
                continue;
            }
            if (removed || has_index) {
                cjsh_env::variable_changed(base_name);
                continue;
            }
        }

        if (has_index) {
            continue;
        }

        const bool had_env =
            env_vars.erase(base_name) > 0 || std::getenv(base_name.c_str()) != nullptr;

        if (unsetenv(base_name.c_str()) != 0) {
            print_error({ErrorType::RUNTIME_ERROR,
                         "unset",
                         std::string("error unsetting ") + base_name + ": " + strerror(errno),
                         {}});
            success = false;
            continue;
        }

        cjsh_env::variable_changed(base_name);

        if (!removed && !had_env && !variables_only && config::is_bash_mode() &&
            interpreter != nullptr && interpreter->has_function(base_name) &&
            !interpreter->unset_function(base_name)) {
            success = false;
        }
    }

    return success ? 0 : 1;
}
