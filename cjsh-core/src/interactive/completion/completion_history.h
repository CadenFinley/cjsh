/*
  completion_history.h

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

#ifndef CJSH_CORE_SRC_INTERACTIVE_COMPLETION_COMPLETION_HISTORY_H
#define CJSH_CORE_SRC_INTERACTIVE_COMPLETION_COMPLETION_HISTORY_H

#include <filesystem>
#include <string>

namespace completion_history {

bool set_history_max_entries(long max_entries, std::string* error_message = nullptr);
long get_history_max_entries();
long get_history_default_history_limit();
long get_history_min_history_limit();
void enforce_history_limit();
void apply_pending_history_limit();
// Apply HISTSIZE and HISTFILESIZE after a startup file or a command can have changed them.
void apply_environment_history_limits();
// Return the maximum number of records in the history file, or -1 for no limit.
long history_file_limit();
// Remove the records past the file limit before the shell ends or another program replaces it.
void apply_file_limit_at_exit();
bool is_editor_history_loaded_for(const std::filesystem::path& path);

}  // namespace completion_history

#endif  // CJSH_CORE_SRC_INTERACTIVE_COMPLETION_COMPLETION_HISTORY_H
