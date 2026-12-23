/*
  test_arithmetic_expansion.cpp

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

#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "arithmetic_evaluator.h"
#include "test_support.h"

namespace {

struct ArithmeticCase {
    const char* expression;
    long long expected;
    std::map<std::string, long long> variables;
    std::map<std::string, long long> expected_variables;
};

void test_arithmetic_cases(test_support::Counts& counts) {
    const std::vector<ArithmeticCase> cases = {
        {"1 + 2 * 3", 7, {}, {}},
        {"(1 + 2) * 3", 9, {}, {}},
        {"20 / 3 % 4", 2, {}, {}},
        {"x / 3", -6, {{"x", -20}}, {{"x", -20}}},
        {"20 % x", 2, {{"x", 3}}, {{"x", 3}}},
        {"-20 % 3", -2, {}, {}},
        {"1 << 2 + 1", 8, {}, {}},
        {"32 >> 2", 8, {}, {}},
        {"12 & 10 ^ 1 | 2", 11, {}, {}},
        {"!0 + !8", 1, {}, {}},
        {"3 < 4 && 5 != 6", 1, {}, {}},
        {"3 == 4 || 7 >= 8", 0, {}, {}},
        {"2**3**2", 512, {}, {}},
        {"010 + 0x10 + 2#11", 27, {}, {}},
        {"64#_ - 64#@", 1, {}, {}},
        {"(x=1+2,x*2)", 6, {{"x", 0}}, {{"x", 3}}},
        {"x = y = 5", 5, {{"x", 0}, {"y", 0}}, {{"x", 5}, {"y", 5}}},
        {"x *= 3 + 2", 10, {{"x", 2}}, {{"x", 10}}},
        {"x++", 1, {{"x", 1}}, {{"x", 2}}},
        {"--x", 0, {{"x", 1}}, {{"x", 0}}},
        {"0 && (x=9)", 0, {{"x", 1}}, {{"x", 1}}},
        {"1 && (x=9)", 1, {{"x", 1}}, {{"x", 9}}},
        {"1 || (x=9)", 1, {{"x", 1}}, {{"x", 1}}},
        {"0 || (x=9)", 1, {{"x", 1}}, {{"x", 9}}},
        {"1 ? (x=4) : (x=9)", 4, {{"x", 1}}, {{"x", 4}}},
        {"0 ? 1/0 : (x=9)", 9, {{"x", 1}}, {{"x", 9}}},
        {"1 || 1/0", 1, {}, {}},
    };

    for (const auto& test : cases) {
        auto variables = test.variables;
        ArithmeticEvaluator evaluator(
            [&](const std::string& name) { return variables[name]; },
            [&](const std::string& name, long long value) { variables[name] = value; });
        const long long result = evaluator.evaluate(test.expression);
        const bool passed = result == test.expected && variables == test.expected_variables;
        (void)counts.check(passed);
        if (!passed) {
            (void)std::fprintf(stderr, "[FAIL] arithmetic %s: result=%lld\n", test.expression,
                               result);
        }
    }
}

void test_arithmetic_errors_and_recovery(test_support::Counts& counts) {
    ArithmeticEvaluator evaluator([](const std::string&) { return 20; },
                                  [](const std::string&, long long) {});
    for (const char* expression :
         {"2#2", "08", "65#1", "1 / 0", "1 % 0", "(2 + 3", "2 +", "(x+1)=4", "2 3", "*"}) {
        bool rejected = false;
        try {
            (void)evaluator.evaluate(expression);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        counts.check(test_support::expect(rejected, expression));
    }

    counts.check(test_support::expect(evaluator.evaluate("-1") == -1,
                                      "a new expression reads its own leading operator"));
    const std::string expression = "(3+4)*5+7";
    counts.check(test_support::expect(evaluator.evaluate(expression) == 42,
                                      "arithmetic precedence workload"));
    volatile long long result = 0;
    test_support::report_function_time("ArithmeticEvaluator::evaluate", "precedence",
                                       [&] { result = evaluator.evaluate(expression); });
    (void)result;

    std::map<std::string, long long> state = {{"a", 300}, {"b", 5}, {"c", 10}};
    ArithmeticEvaluator stateful(
        [&](const std::string& name) { return state[name]; },
        [&](const std::string& name, long long value) { state[name] = value; });
    const std::string compound_expr = "((a & 255) ^ (b << 2)) ? (c += 3) : (c -= 1)";
    counts.check(test_support::expect(stateful.evaluate(compound_expr) == 13 && state["c"] == 13,
                                      "arithmetic bitwise and ternary workload"));
    state["c"] = 10;
    volatile long long compound_result = 0;
    test_support::report_function_time("ArithmeticEvaluator::evaluate", "bitwise_and_ternary", [&] {
        state["c"] = 10;
        compound_result = stateful.evaluate(compound_expr);
    });
    (void)compound_result;
}

}  // namespace

int main() {
    test_support::Counts counts;
    test_arithmetic_cases(counts);
    test_arithmetic_errors_and_recovery(counts);
    counts.report();
    return counts.failed == 0 ? 0 : 1;
}
