/*
  completion_history.cpp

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

#include "completion_history.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>

#include "cjsh_filesystem.h"
#include "isocline.h"
#include "numeric_utils.h"
#include "shell_env.h"
#include "signal_handler.h"

namespace completion_history {

namespace {
constexpr long kHistoryMinEntries = 0;
constexpr long kHistoryDefaultEntries = 1000;

long g_history_max_entries_value = kHistoryDefaultEntries;
// The limit of the history file while HISTFILESIZE is unset.
long g_default_file_limit = kHistoryDefaultEntries;
std::optional<long> g_applied_file_limit;
bool g_history_limit_pending = false;
std::filesystem::path g_loaded_editor_history_path;

// As in bash, a value that is not a number or is negative means no limit.
long parse_history_limit(std::string value) {
    value.erase(value.find_last_not_of(" \t") + 1);
    long limit = 0;
    return numeric_utils::parse_long_strict(value, limit) && limit >= 0 ? limit : -1;
}

}  // namespace

long history_file_limit() {
    static bool was_set = false;
    if (cjsh_env::shell_variable_is_set("HISTFILESIZE")) {
        was_set = true;
        return parse_history_limit(cjsh_env::get_shell_variable_value("HISTFILESIZE"));
    }
    // As in bash, `unset HISTFILESIZE` during a session removes the limit.
    return was_set ? -1 : g_default_file_limit;
}

void enforce_history_limit() {
    g_history_limit_pending = false;
    g_applied_file_limit = history_file_limit();
    if (g_history_max_entries_value == 0) {
        g_loaded_editor_history_path.clear();
        ic_set_history(nullptr, 0);
        return;
    }
    cjsh_filesystem::initialize_history_storage();
    if (!config::history_enabled || !config::history_persistence_enabled) {
        g_loaded_editor_history_path.clear();
        ic_set_history(nullptr, 0);
        return;
    }

    const auto& path = cjsh_filesystem::g_cjsh_history_path();
    ic_set_history_file_limit(*g_applied_file_limit);
    ic_set_history(path.c_str(), g_history_max_entries_value);
    g_loaded_editor_history_path = path;
}

bool is_editor_history_loaded_for(const std::filesystem::path& path) {
    return !path.empty() && g_loaded_editor_history_path == path &&
           ic_history_get_filename() != nullptr;
}

bool set_history_max_entries(long max_entries, std::string* error_message) {
    long resolved = max_entries;
    if (max_entries < 0) {
        if (max_entries == -1) {
            resolved = kHistoryDefaultEntries;
        } else {
            if (error_message != nullptr) {
                *error_message = "History limit must be zero or greater.";
            }
            return false;
        }
    }

    g_history_max_entries_value = std::min(resolved, static_cast<long>(IC_HISTORY_MAX_ENTRIES));
    g_default_file_limit = g_history_max_entries_value;

    // Startup files may still change the limit, history path, or persistence flags.
    // Let editor initialization load the final configuration once.
    if (cjsh_env::startup_active()) {
        g_history_limit_pending = true;
        return true;
    }

    enforce_history_limit();

    return true;
}

void apply_pending_history_limit() {
    if (g_history_limit_pending) {
        enforce_history_limit();
    }
}

void apply_environment_history_limits() {
    static bool environment_limit_active = false;
    if (cjsh_env::shell_variable_is_set("HISTSIZE") &&
        (environment_limit_active || g_history_max_entries_value == kHistoryDefaultEntries)) {
        // The editor has its own maximum, but the file keeps the full number of entries.
        const long limit = parse_history_limit(cjsh_env::get_shell_variable_value("HISTSIZE"));
        g_default_file_limit = limit;
        environment_limit_active = true;
        const long entries = std::min(limit, static_cast<long>(IC_HISTORY_MAX_ENTRIES));
        if (limit >= 0 && entries != g_history_max_entries_value) {
            g_history_max_entries_value = entries;
            g_history_limit_pending = true;
        }
    }
    if (g_applied_file_limit != history_file_limit()) {
        g_history_limit_pending = true;
    }
    // Let editor initialization load the final startup configuration once.
    if (!cjsh_env::startup_active()) {
        apply_pending_history_limit();
    }
}

void apply_file_limit_at_exit() {
    if (!g_loaded_editor_history_path.empty() && !SignalHandler::is_forked_child()) {
        ic_history_apply_file_limit();
    }
}

long get_history_max_entries() {
    return g_history_max_entries_value;
}

long get_history_default_history_limit() {
    return kHistoryDefaultEntries;
}

long get_history_min_history_limit() {
    return kHistoryMinEntries;
}

}  // namespace completion_history
