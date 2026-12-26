/*
  string_utils.h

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

#ifndef CJSH_CORE_SRC_UTILS_STRING_UTILS_H
#define CJSH_CORE_SRC_UTILS_STRING_UTILS_H

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace string_utils {

inline size_t character_length(std::string_view text, std::mbstate_t& state) {
    if (text.empty()) {
        return 1;
    }
    const unsigned char lead = static_cast<unsigned char>(text[0]);
    if (MB_CUR_MAX == 1 || (lead < 0x80 && lead != 0x1B && std::mbsinit(&state) != 0)) {
        return 1;
    }
    const size_t length = std::mbrlen(text.data(), text.size(), &state);
    if (length == static_cast<size_t>(-1) || length == static_cast<size_t>(-2) || length == 0) {
        state = {};
        return 1;
    }
    return length;
}

// Counts the leading bytes that are one character each: ASCII other than ESC, in the
// initial shift state. A skipped byte does not change the state.
inline size_t single_byte_run(std::string_view text, const std::mbstate_t& state) {
    const auto single = [](char ch) {
        const auto byte = static_cast<unsigned char>(ch);
        return byte < 0x80 && byte != 0x1B;
    };
    if (text.empty() || !single(text[0]) || std::mbsinit(&state) == 0) {
        return 0;
    }
    size_t length = 1;
    // Check blocks of 16 bytes with no early exit so that the compiler can vectorize the check.
    while (text.size() - length >= 16) {
        bool stop = false;
        for (size_t i = 0; i < 16; ++i) {
            stop |= !single(text[length + i]);
        }
        if (stop) {
            break;
        }
        length += 16;
    }
    while (length < text.size() && single(text[length])) {
        ++length;
    }
    return length;
}

inline std::string_view first_character(std::string_view text) {
    std::mbstate_t state{};
    return text.empty() ? text : text.substr(0, character_length(text, state));
}

inline size_t character_count(std::string_view text) {
    if (text.empty() || MB_CUR_MAX == 1) {
        return text.size();
    }
    size_t count = 0;
    std::mbstate_t state{};
    for (size_t pos = 0; pos < text.size();) {
        const std::string_view rest = text.substr(pos);
        if (const size_t run = single_byte_run(rest, state); run > 0) {
            pos += run;
            count += run;
            continue;
        }
        pos += character_length(rest, state);
        ++count;
    }
    return count;
}

inline std::vector<size_t> character_offsets(std::string_view text) {
    std::vector<size_t> offsets;
    offsets.reserve(text.size() + 1);
    offsets.push_back(0);
    if (MB_CUR_MAX == 1) {
        for (size_t pos = 1; pos <= text.size(); ++pos) {
            offsets.push_back(pos);
        }
        return offsets;
    }
    std::mbstate_t state{};
    for (size_t pos = 0; pos < text.size();) {
        const std::string_view rest = text.substr(pos);
        if (const size_t run = single_byte_run(rest, state); run > 0) {
            for (const size_t end = pos + run; pos < end;) {
                offsets.push_back(++pos);
            }
            continue;
        }
        pos += character_length(rest, state);
        offsets.push_back(pos);
    }
    return offsets;
}

inline std::string to_lower_copy(std::string value) {
    (void)std::transform(value.begin(), value.end(), value.begin(),
                         [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

inline std::string to_upper_copy(std::string value) {
    (void)std::transform(value.begin(), value.end(), value.begin(),
                         [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return value;
}

inline std::string trim_left_ascii_whitespace_copy(const std::string& input) {
    const size_t begin = input.find_first_not_of(" \t\n\r");
    if (begin == std::string::npos) {
        return "";
    }
    return input.substr(begin);
}

inline std::string trim_right_ascii_whitespace_copy(const std::string& input) {
    const size_t end = input.find_last_not_of(" \t\n\r");
    if (end == std::string::npos) {
        return "";
    }
    return input.substr(0, end + 1);
}

inline std::string trim_ascii_whitespace_copy(const std::string& input) {
    const size_t begin = input.find_first_not_of(" \t\n\r");
    if (begin == std::string::npos) {
        return {};
    }
    const size_t end = input.find_last_not_of(" \t\n\r");
    return input.substr(begin, end - begin + 1);
}

// A command substitution removes only the final newlines. A carriage return stays.
inline std::string trim_trailing_newlines_copy(std::string input) {
    while (!input.empty() && input.back() == '\n') {
        input.pop_back();
    }
    return input;
}

inline bool equals_case_insensitive(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }

    return std::equal(left.begin(), left.end(), right.begin(), [](char a, char b) {
        return a == b || std::tolower(static_cast<unsigned char>(a)) ==
                             std::tolower(static_cast<unsigned char>(b));
    });
}

inline bool starts_with_case_insensitive(std::string_view value, std::string_view prefix) {
    if (prefix.size() > value.size()) {
        return false;
    }

    return std::equal(prefix.begin(), prefix.end(), value.begin(), [](char a, char b) {
        return a == b || std::tolower(static_cast<unsigned char>(a)) ==
                             std::tolower(static_cast<unsigned char>(b));
    });
}

inline std::string join_strings(const std::vector<std::string>& values, std::string_view separator,
                                size_t start_index = 0) {
    if (start_index >= values.size()) {
        return {};
    }

    size_t total_length = 0;
    for (size_t i = start_index; i < values.size(); ++i) {
        total_length += values[i].size();
        if (i + 1 < values.size()) {
            total_length += separator.size();
        }
    }

    std::string result;
    result.reserve(total_length);
    for (size_t i = start_index; i < values.size(); ++i) {
        if (i > start_index) {
            (void)result.append(separator);
        }
        (void)result.append(values[i]);
    }
    return result;
}

}  // namespace string_utils

#endif  // CJSH_CORE_SRC_UTILS_STRING_UTILS_H
