/*
  completion_utils.cpp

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

#include "completion_utils.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cjsh_completions.h"
#include "command_line_utils.h"
#include "string_utils.h"
#include "word_scanner.h"

namespace completion_utils {

namespace {

enum class QuoteMode : std::uint8_t {
    None,
    Single,
    Double,
    Dollar
};

constexpr std::string_view kEscapeNames = "abefnrtv";
constexpr std::string_view kEscapeBytes = "\a\b\x1b\f\n\r\t\v";

bool is_control_byte(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte < 0x20 || byte == 0x7f;
}

// Mark the bytes that a terminal can read as controls: C0 controls, DEL, the C1
// controls U+0080 to U+009F, and every byte that is not part of valid UTF-8.
std::vector<bool> terminal_control_bytes(std::string_view value) {
    std::vector<bool> marks(value.size());
    for (size_t i = 0; i < value.size();) {
        const auto lead = static_cast<unsigned char>(value[i]);
        const size_t length = lead < 0x80   ? 1
                              : lead < 0xc2 ? 0
                              : lead < 0xe0 ? 2
                              : lead < 0xf0 ? 3
                              : lead < 0xf5 ? 4
                                            : 0;
        bool valid = length != 0 && i + length <= value.size();
        for (size_t k = 1; valid && k < length; ++k) {
            valid = (static_cast<unsigned char>(value[i + k]) & 0xc0) == 0x80;
        }
        if (valid && length > 1) {
            const auto next = static_cast<unsigned char>(value[i + 1]);
            // Reject C1 controls, overlong forms, surrogates, and values above U+10FFFF.
            valid = (lead != 0xc2 || next >= 0xa0) && (lead != 0xe0 || next >= 0xa0) &&
                    (lead != 0xed || next < 0xa0) && (lead != 0xf0 || next >= 0x90) &&
                    (lead != 0xf4 || next < 0x90);
        }
        if (!valid || (length == 1 && is_control_byte(value[i]))) {
            marks[i] = true;
            ++i;
        } else {
            i += length;
        }
    }
    return marks;
}

// Bytes that end, expand, or match patterns in an unquoted word. A leading
// '#' or '~' is special only at the start of a word.
bool is_special_unquoted(char c, bool word_start) {
    return std::string_view(" \t'\"\\$`!&|;<>()[]{}*?").find(c) != std::string_view::npos ||
           (word_start && (c == '#' || c == '~'));
}

int digit_value(char c, int base) {
    const int value = std::isdigit(static_cast<unsigned char>(c)) != 0 ? c - '0'
                      : std::isxdigit(static_cast<unsigned char>(c)) != 0
                          ? std::tolower(static_cast<unsigned char>(c)) - 'a' + 10
                          : base;
    return value < base ? value : -1;
}

// Decode the escape that starts after a backslash in $'...' text, as the parser
// does. Return the index of the last byte that the escape uses. Clear `complete`
// when more typed text could still change the escape.
size_t decode_dollar_escape(std::string_view text, size_t i, std::string& out, bool& complete) {
    const char c = text[i];
    if (const size_t name = kEscapeNames.find(c); name != std::string_view::npos) {
        out += kEscapeBytes[name];
        return i;
    }
    if (c == '\\' || c == '\'' || c == '"' || c == '?') {
        out += c;
        return i;
    }
    if (c == 'c') {
        if (i + 1 >= text.size()) {
            complete = false;
            return i;
        }
        char control = text[++i];
        if (control == '\\' && i + 1 >= text.size()) {
            complete = false;  // the parser reads "\c\\" as one escape
        } else if (control == '\\' && text[i + 1] == '\\') {
            ++i;
        }
        out +=
            control == '?' ? '\x7f' : static_cast<char>(static_cast<unsigned char>(control) & 0x1f);
        return i;
    }
    const int base = c == 'x' ? 16 : 8;
    unsigned value = base == 8 ? static_cast<unsigned>(digit_value(c, 8)) : 0;
    if (base == 16 || digit_value(c, 8) >= 0) {
        size_t digits = base == 8 ? 1 : 0;
        size_t end = i;
        while (end + 1 < text.size() && digits < (base == 16 ? 2U : 3U) &&
               digit_value(text[end + 1], base) >= 0) {
            value = value * base + static_cast<unsigned>(digit_value(text[++end], base));
            ++digits;
        }
        if (end + 1 == text.size() && digits < (base == 16 ? 2U : 3U)) {
            complete = false;
        }
        if (digits != 0) {
            out += static_cast<char>(value);
            return end;
        }
    }
    out += '\\';
    out += c;
    return i;
}

struct DecodedWord {
    std::string value;
    QuoteMode start_mode = QuoteMode::None;  // the quote that is open where decoding starts
    QuoteMode mode = QuoteMode::None;        // the quote that is open at the end
    // False when the text expands, matches a pattern, or ends inside an escape.
    bool literal = true;
};

QuoteMode quote_mode(const syntax::QuoteMap& quotes, size_t i) {
    switch (quotes.quote(i)) {
        case syntax::Quote::Single:
            return QuoteMode::Single;
        case syntax::Quote::Double:
            return QuoteMode::Double;
        case syntax::Quote::DollarSingle:
            return QuoteMode::Dollar;
        default:
            return QuoteMode::None;
    }
}

// Decode raw[from, end) of a typed word. The lexer decides the quotes.
DecodedWord decode_word(std::string_view raw, size_t from, bool word_start) {
    const syntax::QuoteMap quotes(raw);
    DecodedWord word;
    word.start_mode = quote_mode(quotes, from);
    for (size_t i = from; i < raw.size(); ++i) {
        const char c = raw[i];
        const bool has_next = i + 1 < raw.size();
        if (quotes.mark(i)) {
            // A quote character or an escaping backslash. Remove a line continuation.
            if (c == '\\' && !has_next) {
                word.literal = false;
            } else if (c == '\\' && raw[i + 1] == '\n') {
                ++i;
            }
            continue;
        }
        if (quotes.escaped(i)) {
            word.value += c;
            continue;
        }
        switch (quote_mode(quotes, i)) {
            case QuoteMode::None:
                word.literal = word.literal && !is_special_unquoted(c, word_start && i == from);
                break;
            case QuoteMode::Single:
                break;
            case QuoteMode::Double:
                word.literal =
                    word.literal && (c != '\\' || has_next) && c != '$' && c != '`' && c != '!';
                break;
            case QuoteMode::Dollar:
                if (c == '\\') {
                    if (has_next) {
                        i = decode_dollar_escape(raw, i + 1, word.value, word.literal);
                    } else {
                        word.literal = false;
                    }
                    continue;
                }
                break;
        }
        word.value += c;
    }
    word.mode = quote_mode(quotes, raw.size());
    return word;
}

char quote_char(QuoteMode mode) {
    return mode == QuoteMode::Double ? '"' : '\'';
}

// Append text that the shell reads back as `value` when the word is in `mode`.
// Terminal control bytes use $'...' text, which ends any other open quote first.
QuoteMode append_literal(std::string_view value, QuoteMode mode, bool word_start,
                         std::string& out) {
    const std::vector<bool> controls = terminal_control_bytes(value);
    if (mode != QuoteMode::Dollar &&
        std::find(controls.begin(), controls.end(), true) != controls.end()) {
        if (mode != QuoteMode::None) {
            out += mode == QuoteMode::Single ? '\'' : '"';
        }
        out += "$'";
        mode = QuoteMode::Dollar;
    }
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        switch (mode) {
            case QuoteMode::None:
                if (is_special_unquoted(c, word_start && i == 0)) {
                    out += '\\';
                }
                out += c;
                break;
            case QuoteMode::Single:
                out += c == '\'' ? std::string_view("'\\''") : std::string_view(&value[i], 1);
                break;
            case QuoteMode::Double:
                if (c == '!') {
                    out += "\"\\!\"";  // history expansion also applies in double quotes
                    break;
                }
                if (c == '$' || c == '`' || c == '"' || c == '\\') {
                    out += '\\';
                }
                out += c;
                break;
            case QuoteMode::Dollar:
                // Write ' and ! as hex escapes, so the text has no quote or
                // history character.
                if (const size_t name = kEscapeBytes.find(c);
                    is_control_byte(c) && name != std::string_view::npos) {
                    out += '\\';
                    out += kEscapeNames[name];
                } else if (controls[i] || c == '\'' || c == '!') {
                    static constexpr char kHex[] = "0123456789abcdef";
                    const auto byte = static_cast<unsigned char>(c);
                    out += "\\x";
                    out += kHex[byte >> 4];
                    out += kHex[byte & 0xf];
                } else {
                    if (c == '\\') {
                        out += '\\';
                    }
                    out += c;
                }
                break;
        }
    }
    return mode;
}

}  // namespace

std::string quote_path_if_needed(const std::string& path) {
    std::string result;
    if (append_literal(path, QuoteMode::None, true, result) == QuoteMode::Dollar) {
        result += '\'';
    }
    return result;
}

std::string unquote_path(const std::string& path) {
    return decode_word(path, 0, true).value;
}

CompletedPath complete_path_component(std::string_view raw_word, std::string_view name,
                                      bool directory) {
    const size_t slash = raw_word.rfind('/');
    const size_t offset = slash == std::string_view::npos ? 0 : slash + 1;
    const std::string_view typed = raw_word.substr(offset);
    const DecodedWord decoded = decode_word(raw_word, offset, offset == 0);
    QuoteMode mode = decoded.start_mode;
    CompletedPath result{{}, static_cast<long>(typed.size())};
    std::string full_name;
    if (const size_t separator = decoded.value.rfind('/'); separator != std::string::npos) {
        // An escape such as \x2f spelled a separator. Write that directory part again.
        full_name = decoded.value.substr(0, separator + 1);
        full_name.append(name);
        name = full_name;
    } else if (decoded.literal && name.substr(0, decoded.value.size()) == decoded.value) {
        // Keep the typed bytes when they already spell the start of the name, so
        // the quote style and the inline hint stay the same.
        result.text = typed;
        mode = decoded.mode;
        name.remove_prefix(decoded.value.size());
    }
    mode = append_literal(name, mode, offset == 0 && result.text.empty(), result.text);
    if (directory) {
        result.text += '/';
    } else {
        if (mode != QuoteMode::None) {
            result.text += quote_char(mode);
        }
        result.text += ' ';
    }
    // The editor can pair the quote that was open at the cursor. Report it when
    // the new text no longer leaves that quote open.
    if (decoded.mode != QuoteMode::None && (!directory || mode != decoded.mode)) {
        result.closing_quote = quote_char(decoded.mode);
    }
    return result;
}

std::vector<std::string> tokenize_command_line(const std::string& line) {
    return command_line_utils::tokenize_shell_words(line);
}

size_t find_last_unquoted_space(const std::string& str) {
    const syntax::QuoteMap quotes(str);
    for (size_t i = str.size(); i-- > 0;) {
        if ((str[i] == ' ' || str[i] == '\t') && !quotes.quoted(i)) {
            return i;
        }
    }
    return std::string::npos;
}

std::string normalize_for_comparison(const std::string& value) {
    if (is_completion_case_sensitive()) {
        return value;
    }

    return string_utils::to_lower_copy(value);
}

bool starts_with_case_insensitive(const std::string& str, const std::string& prefix) {
    return string_utils::starts_with_case_insensitive(str, prefix);
}

bool starts_with_case_sensitive(const std::string& str, const std::string& prefix) {
    if (prefix.length() > str.length()) {
        return false;
    }

    return std::equal(prefix.begin(), prefix.end(), str.begin());
}

bool matches_completion_prefix(const std::string& str, const std::string& prefix) {
    if (is_completion_case_sensitive()) {
        return starts_with_case_sensitive(str, prefix);
    }

    return starts_with_case_insensitive(str, prefix);
}

bool equals_completion_token(const std::string& value, const std::string& target) {
    if (is_completion_case_sensitive()) {
        return value == target;
    }
    return string_utils::equals_case_insensitive(value, target);
}

std::string sanitize_job_command_summary(const std::string& command) {
    std::string summary;
    summary.reserve(command.size());
    bool last_was_space = true;

    for (char ch : command) {
        unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isspace(uch) != 0) {
            if (!summary.empty() && !last_was_space) {
                summary.push_back(' ');
                last_was_space = true;
            }
            continue;
        }
        if (std::isprint(uch) == 0) {
            continue;
        }
        summary.push_back(ch);
        last_was_space = false;
        if (summary.size() >= 80) {
            break;
        }
    }

    while (!summary.empty() && summary.back() == ' ') {
        summary.pop_back();
    }

    return summary;
}

}  // namespace completion_utils
