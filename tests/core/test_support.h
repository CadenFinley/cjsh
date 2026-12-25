/*
  test_support.h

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

#ifndef CJSH_TESTS_CORE_TEST_SUPPORT_H
#define CJSH_TESTS_CORE_TEST_SUPPORT_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>

#include "parameter_expansion_evaluator.h"
#include "pattern_matcher.h"
#include "shell.h"
#include "shell_env.h"
#include "status_line.h"

namespace test_support {

// CPU time excludes time that the process waits for other tests to run.
// Each batch consumes at least 10 ms. Use the fastest of three batches.
template <size_t calls_per_sample = 1, typename Function>
double fastest_run(Function&& function) {
    double best = 0;
    for (int batch = 0; batch < 3; ++batch) {
        const auto start = std::clock();
        size_t calls = 0;
        double seconds = 0;
        do {
            for (size_t i = 0; i < calls_per_sample; ++i) {
                function();
            }
            calls += calls_per_sample;
            seconds = static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
        } while (seconds < 0.01);
        const double per_call = seconds / static_cast<double>(calls);
        best = batch == 0 ? per_call : std::min(best, per_call);
    }
    return best;
}

// The CPU time of function(large) divided by the CPU time of function(small).
// Alternate input sizes so both measurements sample similar runner conditions.
template <typename Function>
double paired_growth(std::string_view small, std::string_view large, Function&& function) {
    const auto ticks = [&](std::string_view source) {
        const auto start = std::clock();
        function(source);
        return std::clock() - start;
    };
    std::array<double, 5> ratios{};
    for (double& ratio : ratios) {
        std::clock_t small_ticks = 0;
        std::clock_t large_ticks = 0;
        do {
            small_ticks += ticks(small);
            large_ticks += ticks(large);
        } while (small_ticks < CLOCKS_PER_SEC / 1000);
        ratio = static_cast<double>(large_ticks) / static_cast<double>(small_ticks);
    }
    std::sort(ratios.begin(), ratios.end());
    return ratios[ratios.size() / 2];
}

template <typename Function>
void report_function_time(const char* name, const char* workload, Function&& function) {
    const double seconds = fastest_run<64>(function);
    (void)std::printf("CJSH_METRIC,%s,%s,%.2f\n", name, workload, seconds * 1e9);
}

struct Counts {
    size_t passed = 0;
    size_t failed = 0;
    size_t skipped = 0;

    bool check(bool condition) {
        if (condition) {
            ++passed;
        } else {
            ++failed;
        }
        return condition;
    }

    void report() const {
        (void)std::printf("CJSH_TEST_COUNTS passed=%zu failed=%zu skipped=%zu\n", passed, failed,
                          skipped);
    }
};

inline bool expect(bool condition, const char* message) {
    if (!condition) {
        (void)std::fprintf(stderr, "[FAIL] %s\n", message);
        return false;
    }
    return true;
}

inline void initialize_shell(std::unique_ptr<Shell>& shell) {
    cjsh_env::reset_shell_state();
    cjsh_env::set_startup_active(false);
    // Disable job control before Shell construction so the test runner keeps its terminal.
    config::interactive_mode = false;
    config::force_interactive = false;
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
}

inline std::string status_message_at_cursor(const std::string& input, size_t cursor) {
    const char* message = status_line::create_below_syntax_message_at_cursor(input.c_str(), cursor);
    return message != nullptr ? message : "";
}

inline size_t reference_endpoint(PatternMatcher& matcher, const std::string& text,
                                 const std::string& pattern, size_t begin, bool longest) {
    size_t expected = std::string::npos;
    for (size_t end = begin; end <= text.size(); ++end) {
        if (matcher.matches_pattern(text.substr(begin, end - begin), pattern)) {
            expected = end;
            if (!longest) {
                break;
            }
        }
    }
    return expected;
}

inline ParameterExpansionEvaluator make_expansion_evaluator(std::string& value,
                                                            PatternMatcher& matcher) {
    return ParameterExpansionEvaluator(
        [&](const std::string&) { return value; },
        [&](const std::string&, const std::string& replacement) { value = replacement; },
        [](const std::string&) { return true; },
        [&](const std::string& text, const std::string& pattern) {
            return matcher.matches_pattern(text, pattern);
        });
}

}  // namespace test_support

#endif
