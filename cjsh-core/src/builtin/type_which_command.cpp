/*
  type_which_command.cpp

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

#include "type_which_command.h"

#include "builtin.h"
#include "builtin_help.h"
#include "builtin_option_parser.h"

#include <sys/stat.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "cjsh_filesystem.h"
#include "command_lookup.h"
#include "error_out.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

using ResolutionEntries = std::vector<command_lookup::CommandResolutionEntry>;
using ResolutionKind = command_lookup::CommandResolutionKind;

constexpr std::array<const char*, 4> kCjshCustomCommands = {"echo", "printf", "pwd", "cd"};

bool has_kind(const ResolutionEntries& entries, ResolutionKind kind) {
    return std::any_of(
        entries.begin(), entries.end(),
        [&](const command_lookup::CommandResolutionEntry& entry) { return entry.kind == kind; });
}

std::string value_for_kind(const ResolutionEntries& entries, ResolutionKind kind) {
    auto it = std::find_if(
        entries.begin(), entries.end(),
        [&](const command_lookup::CommandResolutionEntry& entry) { return entry.kind == kind; });
    return it == entries.end() ? std::string{} : it->value;
}

bool is_cjsh_custom_command(const std::string& name) {
    return std::find(kCjshCustomCommands.begin(), kCjshCustomCommands.end(), name) !=
           kCjshCustomCommands.end();
}

void append_path_resolution(ResolutionEntries& entries, const std::string& name) {
    std::string path = cjsh_filesystem::find_executable_in_path(name);
    if (!path.empty()) {
        entries.push_back({ResolutionKind::Path, std::move(path)});
    }
}

template <typename Printer>
bool emit_which_match(const ResolutionEntries& entries, ResolutionKind kind, bool silent,
                      Printer&& printer) {
    if (!has_kind(entries, kind)) {
        return false;
    }
    if (!silent) {
        printer(value_for_kind(entries, kind));
    }
    return true;
}

std::optional<std::set<char>> lookup_flags(const std::vector<std::string>& args, size_t& first_name,
                                           const char* command, std::string_view allowed) {
    std::set<char> flags;
    if (!builtin_parse_short_options(args, first_name, command, [&](char option) {
            if (allowed.find(option) == std::string_view::npos) {
                return false;
            }
            flags.insert(option);
            return true;
        })) {
        return std::nullopt;
    }
    return flags;
}

}  // namespace

int type_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: type [-afptP] NAME [NAME ...]",
                                   "Display how the shell resolves each NAME."})) {
        return 0;
    }
    // Without a name, type prints nothing and gives status 0, as in Bash and dash.
    size_t start_index = 1;
    const auto flags = lookup_flags(args, start_index, "type", "afptP");
    if (!flags) {
        return 2;
    }
    const bool show_all = flags->count('a') != 0;
    const bool force_path = flags->count('P') != 0;
    // -p and -P print only the path of a file. -p still finds the other kinds.
    const bool path_only = force_path || flags->count('p') != 0;
    const bool inhibit_functions = flags->count('f') != 0;
    const bool show_type_only = flags->count('t') != 0;

    int return_code = 0;

    for (size_t i = start_index; i < args.size(); ++i) {
        const std::string& name = args[i];
        bool found = false;
        const auto entries = command_lookup::list_resolution_entries(name, shell);

        // Report one kind. The result is true when the search for this name stops.
        const auto report = [&](ResolutionKind kind, const char* label, const auto& describe) {
            if (!has_kind(entries, kind)) {
                return false;
            }
            if (show_type_only) {
                std::cout << label << '\n';
            } else if (!path_only) {
                describe(value_for_kind(entries, kind));
            }
            found = true;
            return !show_all;
        };
        const auto report_alias = [&] {
            return report(ResolutionKind::Alias, "alias", [&](const std::string& value) {
                std::cout << name << " is aliased to `" << value << "'\n";
            });
        };
        const auto report_keyword = [&] {
            return report(ResolutionKind::Keyword, "keyword", [&](const std::string&) {
                std::cout << name << " is a shell keyword\n";
            });
        };
        const auto report_function = [&] {
            return !inhibit_functions &&
                   report(ResolutionKind::Function, "function", [&](const std::string&) {
                       std::cout << name << " is a function\n";
                       if (!config::is_posix_mode() && shell != nullptr &&
                           shell->get_interpreter() != nullptr) {
                           if (auto body =
                                   shell->get_interpreter()->get_function_definition_text(name)) {
                               std::cout << *body << '\n';
                           }
                       }
                   });
        };
        const bool special = config::is_posix_mode() && is_posix_special_builtin(name);
        const auto report_builtin = [&] {
            return report(ResolutionKind::Builtin, "builtin", [&](const std::string&) {
                std::cout << name
                          << (special ? " is a special shell builtin\n" : " is a shell builtin\n");
            });
        };
        // Bash finds an alias before a keyword. A POSIX shell finds the keyword first,
        // and a special builtin before a function.
        if (!force_path &&
            (config::is_posix_mode()
                 ? report_keyword() || report_alias() || (special && report_builtin()) ||
                       report_function() || (!special && report_builtin())
                 : report_alias() || report_keyword() || report_function() || report_builtin())) {
            continue;
        }

        const auto report_file = [&](const std::string& path) {
            if (show_type_only) {
                std::cout << "file\n";
            } else if (path_only) {
                std::cout << path << '\n';
            } else {
                std::cout << name << " is " << path << '\n';
            }
            found = true;
        };
        if (name.find('/') != std::string::npos) {
            // PATH has no effect on a name with a slash. Print the name as given.
            if (!cjsh_filesystem::find_executable_in_path(name).empty()) {
                report_file(name);
            }
        } else if (!show_all) {
            if (const std::string path = cjsh_filesystem::find_executable_in_path(name);
                !path.empty()) {
                report_file(path);
            }
        } else {
            const std::string path_value = cjsh_env::get_shell_variable_value("PATH");
            size_t begin = 0;
            while (begin <= path_value.size()) {
                const size_t end = std::min(path_value.find(':', begin), path_value.size());
                const std::string directory = path_value.substr(begin, end - begin);
                const std::string path = cjsh_filesystem::find_executable_in_path_string(
                    name, directory.empty() ? "." : directory);
                if (!path.empty()) {
                    report_file(path);
                }
                begin = end + 1;
            }
        }

        if (!found) {
            if (!show_type_only && !path_only) {
                print_error({ErrorType::UNKNOWN_ERROR,
                             ErrorSeverity::ERROR,
                             "type",
                             name + ": not found",
                             {}});
            }
            return_code = 1;
        }
    }

    return return_code;
}

int which_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args,
                            {"Usage: which [-as] NAME [NAME ...]",
                             "Show how commands would be resolved in the current environment."})) {
        return 0;
    }
    if (args.size() < 2) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "which",
                     "missing name operand",
                     {"Usage: which [-as] NAME [NAME ...]"}});
        return 1;
    }

    size_t start_index = 1;
    const auto flags = lookup_flags(args, start_index, "which", "as");
    if (!flags) {
        return 1;
    }
    const bool show_all = flags->count('a') != 0;
    const bool silent = flags->count('s') != 0;

    int return_code = 0;

    for (size_t i = start_index; i < args.size(); ++i) {
        const std::string& name = args[i];
        bool found = false;
        bool found_executable = false;

        auto entries = command_lookup::list_resolution_entries(name, shell);
        const bool is_cjsh_custom = is_cjsh_custom_command(name);

        if (is_cjsh_custom &&
            emit_which_match(entries, ResolutionKind::Builtin, silent, [&](const std::string&) {
                std::cout << name << " is a cjsh builtin (custom implementation)\n";
            })) {
            found = true;
            if (!show_all) {
                continue;
            }
        }

        append_path_resolution(entries, name);
        if (emit_which_match(entries, ResolutionKind::Path, silent, [&](const std::string& value) {
                std::cout << cjsh_filesystem::absolute_command_path(value) << '\n';
            })) {
            found = true;
            found_executable = true;
            if (!show_all && !is_cjsh_custom) {
                continue;
            }
        }

        if (!found_executable && (name.find('/') != std::string::npos)) {
            struct stat st{};
            if (stat(name.c_str(), &st) == 0 && ((st.st_mode & S_IXUSR) != 0)) {
                if (!silent) {
                    if (name[0] != '/') {
                        const std::string cwd = cjsh_filesystem::safe_current_directory();
                        std::cout << cwd << "/" << name << '\n';
                    } else {
                        std::cout << name << '\n';
                    }
                }
                found = true;
                found_executable = true;
                if (!show_all) {
                    continue;
                }
            }
        }

        if (show_all || (!found_executable && !is_cjsh_custom)) {
            if (emit_which_match(entries, ResolutionKind::Builtin, silent, [&](const std::string&) {
                    std::cout << "which: " << name << " is a shell builtin\n";
                })) {
                found = true;
            }

            if (((shell != nullptr) && (show_all || !found)) &&
                emit_which_match(
                    entries, ResolutionKind::Alias, silent, [&](const std::string& value) {
                        std::cout << "which: " << name << " is aliased to `" << value << "'\n";
                    })) {
                found = true;
            }

            if (((shell != nullptr) && (show_all || !found)) &&
                emit_which_match(entries, ResolutionKind::Function, silent,
                                 [&](const std::string&) {
                                     std::cout << "which: " << name << " is a function\n";
                                 })) {
                found = true;
            }
        }

        if (!found) {
            if (!silent) {
                print_error({ErrorType::UNKNOWN_ERROR,
                             ErrorSeverity::ERROR,
                             "which",
                             name + " not found",
                             {}});
            }
            return_code = 1;
        }
    }

    return return_code;
}
