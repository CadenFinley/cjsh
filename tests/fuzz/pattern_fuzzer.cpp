/*
  pattern_fuzzer.cpp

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

#include <fnmatch.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

#include "pattern_matcher.h"
#include "shell.h"
#include "shell_env.h"

std::unique_ptr<Shell> shell;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > 64) {
        return 0;
    }

    const auto* bytes = reinterpret_cast<const char*>(data);
    const std::size_t split = data[0] % size;
    const std::string text(bytes + 1, split);
    const std::string pattern(bytes + 1 + split, size - split - 1);
    PatternMatcher matcher;
    config::extglob_enabled = true;
    (void)matcher.matches_pattern(text, pattern, true);
    for (bool longest : {false, true}) {
        const auto ends = matcher.match_end_positions(text, pattern, longest);
        if (!ends) {
            continue;
        }
        if (ends->size() != text.size() + 1) {
            std::abort();
        }
        for (std::size_t start = 0; start < ends->size(); ++start) {
            const auto end = (*ends)[start];
            if (end != std::string::npos && (end < start || end > text.size())) {
                std::abort();
            }
        }
    }

    // Compare portable glob syntax with libc.
    std::string portable_text;
    std::string portable_pattern;
    for (std::size_t i = 1; i <= split; ++i) {
        portable_text += "abc"[data[i] % 3];
    }
    for (std::size_t i = split + 1; i < size; ++i) {
        constexpr const char* tokens[] = {"a", "b", "c", "*", "?", "[ab]", "[!c]"};
        portable_pattern += tokens[data[i] % 7];
    }
    const bool expected = fnmatch(portable_pattern.c_str(), portable_text.c_str(), 0) == 0;
    if (matcher.matches_pattern(portable_text, portable_pattern) != expected) {
        std::abort();
    }
    return 0;
}
