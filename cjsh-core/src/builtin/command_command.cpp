/*
  command_command.cpp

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

#include "command_command.h"

#include "builtin_help.h"
#include "builtin_option_parser.h"

#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "builtin.h"
#include "cjsh_filesystem.h"
#include "command_lookup.h"
#include "error_out.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

int command_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: command [-pVv] COMMAND [ARG ...]",
                                   "Execute COMMAND with arguments, bypassing shell functions.", "",
                                   "Options:", "  -p    Use a default PATH value",
                                   "  -v    Print a description of COMMAND (similar to type)",
                                   "  -V    Print a more verbose description of COMMAND"})) {
        return 0;
    }

    bool use_default_path = false;
    bool describe_command = false;
    bool verbose_description = false;
    size_t start_index = 1;

    const bool options_ok =
        builtin_parse_short_options(args, start_index, "command", [&](char option) {
            switch (option) {
                case 'p':
                    use_default_path = true;
                    return true;
                case 'v':
                    describe_command = true;
                    return true;
                case 'V':
                    verbose_description = true;
                    return true;
                default:
                    return false;
            }
        });
    if (!options_ok) {
        return 2;
    }

    if (start_index >= args.size()) {
        return 0;
    }

    if (describe_command || verbose_description) {
        int status = 0;
        bool any_found = false;
        for (size_t i = start_index; i < args.size(); ++i) {
            const std::string& command_name = args[i];
            const auto resolution = command_lookup::resolve_command(command_name, shell);
            const char* kind = nullptr;
            if (resolution.has_alias) {
                kind = "alias";
            } else if (resolution.has_function) {
                kind = "function";
            } else if (resolution.is_builtin) {
                // POSIX requires that the text identifies a special built-in utility.
                kind = config::is_posix_mode() && is_posix_special_builtin(command_name)
                           ? "special shell builtin"
                           : "shell builtin";
            } else if (resolution.is_keyword) {
                kind = "shell keyword";
            }
            if (kind != nullptr) {
                if (verbose_description) {
                    if (resolution.has_alias) {
                        std::cout << command_name << " is aliased to `" << resolution.alias_value
                                  << "'\n";
                    } else {
                        std::cout << command_name << " is a " << kind << '\n';
                        if (resolution.has_function && !config::is_posix_mode()) {
                            std::cout << shell->get_interpreter()
                                             ->get_function_definition_text(command_name)
                                             .value_or("")
                                      << '\n';
                        }
                    }
                } else if (resolution.has_alias) {
                    std::cout << "alias " << command_name << "="
                              << cjsh_env::quote_shell_value(resolution.alias_value) << '\n';
                } else {
                    std::cout << command_name << '\n';
                }
                any_found = true;
                continue;
            }

            std::string full_path =
                use_default_path ? cjsh_filesystem::find_executable_in_default_path(command_name)
                                 : cjsh_filesystem::find_executable_in_path(command_name);
            // POSIX requires an absolute pathname. Bash prints a name with a slash as given.
            if (config::is_bash_mode() && !full_path.empty() &&
                command_name.find('/') != std::string::npos) {
                full_path = command_name;
            }
            if (full_path.empty()) {
                status = 1;
                if (verbose_description) {
                    print_error({ErrorType::UNKNOWN_ERROR,
                                 ErrorSeverity::ERROR,
                                 "command",
                                 command_name + ": not found",
                                 {}});
                }
            } else if (verbose_description) {
                std::cout << command_name << " is " << full_path << '\n';
                any_found = true;
            } else {
                std::cout << full_path << '\n';
                any_found = true;
            }
        }
        // Bash reports success when it found one of the names.
        return config::is_bash_mode() && any_found ? 0 : status;
    }

    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, "command", "shell not initialized properly", {}});
        return 2;
    }

    std::vector<std::string> exec_args(args.begin() + static_cast<long>(start_index), args.end());

    RegularBuiltinScope regular_scope(args[start_index]);
    cjsh_env::PreparedCommand prepared;
    prepared.args = std::move(exec_args);
    prepared.default_path = use_default_path;
    // The trace has the line of `command` itself, as in dash and Bash.
    prepared.traced = true;
    return shell->execute_prepared_command(std::move(prepared));
}
