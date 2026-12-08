/*
  test_builtin_options.cpp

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
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "builtin_option_parser.h"
#include "shell.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

struct OptionCase {
    const char* name;
    std::vector<std::string> args;
    bool success;
    size_t start_index;
    std::vector<BuiltinParsedShortOption> options;
    bool passthrough_long = false;
};

bool run_test(test_support::Counts& counts) {
    const std::vector<OptionCase> cases = {
        {"cluster", {"cmd", "-ab", "tail"}, true, 2, {{'a', {}}, {'b', {}}}},
        {"inline value", {"cmd", "-avalue", "tail"}, true, 2, {{'a', {}}, {'v', "alue"}}},
        {"separate value", {"cmd", "-v", "value", "tail"}, true, 3, {{'v', "value"}}},
        {"delimiter", {"cmd", "-a", "--", "-b"}, true, 3, {{'a', {}}}},
        {"first operand", {"cmd", "operand", "-a"}, true, 1, {}},
        {"single dash", {"cmd", "-", "-a"}, true, 1, {}},
        {"invalid option", {"cmd", "-x"}, false, 1, {}},
        {"missing value", {"cmd", "-v"}, false, 1, {}},
        {"long option", {"cmd", "--help"}, false, 1, {}},
        {"passthrough long", {"cmd", "-a", "--help", "tail"}, true, 2, {{'a', {}}}, true},
    };
    auto valid = [](char option) { return option == 'a' || option == 'b' || option == 'v'; };
    auto needs_value = [](char option) { return option == 'v'; };

    for (const auto& test : cases) {
        size_t start_index = 0;
        std::vector<BuiltinParsedShortOption> options;
        const bool success =
            builtin_parse_short_options_ex(test.args, start_index, "test", valid, needs_value,
                                           options, true, test.passthrough_long);
        bool matches = success == test.success && start_index == test.start_index &&
                       options.size() == test.options.size();
        for (size_t i = 0; matches && i < options.size(); ++i) {
            matches = options[i].option == test.options[i].option &&
                      options[i].value == test.options[i].value;
        }
        if (!counts.check(matches)) {
            (void)std::fprintf(stderr, "[FAIL] builtin option case: %s\n", test.name);
        }
    }

    const std::vector<std::string> timed_args = {"cmd", "-ab", "tail"};
    size_t observed_options = 0;
    test_support::report_function_time("builtin_parse_short_options_ex", "clustered_options", [&] {
        size_t index = 0;
        std::vector<BuiltinParsedShortOption> parsed;
        const bool ok =
            builtin_parse_short_options_ex(timed_args, index, "test", valid, needs_value, parsed);
        observed_options = ok && index == 2 ? parsed.size() : 0;
    });
    counts.check(observed_options == 2);
    counts.report();
    return counts.failed == 0;
}

int main() {
    test_support::Counts counts;
    return run_test(counts) ? 0 : 1;
}
