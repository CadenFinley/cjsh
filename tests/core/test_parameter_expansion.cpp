/*
  test_parameter_expansion.cpp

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

#include <cstddef>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>

#include "parameter_expansion_evaluator.h"
#include "pattern_matcher.h"
#include "shell.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

namespace {

struct Outcome {
    const char* result;
    size_t expansions = 0;
    size_t writes = 0;
};

void test_operand_selection(test_support::Counts& counts) {
    struct Operator {
        const char* spelling;
        Outcome unset;
        Outcome empty;
        Outcome nonempty;
    };
    const Operator operators[] = {
        {"-", {"expanded-word", 1}, {""}, {"value"}},
        {":-", {"expanded-word", 1}, {"expanded-word", 1}, {"value"}},
        {"+", {""}, {"expanded-word", 1}, {"expanded-word", 1}},
        {":+", {""}, {""}, {"expanded-word", 1}},
        {"=", {"expanded-word", 1, 1}, {""}, {"value"}},
        {":=", {"expanded-word", 1, 1}, {"expanded-word", 1, 1}, {"value"}},
        {"?", {nullptr, 1}, {""}, {"value"}},
        {":?", {nullptr, 1}, {nullptr, 1}, {"value"}},
    };

    for (const auto& op : operators) {
        const std::string expression = std::string("v") + op.spelling + "word";
        const char* values[] = {nullptr, "", "value"};
        const Outcome outcomes[] = {op.unset, op.empty, op.nonempty};
        for (size_t i = 0; i < 3; ++i) {
            const char* initial = values[i];
            const auto& expected = outcomes[i];
            size_t expansions = 0;
            size_t writes = 0;
            std::string assignment;
            ParameterExpansionEvaluator evaluator(
                [&](const std::string&) { return initial != nullptr ? initial : ""; },
                [&](const std::string& name, const std::string& value) {
                    ++writes;
                    assignment = name;
                    assignment.append("=").append(value);
                },
                [&](const std::string&) { return initial != nullptr; }, nullptr, nullptr, nullptr,
                [&](const std::string& word) {
                    ++expansions;
                    return "expanded-" + word;
                });
            bool result_matches = false;
            try {
                const std::string result = evaluator.expand(expression);
                result_matches = expected.result != nullptr && result == expected.result;
            } catch (const std::runtime_error& error) {
                result_matches =
                    expected.result == nullptr &&
                    std::string(error.what()).find("v: expanded-word") != std::string::npos;
            }
            if (!counts.check(result_matches && expansions == expected.expansions &&
                              writes == expected.writes &&
                              assignment == (expected.writes != 0 ? "v=expanded-word" : ""))) {
                (void)std::fprintf(stderr, "[FAIL] %s with v=%s: expansions=%zu writes=%zu\n",
                                   expression.c_str(), initial != nullptr ? initial : "<unset>",
                                   expansions, writes);
            }
        }
    }
}

void test_default_workload(test_support::Counts& counts) {
    ParameterExpansionEvaluator evaluator([](const std::string&) { return ""; }, nullptr,
                                          [](const std::string&) { return false; }, nullptr);
    const std::string expression = "v:-fallback";
    counts.check(test_support::expect(evaluator.expand(expression) == "fallback",
                                      "an unset parameter expands to its default"));
    volatile size_t size = 0;
    test_support::report_function_time("ParameterExpansionEvaluator::expand", "unset_default",
                                       [&] { size = evaluator.expand(expression).size(); });
    (void)size;

    std::string value = "/usr/local/alpha/share/alpha/doc";
    PatternMatcher matcher;
    auto pattern_eval = test_support::make_expansion_evaluator(value, matcher);
    const std::string strip_expr = "v##*/*/";
    const std::string replace_expr = "v//alpha/beta";
    counts.check(test_support::expect(pattern_eval.expand(strip_expr) == "doc",
                                      "longest prefix strip extracts the final path segment"));
    counts.check(
        test_support::expect(pattern_eval.expand(replace_expr) == "/usr/local/beta/share/beta/doc",
                             "global pattern replacement updates every occurrence"));
    volatile size_t pattern_size = 0;
    test_support::report_function_time(
        "ParameterExpansionEvaluator::expand", "pattern_strip_and_replace", [&] {
            pattern_size =
                pattern_eval.expand(strip_expr).size() + pattern_eval.expand(replace_expr).size();
        });

    // Verify and benchmark fast paths for *<lit1>*<lit2> prefix strip, escaped slashes,
    // and single-character deletion / replacement.
    value = "/usr/local/alpha/share/doc";
    counts.check(test_support::expect(pattern_eval.expand("v#*local*share/") == "doc",
                                      "shortest double-star literal prefix strip"));
    counts.check(test_support::expect(pattern_eval.expand("v##*local*share/") == "doc",
                                      "longest double-star literal prefix strip"));
    counts.check(test_support::expect(pattern_eval.expand("v##*missing*share/") == value,
                                      "non-matching double-star literal prefix strip"));
    counts.check(test_support::expect(pattern_eval.expand("v##*a*a*") == "",
                                      "trailing star double-star literal prefix strip"));
    counts.check(
        test_support::expect(pattern_eval.expand(R"(v//\//_)") == "_usr_local_alpha_share_doc",
                             "escaped slash global replacement"));
    counts.check(
        test_support::expect(pattern_eval.expand(R"(v/\//_)") == "_usr/local/alpha/share/doc",
                             "escaped slash first replacement"));
    counts.check(
        test_support::expect(pattern_eval.expand("v/#\\/usr/opt") == "opt/local/alpha/share/doc",
                             "anchored prefix replacement with escaped slash"));
    counts.check(
        test_support::expect(pattern_eval.expand("v/%doc/man") == "/usr/local/alpha/share/man",
                             "anchored suffix replacement"));
    counts.check(
        test_support::expect(pattern_eval.expand("v^") == value &&
                                 pattern_eval.expand("v^^") == "/USR/LOCAL/ALPHA/SHARE/DOC" &&
                                 pattern_eval.expand("v,,") == value,
                             "case conversion operators"));
    counts.check(test_support::expect(pattern_eval.expand("v:5:5") == "local",
                                      "substring extraction operator"));
    counts.check(test_support::expect(pattern_eval.expand("#v") == "26", "length operator"));

    const std::string double_star_expr = "v##*local*share/";
    test_support::report_function_time(
        "ParameterExpansionEvaluator::expand", "double_star_prefix_strip",
        [&] { pattern_size = pattern_eval.expand(double_star_expr).size(); });

    std::string digits = "1260771827";
    auto digit_eval = test_support::make_expansion_evaluator(digits, matcher);
    const std::string single_char_expr = "v//7/";
    counts.check(test_support::expect(digit_eval.expand(single_char_expr) == "1260182",
                                      "single-character global deletion removes all matches"));
    counts.check(test_support::expect(digit_eval.expand("v//9/") == digits,
                                      "single-character deletion miss preserves value"));
    counts.check(test_support::expect(digit_eval.expand("v/7/X") == "1260X71827",
                                      "single-character first replacement updates first match"));
    test_support::report_function_time(
        "ParameterExpansionEvaluator::expand", "single_char_delete",
        [&] { pattern_size = digit_eval.expand(single_char_expr).size(); });
    (void)pattern_size;
}

}  // namespace

int main() {
    test_support::Counts counts;
    test_operand_selection(counts);
    test_default_workload(counts);
    counts.report();
    return counts.failed == 0 ? 0 : 1;
}
