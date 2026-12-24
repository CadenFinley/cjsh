/*
  parser_utils.cpp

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

#include "parser_utils.h"
#include "interpreter_utils.h"
#include "quote_state.h"
#include "string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

bool decode_dollar_single_quote(std::string_view text, size_t start, size_t& end,
                                std::string& quoted) {
    std::string value;
    for (size_t i = start + 2; i < text.size(); ++i) {
        char c = text[i];
        if (c == '\'') {
            end = i + 1;
            quoted = "'";
            for (char byte : value) {
                if (byte == '\'') {
                    quoted += "'\\''";
                } else if (byte != '\0') {
                    quoted += byte;
                } else {
                    break;  // Shell words cannot carry NUL bytes.
                }
            }
            quoted += '\'';
            return true;
        }
        if (c == '\\' && i + 1 < text.size()) {
            c = text[++i];
            switch (c) {
                case 'a':
                    c = '\a';
                    break;
                case 'b':
                    c = '\b';
                    break;
                case 'e':
                    c = '\x1b';
                    break;
                case 'f':
                    c = '\f';
                    break;
                case 'n':
                    c = '\n';
                    break;
                case 'r':
                    c = '\r';
                    break;
                case 't':
                    c = '\t';
                    break;
                case 'v':
                    c = '\v';
                    break;
                case '\\':
                case '\'':
                case '"':
                case '?':
                    break;
                case 'c':
                    if (i + 1 < text.size()) {
                        c = text[++i];
                        if (c == '\\' && i + 1 < text.size() && text[i + 1] == '\\') {
                            ++i;
                        }
                        c = c == '?' ? '\x7f'
                                     : static_cast<char>(static_cast<unsigned char>(c) & 0x1f);
                    }
                    break;
                case 'u':
                case 'U': {
                    // POSIX.1-2024: \u takes up to 4 and \U up to 8 hex digits, as UTF-8.
                    unsigned long code_point = 0;
                    int digits = 0;
                    while (i + 1 < text.size() && digits < (c == 'u' ? 4 : 8) &&
                           is_hex_digit(text[i + 1])) {
                        code_point =
                            code_point * 16 + static_cast<unsigned>(from_hex_digit(text[++i]));
                        ++digits;
                    }
                    if (digits == 0) {
                        value += '\\';
                        break;
                    }
                    if (code_point < 0x80) {
                        value += static_cast<char>(code_point);
                    } else if (code_point < 0x800) {
                        value += static_cast<char>(0xC0 | (code_point >> 6));
                        value += static_cast<char>(0x80 | (code_point & 0x3F));
                    } else if (code_point < 0x10000) {
                        value += static_cast<char>(0xE0 | (code_point >> 12));
                        value += static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
                        value += static_cast<char>(0x80 | (code_point & 0x3F));
                    } else if (code_point < 0x200000) {
                        value += static_cast<char>(0xF0 | (code_point >> 18));
                        value += static_cast<char>(0x80 | ((code_point >> 12) & 0x3F));
                        value += static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
                        value += static_cast<char>(0x80 | (code_point & 0x3F));
                    }
                    continue;
                }
                default:
                    if ((c >= '0' && c <= '7') || c == 'x') {
                        const bool hex = c == 'x';
                        unsigned value_byte = hex ? 0 : static_cast<unsigned>(c - '0');
                        int digits = hex ? 0 : 1;
                        while (i + 1 < text.size() && digits < (hex ? 2 : 3)) {
                            const char next = text[i + 1];
                            if (hex ? !is_hex_digit(next) : (next < '0' || next > '7')) {
                                break;
                            }
                            value_byte = value_byte * (hex ? 16 : 8) +
                                         (hex ? from_hex_digit(next) : next - '0');
                            ++i;
                            ++digits;
                        }
                        if (digits != 0) {
                            c = static_cast<char>(value_byte);
                        } else {
                            value += '\\';
                        }
                    } else {
                        value += '\\';
                    }
            }
        }
        value += c;
    }
    return false;
}

size_t posix_parameter_name_end(std::string_view expression) {
    if (expression.empty()) {
        return std::string_view::npos;
    }
    auto is_posix_operator_at = [&](size_t pos) {
        return pos < expression.size() &&
               (std::string_view("-=+?#%").find(expression[pos]) != std::string_view::npos ||
                (expression[pos] == ':' && pos + 1 < expression.size() &&
                 std::string_view("-=+?").find(expression[pos + 1]) != std::string_view::npos));
    };
    if (expression[0] == '#') {
        if (expression.size() == 1) {
            return 1;
        }
        const std::string_view tail = expression.substr(1);
        const bool tail_is_digits = std::all_of(
            tail.begin(), tail.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; });
        const bool tail_is_special =
            tail.size() == 1 && std::string_view("@*#?$!-").find(tail[0]) != std::string_view::npos;
        if (tail_is_digits || is_valid_identifier(tail) || tail_is_special) {
            return expression.size();
        }
        if (is_posix_operator_at(1)) {
            return 1;
        }
        return std::string_view::npos;
    }
    size_t end = 0;
    if (std::isdigit(static_cast<unsigned char>(expression[end]))) {
        while (end < expression.size() &&
               std::isdigit(static_cast<unsigned char>(expression[end]))) {
            ++end;
        }
    } else if (is_valid_identifier_start(expression[end])) {
        while (end < expression.size() && is_valid_identifier_char(expression[end])) {
            ++end;
        }
    } else if (std::string_view("@*#?$!-").find(expression[end]) != std::string_view::npos) {
        ++end;
    }
    if (end == 0) {
        return std::string_view::npos;
    }
    if (end == expression.size()) {
        return end;
    }
    if (is_posix_operator_at(end)) {
        return end;
    }
    return std::string_view::npos;
}

bool is_hex_digit(char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

int from_hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

namespace {

size_t find_token_end_with_quotes(const std::string& text, size_t start, size_t end,
                                  const std::string& delimiter_chars) {
    if (start >= end || start >= text.size()) {
        return start;
    }

    utils::QuoteState quote_state;
    size_t i = start;
    while (i < end) {
        char ch = text[i];
        if (ch == '\\' && !quote_state.in_single_quote && i + 1 < end) {
            i += 2;
            continue;
        }
        (void)quote_state.consume_forward(ch);
        if ((!quote_state.inside_quotes()) &&
            (std::isspace(static_cast<unsigned char>(ch)) != 0 ||
             (!delimiter_chars.empty() && delimiter_chars.find(ch) != std::string::npos))) {
            break;
        }

        ++i;
    }

    return i;
}

bool is_char_escaped(const char* str, size_t pos) {
    if (pos == 0) {
        return false;
    }
    size_t backslash_count = 0;
    size_t i = pos - 1;
    while (true) {
        if (str[i] == '\\') {
            ++backslash_count;
            if (i == 0) {
                break;
            }
            --i;
        } else {
            break;
        }
    }
    return (backslash_count % 2) == 1;
}

}  // namespace

bool is_char_escaped(const std::string& str, size_t pos) {
    return is_char_escaped(str.c_str(), pos);
}

bool parser_starts_with_keyword_token(std::string_view text, std::string_view keyword,
                                      bool allow_open_paren_boundary) {
    if (text == keyword) {
        return true;
    }
    if (text.size() <= keyword.size()) {
        return false;
    }
    if (text.compare(0, keyword.size(), keyword) != 0) {
        return false;
    }

    char next = text[keyword.size()];
    return (std::isspace(static_cast<unsigned char>(next)) != 0) ||
           (allow_open_paren_boundary && next == '(');
}

namespace {

bool parser_is_word_boundary(const std::string& text, size_t start, size_t length) {
    auto is_boundary_char = [](char c) {
        return (std::isspace(static_cast<unsigned char>(c)) != 0) || c == ';' || c == '&' ||
               c == '|' || c == '(' || c == ')' || c == '{' || c == '}';
    };

    if (start > text.size()) {
        return false;
    }

    size_t end = start + length;
    bool start_ok = (start == 0) || is_boundary_char(text[start - 1]);
    bool end_ok = (end >= text.size()) || is_boundary_char(text[end]);
    return start_ok && end_ok;
}

}  // namespace

bool parser_is_command_group_brace(const std::string& text, size_t position) {
    if (position >= text.size() || (text[position] != '{' && text[position] != '}')) {
        return false;
    }

    auto is_token_boundary = [](char c) {
        return (std::isspace(static_cast<unsigned char>(c)) != 0) || c == ';' || c == '&' ||
               c == '|' || c == '(' || c == ')';
    };

    if ((position > 0 && !is_token_boundary(text[position - 1])) ||
        (position + 1 < text.size() && !is_token_boundary(text[position + 1]))) {
        return false;
    }

    size_t previous = position;
    bool follows_newline = false;
    while (previous > 0 && std::isspace(static_cast<unsigned char>(text[previous - 1])) != 0) {
        follows_newline = follows_newline || text[previous - 1] == '\n';
        --previous;
    }

    if (previous == 0 || follows_newline) {
        return true;
    }

    char previous_char = text[previous - 1];
    if (previous_char == ';' || previous_char == '&' || previous_char == '|' ||
        previous_char == '(' || previous_char == ')' || previous_char == '{') {
        return true;
    }

    size_t word_start = previous;
    while (word_start > 0 && std::isalpha(static_cast<unsigned char>(text[word_start - 1])) != 0) {
        --word_start;
    }
    std::string_view previous_word(text.data() + word_start, previous - word_start);
    return previous_word == "if" || previous_word == "then" || previous_word == "elif" ||
           previous_word == "else" || previous_word == "do" || previous_word == "while" ||
           previous_word == "until" || previous_word == "time" || previous_char == '!';
}

size_t parser_find_keyword_token(const std::string& text, const std::string& keyword,
                                 size_t search_from) {
    if (keyword.empty() || search_from >= text.size()) {
        return std::string::npos;
    }

    std::string stripped_storage;
    const std::string& source =
        text.find('#') == std::string::npos
            ? text
            : (stripped_storage = shell_script_interpreter::detail::strip_inline_comment(text));
    utils::QuoteState state;
    bool command_start = true;
    for (size_t i = 0; i < source.size(); ++i) {
        const char c = source[i];
        if (state.consume_forward(c) == utils::QuoteAdvanceResult::Continue ||
            state.inside_quotes()) {
            command_start = false;
            continue;
        }
        if (c == '$' && i + 1 < source.size() && (source[i + 1] == '(' || source[i + 1] == '{')) {
            const size_t end = source[i + 1] == '(' ? find_matching_paren(source, i + 1)
                                                    : find_matching_brace(source, i + 1);
            if (end != std::string::npos) {
                i = end;
            }
            command_start = false;
            continue;
        }
        if (c == '\n' || c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '{' ||
            c == '}') {
            command_start = true;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            continue;
        }
        if (command_start && i >= search_from && source.compare(i, keyword.size(), keyword) == 0 &&
            parser_is_word_boundary(source, i, keyword.size())) {
            return i;
        }
        size_t end = i;
        while (end < source.size() &&
               (std::isalnum(static_cast<unsigned char>(source[end])) != 0 || source[end] == '_')) {
            ++end;
        }
        if (end > i) {
            const std::string_view word(source.data() + i, end - i);
            command_start = command_start && parser_is_word_boundary(source, i, end - i) &&
                            (word == "if" || word == "then" || word == "elif" || word == "else" ||
                             word == "while" || word == "until" || word == "do");
            i = end - 1;
        } else {
            command_start = false;
        }
    }

    return std::string::npos;
}

size_t parser_find_inline_do_position(const std::string& text, size_t search_from) {
    size_t pos = parser_find_keyword_token(text, "do", search_from);
    while (pos != std::string::npos) {
        size_t prev = pos;
        while (prev > 0 && (std::isspace(static_cast<unsigned char>(text[prev - 1])) != 0)) {
            --prev;
        }
        if (prev > 0 && text[prev - 1] == ';') {
            return pos;
        }
        pos = parser_find_keyword_token(text, "do", pos + 2);
    }
    return std::string::npos;
}

size_t parser_find_block_end(const std::string& text, const std::vector<std::string>& openers,
                             const std::string& closer, int& depth) {
    size_t search_from = 0;
    while (search_from < text.size()) {
        size_t next = parser_find_keyword_token(text, closer, search_from);
        bool closing = true;
        size_t length = closer.size();
        for (const auto& opener : openers) {
            const size_t pos = parser_find_keyword_token(text, opener, search_from);
            if (pos < next) {
                next = pos;
                closing = false;
                length = opener.size();
            }
        }
        if (next == std::string::npos) {
            break;
        }
        depth += closing ? -1 : 1;
        if (depth == 0) {
            return next;
        }
        search_from = next + length;
    }
    return std::string::npos;
}

bool parser_find_matching_parameter_expansion_end(std::string_view text, size_t opening,
                                                  size_t& end_out) {
    if (opening >= text.size() || text[opening] != '{') {
        return false;
    }
    int depth = 1;
    char quote = '\0';
    for (size_t i = opening + 1; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\\' && quote != '\'') {
            ++i;
            continue;
        }
        if (quote != '\'' && ch == '$' && i + 1 < text.size() && text[i + 1] == '{') {
            size_t nested;
            if (!parser_find_matching_parameter_expansion_end(text, i + 1, nested)) {
                return false;
            }
            i = nested;
            continue;
        }
        if ((ch == '\'' || ch == '"') && (quote == '\0' || quote == ch)) {
            quote = quote == '\0' ? ch : '\0';
            continue;
        }
        if (quote != '\0') {
            continue;
        }
        if (ch == '{') {
            ++depth;
        }
        if (ch == '}' && --depth == 0) {
            end_out = i;
            return true;
        }
    }
    return false;
}

bool parser_find_matching_command_substitution_end(const std::string& text, size_t start_index,
                                                   size_t& end_out) {
    if (start_index == 0 || start_index > text.size()) {
        return false;
    }

    int depth = 1;
    utils::QuoteState quote_state;
    struct CaseState {
        int depth;
        int phase;
    };
    std::vector<CaseState> cases;
    bool command_start = true;

    for (size_t i = start_index; i < text.size(); ++i) {
        char ch = text[i];

        if (quote_state.consume_forward(ch) == utils::QuoteAdvanceResult::Continue) {
            continue;
        }

        if (quote_state.inside_quotes()) {
            continue;
        }

        if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
            size_t end = i + 1;
            while (end < text.size() &&
                   (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_')) {
                ++end;
            }
            const std::string word = text.substr(i, end - i);
            if (command_start && word == "case") {
                cases.push_back({depth, 0});
            } else if (!cases.empty() && cases.back().depth == depth) {
                if (cases.back().phase == 0 && word == "in") {
                    cases.back().phase = 1;
                } else if (word == "esac" && (command_start || cases.back().phase == 1)) {
                    cases.pop_back();
                }
            }
            command_start = word == "then" || word == "else" || word == "elif" || word == "do" ||
                            word == "if" || word == "while" || word == "until";
            i = end - 1;
            continue;
        }
        if (ch == ';' && i + 1 < text.size() && text[i + 1] == ';' && !cases.empty() &&
            cases.back().depth == depth) {
            cases.back().phase = 1;
            ++i;
            command_start = true;
            continue;
        }
        if (!cases.empty() && cases.back().depth == depth && cases.back().phase == 1) {
            if (ch == ')') {
                cases.back().phase = 2;
                command_start = true;
            }
            continue;
        }
        if (ch == ';' || ch == '\n' || ch == '|' || ch == '&') {
            command_start = true;
        } else if (!std::isspace(static_cast<unsigned char>(ch)) && ch != '(' && ch != ')') {
            command_start = false;
        }

        if (ch == '(') {
            ++depth;
            continue;
        }

        if (ch == ')') {
            --depth;
            if (depth == 0) {
                end_out = i;
                return true;
            }
        }
    }

    return false;
}

bool parser_find_balanced_double_parens(std::string_view text, size_t open_pos,
                                        size_t& content_start_out, size_t& content_end_out,
                                        size_t& after_close_out) {
    if (open_pos + 1 >= text.size() || text.compare(open_pos, 2, "((") != 0) {
        return false;
    }

    int depth = 1;
    bool in_single = false;
    bool in_double = false;
    bool escaped = false;

    for (size_t i = open_pos + 2; i < text.size();) {
        char ch = text[i];

        if (escaped) {
            escaped = false;
            ++i;
            continue;
        }

        if (ch == '\\' && !in_single) {
            escaped = true;
            ++i;
            continue;
        }

        if (!in_double && ch == '\'') {
            in_single = !in_single;
            ++i;
            continue;
        }

        if (!in_single && ch == '"') {
            in_double = !in_double;
            ++i;
            continue;
        }

        if (in_single || in_double) {
            ++i;
            continue;
        }

        if (i + 1 < text.size() && text.compare(i, 2, "((") == 0) {
            ++depth;
            i += 2;
            continue;
        }

        if (i + 1 < text.size() && text.compare(i, 2, "))") == 0) {
            --depth;
            if (depth == 0) {
                content_start_out = open_pos + 2;
                content_end_out = i;
                after_close_out = i + 2;
                return true;
            }
            i += 2;
            continue;
        }

        ++i;
    }

    return false;
}

std::string trim_whitespace(const std::string& s) {
    return string_utils::trim_ascii_whitespace_copy(s);
}

NamedLoopHeader parse_named_loop_header(std::string header, std::string_view keyword,
                                        bool posix_mode) {
    NamedLoopHeader result;
    header = trim_whitespace(header);
    if (!header.empty() && header.back() == ';' && !is_char_escaped(header, header.size() - 1)) {
        header.pop_back();
        header = trim_whitespace(header);
    }

    size_t pos = keyword.size();
    auto next_word = [&] {
        while (pos < header.size() && std::isspace(static_cast<unsigned char>(header[pos]))) {
            ++pos;
        }
        const size_t start = pos;
        pos = find_token_end_with_quotes(header, pos, header.size(), ";&|<>()");
        if (pos == start && pos < header.size()) {
            ++pos;
        }
        return header.substr(start, pos - start);
    };

    result.variable = next_word();
    if (result.variable.empty()) {
        result.error = "expected a loop variable after '" + std::string(keyword) + "'";
        return result;
    }
    if (!is_valid_identifier(result.variable)) {
        result.error = "invalid loop variable '" + result.variable + "'";
        return result;
    }
    if (!posix_mode && result.variable == "in") {
        result.error = "unexpected 'in' where a loop variable was expected after '" +
                       std::string(keyword) + "'; use a variable name such as 'i'";
        return result;
    }

    const std::string token = next_word();
    if (token.empty()) {
        return result;
    }
    if (token != "in") {
        result.error = "unexpected token '" + token + "' after loop variable '" + result.variable +
                       "'; expected 'in' or the end of the loop header";
        return result;
    }

    result.has_in = true;
    result.words = trim_whitespace(header.substr(pos));
    return result;
}

bool parse_assignment(const std::string& arg, std::string& name, std::string& value,
                      bool strip_surrounding_quotes) {
    if (!split_on_first_equals(arg, name, value, true)) {
        return false;
    }

    if ((strip_surrounding_quotes && value.size() >= 2) &&
        ((value.front() == '"' && value.back() == '"') ||
         (value.front() == '\'' && value.back() == '\''))) {
        value = value.substr(1, value.size() - 2);
    }

    return true;
}

bool parse_env_assignment(const std::string& arg, std::string& name, std::string& value,
                          bool strip_surrounding_quotes) {
    std::string parsed_name;
    std::string parsed_value;
    if (!parse_assignment(arg, parsed_name, parsed_value, strip_surrounding_quotes)) {
        return false;
    }

    parsed_name = trim_whitespace(parsed_name);
    if (!is_valid_identifier(parsed_name)) {
        return false;
    }

    name = std::move(parsed_name);
    value = std::move(parsed_value);
    return true;
}

bool parse_assignment_operand(const std::string& arg, AssignmentOperand& operand,
                              bool strip_surrounding_quotes) {
    std::string parsed_name;
    std::string parsed_value;
    if (parse_assignment(arg, parsed_name, parsed_value, strip_surrounding_quotes)) {
        operand.name = std::move(parsed_name);
        operand.value = std::move(parsed_value);
        operand.has_assignment = true;
        return true;
    }

    operand.name = arg;
    operand.value.clear();
    operand.has_assignment = false;
    return true;
}

std::string normalize_assignment_target(std::string target, bool& append) {
    append = false;
    if (!target.empty() && target.back() == '+') {
        append = true;
        target.pop_back();
    }
    return target;
}

std::string assignment_target_base_name(const std::string& target) {
    const size_t left_bracket = target.find('[');
    return left_bracket == std::string::npos ? target : target.substr(0, left_bracket);
}

size_t find_closing_parenthesis_token(const std::vector<std::string>& tokens, size_t open_index) {
    int depth = 0;
    for (size_t index = open_index; index < tokens.size(); ++index) {
        if (tokens[index] == "(") {
            ++depth;
        } else if (tokens[index] == ")" && --depth == 0) {
            return index;
        }
    }
    return std::string::npos;
}

bool split_on_first_equals(const std::string& value, std::string& left, std::string& right,
                           bool require_nonempty_left) {
    size_t equals_pos = value.find('=');
    if (equals_pos == std::string::npos) {
        return false;
    }
    if (require_nonempty_left && equals_pos == 0) {
        return false;
    }

    left = value.substr(0, equals_pos);
    right = value.substr(equals_pos + 1);
    return true;
}

namespace {

bool is_assignment_lhs(const std::string& lhs) {
    if (lhs.empty()) {
        return false;
    }

    std::string candidate = lhs;
    if (!candidate.empty() && candidate.back() == '+') {
        candidate.pop_back();
    }
    if (candidate.empty()) {
        return false;
    }

    if (is_valid_identifier(candidate)) {
        return true;
    }

    if (candidate.front() == '[') {
        if (candidate.back() != ']') {
            return false;
        }
        return candidate.size() > 2;
    }

    size_t left_bracket = candidate.find('[');
    if (left_bracket == std::string::npos || candidate.back() != ']') {
        return false;
    }

    std::string name = candidate.substr(0, left_bracket);
    if (!is_valid_identifier(name)) {
        return false;
    }

    return (left_bracket + 2) < candidate.size();
}

}  // namespace

bool looks_like_assignment(const std::string& value) {
    std::string name;
    std::string rhs;
    if (!split_on_first_equals(value, name, rhs, true)) {
        return false;
    }

    return is_assignment_lhs(name);
}

namespace {

size_t find_matching_delimiter(const std::string& text, size_t start_pos, char opening,
                               char closing) {
    if (start_pos >= text.length() || text[start_pos] != opening) {
        return std::string::npos;
    }

    std::string stripped_storage;
    const std::string& source =
        text.find('#') == std::string::npos
            ? text
            : (stripped_storage = shell_script_interpreter::detail::strip_inline_comment(text));
    utils::QuoteState state;
    int depth = 0;
    // a case pattern ends with an unbalanced ')' and can start with '('. one entry for each
    // open case: 0 waits for `in`, 1 expects a pattern, 2 runs the commands of a pattern.
    std::vector<int> cases;
    auto command_word_at = [&](size_t i, std::string_view word) {
        if (source.compare(i, word.size(), word) != 0 ||
            !parser_is_word_boundary(source, i, word.size())) {
            return false;
        }
        size_t j = i;
        while (j > start_pos && (source[j - 1] == ' ' || source[j - 1] == '\t')) {
            --j;
        }
        if (std::string_view(";&|(){}\n").find(source[j - 1]) != std::string_view::npos) {
            return true;
        }
        static constexpr std::array<std::string_view, 3> kKeywords{"then", "do", "else"};
        return std::any_of(kKeywords.begin(), kKeywords.end(), [&](std::string_view keyword) {
            const size_t k = keyword.size();
            return j >= k && source.compare(j - k, k, keyword) == 0 &&
                   parser_is_word_boundary(source, j - k, k);
        });
    };
    for (size_t i = start_pos; i < source.length(); ++i) {
        if (state.consume_forward(source[i]) == utils::QuoteAdvanceResult::Continue ||
            state.inside_quotes()) {
            continue;
        }

        if (opening == '(' && i > start_pos) {
            const char c = source[i];
            const int top = cases.empty() ? -1 : cases.back();
            if (top == 1 && (c == '(' || c == ')')) {
                cases.back() = c == ')' ? 2 : 1;
                continue;
            }
            if (top == 2 && c == ';' && i + 1 < source.size() &&
                (source[i + 1] == ';' || source[i + 1] == '&')) {
                cases.back() = 1;
                ++i;
                continue;
            }
            if (top == 0 && source.compare(i, 2, "in") == 0 &&
                parser_is_word_boundary(source, i, 2)) {
                cases.back() = 1;
                ++i;
                continue;
            }
            if (top > 0 && command_word_at(i, "esac")) {
                cases.pop_back();
                i += 3;
                continue;
            }
            if (command_word_at(i, "case")) {
                cases.push_back(0);
                i += 3;
                continue;
            }
        }

        if (source[i] == opening) {
            depth++;
        } else if (source[i] == closing) {
            depth--;
            if (depth == 0) {
                return i;
            }
        }
    }

    return std::string::npos;
}

}  // namespace

size_t find_matching_paren(const std::string& text, size_t start_pos) {
    return find_matching_delimiter(text, start_pos, '(', ')');
}

size_t find_matching_brace(const std::string& text, size_t start_pos) {
    return find_matching_delimiter(text, start_pos, '{', '}');
}
