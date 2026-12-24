/*
  bash_readline_commands.cpp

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

#include "bash_readline_commands.h"

#include <dirent.h>
#include <fnmatch.h>
#include <glob.h>
#include <sys/stat.h>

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

#include "builtin.h"
#include "builtin_help.h"
#include "cjsh_completions.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "exec.h"
#include "interpreter.h"
#include "isocline/isocline.h"
#include "keybindings.h"
#include "keycodes.h"
#include "shell.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "variable_manager.h"

namespace {

constexpr std::array<const char*, 34> kReadlineFunctions = {
    "abort",
    "accept-line",
    "backward-char",
    "backward-delete-char",
    "backward-kill-line",
    "backward-kill-word",
    "backward-word",
    "beginning-of-history",
    "beginning-of-line",
    "clear-screen",
    "complete",
    "delete-char",
    "emacs-editing-mode",
    "end-of-history",
    "end-of-line",
    "forward-char",
    "forward-search-history",
    "forward-word",
    "kill-line",
    "kill-word",
    "next-history",
    "possible-completions",
    "previous-history",
    "redraw-current-line",
    "reverse-search-history",
    "self-insert",
    "shell-expand-line",
    "transpose-chars",
    "undo",
    "unix-line-discard",
    "unix-word-rubout",
    "vi-editing-mode",
    "vi-movement-mode",
    "yank-last-arg",
};

constexpr std::array<const char*, 9> kCompOptNames = {
    "bashdefault", "default", "dirnames", "filenames", "fullquote",
    "noquote",     "nosort",  "nospace",  "plusdirs",
};

constexpr std::array<const char*, 22> kShellKeywords = {
    "!",   "[[",       "]]", "case", "coproc", "do",   "done", "elif",  "else",  "esac", "fi",
    "for", "function", "if", "in",   "select", "then", "time", "until", "while", "{",    "}",
};

constexpr std::array<const char*, 20> kShoptNames = {
    "assoc_expand_once",
    "autocd",
    "cdspell",
    "cmdhist",
    "dotglob",
    "extdebug",
    "extglob",
    "failglob",
    "globasciiranges",
    "globstar",
    "histappend",
    "huponexit",
    "interactive_comments",
    "lastpipe",
    "nocaseglob",
    "nocasematch",
    "nullglob",
    "patsub_replacement",
    "progcomp",
    "sourcepath",
};

constexpr std::array<const char*, 22> kSetoptNames = {
    "allexport", "braceexpand", "emacs",   "errexit",   "errtrace",  "functrace",
    "globstar",  "hashall",     "history", "huponexit", "ignoreeof", "interactive-comments",
    "monitor",   "noclobber",   "noexec",  "noglob",    "nounset",   "physical",
    "pipefail",  "posix",       "verbose", "vi",
};

constexpr std::string_view kDefaultCompWordbreaks = " \t\n\"'><=;|&(:";
constexpr long kChordFollowupTimeoutMs = 1500;
constexpr int kMaxConsecutiveMacroExpansions = 64;
constexpr int kMaxCompletionRetries = 8;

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

std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string trim_ascii(std::string_view text) {
    size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start])) != 0) {
        ++start;
    }
    size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

bool has_outer_quotes(std::string_view text) {
    return text.size() >= 2 && ((text.front() == '"' && text.back() == '"') ||
                                (text.front() == '\'' && text.back() == '\''));
}

std::string strip_matching_quotes(std::string_view text) {
    std::string trimmed = trim_ascii(text);
    if (has_outer_quotes(trimmed)) {
        return trimmed.substr(1, trimmed.size() - 2);
    }
    return trimmed;
}

int hex_digit_value(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
        return 10 + (ch - 'A');
    }
    return -1;
}

uint8_t decode_single_escaped_byte(std::string_view text, size_t& pos) {
    if (pos >= text.size()) {
        return 0;
    }
    const char ch = text[pos++];
    switch (ch) {
        case 'a':
            return 0x07;
        case 'b':
            return 0x08;
        case 'd':
            return 0x7f;
        case 'e':
            return 0x1b;
        case 'f':
            return 0x0c;
        case 'n':
            return 0x0a;
        case 'r':
            return 0x0d;
        case 't':
            return 0x09;
        case 'v':
            return 0x0b;
        case '\\':
            return static_cast<uint8_t>('\\');
        case '"':
            return static_cast<uint8_t>('"');
        case '\'':
            return static_cast<uint8_t>('\'');
        case 'x': {
            int val = 0;
            int digits = 0;
            while (pos < text.size() && digits < 2) {
                const int d = hex_digit_value(text[pos]);
                if (d < 0) {
                    break;
                }
                val = (val << 4) | d;
                ++pos;
                ++digits;
            }
            if (digits == 0) {
                return static_cast<uint8_t>('x');
            }
            return static_cast<uint8_t>(val & 0xff);
        }
        default:
            break;
    }

    if (ch >= '0' && ch <= '7') {
        int val = ch - '0';
        int digits = 1;
        while (pos < text.size() && digits < 3 && text[pos] >= '0' && text[pos] <= '7') {
            val = (val << 3) | (text[pos] - '0');
            ++pos;
            ++digits;
        }
        return static_cast<uint8_t>(val & 0xff);
    }

    return static_cast<uint8_t>(ch);
}

uint8_t apply_ctrl_modifier(uint8_t byte) {
    if (byte == '?') {
        return 0x7f;
    }
    if (byte == '@' || byte == ' ') {
        return 0x00;
    }
    const unsigned char upper = static_cast<unsigned char>(std::toupper(byte));
    return static_cast<uint8_t>(upper & 0x1f);
}

// Decode a Readline escape sequence string into raw terminal bytes.
std::string decode_readline_bytes(std::string_view inner) {
    std::string bytes;
    bytes.reserve(inner.size());

    size_t i = 0;
    while (i < inner.size()) {
        if (inner[i] != '\\' || i + 1 >= inner.size()) {
            bytes.push_back(inner[i++]);
            continue;
        }

        if (i + 2 < inner.size() && inner[i + 1] == 'M' && inner[i + 2] == '-') {
            bytes.push_back('\x1b');
            i += 3;
            continue;
        }

        if (i + 2 < inner.size() && inner[i + 1] == 'C' && inner[i + 2] == '-') {
            i += 3;
            if (i >= inner.size()) {
                break;
            }
            uint8_t target = 0;
            if (inner[i] == '\\' && i + 1 < inner.size()) {
                ++i;
                target = decode_single_escaped_byte(inner, i);
            } else {
                target = static_cast<uint8_t>(inner[i++]);
            }
            bytes.push_back(static_cast<char>(apply_ctrl_modifier(target)));
            continue;
        }

        ++i;
        bytes.push_back(static_cast<char>(decode_single_escaped_byte(inner, i)));
    }

    return bytes;
}

std::string decode_readline_macro_bytes(std::string_view raw_macro) {
    return decode_readline_bytes(strip_matching_quotes(raw_macro));
}

ic_keycode_t normalize_alt_byte(uint8_t byte) {
    if (byte == 0x7f) {
        return IC_KEY_WITH_ALT(IC_KEY_BACKSP);
    }
    if (byte == '\r') {
        return IC_KEY_LINEFEED;
    }
    if (byte == '>') {
        return IC_KEY_PAGEDOWN;
    }
    if (byte == '<') {
        return IC_KEY_PAGEUP;
    }
    return IC_KEY_WITH_ALT(static_cast<ic_keycode_t>(byte));
}

ic_keycode_t normalize_plain_byte(uint8_t byte) {
    if (byte == 0x00) {
        return IC_KEY_CTRL_SPACE;
    }
    if (byte == 0x7f) {
        return IC_KEY_BACKSP;
    }
    if (byte == 0x1f) {
        return IC_KEY_WITH_CTRL(static_cast<ic_keycode_t>('_'));
    }
    return static_cast<ic_keycode_t>(byte);
}

bool decode_csi_sequence(const std::string& bytes, size_t& pos, ic_keycode_t& out_key) {
    // Caller sits at ESC followed by '['.
    size_t i = pos + 2;
    if (i >= bytes.size()) {
        return false;
    }

    const char first = bytes[i];
    switch (first) {
        case 'A':
            out_key = IC_KEY_UP;
            pos = i + 1;
            return true;
        case 'B':
            out_key = IC_KEY_DOWN;
            pos = i + 1;
            return true;
        case 'C':
            out_key = IC_KEY_RIGHT;
            pos = i + 1;
            return true;
        case 'D':
            out_key = IC_KEY_LEFT;
            pos = i + 1;
            return true;
        case 'H':
            out_key = IC_KEY_HOME;
            pos = i + 1;
            return true;
        case 'F':
            out_key = IC_KEY_END;
            pos = i + 1;
            return true;
        case 'Z':
            out_key = IC_KEY_SHIFT_TAB;
            pos = i + 1;
            return true;
        default:
            break;
    }

    int num1 = 0;
    bool has_num1 = false;
    while (i < bytes.size() && bytes[i] >= '0' && bytes[i] <= '9') {
        num1 = num1 * 10 + (bytes[i] - '0');
        has_num1 = true;
        ++i;
    }

    int num2 = 0;
    bool has_num2 = false;
    if (i < bytes.size() && bytes[i] == ';') {
        ++i;
        while (i < bytes.size() && bytes[i] >= '0' && bytes[i] <= '9') {
            num2 = num2 * 10 + (bytes[i] - '0');
            has_num2 = true;
            ++i;
        }
    }

    if (i >= bytes.size() || !has_num1) {
        return false;
    }

    const char final_ch = bytes[i];
    ic_keycode_t mods = 0;
    if (has_num2 && num2 >= 2) {
        const int mask = num2 - 1;
        if ((mask & 1) != 0) {
            mods |= IC_KEY_MOD_SHIFT;
        }
        if ((mask & 2) != 0) {
            mods |= IC_KEY_MOD_ALT;
        }
        if ((mask & 4) != 0) {
            mods |= IC_KEY_MOD_CTRL;
        }
    }

    ic_keycode_t base = IC_KEY_NONE;
    if (final_ch == '~') {
        switch (num1) {
            case 1:
            case 7:
                base = IC_KEY_HOME;
                break;
            case 2:
                base = IC_KEY_INS;
                break;
            case 3:
                base = IC_KEY_DEL;
                break;
            case 4:
            case 8:
                base = IC_KEY_END;
                break;
            case 5:
                base = IC_KEY_PAGEUP;
                break;
            case 6:
                base = IC_KEY_PAGEDOWN;
                break;
            case 11:
                base = IC_KEY_F1;
                break;
            case 12:
                base = IC_KEY_F2;
                break;
            case 13:
                base = IC_KEY_F3;
                break;
            case 14:
                base = IC_KEY_F4;
                break;
            case 15:
                base = IC_KEY_F5;
                break;
            case 17:
                base = IC_KEY_F6;
                break;
            case 18:
                base = IC_KEY_F7;
                break;
            case 19:
                base = IC_KEY_F8;
                break;
            case 20:
                base = IC_KEY_F9;
                break;
            case 21:
                base = IC_KEY_F10;
                break;
            case 23:
                base = IC_KEY_F11;
                break;
            case 24:
                base = IC_KEY_F12;
                break;
            default:
                return false;
        }
    } else if (num1 == 1) {
        switch (final_ch) {
            case 'A':
                base = IC_KEY_UP;
                break;
            case 'B':
                base = IC_KEY_DOWN;
                break;
            case 'C':
                base = IC_KEY_RIGHT;
                break;
            case 'D':
                base = IC_KEY_LEFT;
                break;
            case 'H':
                base = IC_KEY_HOME;
                break;
            case 'F':
                base = IC_KEY_END;
                break;
            default:
                return false;
        }
    } else {
        return false;
    }

    out_key = base | mods;
    pos = i + 1;
    return true;
}

bool decode_ss3_sequence(const std::string& bytes, size_t& pos, ic_keycode_t& out_key) {
    if (pos + 2 >= bytes.size() || bytes[pos + 1] != 'O') {
        return false;
    }
    switch (bytes[pos + 2]) {
        case 'A':
            out_key = IC_KEY_UP;
            break;
        case 'B':
            out_key = IC_KEY_DOWN;
            break;
        case 'C':
            out_key = IC_KEY_RIGHT;
            break;
        case 'D':
            out_key = IC_KEY_LEFT;
            break;
        case 'H':
            out_key = IC_KEY_HOME;
            break;
        case 'F':
            out_key = IC_KEY_END;
            break;
        case 'P':
            out_key = IC_KEY_F1;
            break;
        case 'Q':
            out_key = IC_KEY_F2;
            break;
        case 'R':
            out_key = IC_KEY_F3;
            break;
        case 'S':
            out_key = IC_KEY_F4;
            break;
        default:
            return false;
    }
    pos += 3;
    return true;
}

std::vector<ic_keycode_t> decode_named_keyname(std::string_view spec) {
    bool ctrl = false;
    bool meta = false;
    std::string remaining = trim_ascii(spec);

    while (!remaining.empty()) {
        std::string lower = to_lower_ascii(remaining);
        if (lower.rfind("control-", 0) == 0) {
            ctrl = true;
            remaining.erase(0, 8);
        } else if (lower.rfind("ctrl-", 0) == 0) {
            ctrl = true;
            remaining.erase(0, 5);
        } else if (lower.rfind("c-", 0) == 0) {
            ctrl = true;
            remaining.erase(0, 2);
        } else if (lower.rfind("meta-", 0) == 0) {
            meta = true;
            remaining.erase(0, 5);
        } else if (lower.rfind("alt-", 0) == 0) {
            meta = true;
            remaining.erase(0, 4);
        } else if (lower.rfind("m-", 0) == 0) {
            meta = true;
            remaining.erase(0, 2);
        } else {
            break;
        }
    }

    if (remaining.empty()) {
        return {};
    }

    const std::string lower = to_lower_ascii(remaining);
    ic_keycode_t base = IC_KEY_NONE;
    if (lower == "tab") {
        base = IC_KEY_TAB;
    } else if (lower == "ret" || lower == "return") {
        base = IC_KEY_ENTER;
    } else if (lower == "lfd" || lower == "newline") {
        base = IC_KEY_LINEFEED;
    } else if (lower == "esc" || lower == "escape") {
        base = IC_KEY_ESC;
    } else if (lower == "spc" || lower == "space") {
        base = IC_KEY_SPACE;
    } else if (lower == "del" || lower == "rubout" || lower == "backspace") {
        base = IC_KEY_BACKSP;
    } else if (remaining.size() == 1) {
        const uint8_t ch = static_cast<uint8_t>(remaining[0]);
        base = ctrl ? normalize_plain_byte(apply_ctrl_modifier(ch)) : normalize_plain_byte(ch);
        ctrl = false;
    } else {
        return {};
    }

    if (ctrl) {
        if (base == IC_KEY_SPACE) {
            base = IC_KEY_CTRL_SPACE;
        } else {
            base = IC_KEY_WITH_CTRL(base);
        }
    }
    if (meta) {
        if (base < 0x80) {
            base = normalize_alt_byte(static_cast<uint8_t>(base));
        } else {
            base = IC_KEY_WITH_ALT(base);
        }
    }
    return {base};
}

// Convert a Readline keyseq string into isocline keycodes matching tty_read_timeout.
std::vector<ic_keycode_t> decode_readline_keyseq(std::string_view raw_keyseq) {
    const std::string trimmed = trim_ascii(raw_keyseq);
    if (trimmed.empty()) {
        return {};
    }

    if (!has_outer_quotes(trimmed) && trimmed.find('\\') == std::string::npos) {
        auto named = decode_named_keyname(trimmed);
        if (!named.empty()) {
            return named;
        }
    }

    const std::string inner = strip_matching_quotes(trimmed);
    const std::string bytes = decode_readline_bytes(inner);
    std::vector<ic_keycode_t> keys;

    size_t i = 0;
    while (i < bytes.size()) {
        const uint8_t b = static_cast<uint8_t>(bytes[i]);
        if (b == 0x1b) {
            if (i + 1 >= bytes.size()) {
                keys.push_back(IC_KEY_ESC);
                ++i;
                continue;
            }
            ic_keycode_t seq_key = IC_KEY_NONE;
            if (bytes[i + 1] == '[' && decode_csi_sequence(bytes, i, seq_key)) {
                keys.push_back(seq_key);
                continue;
            }
            if (bytes[i + 1] == 'O' && decode_ss3_sequence(bytes, i, seq_key)) {
                keys.push_back(seq_key);
                continue;
            }
            const uint8_t next = static_cast<uint8_t>(bytes[i + 1]);
            keys.push_back(normalize_alt_byte(next));
            i += 2;
            continue;
        }

        if (b < 0x80) {
            keys.push_back(normalize_plain_byte(b));
            ++i;
            continue;
        }

        uint32_t cp = b;
        size_t extra = 0;
        if ((b & 0xe0) == 0xc0) {
            cp = b & 0x1f;
            extra = 1;
        } else if ((b & 0xf0) == 0xe0) {
            cp = b & 0x0f;
            extra = 2;
        } else if ((b & 0xf8) == 0xf0) {
            cp = b & 0x07;
            extra = 3;
        }
        bool valid_utf8 = extra > 0 && i + extra < bytes.size();
        for (size_t k = 1; valid_utf8 && k <= extra; ++k) {
            const uint8_t cont = static_cast<uint8_t>(bytes[i + k]);
            if ((cont & 0xc0) != 0x80) {
                valid_utf8 = false;
            } else {
                cp = (cp << 6) | (cont & 0x3f);
            }
        }
        if (valid_utf8) {
            keys.push_back(ic_key_unicode(cp));
            i += extra + 1;
        } else {
            keys.push_back(static_cast<ic_keycode_t>(b));
            ++i;
        }
    }

    return keys;
}

bool split_binding_spec(std::string_view spec, std::string& keyseq_out, std::string& target_out) {
    std::string trimmed = trim_ascii(spec);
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
        keyseq_out = trim_ascii(std::string_view(trimmed).substr(0, colon));
    }

    target_out = trim_ascii(std::string_view(trimmed).substr(colon + 1));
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
        auto keys = decode_readline_keyseq(raw_keyseq);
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
            add_binding(keymap, keyseq, BindKind::Macro, decode_readline_macro_bytes(macro));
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

std::optional<bool> parse_readline_bool(std::string_view value) {
    const std::string lower = to_lower_ascii(trim_ascii(value));
    if (lower == "on" || lower == "1" || lower == "true") {
        return true;
    }
    if (lower == "off" || lower == "0" || lower == "false") {
        return false;
    }
    return std::nullopt;
}

void apply_readline_variable(const std::string& var_name, const std::string& raw_value,
                             Shell* shell) {
    auto& state = readline_state();
    const std::string lower_name = to_lower_ascii(var_name);
    const std::string lower_val = to_lower_ascii(raw_value);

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

    if (lower_name == "completion-ignore-case") {
        if (auto enabled = parse_readline_bool(raw_value); enabled.has_value()) {
            state.variables["completion-ignore-case"] = *enabled ? "on" : "off";
            set_completion_case_sensitive(!*enabled);
        } else {
            state.variables[var_name] = raw_value;
        }
        return;
    }

    if (lower_name == "show-all-if-ambiguous") {
        if (auto enabled = parse_readline_bool(raw_value); enabled.has_value()) {
            state.variables["show-all-if-ambiguous"] = *enabled ? "on" : "off";
            (void)ic_enable_auto_tab(*enabled);
        } else {
            state.variables[var_name] = raw_value;
        }
        return;
    }

    if (lower_name == "bell-style") {
        state.variables["bell-style"] = lower_val;
        (void)ic_enable_beep(lower_val != "none");
        return;
    }

    if (auto enabled = parse_readline_bool(raw_value); enabled.has_value()) {
        state.variables[var_name] = *enabled ? "on" : "off";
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
    std::string trimmed = trim_ascii(line);
    if (trimmed.empty() || trimmed.front() == '#') {
        return true;
    }

    if (trimmed.rfind("set ", 0) == 0 || trimmed.rfind("set\t", 0) == 0) {
        std::string rest = trim_ascii(std::string_view(trimmed).substr(3));
        size_t sep = rest.find_first_of(" \t");
        if (sep == std::string::npos) {
            return false;
        }
        const std::string var_name = rest.substr(0, sep);
        const std::string var_value = trim_ascii(std::string_view(rest).substr(sep + 1));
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
        state.macro_bindings[keymap][keyseq] = strip_matching_quotes(target);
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
    command = strip_matching_quotes(command);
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

    bool point_applied = false;
    if (cjsh_env::shell_variable_is_set("READLINE_POINT")) {
        const std::string raw_point = cjsh_env::get_shell_variable_value("READLINE_POINT");
        size_t new_pos = 0;
        if ((buffer_updated || raw_point != original_point) &&
            parse_point_value(raw_point, new_pos)) {
            (void)ic_set_cursor_pos(new_pos);
            point_applied = true;
        }
    }
    if (!point_applied && cjsh_env::shell_variable_is_set("CJSH_POINT")) {
        const std::string raw_point = cjsh_env::get_shell_variable_value("CJSH_POINT");
        size_t new_pos = 0;
        if ((buffer_updated || raw_point != original_point) &&
            parse_point_value(raw_point, new_pos)) {
            (void)ic_set_cursor_pos(new_pos);
        }
    }

    (void)cjsh_env::unset_shell_variable_value("READLINE_LINE");
    (void)cjsh_env::unset_shell_variable_value("READLINE_POINT");
    (void)cjsh_env::unset_shell_variable_value("READLINE_MARK");
    (void)cjsh_env::unset_shell_variable_value("CJSH_LINE");
    (void)cjsh_env::unset_shell_variable_value("CJSH_POINT");
    return true;
}

bool execute_shell_expand_line(Shell* shell) {
    if (shell == nullptr) {
        return false;
    }
    const char* buffer = ic_get_buffer();
    if (buffer == nullptr || buffer[0] == '\0') {
        return true;
    }
    const std::string original(buffer);
    const bool terminal_suspended = ic_suspend_readline_terminal();
    const std::string expand_cmd = "builtin printf '%s' " + original;
    auto captured = exec_utils::execute_with_stdout_capture(
        [&]() -> int { return shell->execute(expand_cmd); }, true);
    if (terminal_suspended) {
        (void)ic_resume_readline_terminal();
    }
    if (captured.exit_code == 0) {
        (void)ic_set_buffer(captured.output.c_str());
    }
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

struct CompSpec {
    std::string function_name;
    std::string wordlist;
    std::string command_string;
    std::string glob_pattern;
    std::string prefix;
    std::string suffix;
    std::string filter_pattern;
    std::vector<std::string> actions;
    std::vector<std::string> options;
};

struct ProgrammableCompletionRegistry {
    std::map<std::string, CompSpec> commands;
    std::optional<CompSpec> default_spec;
    std::optional<CompSpec> empty_spec;
    std::optional<CompSpec> initial_spec;
};

ProgrammableCompletionRegistry& completion_registry() {
    static ProgrammableCompletionRegistry registry;
    return registry;
}

struct ActiveCompletionOptions {
    std::vector<std::string>* options = nullptr;
};

ActiveCompletionOptions*& active_completion_options() {
    static ActiveCompletionOptions* current = nullptr;
    return current;
}

struct ScopedActiveCompletionOptions {
    ActiveCompletionOptions* previous;
    ActiveCompletionOptions frame;

    explicit ScopedActiveCompletionOptions(std::vector<std::string>* opts)
        : previous(active_completion_options()), frame{opts} {
        active_completion_options() = &frame;
    }
    ~ScopedActiveCompletionOptions() {
        active_completion_options() = previous;
    }
};

bool is_valid_compopt_name(std::string_view opt) {
    return std::find(kCompOptNames.begin(), kCompOptNames.end(), opt) != kCompOptNames.end();
}

std::string shell_quote_arg(const std::string& value) {
    std::string out = "'";
    for (char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
}

std::string format_compspec(const CompSpec& spec, const std::string& target,
                            const char* special_flag = nullptr) {
    std::string line = "complete";
    for (const char* opt : kCompOptNames) {
        if (std::find(spec.options.begin(), spec.options.end(), opt) != spec.options.end()) {
            line.append(" -o ");
            line.append(opt);
        }
    }
    for (const auto& act : spec.actions) {
        line.append(" -A ");
        line.append(act);
    }
    if (!spec.glob_pattern.empty()) {
        line.append(" -G ");
        line.append(shell_quote_arg(spec.glob_pattern));
    }
    if (!spec.wordlist.empty()) {
        line.append(" -W ");
        line.append(shell_quote_arg(spec.wordlist));
    }
    if (!spec.command_string.empty()) {
        line.append(" -C ");
        line.append(shell_quote_arg(spec.command_string));
    }
    if (!spec.function_name.empty()) {
        line.append(" -F ");
        line.append(spec.function_name);
    }
    if (!spec.prefix.empty()) {
        line.append(" -P ");
        line.append(shell_quote_arg(spec.prefix));
    }
    if (!spec.suffix.empty()) {
        line.append(" -S ");
        line.append(shell_quote_arg(spec.suffix));
    }
    if (!spec.filter_pattern.empty()) {
        line.append(" -X ");
        line.append(shell_quote_arg(spec.filter_pattern));
    }
    if (special_flag != nullptr) {
        line.push_back(' ');
        line.append(special_flag);
    } else if (!target.empty()) {
        line.push_back(' ');
        line.append(target);
    }
    return line;
}

bool add_unique_item(std::vector<std::string>& items, const std::string& value) {
    if (std::find(items.begin(), items.end(), value) == items.end()) {
        items.push_back(value);
        return true;
    }
    return false;
}

void remove_item(std::vector<std::string>& items, std::string_view value) {
    items.erase(std::remove(items.begin(), items.end(), value), items.end());
}

bool spec_has_option(const CompSpec& spec, std::string_view opt) {
    return std::find(spec.options.begin(), spec.options.end(), opt) != spec.options.end();
}

void print_compopt_line(const std::vector<std::string>& options, const std::string& target,
                        const char* special_flag = nullptr) {
    std::cout << "compopt";
    for (const char* name : kCompOptNames) {
        const bool enabled = std::find(options.begin(), options.end(), name) != options.end();
        std::cout << (enabled ? " -o " : " +o ") << name;
    }
    if (special_flag != nullptr) {
        std::cout << ' ' << special_flag;
    } else if (!target.empty()) {
        std::cout << ' ' << target;
    }
    std::cout << '\n';
}

std::string action_for_short_flag(char opt) {
    switch (opt) {
        case 'a':
            return "alias";
        case 'b':
            return "builtin";
        case 'c':
            return "command";
        case 'd':
            return "directory";
        case 'e':
            return "export";
        case 'f':
            return "file";
        case 'g':
            return "group";
        case 'j':
            return "job";
        case 'k':
            return "keyword";
        case 's':
            return "service";
        case 'u':
            return "user";
        case 'v':
            return "variable";
        default:
            return {};
    }
}

struct ParsedCompArgs {
    CompSpec spec;
    bool has_spec_flags = false;
    bool print_mode = false;
    bool remove_mode = false;
    bool default_flag = false;
    bool empty_flag = false;
    bool initial_flag = false;
    std::vector<std::string> operands;
};

bool parse_comp_args(const std::vector<std::string>& args, bool is_complete, const char* cmd_name,
                     ParsedCompArgs& out) {
    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            break;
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
                                 cmd_name,
                                 std::string("-") + opt + ": option requires an argument",
                                 {}});
                    return false;
                }
                dest = args[++i];
                j = arg.size();
                return true;
            };

            std::string short_action = action_for_short_flag(opt);
            if (!short_action.empty()) {
                (void)add_unique_item(out.spec.actions, short_action);
                out.has_spec_flags = true;
                continue;
            }

            if (is_complete) {
                if (opt == 'p') {
                    out.print_mode = true;
                    continue;
                }
                if (opt == 'r') {
                    out.remove_mode = true;
                    continue;
                }
                if (opt == 'D') {
                    out.default_flag = true;
                    continue;
                }
                if (opt == 'E') {
                    out.empty_flag = true;
                    continue;
                }
                if (opt == 'I') {
                    out.initial_flag = true;
                    continue;
                }
            }

            std::string value;
            switch (opt) {
                case 'F':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.function_name = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'W':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.wordlist = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'C':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.command_string = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'G':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.glob_pattern = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'P':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.prefix = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'S':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.suffix = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'X':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.filter_pattern = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'A':
                    if (!consume_value(value)) {
                        return false;
                    }
                    (void)add_unique_item(out.spec.actions, value);
                    out.has_spec_flags = true;
                    break;
                case 'o':
                    if (!consume_value(value)) {
                        return false;
                    }
                    if (!is_valid_compopt_name(value)) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     cmd_name,
                                     value + ": invalid option name",
                                     {}});
                        return false;
                    }
                    (void)add_unique_item(out.spec.options, value);
                    out.has_spec_flags = true;
                    break;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 cmd_name,
                                 std::string("invalid option: -") + opt,
                                 {}});
                    return false;
            }
        }
        ++i;
    }

    while (i < args.size()) {
        out.operands.push_back(args[i]);
        ++i;
    }
    return true;
}

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

void split_wordlist(const std::string& wordlist, std::vector<std::string>& out) {
    std::string ifs_storage;
    const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
    const std::string_view delims = ifs.empty() ? std::string_view(" \t\n") : ifs;

    std::string current;
    bool in_single = false;
    bool in_double = false;
    bool escaped = false;
    bool has_token = false;

    for (char ch : wordlist) {
        if (escaped) {
            current.push_back(ch);
            escaped = false;
            has_token = true;
            continue;
        }
        if (!in_single && ch == '\\') {
            escaped = true;
            has_token = true;
            continue;
        }
        if (!in_double && ch == '\'') {
            in_single = !in_single;
            has_token = true;
            continue;
        }
        if (!in_single && ch == '"') {
            in_double = !in_double;
            has_token = true;
            continue;
        }
        if (!in_single && !in_double && delims.find(ch) != std::string_view::npos) {
            if (has_token) {
                out.push_back(std::move(current));
                current.clear();
                has_token = false;
            }
            continue;
        }
        current.push_back(ch);
        has_token = true;
    }
    if (has_token) {
        out.push_back(std::move(current));
    }
}

void collect_file_completions(const std::string& word, bool dirs_only,
                              std::vector<std::string>& out) {
    std::string dir_prefix;
    std::string base_prefix = word;
    const size_t slash = word.rfind('/');
    if (slash != std::string::npos) {
        dir_prefix = word.substr(0, slash + 1);
        base_prefix = word.substr(slash + 1);
    }

    const std::string dir_to_open = dir_prefix.empty() ? "." : dir_prefix;
    DIR* dir = opendir(dir_to_open.c_str());
    if (dir == nullptr) {
        return;
    }

    const bool show_hidden = !base_prefix.empty() && base_prefix.front() == '.';
    while (const struct dirent* ent = readdir(dir)) {
        const std::string name(ent->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        if (!show_hidden && !name.empty() && name.front() == '.') {
            continue;
        }
        if (!starts_with(name, base_prefix)) {
            continue;
        }
        const std::string full = dir_prefix + name;
        if (dirs_only) {
            struct stat st{};
            if (stat(full.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                continue;
            }
        }
        out.push_back(full);
    }
    (void)closedir(dir);
}

void collect_action_completions(const std::string& action, const std::string& word, Shell* shell,
                                std::vector<std::string>& out) {
    if (action == "file") {
        collect_file_completions(word, false, out);
        return;
    }
    if (action == "directory") {
        collect_file_completions(word, true, out);
        return;
    }
    if (action == "alias") {
        if (shell != nullptr) {
            for (const auto& [name, val] : shell->get_aliases()) {
                (void)val;
                if (starts_with(name, word)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "builtin" || action == "enabled") {
        if (shell != nullptr && shell->get_builtins() != nullptr) {
            for (const auto& name : shell->get_builtins()->get_builtin_commands()) {
                if (starts_with(name, word) && !shell->get_builtins()->is_builtin_disabled(name)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "disabled") {
        if (shell != nullptr && shell->get_builtins() != nullptr) {
            for (const auto& name : shell->get_builtins()->get_builtin_commands()) {
                if (starts_with(name, word) && shell->get_builtins()->is_builtin_disabled(name)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "function") {
        if (shell != nullptr && shell->get_interpreter() != nullptr) {
            for (const auto& name : shell->get_interpreter()->get_function_names()) {
                if (starts_with(name, word)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "keyword") {
        for (const char* kw : kShellKeywords) {
            if (starts_with(kw, word)) {
                out.emplace_back(kw);
            }
        }
        return;
    }
    if (action == "binding") {
        for (const char* fn : kReadlineFunctions) {
            if (starts_with(fn, word)) {
                out.emplace_back(fn);
            }
        }
        return;
    }
    if (action == "shopt") {
        for (const char* opt : kShoptNames) {
            if (starts_with(opt, word)) {
                out.emplace_back(opt);
            }
        }
        return;
    }
    if (action == "setopt") {
        for (const char* opt : kSetoptNames) {
            if (starts_with(opt, word)) {
                out.emplace_back(opt);
            }
        }
        return;
    }
    if (action == "signal") {
        for (const auto& sig : SignalHandler::available_signals()) {
            if (sig.name == nullptr) {
                continue;
            }
            std::string full = std::string("SIG") + sig.name;
            if (starts_with(full, word)) {
                out.push_back(std::move(full));
            }
        }
        return;
    }
    if (action == "export") {
        for (const auto& [name, val] : cjsh_env::env_vars()) {
            (void)val;
            if (starts_with(name, word)) {
                out.push_back(name);
            }
        }
        return;
    }
    if (action == "variable" || action == "arrayvar") {
        std::set<std::string> names;
        for (const auto& [name, val] : cjsh_env::env_vars()) {
            (void)val;
            if (starts_with(name, word)) {
                names.insert(name);
            }
        }
        if (shell != nullptr && shell->get_interpreter() != nullptr) {
            const auto& vm = shell->get_interpreter()->get_variable_manager();
            for (const auto& name : vm.get_global_variable_names()) {
                if (!starts_with(name, word)) {
                    continue;
                }
                if (action == "arrayvar" && !vm.is_indexed_array(name) &&
                    !vm.is_associative_array(name)) {
                    continue;
                }
                names.insert(name);
            }
        }
        out.insert(out.end(), names.begin(), names.end());
        return;
    }
    if (action == "command") {
        collect_action_completions("alias", word, shell, out);
        collect_action_completions("keyword", word, shell, out);
        collect_action_completions("function", word, shell, out);
        collect_action_completions("builtin", word, shell, out);
        for (const auto& exe :
             cjsh_filesystem::get_path_completion_candidates_with_prefix(word, true)) {
            if (starts_with(exe, word)) {
                out.push_back(exe);
            }
        }
    }
}

int generate_completions_from_spec(CompSpec& spec, const std::string& word,
                                   const std::string& cmd_name, const std::string& prev_word,
                                   Shell* shell, bool suspend_tty_for_func,
                                   std::vector<std::string>& out) {
    int func_status = 0;

    for (const auto& action : spec.actions) {
        collect_action_completions(action, word, shell, out);
    }

    if (!spec.glob_pattern.empty()) {
        glob_t glob_result{};
        if (glob(spec.glob_pattern.c_str(), 0, nullptr, &glob_result) == 0) {
            for (size_t i = 0; i < glob_result.gl_pathc; ++i) {
                if (glob_result.gl_pathv[i] != nullptr) {
                    out.emplace_back(glob_result.gl_pathv[i]);
                }
            }
        }
        globfree(&glob_result);
    }

    if (!spec.wordlist.empty()) {
        std::vector<std::string> words;
        split_wordlist(spec.wordlist, words);
        for (const auto& candidate : words) {
            if (starts_with(candidate, word)) {
                out.push_back(candidate);
            }
        }
    }

    if (!spec.command_string.empty() && shell != nullptr) {
        const std::string call = spec.command_string + " " + shell_quote_arg(cmd_name) + " " +
                                 shell_quote_arg(word) + " " + shell_quote_arg(prev_word);
        auto captured = exec_utils::execute_with_stdout_capture(
            [&]() -> int { return shell->execute(call); }, true);
        size_t start = 0;
        while (start < captured.output.size()) {
            size_t nl = captured.output.find('\n', start);
            if (nl == std::string::npos) {
                nl = captured.output.size();
            }
            std::string item = captured.output.substr(start, nl - start);
            if (!item.empty() && item.back() == '\r') {
                item.pop_back();
            }
            if (!item.empty()) {
                out.push_back(std::move(item));
            }
            start = nl + 1;
        }
    }

    if (!spec.function_name.empty() && shell != nullptr && shell->get_interpreter() != nullptr) {
        auto& vm = shell->get_interpreter()->get_variable_manager();
        (void)vm.set_indexed_array_elements("COMPREPLY", {}, true);
        const std::string call = spec.function_name + " " + shell_quote_arg(cmd_name) + " " +
                                 shell_quote_arg(word) + " " + shell_quote_arg(prev_word);
        const ScopedActiveCompletionOptions opt_scope(&spec.options);
        const bool terminal_suspended = suspend_tty_for_func && ic_suspend_readline_terminal();
        func_status = shell->execute(call);
        if (terminal_suspended) {
            (void)ic_resume_readline_terminal();
        }
        if (func_status == 124) {
            return func_status;
        }
        auto replies = vm.get_array_entries("COMPREPLY");
        for (const auto& [idx, val] : replies) {
            (void)idx;
            out.push_back(val);
        }
    }

    if (!spec.filter_pattern.empty()) {
        const bool invert = spec.filter_pattern.front() == '!';
        const std::string pattern = invert ? spec.filter_pattern.substr(1) : spec.filter_pattern;
        std::vector<std::string> filtered;
        filtered.reserve(out.size());
        for (const auto& candidate : out) {
            const bool matches = fnmatch(pattern.c_str(), candidate.c_str(), 0) == 0;
            if (invert ? matches : !matches) {
                filtered.push_back(candidate);
            }
        }
        out = std::move(filtered);
    }

    if (!spec.prefix.empty() || !spec.suffix.empty()) {
        for (auto& candidate : out) {
            if (!spec.prefix.empty()) {
                candidate.insert(0, spec.prefix);
            }
            if (!spec.suffix.empty()) {
                candidate.append(spec.suffix);
            }
        }
    }

    return func_status;
}

void split_comp_line_words(const std::string& line, size_t cursor_pos, std::string_view wordbreaks,
                           std::vector<std::string>& words_out, size_t& cword_out,
                           size_t& cur_start_out) {
    words_out.clear();
    const size_t clamped_cursor = std::min(cursor_pos, line.size());

    struct WordSpan {
        std::string text;
        size_t start = 0;
        size_t end = 0;
        bool is_separator = false;
    };
    std::vector<WordSpan> spans;

    std::string current;
    size_t current_start = 0;
    bool in_word = false;
    bool in_single = false;
    bool in_double = false;
    bool escaped = false;

    auto flush_word = [&](size_t end_pos) {
        if (in_word) {
            spans.push_back(WordSpan{std::move(current), current_start, end_pos, false});
            current.clear();
            in_word = false;
        }
    };

    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (escaped) {
            if (!in_word) {
                in_word = true;
                current_start = i - 1;
            }
            current.push_back(ch);
            escaped = false;
            continue;
        }
        if (!in_single && ch == '\\') {
            if (!in_word) {
                in_word = true;
                current_start = i;
            }
            escaped = true;
            continue;
        }
        if (!in_double && ch == '\'') {
            if (!in_word) {
                in_word = true;
                current_start = i;
            }
            in_single = !in_single;
            continue;
        }
        if (!in_single && ch == '"') {
            if (!in_word) {
                in_word = true;
                current_start = i;
            }
            in_double = !in_double;
            continue;
        }
        if (!in_single && !in_double && wordbreaks.find(ch) != std::string_view::npos) {
            flush_word(i);
            if (ch != ' ' && ch != '\t' && ch != '\n') {
                spans.push_back(WordSpan{std::string(1, ch), i, i + 1, true});
            }
            continue;
        }
        if (!in_word) {
            in_word = true;
            current_start = i;
        }
        current.push_back(ch);
    }
    flush_word(line.size());

    if (spans.empty()) {
        words_out.emplace_back();
        cword_out = 0;
        cur_start_out = clamped_cursor;
        return;
    }

    bool located = false;
    for (size_t idx = 0; idx < spans.size(); ++idx) {
        const auto& span = spans[idx];
        if (!located && clamped_cursor <= span.end) {
            if (clamped_cursor < span.start) {
                words_out.emplace_back();
                cword_out = words_out.size() - 1;
                cur_start_out = clamped_cursor;
                located = true;
            } else if (!span.is_separator) {
                cword_out = words_out.size();
                cur_start_out = span.start;
                located = true;
            } else if (clamped_cursor == span.start) {
                words_out.emplace_back();
                cword_out = words_out.size() - 1;
                cur_start_out = clamped_cursor;
                located = true;
            } else {
                // Cursor sits immediately after a non-whitespace separator token.
                words_out.push_back(span.text);
                if (idx + 1 < spans.size() && spans[idx + 1].start == clamped_cursor &&
                    !spans[idx + 1].is_separator) {
                    cword_out = words_out.size();
                    cur_start_out = spans[idx + 1].start;
                } else {
                    words_out.emplace_back();
                    cword_out = words_out.size() - 1;
                    cur_start_out = clamped_cursor;
                }
                located = true;
                continue;
            }
        }
        words_out.push_back(span.text);
    }

    if (!located) {
        words_out.emplace_back();
        cword_out = words_out.size() - 1;
        cur_start_out = clamped_cursor;
    }
}

const CompSpec* lookup_completion_spec(const ProgrammableCompletionRegistry& reg,
                                       const std::vector<std::string>& words, bool is_empty_line,
                                       bool is_command_pos) {
    if (is_empty_line) {
        return reg.empty_spec.has_value() ? &*reg.empty_spec : nullptr;
    }
    if (is_command_pos) {
        return reg.initial_spec.has_value() ? &*reg.initial_spec : nullptr;
    }
    if (words.empty()) {
        return nullptr;
    }

    const std::string& cmd = words[0];
    if (auto it = reg.commands.find(cmd); it != reg.commands.end()) {
        return &it->second;
    }
    const size_t slash = cmd.rfind('/');
    if (slash != std::string::npos && slash + 1 < cmd.size()) {
        const std::string base = cmd.substr(slash + 1);
        if (auto base_it = reg.commands.find(base); base_it != reg.commands.end()) {
            return &base_it->second;
        }
    }
    if (reg.default_spec.has_value()) {
        return &*reg.default_spec;
    }
    return nullptr;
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
        return execute_decoded_binding(*exact_match, state, shell);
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
        for (const char* fn : kReadlineFunctions) {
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
                    std::cout << keyseq << " outputs \"" << macro << "\"\n";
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
                std::cout << keyseq << ": \"" << cmd << "\"\n";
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
        const bool known = std::find(kReadlineFunctions.begin(), kReadlineFunctions.end(), fn) !=
                           kReadlineFunctions.end();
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
        const std::string quoted = has_outer_quotes(raw_key) ? raw_key : ("\"" + raw_key + "\"");
        const auto target_codes = decode_readline_keyseq(raw_key);

        auto erase_matching = [&](std::map<std::string, std::string>& table) {
            if (table.erase(raw_key) > 0) {
                modified_bindings = true;
            }
            if (table.erase(quoted) > 0) {
                modified_bindings = true;
            }
            if (!target_codes.empty()) {
                for (auto it = table.begin(); it != table.end();) {
                    if (decode_readline_keyseq(it->first) == target_codes) {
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
        if (!apply_bind_line(line, keymap, shell)) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", "invalid binding: " + line, {}});
            status = 1;
        }
    }

    return status;
}

int complete_command(const std::vector<std::string>& args, Shell*) {
    if (builtin_handle_help(
            args,
            {"Usage: complete [-abcdefgjksuv] [-pr] [-DEI] [-o option] [-A action] [-G globpat] "
             "[-W wordlist] [-F function] [-C command] [-X filterpat] [-P prefix] [-S suffix] "
             "[name ...]",
             "Specify how arguments are completed for each NAME."})) {
        return 0;
    }

    ParsedCompArgs parsed;
    if (!parse_comp_args(args, true, "complete", parsed)) {
        return 2;
    }

    auto& reg = completion_registry();

    if (parsed.remove_mode) {
        int status = 0;
        if (parsed.default_flag) {
            reg.default_spec.reset();
        }
        if (parsed.empty_flag) {
            reg.empty_spec.reset();
        }
        if (parsed.initial_flag) {
            reg.initial_spec.reset();
        }
        if (!parsed.default_flag && !parsed.empty_flag && !parsed.initial_flag &&
            parsed.operands.empty()) {
            reg.commands.clear();
            reg.default_spec.reset();
            reg.empty_spec.reset();
            reg.initial_spec.reset();
            return 0;
        }
        for (const auto& name : parsed.operands) {
            if (reg.commands.erase(name) == 0) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "complete",
                             name + ": no completion specification",
                             {}});
                status = 1;
            }
        }
        return status;
    }

    const bool implicit_print = !parsed.has_spec_flags && !parsed.default_flag &&
                                !parsed.empty_flag && !parsed.initial_flag &&
                                parsed.operands.empty();
    if (parsed.print_mode || implicit_print) {
        if (parsed.operands.empty() && !parsed.default_flag && !parsed.empty_flag &&
            !parsed.initial_flag) {
            for (const auto& [name, spec] : reg.commands) {
                std::cout << format_compspec(spec, name) << '\n';
            }
            if (reg.default_spec.has_value()) {
                std::cout << format_compspec(*reg.default_spec, {}, "-D") << '\n';
            }
            if (reg.empty_spec.has_value()) {
                std::cout << format_compspec(*reg.empty_spec, {}, "-E") << '\n';
            }
            if (reg.initial_spec.has_value()) {
                std::cout << format_compspec(*reg.initial_spec, {}, "-I") << '\n';
            }
            return 0;
        }

        int status = 0;
        if (parsed.default_flag) {
            if (reg.default_spec.has_value()) {
                std::cout << format_compspec(*reg.default_spec, {}, "-D") << '\n';
            } else {
                status = 1;
            }
        }
        if (parsed.empty_flag) {
            if (reg.empty_spec.has_value()) {
                std::cout << format_compspec(*reg.empty_spec, {}, "-E") << '\n';
            } else {
                status = 1;
            }
        }
        if (parsed.initial_flag) {
            if (reg.initial_spec.has_value()) {
                std::cout << format_compspec(*reg.initial_spec, {}, "-I") << '\n';
            } else {
                status = 1;
            }
        }
        for (const auto& name : parsed.operands) {
            const auto it = reg.commands.find(name);
            if (it == reg.commands.end()) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "complete",
                             name + ": no completion specification",
                             {}});
                status = 1;
            } else {
                std::cout << format_compspec(it->second, name) << '\n';
            }
        }
        return status;
    }

    if (!parsed.default_flag && !parsed.empty_flag && !parsed.initial_flag &&
        parsed.operands.empty()) {
        print_error({ErrorType::INVALID_ARGUMENT, "complete", "no command names specified", {}});
        return 2;
    }

    if (parsed.default_flag) {
        reg.default_spec = parsed.spec;
    }
    if (parsed.empty_flag) {
        reg.empty_spec = parsed.spec;
    }
    if (parsed.initial_flag) {
        reg.initial_spec = parsed.spec;
    }
    for (const auto& name : parsed.operands) {
        reg.commands[name] = parsed.spec;
    }
    return 0;
}

int compgen_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args,
            {"Usage: compgen [-abcdefgjksuv] [-o option] [-A action] [-G globpat] [-W wordlist] "
             "[-F function] [-C command] [-X filterpat] [-P prefix] [-S suffix] [word]",
             "Generate possible completion matches for WORD."})) {
        return 0;
    }

    ParsedCompArgs parsed;
    if (!parse_comp_args(args, false, "compgen", parsed)) {
        return 2;
    }

    const std::string word = parsed.operands.empty() ? std::string{} : parsed.operands.front();
    std::vector<std::string> candidates;
    (void)generate_completions_from_spec(parsed.spec, word, "compgen", {}, shell, false,
                                         candidates);
    for (const auto& candidate : candidates) {
        std::cout << candidate << '\n';
    }
    return candidates.empty() ? 1 : 0;
}

int compopt_command(const std::vector<std::string>& args, Shell*) {
    if (builtin_handle_help(args, {"Usage: compopt [-o|+o option] [-DEI] [name ...]",
                                   "Modify or display completion options."})) {
        return 0;
    }

    std::vector<std::pair<bool, std::string>> changes;
    bool default_flag = false;
    bool empty_flag = false;
    bool initial_flag = false;
    std::vector<std::string> operands;

    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            while (i < args.size()) {
                operands.push_back(args[i]);
                ++i;
            }
            break;
        }
        if (arg.size() < 2 || (arg[0] != '-' && arg[0] != '+')) {
            operands.push_back(arg);
            ++i;
            continue;
        }

        const bool enable = (arg[0] == '-');
        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            if (opt == 'o') {
                std::string value;
                if (j + 1 < arg.size()) {
                    value = arg.substr(j + 1);
                    j = arg.size();
                } else if (i + 1 < args.size()) {
                    value = args[++i];
                    j = arg.size();
                } else {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "compopt",
                                 std::string(1, arg[0]) + "o: option requires an argument",
                                 {}});
                    return 2;
                }
                if (!is_valid_compopt_name(value)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "compopt",
                                 value + ": invalid option name",
                                 {}});
                    return 2;
                }
                changes.emplace_back(enable, std::move(value));
                continue;
            }
            if (enable && opt == 'D') {
                default_flag = true;
                continue;
            }
            if (enable && opt == 'E') {
                empty_flag = true;
                continue;
            }
            if (enable && opt == 'I') {
                initial_flag = true;
                continue;
            }
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         std::string("invalid option: ") + arg[0] + opt,
                         {}});
            return 2;
        }
        ++i;
    }

    auto apply_changes = [&](std::vector<std::string>& opts) {
        for (const auto& [enable, name] : changes) {
            if (enable) {
                (void)add_unique_item(opts, name);
            } else {
                remove_item(opts, name);
            }
        }
    };

    if (!default_flag && !empty_flag && !initial_flag && operands.empty()) {
        auto* active = active_completion_options();
        if (active == nullptr || active->options == nullptr) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         "not currently executing completion function",
                         {}});
            return 1;
        }
        if (changes.empty()) {
            print_compopt_line(*active->options, {});
        } else {
            apply_changes(*active->options);
        }
        return 0;
    }

    auto& reg = completion_registry();
    int status = 0;

    auto handle_special = [&](std::optional<CompSpec>& slot, const char* flag) {
        if (!slot.has_value()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         std::string(flag) + ": no completion specification",
                         {}});
            status = 1;
            return;
        }
        if (changes.empty()) {
            print_compopt_line(slot->options, {}, flag);
        } else {
            apply_changes(slot->options);
        }
    };

    if (default_flag) {
        handle_special(reg.default_spec, "-D");
    }
    if (empty_flag) {
        handle_special(reg.empty_spec, "-E");
    }
    if (initial_flag) {
        handle_special(reg.initial_spec, "-I");
    }

    for (const auto& name : operands) {
        auto it = reg.commands.find(name);
        if (it == reg.commands.end()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "compopt",
                         name + ": no completion specification",
                         {}});
            status = 1;
            continue;
        }
        if (changes.empty()) {
            print_compopt_line(it->second.options, name);
        } else {
            apply_changes(it->second.options);
        }
    }

    return status;
}

ProgrammableCompletionResult bash_try_programmable_completion(Shell* shell, const std::string& line,
                                                              size_t cursor_pos,
                                                              const std::vector<std::string>& words,
                                                              size_t cword, bool is_empty_line,
                                                              bool is_command_pos) {
    ProgrammableCompletionResult result;
    if (shell == nullptr || shell->get_interpreter() == nullptr ||
        !shell->get_shell_option(ShellOption::Progcomp)) {
        return result;
    }

    const std::string wordbreaks = cjsh_env::shell_variable_is_set("COMP_WORDBREAKS")
                                       ? cjsh_env::get_shell_variable_value("COMP_WORDBREAKS")
                                       : std::string(kDefaultCompWordbreaks);

    std::vector<std::string> comp_words;
    size_t comp_cword = cword;
    size_t cur_start = std::min(cursor_pos, line.size());
    if (!line.empty()) {
        split_comp_line_words(line, cursor_pos, wordbreaks, comp_words, comp_cword, cur_start);
    } else if (!words.empty()) {
        comp_words = words;
        comp_cword = std::min(cword, comp_words.size() - 1);
        cur_start = 0;
    } else {
        comp_words.emplace_back();
        comp_cword = 0;
        cur_start = 0;
    }

    const auto& reg = completion_registry();
    auto& vm = shell->get_interpreter()->get_variable_manager();

    for (int attempt = 0; attempt < kMaxCompletionRetries; ++attempt) {
        const CompSpec* stored_spec =
            lookup_completion_spec(reg, comp_words, is_empty_line, is_command_pos);
        if (stored_spec == nullptr) {
            return result;
        }

        CompSpec active_spec = *stored_spec;
        const size_t clamped_cursor = std::min(cursor_pos, line.size());
        (void)vm.assign_global_variable("COMP_LINE", line);
        (void)vm.assign_global_variable("COMP_POINT", std::to_string(clamped_cursor));
        (void)vm.set_indexed_array_elements("COMP_WORDS", comp_words, true);
        (void)vm.assign_global_variable("COMP_CWORD", std::to_string(comp_cword));
        (void)vm.assign_global_variable("COMP_TYPE", "9");
        (void)vm.assign_global_variable("COMP_KEY", "9");

        const std::string cmd = comp_words.empty() ? std::string{} : comp_words[0];
        const std::string cur = comp_cword < comp_words.size() ? comp_words[comp_cword] : "";
        const std::string prev = (comp_cword > 0 && comp_cword - 1 < comp_words.size())
                                     ? comp_words[comp_cword - 1]
                                     : std::string{};

        result.candidates.clear();
        const int func_status = generate_completions_from_spec(active_spec, cur, cmd, prev, shell,
                                                               true, result.candidates);

        (void)vm.unset_variable("COMP_LINE");
        (void)vm.unset_variable("COMP_POINT");
        (void)vm.unset_variable("COMP_WORDS");
        (void)vm.unset_variable("COMP_CWORD");
        (void)vm.unset_variable("COMP_TYPE");
        (void)vm.unset_variable("COMP_KEY");

        if (func_status == 124) {
            continue;
        }

        result.handled = true;
        result.nospace = spec_has_option(active_spec, "nospace");
        result.filenames = spec_has_option(active_spec, "filenames");
        result.noquote = spec_has_option(active_spec, "noquote");
        result.dirnames = spec_has_option(active_spec, "dirnames");
        result.plusdirs = spec_has_option(active_spec, "plusdirs");
        result.nosort = spec_has_option(active_spec, "nosort");
        result.replace_len = clamped_cursor >= cur_start ? (clamped_cursor - cur_start) : 0;
        result.fallback_default =
            result.candidates.empty() && (spec_has_option(active_spec, "default") ||
                                          spec_has_option(active_spec, "bashdefault"));

        if (!result.nosort && result.candidates.size() > 1) {
            std::sort(result.candidates.begin(), result.candidates.end());
            result.candidates.erase(std::unique(result.candidates.begin(), result.candidates.end()),
                                    result.candidates.end());
        }
        return result;
    }

    return result;
}
