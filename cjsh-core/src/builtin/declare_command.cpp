/*
  declare_command.cpp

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

#include "declare_command.h"
#include <cstdint>

#include "builtin_help.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "error_out.h"
#include "interpreter.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "set_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

enum class AttributeAction : unsigned char {
    NoChange,
    Set,
    Clear,
};

struct DeclareOptions {
    AttributeAction export_action = AttributeAction::NoChange;
    AttributeAction readonly_action = AttributeAction::NoChange;
    AttributeAction array_action = AttributeAction::NoChange;
    AttributeAction associative_action = AttributeAction::NoChange;
    AttributeAction nameref_action = AttributeAction::NoChange;
    AttributeAction integer_action = AttributeAction::NoChange;
    AttributeAction lowercase_action = AttributeAction::NoChange;
    AttributeAction uppercase_action = AttributeAction::NoChange;
    AttributeAction capitalize_action = AttributeAction::NoChange;
    bool print_mode = false;
    bool function_mode = false;
    bool function_name_only = false;
    bool global_scope = false;
    bool inherit = false;
};

bool is_typeset_alias(const std::string& command_name) {
    return command_name == "typeset";
}

std::string preferred_command_name(const std::string& command_name) {
    return is_typeset_alias(command_name) || command_name == "local" ? command_name : "declare";
}

bool print_invalid_option(const std::string& command_name, const std::string& option) {
    print_error({ErrorType::INVALID_ARGUMENT, command_name, "invalid option: " + option, {}});
    return false;
}

bool print_invalid_option(const std::string& command_name, char prefix, char option) {
    return print_invalid_option(command_name, std::string(1, prefix) + option);
}

bool apply_option_char(char prefix, char option, const std::string& command_name,
                       DeclareOptions& opts) {
    switch (option) {
        case 'p':
            if (prefix == '+') {
                return print_invalid_option(command_name, prefix, option);
            }
            opts.print_mode = true;
            return true;
        case 'f':
            if (prefix == '+') {
                return print_invalid_option(command_name, prefix, option);
            }
            opts.function_mode = true;
            return true;
        case 'F':
            if (prefix == '+') {
                return print_invalid_option(command_name, prefix, option);
            }
            opts.function_mode = true;
            opts.function_name_only = true;
            return true;
        case 'g':
            if (prefix == '+') {
                return print_invalid_option(command_name, prefix, option);
            }
            opts.global_scope = true;
            return true;
        case 'I':
            opts.inherit = prefix == '-';
            return true;
        case 'a':
            opts.array_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'A':
            opts.associative_action =
                (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'n':
            opts.nameref_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'x':
            opts.export_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'r':
            opts.readonly_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'i':
            opts.integer_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'l':
            opts.lowercase_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'u':
            opts.uppercase_action = (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        case 'c':
            opts.capitalize_action =
                (prefix == '-') ? AttributeAction::Set : AttributeAction::Clear;
            return true;
        default:
            return print_invalid_option(command_name, prefix, option);
    }
}

bool parse_declare_options(const std::vector<std::string>& args, const std::string& command_name,
                           DeclareOptions& opts, size_t& operand_start) {
    operand_start = 1;

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& token = args[i];
        if (token == "--") {
            operand_start = i + 1;
            break;
        }

        if (token.rfind("--", 0) == 0) {
            return print_invalid_option(command_name, token);
        }

        if (token.size() <= 1 || (token[0] != '-' && token[0] != '+')) {
            operand_start = i;
            break;
        }

        const char prefix = token[0];
        for (size_t j = 1; j < token.size(); ++j) {
            if (!apply_option_char(prefix, token[j], command_name, opts)) {
                return false;
            }
        }

        operand_start = i + 1;
    }

    // Two letter case attributes cancel each other, as in Bash.
    const auto sets = [](AttributeAction action) { return action == AttributeAction::Set; };
    if (sets(opts.lowercase_action) + sets(opts.uppercase_action) + sets(opts.capitalize_action) >
        1) {
        opts.lowercase_action = AttributeAction::Clear;
        opts.uppercase_action = AttributeAction::Clear;
        opts.capitalize_action = AttributeAction::Clear;
    }
    if (opts.array_action == AttributeAction::Set &&
        opts.associative_action == AttributeAction::Set) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command_name,
                     "cannot combine indexed and associative array attributes",
                     {}});
        return false;
    }
    if (opts.nameref_action == AttributeAction::Set &&
        (opts.array_action == AttributeAction::Set ||
         opts.associative_action == AttributeAction::Set)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command_name,
                     "cannot combine nameref and array attributes",
                     {}});
        return false;
    }

    if (opts.function_mode && (opts.array_action == AttributeAction::Set ||
                               opts.associative_action == AttributeAction::Set ||
                               opts.nameref_action == AttributeAction::Set || opts.global_scope)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command_name,
                     "incompatible option combination for function mode",
                     {"Use -f/-F with optional -r, -x, or -p"}});
        return false;
    }

    return true;
}

bool target_has_index(const std::string& target) {
    size_t left_bracket = target.find('[');
    return left_bracket != std::string::npos && !target.empty() && target.back() == ']';
}

void print_function_attributes(const std::string& name) {
    std::string flags = "f";
    if (readonly_function_manager_is(name)) {
        flags += 'r';
    }
    if (exported_function_manager_is(name)) {
        flags += 'x';
    }
    std::cout << "declare -" << flags << ' ' << name << '\n';
}

int handle_function_mode(const std::vector<std::string>& args, size_t operand_start,
                         const DeclareOptions& opts, const std::string& command_name,
                         Shell* shell) {
    auto* interpreter = shell->get_interpreter();

    bool success = true;
    std::vector<std::string> function_names;
    if (operand_start >= args.size()) {
        function_names = interpreter->get_function_names();
    } else {
        function_names.assign(args.begin() + static_cast<std::ptrdiff_t>(operand_start),
                              args.end());
    }

    std::sort(function_names.begin(), function_names.end());

    std::vector<std::string> found_names;
    for (const std::string& function_name : function_names) {
        if (!interpreter->has_function(function_name)) {
            if (!opts.function_name_only) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             command_name,
                             function_name + ": function not found",
                             {}});
            }
            success = false;
            continue;
        }

        if (opts.readonly_action == AttributeAction::Set) {
            if (operand_start >= args.size()) {
                if (!readonly_function_manager_is(function_name)) {
                    continue;  // -r without a name lists only the readonly functions
                }
            } else {
                readonly_function_manager_set(function_name);
            }
        }
        if (opts.export_action == AttributeAction::Set) {
            if (operand_start >= args.size()) {
                if (!exported_function_manager_is(function_name)) {
                    continue;  // -x without a name lists only the exported functions
                }
            } else {
                exported_function_manager_set(
                    function_name, interpreter->get_function_definition_text(function_name)
                                       .value_or(function_name));
            }
        } else if (opts.export_action == AttributeAction::Clear) {
            if (operand_start >= args.size()) {
                if (exported_function_manager_is(function_name)) {
                    continue;
                }
            } else {
                exported_function_manager_clear(function_name);
            }
        }
        found_names.push_back(function_name);
    }

    if ((operand_start >= args.size() || opts.print_mode || opts.function_name_only ||
         (opts.readonly_action == AttributeAction::NoChange &&
          opts.export_action == AttributeAction::NoChange)) &&
        !found_names.empty()) {
        // Like Bash, -F with a name operand prints only the name.
        const bool names_only =
            opts.function_name_only && !opts.print_mode && operand_start < args.size();
        for (const std::string& name : found_names) {
            if (names_only) {
                std::cout << name;
                if (shell->get_shell_option(ShellOption::Extdebug)) {
                    std::cout << ' ' << interpreter->function_location(name);
                }
                std::cout << '\n';
                continue;
            }
            if (!opts.function_name_only) {
                std::cout << interpreter->get_function_definition_text(name).value_or(name) << '\n';
            }
            const bool has_extra_attrs =
                readonly_function_manager_is(name) || exported_function_manager_is(name);
            if (opts.function_name_only ||
                ((operand_start >= args.size() || opts.print_mode) && has_extra_attrs)) {
                print_function_attributes(name);
            }
        }
    }

    return success ? 0 : 1;
}

std::vector<std::string> collect_printable_variable_names(ShellScriptInterpreter* interpreter,
                                                          bool global_only) {
    std::vector<std::string> names;
    if (interpreter == nullptr) {
        return names;
    }

    names = global_only ? interpreter->get_variable_manager().get_global_variable_names()
                        : interpreter->get_variable_manager().get_variable_names();
    (void)names.erase(
        std::remove_if(names.begin(), names.end(),
                       [](const std::string& name) { return !is_valid_identifier(name); }),
        names.end());
    std::sort(names.begin(), names.end());
    return names;
}

bool variable_matches_print_filter(const std::string& name, const DeclareOptions& opts,
                                   ShellScriptInterpreter* interpreter) {
    if (opts.readonly_action == AttributeAction::Set && !readonly_manager_is(name)) {
        return false;
    }

    if (opts.export_action == AttributeAction::Set &&
        !interpreter->get_variable_manager().is_exported(name)) {
        return false;
    }

    auto* variable_manager =
        interpreter == nullptr ? nullptr : &interpreter->get_variable_manager();
    const bool global_only = opts.global_scope;
    if (opts.nameref_action == AttributeAction::Set &&
        (variable_manager == nullptr || !(global_only ? variable_manager->is_global_nameref(name)
                                                      : variable_manager->is_nameref(name)))) {
        return false;
    }
    if (opts.array_action == AttributeAction::Set &&
        (variable_manager == nullptr ||
         !(global_only ? variable_manager->is_global_indexed_array(name)
                       : variable_manager->is_indexed_array(name)))) {
        return false;
    }
    if (opts.associative_action == AttributeAction::Set &&
        (variable_manager == nullptr ||
         !(global_only ? variable_manager->is_global_associative_array(name)
                       : variable_manager->is_associative_array(name)))) {
        return false;
    }
    const std::uint8_t var_attrs =
        variable_manager != nullptr ? variable_manager->get_variable_attributes(name, global_only)
                                    : VariableManager::AttrNone;
    if (opts.integer_action == AttributeAction::Set &&
        (var_attrs & VariableManager::AttrInteger) == 0) {
        return false;
    }
    if (opts.lowercase_action == AttributeAction::Set &&
        (var_attrs & VariableManager::AttrLowercase) == 0) {
        return false;
    }
    if (opts.uppercase_action == AttributeAction::Set &&
        (var_attrs & VariableManager::AttrUppercase) == 0) {
        return false;
    }
    if (opts.capitalize_action == AttributeAction::Set &&
        (var_attrs & VariableManager::AttrCapitalize) == 0) {
        return false;
    }

    return true;
}

void print_variable_declaration(const std::string& name, ShellScriptInterpreter* interpreter,
                                bool global_only) {
    std::string attrs;
    auto* variable_manager =
        interpreter == nullptr ? nullptr : &interpreter->get_variable_manager();
    const bool is_nameref =
        variable_manager != nullptr && (global_only ? variable_manager->is_global_nameref(name)
                                                    : variable_manager->is_nameref(name));
    const bool is_associative = !is_nameref && variable_manager != nullptr &&
                                (global_only ? variable_manager->is_global_associative_array(name)
                                             : variable_manager->is_associative_array(name));
    const bool is_indexed = !is_nameref && variable_manager != nullptr &&
                            (global_only ? variable_manager->is_global_indexed_array(name)
                                         : variable_manager->is_indexed_array(name));
    const std::uint8_t var_attrs =
        variable_manager != nullptr ? variable_manager->get_variable_attributes(name, global_only)
                                    : VariableManager::AttrNone;
    // Bash prints the attribute letters in this order.
    if (is_associative) {
        attrs.push_back('A');
    } else if (is_indexed) {
        attrs.push_back('a');
    }
    if ((var_attrs & VariableManager::AttrInteger) != 0) {
        attrs.push_back('i');
    }
    if (is_nameref) {
        attrs.push_back('n');
    }
    if (readonly_manager_is(name)) {
        attrs.push_back('r');
    }
    if (variable_manager != nullptr ? variable_manager->is_exported(name)
                                    : std::getenv(name.c_str()) != nullptr) {
        attrs.push_back('x');
    }
    if ((var_attrs & VariableManager::AttrLowercase) != 0) {
        attrs.push_back('l');
    }
    if ((var_attrs & VariableManager::AttrCapitalize) != 0) {
        attrs.push_back('c');
    }
    if ((var_attrs & VariableManager::AttrUppercase) != 0) {
        attrs.push_back('u');
    }

    std::cout << "declare -" << (attrs.empty() ? "-" : attrs);

    std::string value;
    bool has_value = false;
    if (is_nameref) {
        value = global_only ? variable_manager->get_global_nameref_target(name)
                            : variable_manager->get_nameref_target(name);
        has_value = !value.empty();
    } else if ((is_associative || is_indexed) && variable_manager != nullptr) {
        const auto entries = global_only ? variable_manager->get_global_array_entries(name)
                                         : variable_manager->get_array_entries(name);
        std::cout << ' ' << name;
        if (!entries.empty() || (var_attrs & VariableManager::AttrUnassigned) == 0) {
            std::cout << '=' << cjsh_env::format_array_assignment(entries, is_associative);
        }
        std::cout << '\n';
        return;
    } else if (global_only && variable_manager != nullptr) {
        if (variable_manager->has_global_value(name)) {
            value = variable_manager->get_global_value(name);
            has_value = true;
        }
    } else if (variable_manager != nullptr && variable_manager->variable_is_set(name)) {
        value = variable_manager->get_variable_value(name);
        has_value = true;
    } else if (!global_only && interpreter != nullptr && !interpreter->is_local_variable(name)) {
        if (const char* env_val = std::getenv(name.c_str()); env_val != nullptr) {
            value = env_val;
            has_value = true;
        }
    }

    if (has_value) {
        std::cout << ' ' << name << '=' << cjsh_env::quote_declared_value(value);
    } else {
        std::cout << ' ' << name;
    }
    std::cout << '\n';
}

int handle_print_mode(const std::vector<std::string>& args, size_t operand_start,
                      const DeclareOptions& opts, const std::string& command_name,
                      ShellScriptInterpreter* interpreter) {
    // Like Bash, -g does not change which variables -p prints.
    const bool global_only = false;
    std::vector<std::string> all_names =
        command_name == "local" ? interpreter->get_variable_manager().get_current_local_names()
                                : collect_printable_variable_names(interpreter, global_only);
    std::unordered_set<std::string> all_name_set(all_names.begin(), all_names.end());
    auto* variable_manager =
        interpreter == nullptr ? nullptr : &interpreter->get_variable_manager();

    bool success = true;

    if (operand_start >= args.size()) {
        for (const std::string& name : all_names) {
            // Like Bash, local lists each local variable with any attributes.
            if (command_name != "local" &&
                !variable_matches_print_filter(name, opts, interpreter)) {
                continue;
            }
            print_variable_declaration(name, interpreter, global_only);
        }
        return 0;
    }

    for (size_t i = operand_start; i < args.size(); ++i) {
        const std::string& name = args[i];
        if (!is_valid_identifier(name)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, command_name, "invalid variable name: " + name, {}});
            success = false;
            continue;
        }

        const bool exists =
            all_name_set.find(name) != all_name_set.end() ||
            (command_name != "local" && variable_manager != nullptr &&
             (global_only ? (variable_manager->has_global_value(name) ||
                             variable_manager->is_declared_unset(name, true) ||
                             variable_manager->is_global_indexed_array(name) ||
                             variable_manager->is_global_associative_array(name))
                          : (variable_manager->variable_is_set(name) ||
                             variable_manager->is_declared_unset(name, false) ||
                             variable_manager->is_indexed_array(name) ||
                             variable_manager->is_associative_array(name)))) ||
            (command_name != "local" && !global_only && std::getenv(name.c_str()) != nullptr);
        if (!exists) {
            print_error({ErrorType::INVALID_ARGUMENT, command_name, name + ": not found", {}});
            success = false;
            continue;
        }

        // Like Bash, a name operand prints with any attributes.
        print_variable_declaration(name, interpreter, global_only);
    }

    return success ? 0 : 1;
}

void apply_export_attribute(const std::string& name, AttributeAction action, bool local_scope,
                            ShellScriptInterpreter* interpreter) {
    if (action == AttributeAction::NoChange) {
        return;
    }

    auto& variables = interpreter->get_variable_manager();
    if (action == AttributeAction::Clear) {
        variables.clear_export(name, !local_scope);
        return;
    }
    if (local_scope) {
        interpreter->mark_local_as_exported(name);
    } else {
        cjsh_env::mark_exported(name);
    }
    // The environment gets the name that a reference holds, as in Bash.
    if (variables.is_nameref(name)) {
        const std::string target = variables.get_nameref_target(name);
        (void)cjsh_env::set_process_env(name.c_str(), target.c_str(), 1);
        return;
    }
    // An exported array stays out of the environment, as in Bash.
    if (variables.is_indexed_array(name) || variables.is_associative_array(name)) {
        return;
    }
    if (const auto value = variables.get_variable_if_set(name)) {
        if (!local_scope) {
            cjsh_env::env_vars()[name] = *value;
        }
        (void)cjsh_env::set_process_env(name.c_str(), value->c_str(), 1);
    }
}

bool assign_value_for_scope(VariableManager& variable_manager, bool force_global,
                            const std::string& target, const std::string& value, bool append) {
    return force_global ? variable_manager.assign_global_variable(target, value, append)
                        : variable_manager.assign_variable(target, value, append);
}

}  // namespace

int declare_command(const std::vector<std::string>& args, Shell* shell) {
    const std::string command_name =
        args.empty() ? std::string("declare") : preferred_command_name(args[0]);

    if (config::is_posix_mode() && command_name != "local") {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command_name,
                     "'" + command_name + "' is disabled in POSIX mode",
                     {"Use assignment, 'export', and 'readonly' instead"}});
        return 1;
    }

    if (builtin_handle_help(
            args,
            {"Usage: " + command_name + " [-aAcFfgIilnprxu] [NAME[=VALUE] ...]",
             "Set variable attributes and values.", "-a declare indexed arrays.",
             "-A declare associative arrays.", "-i treat values as integers.",
             "-l convert values to lowercase on assignment.",
             "-u convert values to uppercase on assignment.", "-c capitalize values on assignment.",
             "-I inherit the value and attributes of the previous scope.",
             "-n make names references to variables.", "-f/-F operate on shell functions.",
             "-g force global scope inside functions.", "-p print declarations.",
             "-r mark names readonly.", "-x mark names exported.",
             "+x remove export attribute."})) {
        return 0;
    }

    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        print_error(
            {ErrorType::RUNTIME_ERROR, command_name, "shell interpreter not available", {}});
        return 1;
    }

    if (args.size() == 1 && command_name != "local" && config::is_bash_mode()) {
        return set_command({"set"}, shell);
    }

    auto* interpreter = shell->get_interpreter();

    DeclareOptions opts;
    size_t operand_start = 1;
    if (!parse_declare_options(args, command_name, opts, operand_start)) {
        return 2;
    }

    if (opts.function_mode) {
        return handle_function_mode(args, operand_start, opts, command_name, shell);
    }

    if (opts.print_mode) {
        return handle_print_mode(args, operand_start, opts, command_name, interpreter);
    }

    if (operand_start >= args.size()) {
        return handle_print_mode(args, operand_start, opts, command_name, interpreter);
    }

    const bool in_function_scope = interpreter->in_function_scope();
    const bool force_global_scope = in_function_scope && opts.global_scope;
    const bool local_scope = in_function_scope && !opts.global_scope;

    bool all_successful = true;
    auto& variable_manager = interpreter->get_variable_manager();

    for (size_t i = operand_start; i < args.size(); ++i) {
        AssignmentOperand operand;
        (void)parse_assignment_operand(args[i], operand, false);

        bool append = false;
        std::string normalized_target = normalize_assignment_target(operand.name, append);
        std::string base_name = assignment_target_base_name(normalized_target);
        const auto fail = [&](const std::string& message) {
            print_error({ErrorType::INVALID_ARGUMENT, command_name, message, {}});
            all_successful = false;
        };

        if (!is_valid_identifier(base_name) ||
            (normalized_target.size() > base_name.size() && normalized_target.back() != ']') ||
            (config::is_posix_mode() && operand.name != base_name)) {
            fail("invalid variable name: " + operand.name);
            continue;
        }

        const bool associative = opts.associative_action == AttributeAction::Set;
        // Like Bash, name[index] without a value declares the array.
        const bool indexed = opts.array_action == AttributeAction::Set ||
                             (!operand.has_assignment && target_has_index(normalized_target));

        // a readonly name keeps its value and type, and a function cannot shadow it.
        if (readonly_manager_is_declared(base_name) &&
            (operand.has_assignment || local_scope || associative || indexed ||
             opts.readonly_action == AttributeAction::Clear ||
             opts.nameref_action == AttributeAction::Set)) {
            fail(base_name + ": readonly variable");
            continue;
        }

        const bool creates_local =
            local_scope && !variable_manager.is_current_local_variable(base_name);
        if (creates_local && opts.nameref_action != AttributeAction::Set) {
            variable_manager.declare_local(base_name, opts.inherit);
            if (const auto value =
                    cjsh_env::TemporaryEnvAssignmentScope::value_for_local(base_name)) {
                variable_manager.set_local_variable(base_name, *value);
            }
        }
        const auto is_array = [&] {
            return force_global_scope ? variable_manager.is_global_indexed_array(base_name) ||
                                            variable_manager.is_global_associative_array(base_name)
                                      : variable_manager.is_indexed_array(base_name) ||
                                            variable_manager.is_associative_array(base_name);
        };
        if ((opts.array_action == AttributeAction::Clear ||
             opts.associative_action == AttributeAction::Clear) &&
            is_array()) {
            fail(base_name + ": cannot destroy array variables in this way");
            continue;
        }

        for (const auto [action, attribute] :
             {std::pair{opts.integer_action, VariableManager::AttrInteger},
              std::pair{opts.lowercase_action, VariableManager::AttrLowercase},
              std::pair{opts.uppercase_action, VariableManager::AttrUppercase},
              std::pair{opts.capitalize_action, VariableManager::AttrCapitalize}}) {
            if (action != AttributeAction::NoChange) {
                variable_manager.set_variable_attribute(base_name, attribute,
                                                        action == AttributeAction::Set, local_scope,
                                                        force_global_scope);
            }
        }

        if (!local_scope && (opts.export_action == AttributeAction::Set ||
                             opts.readonly_action == AttributeAction::Set)) {
            (void)cjsh_env::TemporaryEnvAssignmentScope::keep(
                base_name,
                operand.has_assignment ? std::optional<std::string>(operand.value) : std::nullopt,
                opts.readonly_action == AttributeAction::Set);
        }

        bool assignment_ok = true;

        if (opts.nameref_action == AttributeAction::Set) {
            std::string nameref_target;
            if (operand.has_assignment) {
                nameref_target = operand.value;
            } else if (variable_manager.is_nameref(base_name)) {
                nameref_target = variable_manager.get_nameref_target(base_name);
            } else if (variable_manager.variable_is_set(base_name)) {
                nameref_target = variable_manager.get_variable_value(base_name);
            }
            assignment_ok =
                variable_manager.set_nameref(base_name, nameref_target, force_global_scope);
        } else {
            if (opts.nameref_action == AttributeAction::Clear) {
                assignment_ok =
                    variable_manager.clear_nameref_attribute(base_name, force_global_scope);
            }
            if (assignment_ok && (associative || indexed) &&
                !variable_manager.declare_array_attribute(base_name, associative, local_scope,
                                                          force_global_scope)) {
                fail(base_name + ": cannot convert " +
                     (associative ? "indexed to associative" : "associative to indexed") +
                     " array");
                continue;
            }
            if (!assignment_ok) {
                fail("invalid assignment target: " + operand.name);
                continue;
            }
            if (!operand.has_assignment) {
                if (!local_scope) {
                    variable_manager.declare_global_unset(base_name);
                }
            } else if (operand.value.size() > 1 && operand.value.front() == '(' &&
                       operand.value.back() == ')' && is_array()) {
                assignment_ok = variable_manager.assign_array_literal(
                    base_name, interpreter->expand_array_text(operand.value, base_name), append,
                    force_global_scope);
            } else {
                assignment_ok = assign_value_for_scope(variable_manager, force_global_scope,
                                                       normalized_target, operand.value, append);
            }
        }

        if (!assignment_ok) {
            fail("invalid assignment target: " + operand.name);
            continue;
        }

        if (opts.readonly_action == AttributeAction::Set) {
            if (local_scope) {
                variable_manager.mark_readonly(base_name);
            } else {
                readonly_manager_set(base_name);
            }
        }

        apply_export_attribute(base_name, opts.export_action, local_scope, interpreter);
        if (local_scope) {
            variable_manager.apply_local_effect(base_name);
        }
    }

    return all_successful ? 0 : 1;
}
