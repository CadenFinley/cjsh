/*
  history_file_utils.cpp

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

#include "history_file_utils.h"

#include <cstddef>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "completion_history.h"
#include "isocline.h"
#include "shell_env.h"

namespace history_file_utils {

std::vector<std::string> parse_history_entries(const std::string& history_content) {
    std::vector<std::string> entries;
    entries.reserve(256);

    std::stringstream content_stream(history_content);
    std::string line;
    while (std::getline(content_stream, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        // Use the same decoder as the editor so multiline entries remain one event and
        // literal backslashes are restored exactly once before parsing or execution.
        std::string decoded(line.size() + 1, '\0');
        size_t decoded_length = 0;
        if (!ic_history_decode_entry(line.data(), line.size(), decoded.data(), decoded.size(),
                                     &decoded_length) ||
            decoded_length == 0) {
            continue;
        }
        decoded.resize(decoded_length);
        if (decoded.find_first_not_of(" \t\r\n") == std::string::npos) {
            continue;
        }
        entries.push_back(std::move(decoded));
    }

    return entries;
}

size_t first_kept_history_entry(const std::string& history_path, size_t entry_count) {
    const long limit = ic_history_file_limit(history_path.c_str());
    if (limit <= 0 || entry_count <= static_cast<size_t>(limit)) {
        return 0;
    }
    return entry_count - static_cast<size_t>(limit);
}

std::vector<std::string> read_history_entries(const std::string& history_path) {
    // --secure and --no-history must not expose the saved history file.
    if (!config::history_enabled || history_path.empty() ||
        completion_history::get_history_max_entries() == 0) {
        return {};
    }
    // The file can be much larger than the part that the editor loads.
    if (completion_history::is_editor_history_loaded_for(history_path)) {
        std::vector<std::string> entries;
        const auto visitor = [](const ic_history_record_view_t* record, void* arg) {
            if (record->command[0] != '\0') {
                static_cast<std::vector<std::string>*>(arg)->emplace_back(record->command);
            }
            return true;
        };
        if (ic_history_visit_entries(visitor, &entries, false)) {
            return entries;
        }
    }
    auto read_result = cjsh_filesystem::read_file_content(history_path, true);
    if (read_result.is_error()) {
        return {};
    }

    auto entries = parse_history_entries(read_result.value());
    const auto first_kept =
        static_cast<std::ptrdiff_t>(first_kept_history_entry(history_path, entries.size()));
    entries.erase(entries.begin(), entries.begin() + first_kept);
    return entries;
}

}  // namespace history_file_utils
