/*
  alias_abbr_commands.cpp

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

#include "alias_abbr_commands.h"
#include <algorithm>

#include <cctype>
#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "error_out.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

template <typename Mapping>
void print_named_mapping(const Mapping& mapping, const std::string& command_name,
                         const std::string& empty_message, bool omit_prefix = false) {
    if (mapping.empty()) {
        if (!empty_message.empty()) {
            std::cout << empty_message << '\n';
        }
        return;
    }

    std::vector<std::pair<std::string, std::string>> entries(mapping.begin(), mapping.end());
    std::sort(entries.begin(), entries.end(),
              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    for (const auto& [name, value] : entries) {
        if (!omit_prefix) {
            std::cout << command_name << " ";
        }
        std::cout << name << "=" << cjsh_env::quote_shell_value(value) << '\n';
    }
}

template <typename Mapping, typename NameValidator>
bool assign_or_print_named_entries(const std::vector<std::string>& args, size_t start_index,
                                   Mapping& mapping, const std::string& command_name,
                                   const std::vector<std::string>& not_found_hints,
                                   NameValidator&& validate_name, bool omit_prefix = false) {
    bool all_successful = true;

    for (size_t i = start_index; i < args.size(); ++i) {
        std::string name;
        std::string value;
        if (parse_assignment(args[i], name, value, true)) {
            if (!validate_name(name)) {
                all_successful = false;
                continue;
            }
            mapping[name] = value;
            continue;
        }

        auto it = mapping.find(args[i]);
        if (it != mapping.end()) {
            if (!omit_prefix) {
                std::cout << command_name << " ";
            }
            std::cout << it->first << "=" << cjsh_env::quote_shell_value(it->second) << '\n';
        } else {
            print_error(
                {ErrorType::UNKNOWN_ERROR, command_name, args[i] + ": not found", not_found_hints});
            all_successful = false;
        }
    }

    return all_successful;
}

template <typename Mapping>
bool remove_named_entries(const std::vector<std::string>& args, size_t start_index,
                          Mapping& mapping, const std::string& command_name) {
    bool success = true;
    for (size_t i = start_index; i < args.size(); ++i) {
        const std::string& name = args[i];
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            mapping.erase(it);
        } else {
            print_error({ErrorType::UNKNOWN_ERROR, command_name, name + ": not found", {}});
            success = false;
        }
    }
    return success;
}

}  // namespace

int alias_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args,
                            {"Usage: alias [-p] [NAME[=VALUE] ...]", "List or define aliases.",
                             "With no operands, display all aliases.",
                             "NAME=VALUE defines an alias, NAME shows its definition.",
                             "-p prints aliases in reusable form."})) {
        return 0;
    }
    bool print_mode = false;
    size_t start_index = 1;
    const bool options_ok =
        builtin_parse_short_options(args, start_index, "alias", [&](char option) {
            if (option == 'p') {
                print_mode = true;
                return true;
            }
            return false;
        });
    if (!options_ok) {
        return 2;
    }

    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, "alias", "shell not initialized properly", {}});
        return 1;
    }

    const bool posix_format = config::is_posix_mode() && !print_mode;

    if (start_index >= args.size()) {
        auto& aliases = shell->get_aliases();
        print_named_mapping(aliases, "alias", "", posix_format);
        return 0;
    }

    auto& aliases = shell->get_aliases();

    if (print_mode) {
        bool all_successful = true;
        for (size_t i = start_index; i < args.size(); ++i) {
            auto it = aliases.find(args[i]);
            if (it != aliases.end()) {
                std::cout << "alias " << it->first << "=" << cjsh_env::quote_shell_value(it->second)
                          << '\n';
            } else {
                print_error({ErrorType::UNKNOWN_ERROR, "alias", args[i] + ": not found", {}});
                all_successful = false;
            }
        }
        return all_successful ? 0 : 1;
    }

    // A word with one of these characters is not a command name, so no alias has such a name.
    // Bash also rejects a slash.
    const auto valid_name = [](const std::string& name) {
        if (!name.empty() && name.find_first_of(" \t\n|&;()<>\"'\\`$") == std::string::npos &&
            (!config::is_bash_mode() || name.find('/') == std::string::npos)) {
            return true;
        }
        print_error(
            {ErrorType::INVALID_ARGUMENT, "alias", "`" + name + "': invalid alias name", {}});
        return false;
    };
    bool all_successful = assign_or_print_named_entries(args, start_index, aliases, "alias", {},
                                                        valid_name, posix_format);

    return all_successful ? 0 : 1;
}

int unalias_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: unalias [-a] [NAME ...]", "Remove one or more aliases.",
                                   "-a removes all aliases.",
                                   "Use 'alias --help' to learn how to create aliases."})) {
        return 0;
    }
    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, "unalias", "shell not initialized properly", {}});
        return 1;
    }

    bool remove_all = false;
    size_t start_index = 1;
    const bool options_ok =
        builtin_parse_short_options(args, start_index, "unalias", [&](char option) {
            if (option == 'a') {
                remove_all = true;
                return true;
            }
            return false;
        });
    if (!options_ok) {
        return 2;
    }

    if (remove_all) {
        // As in dash and Bash, operands after -a have no effect in POSIX mode and the bash
        // dialect. The native dialect reports them.
        if (start_index < args.size() && !config::is_posix_mode() && !config::is_bash_mode()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "unalias",
                         "unalias -a does not accept additional operands",
                         {"Usage: unalias -a"}});
            return 1;
        }
        shell->get_aliases().clear();
        return 0;
    }

    if (start_index >= args.size()) {
        print_error({ErrorType::INVALID_ARGUMENT, "unalias", "not enough arguments", {}});
        return 2;
    }

    auto& aliases = shell->get_aliases();
    bool success = remove_named_entries(args, start_index, aliases, "unalias");

    return success ? 0 : 1;
}

int abbr_command(const std::vector<std::string>& args, Shell* shell) {
    const std::string command_name =
        !args.empty() && args[0] == "abbreviate" ? "abbreviate" : "abbr";
    if (builtin_handle_help(
            args, {"Usage: " + command_name + " [NAME=EXPANSION ...]",
                   "List or define abbreviations.", "With no operands, display all abbreviations.",
                   "NAME=EXPANSION defines an abbreviation, NAME shows its expansion."})) {
        return 0;
    }

    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, command_name, "shell not initialized properly", {}});
        return 1;
    }

    auto& abbreviations = shell->get_abbreviations();

    if (args.size() == 1) {
        print_named_mapping(abbreviations, "abbr", "No abbreviations defined.");
        return 0;
    }

    bool all_successful = assign_or_print_named_entries(
        args, 1, abbreviations, command_name, {"Define it with 'abbr NAME=EXPANSION'."},
        [&command_name](const std::string& name) {
            if (name.empty()) {
                print_error(
                    {ErrorType::INVALID_ARGUMENT, command_name, "name cannot be empty", {}});
                return false;
            }

            if (std::any_of(name.begin(), name.end(),
                            [](unsigned char ch) { return std::isspace(ch) != 0; })) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             command_name,
                             "abbreviation name cannot contain whitespace",
                             {}});
                return false;
            }

            return true;
        });

    shell->set_abbreviations(abbreviations);

    return all_successful ? 0 : 1;
}

int unabbr_command(const std::vector<std::string>& args, Shell* shell) {
    const std::string command_name =
        !args.empty() && args[0] == "unabbreviate" ? "unabbreviate" : "unabbr";
    if (builtin_handle_help(args, {"Usage: " + command_name + " NAME [NAME ...]",
                                   "Remove one or more abbreviations.",
                                   "Use 'abbr --help' to learn how to create abbreviations."})) {
        return 0;
    }

    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, command_name, "shell not initialized properly", {}});
        return 1;
    }

    if (args.size() < 2) {
        print_error({ErrorType::INVALID_ARGUMENT, command_name, "not enough arguments", {}});
        return 1;
    }

    auto& abbreviations = shell->get_abbreviations();
    bool success = remove_named_entries(args, 1, abbreviations, command_name);

    shell->set_abbreviations(abbreviations);

    return success ? 0 : 1;
}
