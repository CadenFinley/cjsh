/*
  hash_command.cpp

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

#include "hash_command.h"

#include <cstddef>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "cjsh_filesystem.h"
#include "command_lookup.h"
#include "error_out.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"

namespace {

void print_cache_entries(const std::vector<cjsh_filesystem::PathHashEntry>& entries,
                         bool reusable_format) {
    if (entries.empty()) {
        // Bash prints this text outside POSIX mode. dash, ksh, and yash print nothing.
        if (!reusable_format && !config::is_posix_mode()) {
            std::cout << "hash: hash table empty" << '\n';
        }
        return;
    }

    if (reusable_format) {
        for (const auto& entry : entries) {
            std::cout << "builtin hash -p " << entry.path << ' ' << entry.command << '\n';
        }
        return;
    }

    if (config::is_posix_mode()) {
        // Print the path names only, as dash and yash do.
        for (const auto& entry : entries) {
            std::cout << entry.path << '\n';
        }
        return;
    }

    std::cout << "hits\tcommand\n";
    for (const auto& entry : entries) {
        std::cout << std::right << std::setw(4) << entry.hits << '\t' << entry.path << '\n';
    }
}

void report_target_missing(const std::string& name) {
    print_error({ErrorType::UNKNOWN_ERROR, "hash", name + ": not found", {}});
}

bool runs_without_search(const std::string& name) {
    return command_lookup::is_shell_builtin(name, shell.get()) ||
           (shell != nullptr && shell->get_interpreter() != nullptr &&
            shell->get_interpreter()->has_function(name));
}

}  // namespace

int hash_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(args, {"Usage: hash [-lr] [-p pathname] [-dt] [NAME ...]",
                                   "Display or populate the command path hash cache.",
                                   "  -r           forget all remembered locations",
                                   "  -d           forget the remembered location of each NAME",
                                   "  -l           display in a format that can be reused as input",
                                   "  -p pathname  use PATHNAME as the full path for NAME",
                                   "  -t           print the remembered location of each NAME"})) {
        return 0;
    }

    if (!config::is_posix_mode() && !shell->get_shell_option(ShellOption::Hashall)) {
        print_error({ErrorType::RUNTIME_ERROR, "hash", "hashing disabled", {}});
        return 1;
    }

    bool reset_cache = false;
    bool delete_entries = false;
    bool reusable_format = false;
    bool print_targets = false;
    std::optional<std::string> manual_path;

    size_t start_index = 1;
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        args, start_index, "hash",
        [](char option) {
            return option == 'r' || option == 'd' || option == 'l' || option == 't' ||
                   option == 'p';
        },
        [](char option) { return option == 'p'; }, parsed_options);
    if (!options_ok) {
        return 2;
    }

    for (const auto& opt : parsed_options) {
        if (config::is_posix_mode() && opt.option != 'r') {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "hash",
                         "option is disabled in POSIX mode: -" + std::string(1, opt.option),
                         {}});
            return 2;
        }
        switch (opt.option) {
            case 'r':
                reset_cache = true;
                break;
            case 'd':
                delete_entries = true;
                break;
            case 'l':
                reusable_format = true;
                break;
            case 't':
                print_targets = true;
                break;
            case 'p':
                manual_path = opt.value.value_or("");
                break;
            default:
                break;
        }
    }

    std::vector<std::string> targets(args.begin() + static_cast<std::ptrdiff_t>(start_index),
                                     args.end());

    if (reset_cache) {
        cjsh_filesystem::reset_path_hash();
        if (targets.empty() && !print_targets) {
            return 0;
        }
    }

    if (targets.empty() && (print_targets || delete_entries)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "hash",
                     std::string(print_targets ? "-t" : "-d") + ": option requires an argument",
                     {}});
        return 1;
    }

    if (print_targets) {
        int status = 0;
        const bool show_names = targets.size() > 1;
        for (const auto& name : targets) {
            auto found = cjsh_filesystem::get_path_hash_entry(name);
            if (!found.has_value()) {
                print_error({ErrorType::UNKNOWN_ERROR, "hash", name + ": not found", {}});
                status = 1;
            } else if (show_names) {
                std::cout << name << '\t' << *found << '\n';
            } else {
                std::cout << *found << '\n';
            }
        }
        return status;
    }

    if (delete_entries) {
        int status = 0;
        for (const auto& name : targets) {
            if (!cjsh_filesystem::remove_path_hash_entry(name)) {
                print_error({ErrorType::UNKNOWN_ERROR, "hash", name + ": not found", {}});
                status = 1;
            }
        }
        return status;
    }

    if (manual_path.has_value()) {
        int status = 0;
        for (const auto& name : targets) {
            if (!cjsh_filesystem::set_path_hash_entry(name, *manual_path)) {
                report_target_missing(name);
                status = 1;
            }
        }
        return status;
    }

    if (targets.empty()) {
        print_cache_entries(cjsh_filesystem::get_path_hash_entries(), reusable_format);
        return 0;
    }

    int status = 0;
    for (const auto& name : targets) {
        if (reusable_format) {
            auto found = cjsh_filesystem::get_path_hash_entry(name);
            if (found.has_value()) {
                std::cout << "builtin hash -p " << *found << ' ' << name << '\n';
            } else {
                print_error({ErrorType::UNKNOWN_ERROR, "hash", name + ": not found", {}});
                status = 1;
            }
            continue;
        }
        // A path, a function, and a builtin need no search in PATH.
        if (name.find('/') != std::string::npos || runs_without_search(name)) {
            continue;
        }
        std::string resolved;
        if (!cjsh_filesystem::hash_executable(name, &resolved)) {
            report_target_missing(name);
            status = 1;
        }
    }

    return status;
}
