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
#include "shell_env.h"

namespace {

bool write_history_file(const std::string& path, std::string_view content) {
    auto fd_result =
        cjsh_filesystem::safe_open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd_result.is_error()) {
        return false;
    }
    int fd = fd_result.value();
    auto write_result = cjsh_filesystem::write_all(fd, content);
    cjsh_filesystem::safe_close(fd);
    return write_result.is_ok();
}

}  // namespace

int history_command(const std::vector<std::string>& args) {
    auto run = [&]() -> int {
        if (builtin_handle_help(args, {"Usage: history [COUNT | -c | -d OFFSET | -a | -r]",
                                       "Display or manipulate command history.",
                                       "  -c         clear the history list",
                                       "  -d OFFSET  delete the history entry at OFFSET",
                                       "  -a         append/flush history to the history file",
                                       "  -r         reload history from the history file"})) {
            return 0;
        }

        if (args.size() >= 2 && !args[1].empty() && args[1][0] == '-' &&
            (args[1].size() == 1 || !std::isdigit(static_cast<unsigned char>(args[1][1])))) {
            const std::string& opt = args[1];
            if (opt == "-c") {
                if (args.size() > 2) {
                    print_error({ErrorType::INVALID_ARGUMENT, "history", "too many arguments", {}});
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
            if (opt == "-a" || opt == "-w") {
                return 0;
            }
            if (opt == "-r") {
                if (config::history_enabled && !cjsh_filesystem::g_user_home_path().empty()) {
                    cjsh_filesystem::initialize_history_storage();
                    const auto& path = cjsh_filesystem::g_cjsh_history_path();
                    if (!path.empty()) {
                        ic_set_history(path.c_str(), completion_history::get_history_max_entries());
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
                if (!numeric_utils::parse_int_strict(args[2], offset) || offset < 0) {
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
                        // Drop the records past the limit, so that the offsets match the list.
                        const size_t first_kept = history_file_utils::first_kept_history_entry(
                            path.string(),
                            history_file_utils::parse_history_entries(read_result.value()).size());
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
                            if (entry_index < first_kept) {
                                pending_comments.clear();
                            } else if (entry_index - first_kept == static_cast<size_t>(offset)) {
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
                        ic_set_history(path.c_str(), completion_history::get_history_max_entries());
                    }
                }
                return 0;
            }
            print_error({ErrorType::INVALID_ARGUMENT, "history", "invalid option: " + opt, {}});
            return 2;
        }

        std::vector<std::string> entries;
        // --secure and --no-history must not expose the saved history file.
        if (config::history_enabled && completion_history::get_history_max_entries() > 0 &&
            !cjsh_filesystem::g_user_home_path().empty()) {
            cjsh_filesystem::initialize_history_storage();
            const auto& path = cjsh_filesystem::g_cjsh_history_path();
            auto read_result = cjsh_filesystem::read_file_content(path.string(), true);
            if (read_result.is_ok()) {
                entries = history_file_utils::parse_history_entries(read_result.value());
                const auto first_kept =
                    history_file_utils::first_kept_history_entry(path.string(), entries.size());
                entries.erase(entries.begin(),
                              entries.begin() + static_cast<std::ptrdiff_t>(first_kept));
            } else if (!config::history_persistence_enabled) {
                return 1;
            } else if (cjsh_filesystem::file_exists(path)) {
                print_error({ErrorType::RUNTIME_ERROR, "history", read_result.error(), {}});
                return 1;
            }
        }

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
            std::cout << std::setw(5) << i << "  " << entries[static_cast<size_t>(i)] << '\n';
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
