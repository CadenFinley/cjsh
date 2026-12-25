/*
  history_command.cpp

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

#include "history_command.h"

#include "builtin_help.h"

#include <fcntl.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "completion_history.h"
#include "error_out.h"
#include "history_file_utils.h"
#include "isocline.h"
#include "numeric_utils.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

// The history list of a Bash script. It starts empty, and only HISTFILE or an operand names a
// file for it. An interactive shell uses the history file that the line editor keeps.
struct SessionHistoryState {
    std::vector<std::string> entries;
    size_t appended_count = 0;
    size_t read_file_lines = 0;
};

SessionHistoryState& session_history() {
    static SessionHistoryState state;
    return state;
}

std::string resolve_history_file_path(const std::optional<std::string>& explicit_path) {
    if (explicit_path && !explicit_path->empty()) {
        return *explicit_path;
    }
    if (cjsh_env::shell_variable_is_set("HISTFILE")) {
        const std::string env_hist = cjsh_env::get_shell_variable_value("HISTFILE");
        if (!env_hist.empty()) {
            return env_hist;
        }
    }
    return {};
}

bool write_history_file(const std::string& path, std::string_view content, bool append = false) {
    const int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC) | O_CLOEXEC;
    auto fd_result = cjsh_filesystem::safe_open(path, flags, 0600);
    if (fd_result.is_error()) {
        return false;
    }
    int fd = fd_result.value();
    auto write_result = cjsh_filesystem::write_all(fd, content);
    cjsh_filesystem::safe_close(fd);
    return write_result.is_ok();
}

std::vector<std::string> load_entries_from_path(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    auto read_result = cjsh_filesystem::read_file_content(path, true);
    if (read_result.is_error()) {
        return {};
    }
    // These files have the format of bash: plain lines, with an optional #TIME line before each.
    std::vector<std::string> entries;
    std::istringstream stream(read_result.value());
    for (std::string line; std::getline(stream, line);) {
        const bool timestamp = line.size() > 1 && line[0] == '#' &&
                               std::isdigit(static_cast<unsigned char>(line[1])) != 0;
        if (!line.empty() && !timestamp) {
            entries.push_back(std::move(line));
        }
    }
    return entries;
}

// Read the operand of history -d in Bash mode: N, -N, or a range of them. An operand below zero
// counts from the end of the list. The results are indexes from zero.
std::optional<std::pair<size_t, size_t>> parse_delete_range(const std::string& text, size_t count) {
    const auto position = [count](const std::string& number) -> std::optional<size_t> {
        int value = 0;
        if (!numeric_utils::parse_int_strict(number, value)) {
            return std::nullopt;
        }
        const long long index =
            value < 0 ? static_cast<long long>(count) + value : static_cast<long long>(value) - 1;
        if (index < 0 || index >= static_cast<long long>(count)) {
            return std::nullopt;
        }
        return static_cast<size_t>(index);
    };
    const size_t dash = text.find('-', 1);
    const auto first = position(text.substr(0, dash));
    const auto last = dash == std::string::npos ? first : position(text.substr(dash + 1));
    if (!first || !last || *first > *last) {
        return std::nullopt;
    }
    return std::make_pair(*first, *last);
}

}  // namespace

std::vector<std::string> history_command_get_entries() {
    return session_history().entries;
}

int history_command(const std::vector<std::string>& args) {
    auto run = [&]() -> int {
        if (builtin_handle_help(
                args,
                {"Usage: history [COUNT | -c | -d OFFSET | -a [FILE] | -w [FILE] | -r [FILE] | "
                 "-n [FILE] | -s ARG... | -p ARG...]",
                 "Display or manipulate command history.", "  -c           clear the history list",
                 "  -d OFFSET    delete the history entry at OFFSET",
                 "  -a [FILE]    append new history lines to FILE",
                 "  -w [FILE]    write current history to FILE",
                 "  -r [FILE]    read history from FILE and append to list",
                 "  -n [FILE]    read unread lines from FILE and append to list",
                 "  -s ARG...    append ARG... to history as a single entry",
                 "  -p ARG...    display ARG... without storing in history"})) {
            return 0;
        }

        if (!config::is_bash_mode() || config::interactive_mode) {
            const int first_number = config::is_bash_mode() ? 1 : 0;
            if (args.size() >= 2 && !args[1].empty() && args[1][0] == '-' &&
                (args[1].size() == 1 ||
                 std::isdigit(static_cast<unsigned char>(args[1][1])) == 0)) {
                const std::string& opt = args[1];
                if (opt == "-c") {
                    if (args.size() > 2) {
                        print_error(
                            {ErrorType::INVALID_ARGUMENT, "history", "too many arguments", {}});
                        return 2;
                    }
                    ic_history_clear();
                    if (config::history_enabled && config::history_persistence_enabled &&
                        !cjsh_filesystem::g_user_home_path().empty()) {
                        const auto& path = cjsh_filesystem::g_cjsh_history_path();
                        (void)write_history_file(path.string(), "");
                    }
                    return 0;
                }
                if (opt == "-p") {
                    for (size_t i = 2; i < args.size(); ++i) {
                        std::cout << args[i] << '\n';
                    }
                    return 0;
                }
                if (opt == "-s") {
                    std::string entry;
                    for (size_t i = 2; i < args.size(); ++i) {
                        if (i > 2) {
                            entry.push_back(' ');
                        }
                        entry += args[i];
                    }
                    if (!entry.empty()) {
                        ic_history_add(entry.c_str());
                    }
                    return 0;
                }
                const bool file_option = opt == "-a" || opt == "-w" || opt == "-r" || opt == "-n";
                if (file_option && args.size() > 3) {
                    print_error({ErrorType::INVALID_ARGUMENT, "history", "too many arguments", {}});
                    return 2;
                }
                if (file_option && args.size() == 3) {
                    if (opt == "-w") {
                        std::string payload;
                        for (const auto& entry : history_file_utils::read_history_entries(
                                 cjsh_filesystem::g_cjsh_history_path().string())) {
                            payload += entry + '\n';
                        }
                        if (write_history_file(args[2], payload)) {
                            return 0;
                        }
                        print_error({ErrorType::RUNTIME_ERROR,
                                     "history",
                                     "cannot write history file: " + args[2],
                                     {}});
                        return 1;
                    }
                    if (opt == "-r") {
                        for (const auto& entry : load_entries_from_path(args[2])) {
                            ic_history_add(entry.c_str());
                        }
                        return 0;
                    }
                    // The editor saves each line at once, so no line of this list is new.
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "history",
                                 opt + ": an interactive shell does not accept a file here",
                                 {}});
                    return 1;
                }
                if (opt == "-a" || opt == "-w") {
                    return 0;
                }
                if (opt == "-r" || opt == "-n") {
                    if (config::history_enabled && !cjsh_filesystem::g_user_home_path().empty()) {
                        cjsh_filesystem::initialize_history_storage();
                        const auto& path = cjsh_filesystem::g_cjsh_history_path();
                        if (!path.empty()) {
                            ic_set_history(path.c_str(),
                                           completion_history::get_history_max_entries());
                        }
                    }
                    return 0;
                }
                if (opt == "-d") {
                    if (args.size() < 3) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     "history",
                                     "-d requires a history offset",
                                     {}});
                        return 2;
                    }
                    int offset = -1;
                    if (!config::is_bash_mode() &&
                        (!numeric_utils::parse_int_strict(args[2], offset) || offset < 0)) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     "history",
                                     "history position out of range: " + args[2],
                                     {}});
                        return 1;
                    }
                    if (config::history_enabled && !cjsh_filesystem::g_user_home_path().empty()) {
                        cjsh_filesystem::initialize_history_storage();
                        const auto& path = cjsh_filesystem::g_cjsh_history_path();
                        auto read_result = cjsh_filesystem::read_file_content(path.string(), true);
                        if (read_result.is_ok()) {
                            std::optional<std::pair<size_t, size_t>> range(
                                std::in_place, static_cast<size_t>(offset),
                                static_cast<size_t>(offset));
                            if (config::is_bash_mode()) {
                                range = parse_delete_range(
                                    args[2],
                                    history_file_utils::parse_history_entries(read_result.value())
                                        .size());
                            }
                            std::istringstream stream(read_result.value());
                            std::vector<std::string> kept_lines;
                            std::vector<std::string> pending_comments;
                            std::string raw_line;
                            size_t entry_index = 0;
                            bool deleted = false;
                            while (std::getline(stream, raw_line)) {
                                if (raw_line.empty() || raw_line[0] == '#') {
                                    pending_comments.push_back(raw_line);
                                    continue;
                                }
                                std::string decoded(raw_line.size() + 1, '\0');
                                size_t decoded_length = 0;
                                if (!ic_history_decode_entry(raw_line.data(), raw_line.size(),
                                                             decoded.data(), decoded.size(),
                                                             &decoded_length) ||
                                    decoded_length == 0) {
                                    for (auto& comment : pending_comments) {
                                        kept_lines.push_back(std::move(comment));
                                    }
                                    pending_comments.clear();
                                    kept_lines.push_back(raw_line);
                                    continue;
                                }
                                if (range && entry_index >= range->first &&
                                    entry_index <= range->second) {
                                    pending_comments.clear();
                                    deleted = true;
                                } else {
                                    for (auto& comment : pending_comments) {
                                        kept_lines.push_back(std::move(comment));
                                    }
                                    pending_comments.clear();
                                    kept_lines.push_back(raw_line);
                                }
                                ++entry_index;
                            }
                            for (auto& comment : pending_comments) {
                                kept_lines.push_back(std::move(comment));
                            }
                            if (!deleted) {
                                print_error({ErrorType::INVALID_ARGUMENT,
                                             "history",
                                             "history position out of range: " + args[2],
                                             {}});
                                return 1;
                            }
                            std::string rebuilt;
                            for (const auto& entry_line : kept_lines) {
                                rebuilt += entry_line;
                                rebuilt.push_back('\n');
                            }
                            (void)write_history_file(path.string(), rebuilt);
                            ic_set_history(path.c_str(),
                                           completion_history::get_history_max_entries());
                        }
                    }
                    return 0;
                }
                print_error({ErrorType::INVALID_ARGUMENT, "history", "invalid option: " + opt, {}});
                return 2;
            }

            std::string content;
            if (config::history_enabled && completion_history::get_history_max_entries() > 0 &&
                !cjsh_filesystem::g_user_home_path().empty()) {
                cjsh_filesystem::initialize_history_storage();
                const auto& path = cjsh_filesystem::g_cjsh_history_path();
                auto read_result = cjsh_filesystem::read_file_content(path.string(), true);
                if (read_result.is_ok()) {
                    content = std::move(read_result.value());
                } else if (!config::history_persistence_enabled) {
                    return 1;
                } else if (cjsh_filesystem::file_exists(path)) {
                    print_error({ErrorType::RUNTIME_ERROR, "history", read_result.error(), {}});
                    return 1;
                }
            }

            std::vector<std::string> entries = history_file_utils::parse_history_entries(content);
            int limit = static_cast<int>(entries.size());
            if (args.size() > 1) {
                if (args.size() > 2) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "history",
                                 "too many arguments",
                                 {"Usage: history [COUNT | -c | -d OFFSET | -a | -r]"}});
                    return 2;
                }
                if (!numeric_utils::parse_int_strict(args[1], limit)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "history",
                                 "invalid history count: " + args[1],
                                 {}});
                    return 1;
                }
                if (limit < 0) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "history",
                                 "COUNT must be a non-negative integer",
                                 {}});
                    return 1;
                }
                limit = std::min(limit, static_cast<int>(entries.size()));
            }
            const int start = static_cast<int>(entries.size()) - limit;
            for (int i = start; i < static_cast<int>(entries.size()); ++i) {
                std::cout << std::setw(5) << (i + first_number) << "  "
                          << entries[static_cast<size_t>(i)] << '\n';
            }
            return 0;
        }

        auto& state = session_history();

        if (args.size() >= 2 && !args[1].empty() && args[1][0] == '-' &&
            (args[1].size() == 1 || !std::isdigit(static_cast<unsigned char>(args[1][1])))) {
            const std::string& opt = args[1];
            if (opt == "-c") {
                if (args.size() > 2) {
                    print_error({ErrorType::INVALID_ARGUMENT, "history", "too many arguments", {}});
                    return 2;
                }
                state.entries.clear();
                state.appended_count = 0;
                ic_history_clear();
                return 0;
            }
            if (opt == "-s") {
                std::string entry;
                for (size_t i = 2; i < args.size(); ++i) {
                    if (i > 2) {
                        entry.push_back(' ');
                    }
                    entry += args[i];
                }
                if (!entry.empty()) {
                    state.entries.push_back(entry);
                    ic_history_add(entry.c_str());
                }
                return 0;
            }
            if (opt == "-p") {
                for (size_t i = 2; i < args.size(); ++i) {
                    std::cout << args[i] << '\n';
                }
                return 0;
            }
            if (opt == "-a" || opt == "-w") {
                if (args.size() > 3) {
                    print_error({ErrorType::INVALID_ARGUMENT, "history", "too many arguments", {}});
                    return 2;
                }
                const std::optional<std::string> explicit_file =
                    args.size() == 3 ? std::optional<std::string>(args[2]) : std::nullopt;
                const std::string target = resolve_history_file_path(explicit_file);
                if (target.empty()) {
                    return 0;
                }
                const bool append_mode = (opt == "-a");
                const size_t begin_idx = append_mode ? state.appended_count : 0;
                std::string payload;
                for (size_t i = begin_idx; i < state.entries.size(); ++i) {
                    payload += state.entries[i];
                    payload.push_back('\n');
                }
                if (append_mode && payload.empty()) {
                    return 0;
                }
                if (!write_history_file(target, payload, append_mode)) {
                    print_error({ErrorType::RUNTIME_ERROR,
                                 "history",
                                 "cannot write history file: " + target,
                                 {}});
                    return 1;
                }
                // history -n does not read these lines again.
                state.read_file_lines =
                    (append_mode ? state.read_file_lines : 0) + state.entries.size() - begin_idx;
                state.appended_count = state.entries.size();
                return 0;
            }
            if (opt == "-r" || opt == "-n") {
                if (args.size() > 3) {
                    print_error({ErrorType::INVALID_ARGUMENT, "history", "too many arguments", {}});
                    return 2;
                }
                const std::optional<std::string> explicit_file =
                    args.size() == 3 ? std::optional<std::string>(args[2]) : std::nullopt;
                const std::string target = resolve_history_file_path(explicit_file);
                if (!target.empty()) {
                    auto loaded = load_entries_from_path(target);
                    const size_t start_idx =
                        (opt == "-n") ? std::min(state.read_file_lines, loaded.size()) : 0;
                    for (size_t i = start_idx; i < loaded.size(); ++i) {
                        state.entries.push_back(loaded[i]);
                        ic_history_add(loaded[i].c_str());
                    }
                    state.read_file_lines = loaded.size();
                    state.appended_count = state.entries.size();
                }
                return 0;
            }
            if (opt == "-d") {
                if (args.size() < 3) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "history",
                                 "-d requires a history offset",
                                 {}});
                    return 2;
                }
                const auto range = parse_delete_range(args[2], state.entries.size());
                if (!range) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "history",
                                 "history position out of range: " + args[2],
                                 {}});
                    return 1;
                }
                const auto begin = state.entries.begin();
                state.entries.erase(begin + static_cast<std::ptrdiff_t>(range->first),
                                    begin + static_cast<std::ptrdiff_t>(range->second) + 1);
                if (state.appended_count > range->first) {
                    state.appended_count -=
                        std::min(state.appended_count, range->second + 1) - range->first;
                }
                return 0;
            }
            print_error({ErrorType::INVALID_ARGUMENT, "history", "invalid option: " + opt, {}});
            return 2;
        }

        const std::vector<std::string>& entries = state.entries;

        int limit = static_cast<int>(entries.size());
        if (args.size() > 1) {
            if (args.size() > 2) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "history",
                             "too many arguments",
                             {"Usage: history [COUNT | -c | -d OFFSET | -a | -r]"}});
                return 2;
            }
            if (!numeric_utils::parse_int_strict(args[1], limit)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "history",
                             "invalid history count: " + args[1],
                             {}});
                return 1;
            }

            if (limit < 0) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "history",
                             "COUNT must be a non-negative integer",
                             {}});
                return 1;
            }

            limit = std::min(limit, static_cast<int>(entries.size()));
        }

        const int start = static_cast<int>(entries.size()) - limit;
        for (int i = start; i < static_cast<int>(entries.size()); ++i) {
            std::cout << std::setw(5) << (i + 1) << "  " << entries[static_cast<size_t>(i)] << '\n';
        }

        return 0;
    };

    try {
        return run();
    } catch (...) {
        print_error({ErrorType::INVALID_ARGUMENT, "history", "unable to process arguments", {}});
        return 1;
    }
}
