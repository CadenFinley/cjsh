/*
  bind_command.cpp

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

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bash_commands.h"
#include "builtin_help.h"
#include "cjsh_completions.h"
#include "error_out.h"
#include "interpreter.h"
#include "isocline/isocline.h"
#include "keybindings.h"
#include "keycodes.h"
#include "parser.h"
#include "readline_keys.h"
#include "shell.h"
#include "shell_env.h"

namespace {

constexpr std::array<const char*, 8> kKeymapNames = {
    "emacs", "emacs-standard", "emacs-meta", "emacs-ctlx",
    "vi",    "vi-move",        "vi-command", "vi-insert",
};

constexpr long kChordFollowupTimeoutMs = 1500;
constexpr int kMaxConsecutiveMacroExpansions = 64;

enum class BindKind : uint8_t {
    ShellCommand,
    Function,
    Macro,
};

struct DecodedBinding {
    std::vector<ic_keycode_t> keys;
    BindKind kind = BindKind::Function;
    std::string payload;
    std::string raw_keyseq;
};

struct ReadlineState {
    // Keymap -> (raw keyseq -> shell command) for bind -x.
    std::map<std::string, std::map<std::string, std::string>> shell_bindings;
    // Keymap -> (raw keyseq -> readline function name).
    std::map<std::string, std::map<std::string, std::string>> function_bindings;
    // Keymap -> (raw keyseq -> macro string).
    std::map<std::string, std::map<std::string, std::string>> macro_bindings;
    // Keymap -> decoded bindings ready for runtime dispatch.
    std::map<std::string, std::vector<DecodedBinding>> active_bindings;
    // First chord keycode -> prior isocline action saved before installing runoff.
    std::unordered_map<ic_keycode_t, std::optional<ic_key_action_t>> saved_key_actions;
    // Readline variable name -> value.
    std::map<std::string, std::string> variables = {
        {"bell-style", "audible"},  {"completion-ignore-case", "off"},
        {"editing-mode", "emacs"},  {"enable-bracketed-paste", "on"},
        {"mark-directories", "on"}, {"show-all-if-ambiguous", "off"},
    };
    int consecutive_macro_expansions = 0;
    std::chrono::steady_clock::time_point last_macro_time;
};

ReadlineState& readline_state() {
    static ReadlineState state;
    return state;
}

bool is_readline_function(std::string_view name) {
    return std::find(bash_readline::kReadlineFunctions.begin(),
                     bash_readline::kReadlineFunctions.end(),
                     name) != bash_readline::kReadlineFunctions.end();
}

std::string normalize_keymap(std::string_view keymap) {
    if (keymap.empty() || keymap == "emacs" || keymap == "emacs-standard") {
        return "emacs";
    }
    if (keymap == "vi" || keymap == "vi-move" || keymap == "vi-command") {
        return "vi-command";
    }
    if (keymap == "vi-insert") {
        return "vi-insert";
    }
    return std::string(keymap);
}

std::string escape_double_quotes(std::string_view text) {
    std::string out;
    for (const char ch : text) {
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    return out;
}

bool split_binding_spec(std::string_view spec, std::string& keyseq_out, std::string& target_out) {
    std::string trimmed = bash_readline::trim_ascii(spec);
    if (trimmed.empty()) {
        return false;
    }

    size_t colon = std::string::npos;
    if (trimmed.front() == '"' || trimmed.front() == '\'') {
        const char quote = trimmed.front();
        bool escaped = false;
        size_t close_quote = std::string::npos;
        for (size_t i = 1; i < trimmed.size(); ++i) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (quote == '"' && trimmed[i] == '\\') {
                escaped = true;
                continue;
            }
            if (trimmed[i] == quote) {
                close_quote = i;
                break;
            }
        }
        if (close_quote == std::string::npos) {
            return false;
        }
        size_t pos = close_quote + 1;
        while (pos < trimmed.size() &&
               std::isspace(static_cast<unsigned char>(trimmed[pos])) != 0) {
            ++pos;
        }
        if (pos >= trimmed.size() || trimmed[pos] != ':') {
            return false;
        }
        colon = pos;
        keyseq_out = trimmed.substr(0, close_quote + 1);
    } else {
        colon = trimmed.find(':');
        if (colon == std::string::npos || colon == 0) {
            return false;
        }
        keyseq_out = bash_readline::trim_ascii(std::string_view(trimmed).substr(0, colon));
    }

    target_out = bash_readline::trim_ascii(std::string_view(trimmed).substr(colon + 1));
    return !keyseq_out.empty();
}

void install_runoff_for_key(ReadlineState& state, ic_keycode_t first_key) {
    if (first_key == IC_KEY_NONE) {
        return;
    }
    if (state.saved_key_actions.find(first_key) == state.saved_key_actions.end()) {
        ic_key_action_t prior = IC_KEY_ACTION_NONE;
        const bool had_prior = ic_get_key_binding(first_key, &prior);
        if (had_prior) {
            state.saved_key_actions.emplace(first_key, prior);
        } else {
            state.saved_key_actions.emplace(first_key, std::nullopt);
        }
    }
    (void)ic_bind_key(first_key, IC_KEY_ACTION_RUNOFF);
}

void rebuild_active_bindings(ReadlineState& state) {
    state.active_bindings.clear();
    std::set<ic_keycode_t> needed_first_keys;

    auto add_binding = [&](const std::string& keymap, const std::string& raw_keyseq, BindKind kind,
                           std::string payload) {
        auto keys = bash_readline::decode_readline_keyseq(raw_keyseq);
        if (keys.empty()) {
            return;
        }
        auto& list = state.active_bindings[keymap];
        for (auto& existing : list) {
            if (existing.keys == keys) {
                existing.kind = kind;
                existing.payload = std::move(payload);
                existing.raw_keyseq = raw_keyseq;
                needed_first_keys.insert(keys.front());
                return;
            }
        }
        needed_first_keys.insert(keys.front());
        list.push_back(DecodedBinding{std::move(keys), kind, std::move(payload), raw_keyseq});
    };

    // Apply functions, then macros, then bind -x shell commands.
    for (const auto& [keymap, entries] : state.function_bindings) {
        for (const auto& [keyseq, fn] : entries) {
            add_binding(keymap, keyseq, BindKind::Function, fn);
        }
    }
    for (const auto& [keymap, entries] : state.macro_bindings) {
        for (const auto& [keyseq, macro] : entries) {
            add_binding(keymap, keyseq, BindKind::Macro,
                        bash_readline::decode_readline_macro_bytes(macro));
        }
    }
    for (const auto& [keymap, entries] : state.shell_bindings) {
        for (const auto& [keyseq, cmd] : entries) {
            add_binding(keymap, keyseq, BindKind::ShellCommand, cmd);
        }
    }

    for (ic_keycode_t first_key : needed_first_keys) {
        install_runoff_for_key(state, first_key);
    }

    for (auto it = state.saved_key_actions.begin(); it != state.saved_key_actions.end();) {
        if (needed_first_keys.find(it->first) == needed_first_keys.end()) {
            if (it->second.has_value()) {
                (void)ic_bind_key(it->first, *it->second);
            } else {
                (void)ic_clear_key_binding(it->first);
            }
            it = state.saved_key_actions.erase(it);
        } else {
            ++it;
        }
    }
}

bool readline_bool(std::string_view value) {
    const std::string lower = bash_readline::to_lower_ascii(bash_readline::trim_ascii(value));
    return lower.empty() || lower == "on" || lower == "1";
}

void apply_readline_variable(const std::string& var_name, const std::string& raw_value,
                             Shell* shell) {
    auto& state = readline_state();
    const std::string lower_name = bash_readline::to_lower_ascii(var_name);
    const std::string lower_val = bash_readline::to_lower_ascii(raw_value);

    if (lower_name == "editing-mode") {
        if (lower_val == "vi") {
            state.variables["editing-mode"] = "vi";
            if (shell != nullptr) {
                shell->set_shell_option(ShellOption::Vi, true);
            } else {
                (void)ic_enable_vi_mode(true);
            }
        } else if (lower_val == "emacs") {
            state.variables["editing-mode"] = "emacs";
            if (shell != nullptr) {
                shell->set_shell_option(ShellOption::Emacs, true);
            } else {
                (void)ic_enable_vi_mode(false);
            }
        } else {
            state.variables[var_name] = raw_value;
        }
        return;
    }

    // As in Readline, each value other than an "on" value turns these variables off.
    if (lower_name == "completion-ignore-case") {
        const bool enabled = readline_bool(raw_value);
        state.variables["completion-ignore-case"] = enabled ? "on" : "off";
        set_completion_case_sensitive(!enabled);
        return;
    }

    if (lower_name == "show-all-if-ambiguous") {
        const bool enabled = readline_bool(raw_value);
        state.variables["show-all-if-ambiguous"] = enabled ? "on" : "off";
        (void)ic_enable_auto_tab(enabled);
        return;
    }

    if (lower_name == "bell-style") {
        state.variables["bell-style"] = lower_val;
        (void)ic_enable_beep(lower_val != "none");
        return;
    }

    const auto known = state.variables.find(var_name);
    if (known != state.variables.end() && (known->second == "on" || known->second == "off")) {
        known->second = readline_bool(raw_value) ? "on" : "off";
    } else {
        state.variables[var_name] = raw_value;
    }
}

void sync_readline_variables_from_runtime(Shell* shell) {
    auto& state = readline_state();
    const bool vi_enabled =
        (shell != nullptr && shell->get_shell_option(ShellOption::Vi)) || ic_vi_mode_is_enabled();
    state.variables["editing-mode"] = vi_enabled ? "vi" : "emacs";
    state.variables["completion-ignore-case"] = is_completion_case_sensitive() ? "off" : "on";
    state.variables["show-all-if-ambiguous"] = ic_auto_tab_is_enabled() ? "on" : "off";
}

bool apply_bind_line(const std::string& line, const std::string& keymap, Shell* shell) {
    std::string trimmed = bash_readline::trim_ascii(line);
    if (trimmed.empty() || trimmed.front() == '#') {
        return true;
    }

    if (trimmed.rfind("set ", 0) == 0 || trimmed.rfind("set\t", 0) == 0) {
        std::string rest = bash_readline::trim_ascii(std::string_view(trimmed).substr(3));
        const size_t sep = std::min(rest.find_first_of(" \t"), rest.size());
        const std::string var_name = rest.substr(0, sep);
        const std::string var_value = bash_readline::trim_ascii(std::string_view(rest).substr(sep));
        apply_readline_variable(var_name, var_value, shell);
        return true;
    }

    std::string keyseq;
    std::string target;
    if (!split_binding_spec(trimmed, keyseq, target)) {
        return false;
    }

    auto& state = readline_state();
    if (!target.empty() && (target.front() == '"' || target.front() == '\'')) {
        state.macro_bindings[keymap][keyseq] = bash_readline::strip_matching_quotes(target);
        state.function_bindings[keymap].erase(keyseq);
        state.shell_bindings[keymap].erase(keyseq);
    } else {
        state.function_bindings[keymap][keyseq] = target;
        state.macro_bindings[keymap].erase(keyseq);
        state.shell_bindings[keymap].erase(keyseq);
    }
    rebuild_active_bindings(state);
    return true;
}

bool apply_bind_shell_command(const std::string& spec, const std::string& keymap) {
    std::string keyseq;
    std::string command;
    if (!split_binding_spec(spec, keyseq, command)) {
        return false;
    }
    command = bash_readline::strip_matching_quotes(command);
    auto& state = readline_state();
    state.shell_bindings[keymap][keyseq] = command;
    state.function_bindings[keymap].erase(keyseq);
    state.macro_bindings[keymap].erase(keyseq);
    rebuild_active_bindings(state);
    return true;
}

bool execute_readline_shell_command(const std::string& command, Shell* shell) {
    if (command.empty() || shell == nullptr) {
        return false;
    }

    const char* buffer = ic_get_buffer();
    size_t cursor_pos = 0;
    (void)ic_get_cursor_pos(&cursor_pos);

    const std::string original_buffer = buffer != nullptr ? std::string(buffer) : std::string{};
    const std::string original_point = std::to_string(cursor_pos);

    (void)cjsh_env::set_shell_variable_value("READLINE_LINE", original_buffer);
    (void)cjsh_env::set_shell_variable_value("READLINE_POINT", original_point);
    (void)cjsh_env::set_shell_variable_value("READLINE_MARK", "0");
    (void)cjsh_env::set_shell_variable_value("CJSH_LINE", original_buffer);
    (void)cjsh_env::set_shell_variable_value("CJSH_POINT", original_point);

    const bool terminal_suspended = ic_suspend_readline_terminal();
    (void)shell->execute(command);
    if (terminal_suspended) {
        (void)ic_resume_readline_terminal();
    }

    std::string final_buffer = original_buffer;
    bool buffer_updated = false;
    if (cjsh_env::shell_variable_is_set("READLINE_LINE")) {
        std::string new_readline = cjsh_env::get_shell_variable_value("READLINE_LINE");
        if (new_readline != original_buffer) {
            final_buffer = std::move(new_readline);
            buffer_updated = true;
        }
    }
    if (!buffer_updated && cjsh_env::shell_variable_is_set("CJSH_LINE")) {
        std::string new_cjsh = cjsh_env::get_shell_variable_value("CJSH_LINE");
        if (new_cjsh != original_buffer) {
            final_buffer = std::move(new_cjsh);
            buffer_updated = true;
        }
    }
    if (buffer_updated) {
        (void)ic_set_buffer(final_buffer.c_str());
    }

    auto parse_point_value = [&](const std::string& raw, size_t& out) -> bool {
        if (raw.empty()) {
            return false;
        }
        char* end_ptr = nullptr;
        errno = 0;
        const long long parsed = std::strtoll(raw.c_str(), &end_ptr, 0);
        if (errno != 0 || end_ptr == raw.c_str() || *end_ptr != '\0' || parsed < 0) {
            return false;
        }
        out = std::min<size_t>(static_cast<size_t>(parsed), final_buffer.size());
        return true;
    };

    // The name that the command changed gives the cursor position.
    std::string raw_point = original_point;
    for (const char* name : {"READLINE_POINT", "CJSH_POINT"}) {
        if (raw_point == original_point && cjsh_env::shell_variable_is_set(name)) {
            raw_point = cjsh_env::get_shell_variable_value(name);
        }
    }
    size_t new_pos = 0;
    if ((buffer_updated || raw_point != original_point) && parse_point_value(raw_point, new_pos)) {
        (void)ic_set_cursor_pos(new_pos);
    }

    (void)cjsh_env::unset_shell_variable_value("READLINE_LINE");
    (void)cjsh_env::unset_shell_variable_value("READLINE_POINT");
    (void)cjsh_env::unset_shell_variable_value("READLINE_MARK");
    (void)cjsh_env::unset_shell_variable_value("CJSH_LINE");
    (void)cjsh_env::unset_shell_variable_value("CJSH_POINT");
    return true;
}

// As in bash, expand history and aliases, and then expand the line as one word.
bool execute_shell_expand_line(Shell* shell) {
    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        return false;
    }
    const char* buffer = ic_get_buffer();
    if (buffer == nullptr || buffer[0] == '\0') {
        return true;
    }
    std::string line(buffer);
    size_t old_point = line.size();
    (void)ic_get_cursor_pos(&old_point);
    const bool at_end = old_point >= line.size();

    const bool terminal_suspended = ic_suspend_readline_terminal();
    if (const Parser* parser = shell->get_parser()) {
        // After a history expansion error, bash keeps the line and prints no error.
        const auto history = parser->perform_history_expansion(line);
        if (!history.has_error) {
            line = history.expanded_command;
        }
        // Bash expands aliases here even when expand_aliases is off.
        line = parser->expand_aliases(line, false);
    }
    // After an expansion error, bash discards the line.
    auto expanded = shell->get_interpreter()->expand_line_as_word(line);
    line = expanded ? std::move(*expanded) : std::string{};
    if (terminal_suspended) {
        (void)ic_resume_readline_terminal();
    }
    (void)ic_set_buffer(line.c_str());

    // Readline keeps the cursor at the end, or at the same offset. Inside a word, the
    // cursor moves to the end of that word.
    size_t point = line.size();
    if (!at_end && old_point < line.size()) {
        point = old_point;
        if (std::isspace(static_cast<unsigned char>(line[point])) == 0) {
            const auto is_word_byte = [&](size_t index) {
                const auto ch = static_cast<unsigned char>(line[index]);
                return std::isalnum(ch) != 0 || ch >= 0x80;
            };
            while (point < line.size() && !is_word_byte(point)) {
                ++point;
            }
            while (point < line.size() && is_word_byte(point)) {
                ++point;
            }
        }
    }
    (void)ic_set_cursor_pos(point);
    return true;
}

bool execute_readline_function(std::string_view fn_name, Shell* shell) {
    if (fn_name == "self-insert") {
        return false;
    }
    if (fn_name == "abort") {
        return true;
    }
    if (fn_name == "accept-line") {
        return ic_request_submit();
    }
    if (fn_name == "redraw-current-line") {
        return ic_current_loop_reset(nullptr, nullptr, nullptr);
    }
    if (fn_name == "emacs-editing-mode") {
        apply_readline_variable("editing-mode", "emacs", shell);
        return true;
    }
    if (fn_name == "vi-editing-mode") {
        apply_readline_variable("editing-mode", "vi", shell);
        return true;
    }
    if (fn_name == "vi-movement-mode") {
        apply_readline_variable("editing-mode", "vi", shell);
        if (ic_get_vi_mode() == IC_VI_MODE_INSERT) {
            const ic_keycode_t esc = IC_KEY_ESC;
            (void)ic_push_key_sequence(&esc, 1);
        }
        return true;
    }
    if (fn_name == "shell-expand-line") {
        return execute_shell_expand_line(shell);
    }

    ic_key_action_t action = IC_KEY_ACTION__MAX;
    if (fn_name == "backward-char") {
        action = IC_KEY_ACTION_CURSOR_LEFT;
    } else if (fn_name == "backward-delete-char") {
        action = IC_KEY_ACTION_DELETE_BACKWARD;
    } else if (fn_name == "backward-kill-line" || fn_name == "unix-line-discard") {
        action = IC_KEY_ACTION_DELETE_LINE_START;
    } else if (fn_name == "backward-kill-word") {
        action = IC_KEY_ACTION_DELETE_WORD_START;
    } else if (fn_name == "unix-word-rubout") {
        action = IC_KEY_ACTION_DELETE_WORD_START_WS;
    } else if (fn_name == "backward-word") {
        action = IC_KEY_ACTION_CURSOR_WORD_PREV;
    } else if (fn_name == "beginning-of-history") {
        action = IC_KEY_ACTION_CURSOR_INPUT_START;
    } else if (fn_name == "beginning-of-line") {
        action = IC_KEY_ACTION_CURSOR_LINE_START;
    } else if (fn_name == "clear-screen") {
        action = IC_KEY_ACTION_CLEAR_SCREEN;
    } else if (fn_name == "complete" || fn_name == "possible-completions") {
        action = IC_KEY_ACTION_COMPLETE;
    } else if (fn_name == "delete-char") {
        action = IC_KEY_ACTION_DELETE_FORWARD;
    } else if (fn_name == "end-of-history") {
        action = IC_KEY_ACTION_CURSOR_INPUT_END;
    } else if (fn_name == "end-of-line") {
        action = IC_KEY_ACTION_CURSOR_LINE_END;
    } else if (fn_name == "forward-char") {
        action = IC_KEY_ACTION_CURSOR_RIGHT_OR_COMPLETE;
    } else if (fn_name == "forward-search-history" || fn_name == "reverse-search-history") {
        action = IC_KEY_ACTION_HISTORY_SEARCH;
    } else if (fn_name == "forward-word") {
        action = IC_KEY_ACTION_CURSOR_WORD_NEXT_OR_COMPLETE;
    } else if (fn_name == "kill-line") {
        action = IC_KEY_ACTION_DELETE_LINE_END;
    } else if (fn_name == "kill-word") {
        action = IC_KEY_ACTION_DELETE_WORD_END;
    } else if (fn_name == "next-history") {
        action = IC_KEY_ACTION_HISTORY_NEXT;
    } else if (fn_name == "previous-history") {
        action = IC_KEY_ACTION_HISTORY_PREV;
    } else if (fn_name == "transpose-chars") {
        action = IC_KEY_ACTION_TRANSPOSE_CHARS;
    } else if (fn_name == "undo") {
        action = IC_KEY_ACTION_UNDO;
    } else if (fn_name == "yank-last-arg") {
        action = IC_KEY_ACTION_YANK_LAST_ARG;
    } else {
        return false;
    }

    return ic_execute_key_action(action);
}

bool execute_decoded_binding(const DecodedBinding& binding, ReadlineState& state, Shell* shell) {
    if (binding.kind == BindKind::Macro) {
        const auto now = std::chrono::steady_clock::now();
        if (state.last_macro_time.time_since_epoch().count() != 0 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - state.last_macro_time)
                    .count() > 50) {
            state.consecutive_macro_expansions = 0;
        }
        state.last_macro_time = now;
        if (state.consecutive_macro_expansions >= kMaxConsecutiveMacroExpansions) {
            return true;
        }
        ++state.consecutive_macro_expansions;
        if (binding.payload.empty()) {
            return true;
        }
        return ic_push_raw_input(reinterpret_cast<const uint8_t*>(binding.payload.data()),
                                 binding.payload.size());
    }

    state.consecutive_macro_expansions = 0;
    if (binding.kind == BindKind::ShellCommand) {
        return execute_readline_shell_command(binding.payload, shell);
    }
    return execute_readline_function(binding.payload, shell);
}

std::string active_keymap_name(Shell* shell) {
    const bool vi_enabled =
        ic_vi_mode_is_enabled() || (shell != nullptr && shell->get_shell_option(ShellOption::Vi));
    if (!vi_enabled) {
        return "emacs";
    }
    return ic_get_vi_mode() == IC_VI_MODE_NORMAL ? "vi-command" : "vi-insert";
}

bool fallback_saved_action(const ReadlineState& state, ic_keycode_t key,
                           const std::string& keymap) {
    if (keymap == "vi-command") {
        return false;
    }
    const auto it = state.saved_key_actions.find(key);
    if (it == state.saved_key_actions.end() || !it->second.has_value()) {
        return false;
    }
    const ic_key_action_t prior = *it->second;
    if (prior == IC_KEY_ACTION_RUNOFF) {
        return false;
    }
    return ic_execute_key_action(prior);
}

}  // namespace

bool bash_handle_readline_key(ic_keycode_t key, Shell* shell) {
    auto& state = readline_state();
    if (state.active_bindings.empty() && state.saved_key_actions.empty()) {
        return false;
    }

    const std::string keymap = active_keymap_name(shell);
    const auto km_it = state.active_bindings.find(keymap);
    if (km_it == state.active_bindings.end() || km_it->second.empty()) {
        state.consecutive_macro_expansions = 0;
        return fallback_saved_action(state, key, keymap);
    }

    const auto& bindings = km_it->second;
    std::vector<ic_keycode_t> sequence = {key};

    const DecodedBinding* exact_match = nullptr;
    size_t exact_match_len = 0;

    while (true) {
        bool has_longer_prefix = false;
        for (const auto& entry : bindings) {
            if (entry.keys.size() < sequence.size()) {
                continue;
            }
            bool matches_prefix = true;
            for (size_t i = 0; i < sequence.size(); ++i) {
                if (entry.keys[i] != sequence[i]) {
                    matches_prefix = false;
                    break;
                }
            }
            if (!matches_prefix) {
                continue;
            }
            if (entry.keys.size() == sequence.size()) {
                exact_match = &entry;
                exact_match_len = sequence.size();
            } else {
                has_longer_prefix = true;
            }
        }

        if (!has_longer_prefix) {
            break;
        }

        ic_keycode_t next_key = IC_KEY_NONE;
        if (!ic_read_next_key_timeout(kChordFollowupTimeoutMs, &next_key) ||
            next_key == IC_KEY_NONE) {
            break;
        }
        sequence.push_back(next_key);
    }

    if (exact_match != nullptr) {
        if (sequence.size() > exact_match_len) {
            (void)ic_push_key_sequence(sequence.data() + exact_match_len,
                                       sequence.size() - exact_match_len);
        }
        // The command can call bind, which replaces the stored bindings.
        const DecodedBinding binding = *exact_match;
        return execute_decoded_binding(binding, state, shell);
    }

    if (sequence.size() > 1) {
        (void)ic_push_key_sequence(sequence.data() + 1, sequence.size() - 1);
    }
    state.consecutive_macro_expansions = 0;
    return fallback_saved_action(state, key, keymap);
}

int bind_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args,
            {"Usage: bind [-lpsvPSVX] [-m keymap] [-f filename] [-q name] [-u name] [-r keyseq] "
             "[-x keyseq:shell-command] [readline-line ...]",
             "Set or display Readline key bindings and variables."})) {
        return 0;
    }

    std::string keymap = "emacs";
    bool list_functions = false;
    bool print_functions = false;
    bool print_functions_reusable = false;
    bool print_macros = false;
    bool print_macros_reusable = false;
    bool print_vars = false;
    bool print_vars_reusable = false;
    bool print_shell_cmds = false;
    std::vector<std::string> query_funcs;
    std::vector<std::string> unbind_funcs;
    std::vector<std::string> remove_keys;
    std::vector<std::string> shell_specs;
    std::vector<std::string> bind_files;
    std::vector<std::string> readline_lines;

    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            while (i < args.size()) {
                readline_lines.push_back(args[i]);
                ++i;
            }
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            readline_lines.push_back(arg);
            ++i;
            continue;
        }

        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            auto consume_value = [&](std::string& dest) -> bool {
                if (j + 1 < arg.size()) {
                    dest = arg.substr(j + 1);
                    j = arg.size();
                    return true;
                }
                if (i + 1 >= args.size()) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "bind",
                                 std::string("-") + opt + ": option requires an argument",
                                 {}});
                    return false;
                }
                dest = args[++i];
                j = arg.size();
                return true;
            };

            std::string value;
            switch (opt) {
                case 'm':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    if (std::find(kKeymapNames.begin(), kKeymapNames.end(), value) ==
                        kKeymapNames.end()) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     "bind",
                                     "`" + value + "': invalid keymap name",
                                     {}});
                        return 1;
                    }
                    keymap = normalize_keymap(value);
                    break;
                case 'l':
                    list_functions = true;
                    break;
                case 'p':
                    print_functions_reusable = true;
                    break;
                case 'P':
                    print_functions = true;
                    break;
                case 's':
                    print_macros_reusable = true;
                    break;
                case 'S':
                    print_macros = true;
                    break;
                case 'v':
                    print_vars_reusable = true;
                    break;
                case 'V':
                    print_vars = true;
                    break;
                case 'X':
                    print_shell_cmds = true;
                    break;
                case 'f':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    bind_files.push_back(std::move(value));
                    break;
                case 'q':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    query_funcs.push_back(std::move(value));
                    break;
                case 'u':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    unbind_funcs.push_back(std::move(value));
                    break;
                case 'r':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    remove_keys.push_back(std::move(value));
                    break;
                case 'x':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    shell_specs.push_back(std::move(value));
                    break;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "bind",
                                 std::string("invalid option: -") + opt,
                                 {}});
                    return 2;
            }
        }
        ++i;
    }

    auto& state = readline_state();
    int status = 0;

    if (list_functions) {
        for (const char* fn : bash_readline::kReadlineFunctions) {
            std::cout << fn << '\n';
        }
    }

    if (print_functions || print_functions_reusable) {
        const auto km_it = state.function_bindings.find(keymap);
        if (km_it != state.function_bindings.end()) {
            for (const auto& [keyseq, fn] : km_it->second) {
                if (print_functions_reusable) {
                    std::cout << keyseq << ": " << fn << '\n';
                } else {
                    std::cout << fn << " can be found on " << keyseq << ".\n";
                }
            }
        }
    }

    if (print_macros || print_macros_reusable) {
        const auto km_it = state.macro_bindings.find(keymap);
        if (km_it != state.macro_bindings.end()) {
            for (const auto& [keyseq, macro] : km_it->second) {
                if (print_macros_reusable) {
                    std::cout << keyseq << ": \"" << macro << "\"\n";
                } else {
                    std::cout << bash_readline::strip_matching_quotes(keyseq) << " outputs "
                              << macro << '\n';
                }
            }
        }
    }

    if (print_vars || print_vars_reusable) {
        sync_readline_variables_from_runtime(shell);
        for (const auto& [name, val] : state.variables) {
            if (print_vars_reusable) {
                std::cout << "set " << name << ' ' << val << '\n';
            } else {
                std::cout << name << " is set to `" << val << "'\n";
            }
        }
    }

    if (print_shell_cmds) {
        const auto km_it = state.shell_bindings.find(keymap);
        if (km_it != state.shell_bindings.end()) {
            for (const auto& [keyseq, cmd] : km_it->second) {
                std::cout << keyseq << " \"" << escape_double_quotes(cmd) << "\"\n";
            }
        }
    }

    for (const auto& fn : query_funcs) {
        std::vector<std::string> keys;
        const auto km_it = state.function_bindings.find(keymap);
        if (km_it != state.function_bindings.end()) {
            for (const auto& [keyseq, target] : km_it->second) {
                if (target == fn) {
                    keys.push_back(keyseq);
                }
            }
        }
        const bool known = is_readline_function(fn);
        if (!known && keys.empty()) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", fn + ": unknown function name", {}});
            status = 1;
        } else if (keys.empty()) {
            std::cout << fn << " is not bound to any keys.\n";
        } else {
            std::cout << fn << " can be invoked via ";
            for (size_t k = 0; k < keys.size(); ++k) {
                if (k > 0) {
                    std::cout << ", ";
                }
                std::cout << keys[k];
            }
            std::cout << ".\n";
        }
    }

    bool modified_bindings = false;
    for (const auto& fn : unbind_funcs) {
        if (!is_readline_function(fn)) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", fn + ": unknown function name", {}});
            status = 1;
            continue;
        }
        auto km_it = state.function_bindings.find(keymap);
        if (km_it != state.function_bindings.end()) {
            for (auto it = km_it->second.begin(); it != km_it->second.end();) {
                if (it->second == fn) {
                    it = km_it->second.erase(it);
                    modified_bindings = true;
                } else {
                    ++it;
                }
            }
        }
    }

    for (const auto& raw_key : remove_keys) {
        const std::string quoted =
            bash_readline::has_outer_quotes(raw_key) ? raw_key : ("\"" + raw_key + "\"");
        const auto target_codes = bash_readline::decode_readline_keyseq(quoted);

        auto erase_matching = [&](std::map<std::string, std::string>& table) {
            if (table.erase(raw_key) > 0) {
                modified_bindings = true;
            }
            if (table.erase(quoted) > 0) {
                modified_bindings = true;
            }
            if (!target_codes.empty()) {
                for (auto it = table.begin(); it != table.end();) {
                    if (bash_readline::decode_readline_keyseq(it->first) == target_codes) {
                        it = table.erase(it);
                        modified_bindings = true;
                    } else {
                        ++it;
                    }
                }
            }
        };

        erase_matching(state.function_bindings[keymap]);
        erase_matching(state.macro_bindings[keymap]);
        erase_matching(state.shell_bindings[keymap]);
    }

    if (modified_bindings) {
        rebuild_active_bindings(state);
    }

    for (const auto& file_path : bind_files) {
        std::ifstream input(file_path);
        if (!input.is_open()) {
            print_error({ErrorType::FILE_NOT_FOUND, "bind", file_path + ": cannot read file", {}});
            status = 1;
            continue;
        }
        std::string line;
        while (std::getline(input, line)) {
            (void)apply_bind_line(line, keymap, shell);
        }
    }

    for (const auto& spec : shell_specs) {
        if (!apply_bind_shell_command(spec, keymap)) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", "invalid binding: " + spec, {}});
            status = 1;
        }
    }

    for (const auto& line : readline_lines) {
        // As in Bash, a line that Readline rejects does not change the status.
        if (!apply_bind_line(line, keymap, shell)) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", "invalid binding: " + line, {}});
        }
    }

    return status;
}
