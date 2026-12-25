/*
  test_utility_functions.cpp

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

#include <array>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "edit_distance_utils.h"
#include "numeric_utils.h"
#include "quote_info.h"
#include "redirection_utils.h"
#include "string_utils.h"
#include "test_support.h"
#include "wait_status_utils.h"

// The frame is larger than one page, so the compiler emits a stack probe for it.
[[gnu::noinline]] int throw_across_large_frame(size_t index) {
    std::array<volatile char, 3 * 4096> buffer;
    buffer[index % buffer.size()] = 1;
    if (buffer[index % buffer.size()] == 1) {
        throw std::runtime_error("large frame");
    }
    return buffer[0];
}

bool catches_exception_across_large_frame() {
    try {
        return throw_across_large_frame(7) < 0;
    } catch (const std::runtime_error&) {
        return true;
    }
}

int main() {
    test_support::Counts counts;
    const auto expect = [&](bool condition, const char* name) {
        counts.check(test_support::expect(condition, name));
    };
    expect(catches_exception_across_large_frame(),
           "an exception crosses a stack frame larger than one page");
    expect(remove_escape_markers("literal") == "literal", "plain text needs no escape decoding");
    expect(remove_escape_markers("a\x1f*\x1f") == "a*",
           "a trailing escape marker adds no character");
    expect(remove_escape_markers("\x1f\x1f") == "\x1f",
           "an escaped marker represents a literal marker");
    const std::vector<std::string> parts = {"unused", "", "value", ""};
    expect(string_utils::join_strings(parts, ":", 1) == ":value:",
           "joining a suffix preserves its empty elements");
    volatile size_t joined_size = 0;
    test_support::report_function_time(
        "string_utils::join_strings", "suffix_with_empty_elements",
        [&] { joined_size = string_utils::join_strings(parts, ":", 1).size(); });
    (void)joined_size;
    expect(string_utils::join_strings(parts, ":", parts.size()).empty() &&
               string_utils::join_strings({}, ":").empty(),
           "joining an empty range produces an empty string");

    struct NumericCase {
        const char* text;
        bool valid;
        long value;
    };
    const std::vector<NumericCase> numeric_cases = {
        {"0", true, 0},   {"-17", true, -17}, {"+42", true, 42}, {" 4", true, 4},
        {"4 ", false, 0}, {"+", false, 0},    {"4x", false, 0},  {"", false, 0}};
    for (const auto& test : numeric_cases) {
        long value = 0;
        const bool valid = numeric_utils::parse_long_strict(test.text, value);
        if (!counts.check(valid == test.valid && value == test.value)) {
            (void)std::fprintf(stderr, "[FAIL] parse_long_strict input '%s'\n", test.text);
        }
    }
    const std::string max_long = std::to_string(std::numeric_limits<long>::max());
    long long_value = 19;
    expect(!numeric_utils::parse_long_strict(max_long + "0", long_value) && long_value == 19,
           "long overflow preserves the output value");
    expect(numeric_utils::parse_long_strict(max_long, long_value) &&
               long_value == std::numeric_limits<long>::max(),
           "the maximum long value parses");
    int int_value = 0;
    expect(numeric_utils::parse_int_strict("-20", int_value) && int_value == -20, "negative int");
    expect(numeric_utils::parse_int_in_range("10", 10, 15, int_value) && int_value == 10,
           "the lower bound is inclusive");
    expect(numeric_utils::parse_int_in_range("15", 10, 15, int_value) && int_value == 15,
           "the upper bound is inclusive");
    expect(!numeric_utils::parse_int_in_range("16", 10, 15, int_value) && int_value == 15,
           "an out-of-range value preserves the output value");
    expect(numeric_utils::parse_exit_status_or("8", 7) == 8, "valid exit status");
    expect(numeric_utils::parse_exit_status_or("bad", 7) == 7, "invalid exit status fallback");

    using redirection_utils::RedirectionOperator;
    struct RedirectionCase {
        std::string_view spelling;
        RedirectionOperator op;
        bool operand;
    };
    const std::vector<RedirectionCase> redirections = {
        {"<", RedirectionOperator::Input, true},
        {">", RedirectionOperator::Output, true},
        {">>", RedirectionOperator::Append, true},
        {">|", RedirectionOperator::ForceOutput, true},
        {"&>", RedirectionOperator::BothOutput, true},
        {"<<", RedirectionOperator::HereDoc, true},
        {"<<-", RedirectionOperator::HereDocStrip, true},
        {"<<<", RedirectionOperator::HereString, true},
        {"<>", RedirectionOperator::ReadWrite, true},
        {"<&", RedirectionOperator::DupInput, true},
        {">&", RedirectionOperator::DupOutput, true},
        {"2>", RedirectionOperator::StderrOutput, true},
        {"2>>", RedirectionOperator::StderrAppend, true},
        {"2>&1", RedirectionOperator::StderrToStdout, false},
        {">&2", RedirectionOperator::StdoutToStderr, false}};
    for (const auto& test : redirections) {
        const auto parsed = redirection_utils::parse_operator_token(test.spelling);
        expect(parsed == test.op && redirection_utils::requires_operand(test.op) == test.operand &&
                   test.spelling == redirection_utils::operator_spelling(test.op),
               test.spelling.data());
        const auto at =
            redirection_utils::parse_operator_at("x" + std::string(test.spelling) + "y", 1);
        expect(at && at->op == test.op && at->length == test.spelling.size(), test.spelling.data());
    }
    expect(!redirection_utils::parse_operator_token("???"), "unknown redirection operator");
    expect(!redirection_utils::parse_operator_at("x", 1), "operator at end of input");

    expect(wait_status_utils::to_exit_code(7 << 8) == 7, "normal process exit");
    expect(wait_status_utils::to_exit_code(SIGTERM) == 128 + SIGTERM, "signal termination");
    expect(wait_status_utils::to_exit_code((SIGSTOP << 8) | 0x7f, 9) == 9,
           "stopped process fallback");

    struct DistanceCase {
        std::string source;
        std::string target;
        int distance;
    };
    const std::vector<DistanceCase> distances = {
        {"", "", 0}, {"kitten", "sitting", 3}, {"same", "same", 0}, {"abc", "ab", 1}};
    for (const auto& test : distances) {
        expect(edit_distance_utils::levenshtein_distance(test.source, test.target) == test.distance,
               test.target.c_str());
        expect(edit_distance_utils::levenshtein_distance_with_limit(test.source, test.target,
                                                                    test.distance) == test.distance,
               test.target.c_str());
    }
    expect(edit_distance_utils::levenshtein_distance_with_limit("same", "same", -1) ==
               std::numeric_limits<int>::max(),
           "negative edit distance limit");
    expect(edit_distance_utils::levenshtein_distance_with_limit("abcd", "a", 1) == 2,
           "length difference exceeds the limit");
    expect(edit_distance_utils::levenshtein_distance_with_limit("abcd", "wxyz", 1) == 2,
           "substitution count exceeds the limit");

    volatile long parsed_number = 0;
    test_support::report_function_time("numeric_utils::parse_long_strict", "signed_decimal", [&] {
        long value = 0;
        parsed_number = numeric_utils::parse_long_strict("-123456", value) ? value : 0;
    });
    volatile size_t operator_length = 0;
    test_support::report_function_time(
        "redirection_utils::parse_operator_at", "descriptor_dup", [&] {
            const auto op = redirection_utils::parse_operator_at("cmd 2>&1", 4);
            operator_length = op ? op->length : 0;
        });
    const std::string source = "completion";
    const std::string target = "completions";
    volatile int distance = 0;
    test_support::report_function_time(
        "edit_distance_utils::levenshtein_distance_with_limit", "command_suggestion", [&] {
            distance = edit_distance_utils::levenshtein_distance_with_limit(source, target, 2);
        });
    const std::string utf8_line = "echo caf\xc3\xa9 \xe7\x95\x8c\xe7\x95\x8c plain_ascii 12345";
    const auto utf8_offsets = string_utils::character_offsets(utf8_line);
    const size_t expected_offsets = MB_CUR_MAX > 1 ? 31 : utf8_line.size() + 1;
    expect(utf8_offsets.size() == expected_offsets && utf8_offsets.front() == 0 &&
               utf8_offsets.back() == utf8_line.size(),
           "utf8 character offsets track multibyte boundaries");
    volatile size_t offset_count = 0;
    test_support::report_function_time("string_utils::character_offsets", "utf8_line", [&] {
        offset_count = string_utils::character_offsets(utf8_line).size();
    });
    (void)offset_count;
    expect(parsed_number == -123456, "signed decimal workload");
    expect(operator_length == 4, "descriptor duplication workload");
    expect(distance == 1, "command suggestion workload");
    counts.report();
    return counts.failed == 0 ? 0 : 1;
}
