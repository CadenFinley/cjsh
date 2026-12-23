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

#include <climits>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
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
        // Simple fast path and compound assignments.
        {"x += 5", 8, {{"x", 3}}, {{"x", 8}}},
        {"x -= 5", -2, {{"x", 3}}, {{"x", -2}}},
        {"x *= 4", 12, {{"x", 3}}, {{"x", 12}}},
        {"x /= 3", 6, {{"x", 20}}, {{"x", 6}}},
        {"x %= 3", 2, {{"x", 20}}, {{"x", 2}}},
        {"x <<= 2", 12, {{"x", 3}}, {{"x", 12}}},
        {"x >>= 1", 4, {{"x", 9}}, {{"x", 4}}},
        {"x &= 6", 2, {{"x", 3}}, {{"x", 2}}},
        {"x ^= 5", 6, {{"x", 3}}, {{"x", 6}}},
        {"x |= 4", 7, {{"x", 3}}, {{"x", 7}}},
        {"++x", 4, {{"x", 3}}, {{"x", 4}}},
        {"x--", 3, {{"x", 3}}, {{"x", 2}}},
        {"++5", 5, {}, {}},
        {"--5", 5, {}, {}},
        {"+-~0", 1, {}, {}},
        {"a[1] += 5", 12, {{"a[1]", 7}}, {{"a[1]", 12}}},
        {"(x += 2) + (y -= 1)", 14, {{"x", 3}, {"y", 10}}, {{"x", 5}, {"y", 9}}},
        {"(++x) + (--y)", 13, {{"x", 3}, {"y", 10}}, {{"x", 4}, {"y", 9}}},
        {"(x++) + (y--)", 13, {{"x", 3}, {"y", 10}}, {{"x", 4}, {"y", 9}}},
        {"x += (x = 5)", 7, {{"x", 2}}, {{"x", 7}}},
        {"a[0] ? (1 << 2) + (8 >> 1) + ((3 & 6) | (1 ^ 2)) + (2 ** 3) : 0",
         19,
         {{"a[0]", 1}},
         {{"a[0]", 1}}},
        {"a[0] ? 0 : (1 || (a[0] = 9)) + (0 && (a[0] = 8))", 1, {{"a[0]", 0}}, {{"a[0]", 0}}},
        {"x + a[i+1]",
         15,
         {{"x", 4}, {"i", 2}, {"a[i+1]", 11}},
         {{"x", 4}, {"i", 2}, {"a[i+1]", 11}}},
        {"0 && (1 / 0) + (x = 9)", 0, {{"x", 1}}, {{"x", 1}}},
        {"0 && (x = 1) || (y = 2)", 1, {{"x", 0}, {"y", 0}}, {{"x", 0}, {"y", 2}}},
        {"(product - first - second) % 9 || (first % 10 == 0 && second % 10 == 0)",
         0,
         {{"product", 1260}, {"first", 21}, {"second", 60}},
         {{"product", 1260}, {"first", 21}, {"second", 60}}},
        {"(product - first - second) % 9 || (first % 10 == 0 && second % 10 == 0)",
         1,
         {{"product", 1200}, {"first", 20}, {"second", 60}},
         {{"product", 1200}, {"first", 20}, {"second", 60}}},
        {"9000000000000000000 + 1", 9000000000000000001LL, {}, {}},
        {"-9223372036854775807 - 1", LLONG_MIN, {}, {}},
    };

    for (const auto& test : cases) {
        auto variables = test.variables;
        ArithmeticEvaluator evaluator(
            [&](const std::string& name) { return variables[name]; },
            [&](const std::string& name, long long value) { variables[name] = value; });
        const long long result = evaluator.evaluate(test.expression);
        // Evaluate a second time to exercise the cached bytecode path with fresh state.
        auto variables_second = test.variables;
        ArithmeticEvaluator cached_evaluator(
            [&](const std::string& name) { return variables_second[name]; },
            [&](const std::string& name, long long value) { variables_second[name] = value; });
        const long long cached_result = cached_evaluator.evaluate(test.expression);
        const bool passed = result == test.expected && variables == test.expected_variables &&
                            cached_result == test.expected &&
                            variables_second == test.expected_variables;
        (void)counts.check(passed);
        if (!passed) {
            (void)std::fprintf(stderr, "[FAIL] arithmetic %s: result=%lld cached=%lld\n",
                               test.expression, result, cached_result);
        }
    }

    // Exercise bytecode compiler fallbacks: deep unary, deep assignment, >64 ops, and reentrancy.
    {
        std::map<std::string, long long> vars;
        ArithmeticEvaluator eval(
            [&](const std::string& name) { return vars[name]; },
            [&](const std::string& name, long long value) { vars[name] = value; });
        const std::string deep_unary(40, '-');
        counts.check(test_support::expect(eval.evaluate(deep_unary + "7") == 7,
                                          "deep unary nesting falls back cleanly"));

        std::string deep_assign;
        for (int i = 0; i < 36; ++i) {
            deep_assign += 'v';
            deep_assign += std::to_string(i);
            deep_assign += '=';
        }
        deep_assign += '9';
        counts.check(test_support::expect(
            eval.evaluate(deep_assign) == 9 && vars["v0"] == 9 && vars["v35"] == 9,
            "deep chained assignment falls back cleanly"));

        std::string many_ops = "1";
        for (int i = 0; i < 70; ++i) {
            many_ops += "+1";
        }
        counts.check(test_support::expect(eval.evaluate(many_ops) == 71,
                                          "expressions over 64 ops fall back cleanly"));

        // Reentrant evaluation of the exact same expression exercises slot.active > 0.
        int depth = 0;
        const std::string reentrant_expr = "(r + 1) * 2";
        ArithmeticEvaluator reentrant_eval(
            [&](const std::string&) -> long long {
                if (depth++ == 0) {
                    return reentrant_eval.evaluate(reentrant_expr);
                }
                return 3;
            },
            [](const std::string&, long long) {});
        counts.check(test_support::expect(reentrant_eval.evaluate(reentrant_expr) == 18,
                                          "reentrant cached bytecode evaluation succeeds"));

        // LLONG_MIN / -1 and LLONG_MIN % -1 wrap cleanly in cached bytecode.
        vars["minv"] = LLONG_MIN;
        vars["neg1"] = -1;
        counts.check(test_support::expect(eval.evaluate("(minv / neg1) + 0") == LLONG_MIN &&
                                              eval.evaluate("(minv % neg1) + 0") == 0,
                                          "LLONG_MIN division and modulo by -1 wrap safely"));

        // Exercise the fast function-pointer constructor directly.
        struct FastState {
            long long a = 6;
            long long b = 7;
        } fast_state;
        ArithmeticEvaluator fast_eval(
            &fast_state,
            [](void* ctx, std::string_view name) -> long long {
                const auto* st = static_cast<const FastState*>(ctx);
                return name == "a" ? st->a : st->b;
            },
            [](void* ctx, std::string_view name, long long val) {
                auto* st = static_cast<FastState*>(ctx);
                if (name == "a") {
                    st->a = val;
                } else {
                    st->b = val;
                }
            });
        counts.check(test_support::expect(fast_eval.evaluate("a += b") == 13 &&
                                              fast_state.a == 13 &&
                                              fast_eval.evaluate("(a * 2) - b") == 19,
                                          "fast callback constructor evaluates simple and cached"));
    }
}

