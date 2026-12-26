/*
  history_file_utils.h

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

#ifndef CJSH_CORE_SRC_UTILS_HISTORY_FILE_UTILS_H
#define CJSH_CORE_SRC_UTILS_HISTORY_FILE_UTILS_H

#include <cstddef>
#include <string>
#include <vector>

namespace history_file_utils {

std::vector<std::string> parse_history_entries(const std::string& history_content);
// The editor appends at the history limit, so the file can hold older records past the limit
// that its last writer recorded. Return the index of the oldest entry that this limit keeps.
// Keep all entries when the limit is unknown.
size_t first_kept_history_entry(const std::string& history_path, size_t entry_count);
// Return the entries of the editor when it uses this file. Otherwise read the file.
std::vector<std::string> read_history_entries(const std::string& history_path);

}  // namespace history_file_utils

#endif  // CJSH_CORE_SRC_UTILS_HISTORY_FILE_UTILS_H
