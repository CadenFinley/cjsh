/*
  fc_command.cpp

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

#include "fc_command.h"

#include "builtin_help.h"
#include "builtin_option_parser.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>  // IWYU pragma: keep

#include "cjsh_filesystem.h"
#include "error_out.h"
#include "history_command.h"
#include "history_file_utils.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

const std::vector<std::string>& fc_help_lines() {
    static const std::vector<std::string> lines = {
        "Usage: fc [-e editor] [-lnr] [first [last]]",
        "       fc -s [old=new] [command]",
        "       fc (-c|--command) command_string",
        "",
        "Fix Command - Edit and re-execute commands from history.",
        "",
        "Options:",
        "  -e editor   Use specified editor (default: $FCEDIT, $EDITOR, or nano)",
        "  -l          List commands instead of editing",
        "  -n          Suppress line numbers when listing",
        "  -r          Reverse order of commands when listing",
        "  -s          Re-execute command with optional substitution",
        "  -c, --command string  Open editor with the provided string",
        "",
        "Arguments:",
        "  first       First command to edit/list (default: previous command)",
        "  last        Last command to edit/list (default: same as first)",
        "  old=new     String substitution (for -s option)",
        "  command     Command pattern to match (for -s option)",
        "",
        "Examples:",
        "  fc              Edit the previous command",
        "  fc -l           List recent history",
        "  fc -l 10 20     List commands 10 through 20",
        "  fc 53           Edit command 53",
        "  fc -e nano      Edit previous command with nano",
        "  fc -s           Re-execute the previous command",
        "  fc -s echo      Re-execute most recent 'echo' command",
        "  fc -s old=new   Re-execute previous command, replacing 'old' with 'new'",
        "  fc -c 'echo hello'  Open editor with 'echo hello' as initial content"};
    return lines;
}

std::vector<std::string> read_history_entries() {
    if (config::is_bash_mode()) {
        auto session_entries = history_command_get_entries();
        if (!session_entries.empty()) {
            return session_entries;
        }
    }
    cjsh_filesystem::initialize_history_storage();
    return history_file_utils::read_history_entries(
        cjsh_filesystem::g_cjsh_history_path().string());
}

bool is_fc_history_entry(const std::string& entry) {
    if (entry.length() < 2) {
        return entry == "fc";
    }

    if (entry.compare(0, 2, "fc") != 0) {
        return false;
    }

    if (entry.length() == 2) {
        return true;
    }

    unsigned char next = static_cast<unsigned char>(entry[2]);
    if (std::isspace(next) != 0) {
        return true;
    }

    switch (entry[2]) {
        case ';':
        case '&':
        case '|':
        case '>':
        case '<':
        case ')':
        case '(':
            return true;
        default:
            return false;
    }
}

int find_last_non_fc_index(const std::vector<std::string>& entries) {
    for (int i = static_cast<int>(entries.size()) - 1; i >= 0; --i) {
        if (!is_fc_history_entry(entries[static_cast<size_t>(i)])) {
            return i;
        }
    }
    return -1;
}

bool parse_history_index(const std::string& arg, const std::vector<std::string>& entries,
                         int& result, bool clamp_range = false) {
    const size_t history_size = entries.size();
    if (history_size == 0 || history_size > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return false;
    }

    const bool is_number =
        !arg.empty() && ((arg[0] == '-' || arg[0] == '+') ? arg.size() > 1 : true) &&
        std::all_of(arg.begin() + ((arg[0] == '-' || arg[0] == '+') ? 1 : 0), arg.end(),
                    [](unsigned char ch) { return std::isdigit(ch) != 0; });
    if (is_number) {
        try {
            long long index = std::stoll(arg);
            const long long history_size_ll = static_cast<long long>(history_size);

            if (index < 0) {
                index = history_size_ll + index;
                if (clamp_range && index < 0) {
                    index = 0;
                }
            } else if (clamp_range && index >= history_size_ll) {
                index = history_size_ll - 1;
            }

            if (index < 0 || index >= history_size_ll) {
                return false;
            }

            result = static_cast<int>(index);
            return true;
        } catch (...) {
            return false;
        }
    }

    // POSIX: a non-numeric operand selects the most recent command starting with that prefix.
    for (int i = static_cast<int>(history_size) - 1; i >= 0; --i) {
        if (entries[static_cast<size_t>(i)].rfind(arg, 0) == 0) {
            result = i;
            return true;
        }
    }
    return false;
}

int list_history(const std::vector<std::string>& entries, int first, int last, bool show_numbers,
                 bool reverse_order) {
    if (first < 0 || first >= static_cast<int>(entries.size())) {
        first = 0;
    }
    if (last < 0 || last >= static_cast<int>(entries.size())) {
        last = static_cast<int>(entries.size()) - 1;
    }

    bool descending = reverse_order;
    if (first > last) {
        std::swap(first, last);
        descending = !descending;
    }

    if (descending) {
        for (int i = last; i >= first; --i) {
            if (show_numbers) {
                const int display_num = config::is_bash_mode() ? (i + 1) : i;
                std::cout << std::setw(5) << display_num << "  ";
            } else if (config::is_bash_mode()) {
                std::cout << "\t ";
            }
            std::cout << entries[static_cast<size_t>(i)] << '\n';
        }
    } else {
        for (int i = first; i <= last; ++i) {
            if (show_numbers) {
                const int display_num = config::is_bash_mode() ? (i + 1) : i;
                std::cout << std::setw(5) << display_num << "  ";
            } else if (config::is_bash_mode()) {
                std::cout << "\t ";
            }
            std::cout << entries[static_cast<size_t>(i)] << '\n';
        }
    }

    return 0;
}

std::string get_editor() {
    std::string fcedit = cjsh_env::get_shell_variable_value("FCEDIT");
    if (!fcedit.empty()) {
        return fcedit;
    }

    std::string editor = cjsh_env::get_shell_variable_value("EDITOR");
    if (!editor.empty()) {
        return editor;
    }

    return "nano";
}

int edit_and_execute_content(const std::string& initial_content, const std::string& editor,
                             Shell* shell) {
    if (editor == "-") {
        return shell->execute(initial_content);
    }

    (void)cjsh_filesystem::initialize_cjsh_directories();
    std::filesystem::path temp_dir = cjsh_filesystem::g_cjsh_cache_path();
    if (temp_dir.empty()) {
        // No home directory. Never create the file in the working directory.
        std::error_code temp_error;
        temp_dir = std::filesystem::temp_directory_path(temp_error);
        if (temp_error) {
            temp_dir = "/tmp";
        }
    }
    std::string temp_template = (temp_dir / "fc_edit_XXXXXX").string();
    std::vector<char> temp_template_buffer(temp_template.begin(), temp_template.end());
    temp_template_buffer.push_back('\0');

    int temp_fd = mkstemp(temp_template_buffer.data());
    if (temp_fd == -1) {
        print_error({ErrorType::RUNTIME_ERROR, "fc", "Failed to create temporary file", {}});
        return 1;
    }
    std::filesystem::path temp_file(temp_template_buffer.data());
    // the editor can replace the file, so a failed removal must not throw.
    const auto remove_temp_file = [&temp_file] {
        std::error_code remove_error;
        (void)std::filesystem::remove(temp_file, remove_error);
    };

    auto write_result = cjsh_filesystem::write_all(temp_fd, initial_content);
    cjsh_filesystem::safe_close(temp_fd);
    if (write_result.is_error()) {
        remove_temp_file();
        print_error({ErrorType::RUNTIME_ERROR, "fc", "Failed to write temporary file", {}});
        return 1;
    }

    std::vector<std::string> editor_args = {editor, temp_file.string()};
    int editor_exit_code = shell->execute_command(editor_args);

    if (editor_exit_code != 0) {
        remove_temp_file();
        return editor_exit_code;
    }

    auto read_result = cjsh_filesystem::read_file_content(temp_file.string());
    remove_temp_file();

    if (read_result.is_error()) {
        print_error({ErrorType::RUNTIME_ERROR, "fc", "Failed to read edited commands", {}});
        return 1;
    }

    const std::string& edited_content = read_result.value();

    if (edited_content.empty()) {
        return 0;
    }

    std::istringstream iss(edited_content);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line[0] != '#') {
            std::cerr << line << '\n';
        }
    }

    int exit_code = shell->execute(edited_content);

    return exit_code;
}

int edit_and_execute_string(const std::string& initial_content, const std::string& editor,
                            Shell* shell) {
    return edit_and_execute_content(initial_content + '\n', editor, shell);
}

int edit_and_execute(const std::vector<std::string>& entries, int first, int last,
                     const std::string& editor, Shell* shell, bool reverse_order) {
    if (first < 0 || first >= static_cast<int>(entries.size())) {
        first = static_cast<int>(entries.size()) - 1;
    }
    if (last < 0 || last >= static_cast<int>(entries.size())) {
        last = first;
    }

    bool descending = reverse_order;
    if (first > last) {
        std::swap(first, last);
        descending = !descending;
    }

    std::ostringstream initial_content;
    if (descending) {
        for (int i = last; i >= first; --i) {
            initial_content << entries[static_cast<size_t>(i)] << '\n';
        }
    } else {
        for (int i = first; i <= last; ++i) {
            initial_content << entries[static_cast<size_t>(i)] << '\n';
        }
    }

    return edit_and_execute_content(initial_content.str(), editor, shell);
}

int substitute_and_execute(const std::vector<std::string>& entries, const std::string& old_str,
                           const std::string& new_str, const std::string& pattern, Shell* shell,
                           int default_index) {
    int target_idx = default_index;

    if (!pattern.empty()) {
        target_idx = -1;
        for (int i = static_cast<int>(entries.size()) - 1; i >= 0; --i) {
            if (entries[static_cast<size_t>(i)].find(pattern) == 0) {
                target_idx = i;
                break;
            }
        }

        if (target_idx < 0) {
            print_error({ErrorType::RUNTIME_ERROR,
                         "fc",
                         "No command in history starting with: " + pattern,
                         {}});
            return 1;
        }
    }

    if (target_idx < 0 || target_idx >= static_cast<int>(entries.size())) {
        print_error({ErrorType::RUNTIME_ERROR, "fc", "No commands in history", {}});
        return 1;
    }

    std::string command = entries[static_cast<size_t>(target_idx)];

    if (!old_str.empty()) {
        size_t pos = command.find(old_str);
        if (pos != std::string::npos) {
            (void)command.replace(pos, old_str.length(), new_str);
        }
    }

    std::cerr << command << '\n';

    int exit_code = shell->execute(command);

    return exit_code;
}

}  // namespace

int fc_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, fc_help_lines(), BuiltinHelpScanMode::AnyArgument)) {
        return 0;
    }

    bool list_mode = false;
    bool substitute_mode = false;
    bool command_mode = false;
    bool show_numbers = true;
    bool reverse_order = false;
    std::string editor = get_editor();
    std::string old_pattern;
    std::string new_pattern;
    std::string command_pattern;
    std::string initial_command;
    std::optional<size_t> first_idx;
    std::optional<size_t> last_idx;

    std::vector<std::string> parsed_args = args;
    for (size_t i = 1; i < parsed_args.size(); ++i) {
        if ((parsed_args[i] == "-e" || parsed_args[i] == "-c") && i + 1 < parsed_args.size()) {
            ++i;
            continue;
        }
        const std::string& arg = parsed_args[i];
        if (arg.size() > 1 && arg[0] == '-' &&
            std::isdigit(static_cast<unsigned char>(arg[1])) != 0 &&
            std::all_of(arg.begin() + 1, arg.end(),
                        [](unsigned char c) { return std::isdigit(c) != 0; })) {
            parsed_args.insert(parsed_args.begin() + static_cast<std::ptrdiff_t>(i), "--");
            break;
        }
    }

    size_t start_index = 1;
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        parsed_args, start_index, "fc",
        [](char option) {
            if (option == 'c' && config::is_posix_mode()) {
                return false;
            }
            return option == 'l' || option == 'n' || option == 'r' || option == 'e' ||
                   option == 's' || option == 'c';
        },
        [](char option) { return option == 'e' || option == 'c'; }, parsed_options, true, true);
    if (!options_ok) {
        return 2;
    }

    for (const auto& option : parsed_options) {
        switch (option.option) {
            case 'l':
                list_mode = true;
                break;
            case 'n':
                show_numbers = false;
                break;
            case 'r':
                reverse_order = true;
                break;
            case 'e':
                editor = option.value.value_or("");
                break;
            case 'c':
                command_mode = true;
                initial_command = option.value.value_or("");
                break;
            case 's':
                substitute_mode = true;
                break;
            default:
                break;
        }
    }

    size_t i = start_index;
    while (i < parsed_args.size()) {
        const std::string& arg = parsed_args[i];

        if (arg == "--command") {
            if (config::is_posix_mode()) {
                print_error({ErrorType::INVALID_ARGUMENT, "fc", "Unknown option: --command", {}});
                return 1;
            }
            if (i + 1 >= parsed_args.size()) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "fc",
                             "--command requires a command string argument",
                             {}});
                return 1;
            }
            command_mode = true;
            initial_command = parsed_args[i + 1];
            i += 2;
        } else if (!arg.empty() && arg[0] == '-' &&
                   (substitute_mode || arg.size() < 2 ||
                    std::isdigit(static_cast<unsigned char>(arg[1])) == 0)) {
            print_error({ErrorType::INVALID_ARGUMENT, "fc", "Unknown option: " + arg, {}});
            return 1;
        } else {
            if (substitute_mode) {
                if (split_on_first_equals(arg, old_pattern, new_pattern, false)) {
                    ++i;
                } else if (command_pattern.empty()) {
                    command_pattern = arg;
                    ++i;
                } else {
                    print_error(
                        {ErrorType::INVALID_ARGUMENT, "fc", "Too many arguments for -s", {}});
                    return 1;
                }
            } else {
                if (!first_idx.has_value()) {
                    first_idx = i;
                    ++i;
                } else if (!last_idx.has_value()) {
                    last_idx = i;
                    ++i;
                } else {
                    print_error({ErrorType::INVALID_ARGUMENT, "fc", "Too many arguments", {}});
                    return 1;
                }
            }
        }
    }

    if (command_mode) {
        return edit_and_execute_string(initial_command, editor, shell);
    }

    if (!shell->get_interactive_mode() && !(list_mode && config::is_bash_mode())) {
        print_error(
            {ErrorType::RUNTIME_ERROR, "fc", "Saved history requires an interactive shell", {}});
        return 1;
    }

    std::vector<std::string> entries = read_history_entries();
    int last_non_fc_index = find_last_non_fc_index(entries);

    if (entries.empty()) {
        print_error({ErrorType::RUNTIME_ERROR, "fc", "No commands in history", {}});
        return 1;
    }

    if (substitute_mode) {
        if (last_non_fc_index < 0 && command_pattern.empty()) {
            print_error({ErrorType::RUNTIME_ERROR, "fc", "No commands in history", {}});
            return 1;
        }
        return substitute_and_execute(entries, old_pattern, new_pattern, command_pattern, shell,
                                      last_non_fc_index);
    }

    int first = -1;
    int last = -1;

    if (first_idx.has_value()) {
        if (!parse_history_index(parsed_args[*first_idx], entries, first,
                                 list_mode && config::is_bash_mode())) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "fc",
                         "Invalid history index: " + parsed_args[*first_idx],
                         {}});
            return 1;
        }
    } else {
        if (list_mode) {
            int default_last =
                (last_non_fc_index >= 0) ? last_non_fc_index : static_cast<int>(entries.size()) - 1;
            if (default_last < 0) {
                print_error({ErrorType::RUNTIME_ERROR, "fc", "No commands in history", {}});
                return 1;
            }
            first = std::max(0, default_last - 15);
            last = default_last;
        } else {
            if (last_non_fc_index < 0) {
                print_error({ErrorType::RUNTIME_ERROR, "fc", "No commands in history", {}});
                return 1;
            }
            first = last_non_fc_index;
            last = first;
        }
    }

    if (last_idx.has_value()) {
        if (!parse_history_index(parsed_args[*last_idx], entries, last,
                                 list_mode && config::is_bash_mode())) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "fc",
                         "Invalid history index: " + parsed_args[*last_idx],
                         {}});
            return 1;
        }
    } else if (first_idx.has_value()) {
        if (list_mode) {
            last =
                (last_non_fc_index >= 0) ? last_non_fc_index : static_cast<int>(entries.size()) - 1;
        } else {
            last = first;
        }
    }

    if (list_mode) {
        return list_history(entries, first, last, show_numbers, reverse_order);
    } else {
        return edit_and_execute(entries, first, last, editor, shell, reverse_order);
    }
}
