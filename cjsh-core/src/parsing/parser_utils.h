/*
  parser_utils.h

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

#ifndef CJSH_CORE_SRC_PARSING_PARSER_UTILS_H
#define CJSH_CORE_SRC_PARSING_PARSER_UTILS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Append the UTF-8 form of a code point. Like Bash, encode surrogates and values up to U+7FFFFFFF.
// Like dash, POSIX mode gives no text for a value above U+10FFFF.
void append_utf8(std::string& out, std::uint32_t code_point);

// Decode the escapes of the text between the quotes of $'...'.
// Without DOLLAR_QUOTE, decode them as ${value@E} does: \c\\ is control-backslash and a backslash.
std::string decode_ansi_c_escapes(std::string_view text, bool dollar_quote);

// End of the parameter name (including an optional length prefix), or npos
// when the expression uses syntax outside POSIX.1-2024.
size_t posix_parameter_name_end(std::string_view expression);
bool parser_find_matching_parameter_expansion_end(std::string_view text, size_t opening,
                                                  size_t& end_out);
std::string trim_whitespace(const std::string& s);
// A shell name: [A-Za-z_][A-Za-z0-9_]*. Use only ASCII, so the locale cannot change the result.
inline bool is_valid_identifier_start(char c) {
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
inline bool is_valid_identifier_char(char c) {
    return is_valid_identifier_start(c) || (c >= '0' && c <= '9');
}
inline bool is_valid_identifier(std::string_view name) {
    return !name.empty() && is_valid_identifier_start(name.front()) &&
           std::all_of(name.begin(), name.end(), is_valid_identifier_char);
}

struct NamedLoopHeader {
    std::string variable;
    bool has_in = false;
    std::string words;
    std::string error;
};

// Parse an unexpanded for/select header, excluding the do keyword and body.
NamedLoopHeader parse_named_loop_header(std::string header, std::string_view keyword,
                                        bool posix_mode);

bool parse_assignment(const std::string& arg, std::string& name, std::string& value,
                      bool strip_surrounding_quotes = false);
bool parse_env_assignment(const std::string& arg, std::string& name, std::string& value,
                          bool strip_surrounding_quotes = false);

struct AssignmentOperand {
    std::string name;
    std::string value;
    bool has_assignment = false;
};

bool parse_assignment_operand(const std::string& arg, AssignmentOperand& operand,
                              bool strip_surrounding_quotes = false);
std::string normalize_assignment_target(std::string target, bool& append);
std::string assignment_target_base_name(const std::string& target);

bool split_on_first_equals(const std::string& value, std::string& left, std::string& right,
                           bool require_nonempty_left = true);
bool looks_like_assignment(const std::string& value);

bool is_hex_digit(char c);
int from_hex_digit(char c);

bool is_char_escaped(const std::string& str, size_t pos);

bool parser_starts_with_keyword_token(std::string_view text, std::string_view keyword,
                                      bool allow_open_paren_boundary = false);

bool parser_is_command_group_brace(const std::string& text, size_t position);
size_t parser_find_keyword_token(const std::string& text, const std::string& keyword,
                                 size_t search_from = 0);
size_t parser_find_inline_do_position(const std::string& text, size_t search_from = 0);
bool parser_find_balanced_double_parens(std::string_view text, size_t open_pos,
                                        size_t& content_start_out, size_t& content_end_out,
                                        size_t& after_close_out);
size_t find_matching_paren(const std::string& text, size_t start_pos);
size_t find_matching_brace(const std::string& text, size_t start_pos);
// Track nesting across source lines and return the closer that finishes the block.
size_t parser_find_block_end(const std::string& text, const std::vector<std::string>& openers,
                             const std::string& closer, int& depth);
#endif  // CJSH_CORE_SRC_PARSING_PARSER_UTILS_H