void test_arithmetic_errors_and_recovery(test_support::Counts& counts) {
    ArithmeticEvaluator evaluator([](const std::string&) { return 20; },
                                  [](const std::string&, long long) {});
    for (const char* expression :
         {"2#2", "08", "65#1", "1 / 0", "1 % 0", "(1 + 2) / 0", "(1 + 2) % 0", "2 ** -1", "(2 + 3",
          "2 +", "(x+1)=4", "2 3", "*"}) {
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

    // Benchmark hot loop compound assignment and multi-clause modulo filter.
    struct LoopVars {
        long long total = 0;
        long long step = 3;
        long long product = 1260;
        long long first = 21;
        long long second = 60;
    } loop_vars;
    ArithmeticEvaluator fast_loop(
        &loop_vars,
        [](void* ctx, std::string_view name) -> long long {
            const auto* v = static_cast<const LoopVars*>(ctx);
            if (name == "total") {
                return v->total;
            }
            if (name == "step") {
                return v->step;
            }
            if (name == "product") {
                return v->product;
            }
            if (name == "first") {
                return v->first;
            }
            return v->second;
        },
        [](void* ctx, std::string_view name, long long val) {
            auto* v = static_cast<LoopVars*>(ctx);
            if (name == "total") {
                v->total = val;
            }
        });
    const std::string add_assign_expr = "total += step";
    counts.check(
        test_support::expect(fast_loop.evaluate(add_assign_expr) == 3 && loop_vars.total == 3,
                             "simple compound assignment workload"));
    volatile long long loop_result = 0;
    test_support::report_function_time("ArithmeticEvaluator::evaluate", "simple_compound_assign",
                                       [&] {
                                           loop_vars.total = 0;
                                           loop_result = fast_loop.evaluate(add_assign_expr);
                                       });

    const std::string mod_filter_expr =
        "(product - first - second) % 9 || (first % 10 == 0 && second % 10 == 0)";
    counts.check(test_support::expect(fast_loop.evaluate(mod_filter_expr) == 0,
                                      "modulo filter workload returns 0 for vampire candidate"));
    test_support::report_function_time("ArithmeticEvaluator::evaluate", "vampire_mod_filter",
                                       [&] { loop_result = fast_loop.evaluate(mod_filter_expr); });
    (void)loop_result;
}

}  // namespace

int main() {
    test_support::Counts counts;
    test_arithmetic_cases(counts);
    test_arithmetic_errors_and_recovery(counts);
    counts.report();
    return counts.failed == 0 ? 0 : 1;
}
