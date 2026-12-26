/*
  readline_keys.cpp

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

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "readline_keys.h"

namespace bash_readline {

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

namespace {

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
    while (i < bytes.size() && bytes[i] >= '0' && bytes[i] <= '9' && num1 < 1000) {
        num1 = num1 * 10 + (bytes[i] - '0');
        has_num1 = true;
        ++i;
    }

    int num2 = 0;
    bool has_num2 = false;
    if (i < bytes.size() && bytes[i] == ';') {
        ++i;
        while (i < bytes.size() && bytes[i] >= '0' && bytes[i] <= '9' && num2 < 1000) {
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

}  // namespace

std::string decode_readline_macro_bytes(std::string_view raw_macro) {
    return decode_readline_bytes(strip_matching_quotes(raw_macro));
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

}  // namespace bash_readline
