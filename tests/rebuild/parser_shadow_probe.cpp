/*
  parser_shadow_probe.cpp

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

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "parser.h"
#include "shell.h"
#include "shell_dialect.h"

std::unique_ptr<Shell> shell;

namespace {

// shortcut: Compare line boundaries for simple commands. Extend the grammar in C1.
std::optional<std::vector<std::string_view>> shadow_lines(std::string_view source) {
    if (source.find_first_of("#`\r") != std::string_view::npos ||
        source.find('\0') != std::string_view::npos ||
        source.find("<<") != std::string_view::npos ||
        source.find("${") != std::string_view::npos ||
        source.find("$'") != std::string_view::npos) {
        return std::nullopt;
    }

    std::vector<std::string_view> lines;
    std::vector<char> enclosing_quotes;
    char quote = '\0';
    size_t start = 0;
    for (size_t i = 0; i < source.size(); ++i) {
        const char ch = source[i];
        const char next = i + 1 < source.size() ? source[i + 1] : '\0';
        if (quote == '\'') {
            if (ch == quote) {
                quote = '\0';
            }
        } else if (ch == '\\') {
            if (next == '\n' || next == '\0') {
                return std::nullopt;
            }
            ++i;
        } else if (ch == '"') {
            quote = quote == '"' ? '\0' : '"';
        } else if (ch == '$' && next == '$') {
            ++i;
        } else if (ch == '$' && next == '(') {
            enclosing_quotes.push_back(quote);
            quote = '\0';
            ++i;
        } else if (quote == '\0') {
            if (ch == '\'') {
                quote = ch;
            } else if (ch == ')' && !enclosing_quotes.empty()) {
                quote = enclosing_quotes.back();
                enclosing_quotes.pop_back();
            } else if (std::string_view("(){}").find(ch) != std::string_view::npos) {
                return std::nullopt;
            } else if (ch == '\n' && enclosing_quotes.empty()) {
                lines.push_back(source.substr(start, i - start));
                start = i + 1;
            }
        }
    }

    if (quote != '\0' || !enclosing_quotes.empty()) {
        return std::nullopt;
    }
    if (start < source.size()) {
        lines.push_back(source.substr(start));
    }
    return lines;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--posix") {
        config::set_shell_dialect(config::ShellDialect::Posix);
    } else if (argc != 1) {
        std::cerr << "Use parser_shadow_probe [--posix] with shell text on standard input.\n";
        return 2;
    }

    const std::string source{std::istreambuf_iterator<char>(std::cin),
                             std::istreambuf_iterator<char>()};
    Parser parser;
    const auto legacy = parser.parse_into_lines(source);
    const auto candidate = shadow_lines(source);
    if (!candidate) {
        std::cout << "compared=0 differences=0 skipped=1\n";
        return 0;
    }

    const auto mismatch =
        std::mismatch(legacy.begin(), legacy.end(), candidate->begin(), candidate->end());
    const bool differs = mismatch.first != legacy.end() || mismatch.second != candidate->end();
    std::cout << "compared=1 differences=" << (differs ? 1 : 0) << " skipped=0";
    if (differs) {
        std::cout << " legacy_lines=" << legacy.size() << " candidate_lines=" << candidate->size()
                  << " first_difference=" << (mismatch.first - legacy.begin() + 1);
    }
    std::cout << '\n';
}
