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
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "grammar_rules.h"
#include "interpreter.h"
#include "parser.h"
#include "shell.h"
#include "shell_dialect.h"
#include "syntax_parser.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

namespace {

struct ParseResult {
    bool accepted = true;
    std::vector<std::string> lines;
    std::string error;
};

std::string trimmed(std::string_view text) {
    const size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
        return {};
    }
    const size_t end = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(begin, end - begin + 1));
}

// The legacy parser splits the input into lines. Its validator gives the verdict.
ParseResult legacy_result(const std::string& source) {
    ParseResult result;
    const auto lines = shell->get_parser()->parse_into_lines(source);
    result.accepted = !shell->get_interpreter()->has_syntax_errors(lines, false);
    for (const auto& line : lines) {
        if (std::string text = trimmed(line); !text.empty()) {
            result.lines.push_back(std::move(text));
        }
    }
    return result;
}

// The syntax tree parser gives one line for each complete command.
ParseResult candidate_result(const std::string& source) {
    ParseResult result;
    syntax::Parser parser(source, syntax::current_grammar_rules());
    try {
        while (auto command = parser.next_complete_command()) {
            result.lines.push_back(trimmed(std::string_view(source).substr(
                command->span.begin, command->span.end - command->span.begin)));
        }
    } catch (const syntax::SyntaxError& error) {
        result.accepted = false;
        result.error =
            "line " + std::to_string(parser.line_of(error.offset())) + ": " + error.what();
    }
    return result;
}

const char* verdict(bool accepted) {
    return accepted ? "accept" : "reject";
}

void report(const std::string& source) {
    const ParseResult legacy = legacy_result(source);
    const ParseResult candidate = candidate_result(source);
    const auto mismatch = std::mismatch(legacy.lines.begin(), legacy.lines.end(),
                                        candidate.lines.begin(), candidate.lines.end());
    const bool lines_differ =
        mismatch.first != legacy.lines.end() || mismatch.second != candidate.lines.end();
    const bool differs =
        legacy.accepted != candidate.accepted || (candidate.accepted && lines_differ);
    std::cout << "compared=1 differences=" << (differs ? 1 : 0) << " skipped=0"
              << " legacy=" << verdict(legacy.accepted)
              << " candidate=" << verdict(candidate.accepted)
              << " legacy_lines=" << legacy.lines.size()
              << " candidate_lines=" << candidate.lines.size();
    if (candidate.accepted && lines_differ) {
        std::cout << " first_difference=" << (mismatch.first - legacy.lines.begin() + 1);
    }
    if (!candidate.accepted) {
        std::cout << " candidate_error=" << std::quoted(candidate.error);
    }
    std::cout << '\n';
}

int run(int argc, char** argv) {
    int first_file = 1;
    if (argc > 1 && std::string_view(argv[1]) == "--posix") {
        config::set_shell_dialect(config::ShellDialect::Posix);
        first_file = 2;
    }
    if (first_file == argc) {
        report(std::string{std::istreambuf_iterator<char>(std::cin),
                           std::istreambuf_iterator<char>()});
        return 0;
    }
    for (int i = first_file; i < argc; ++i) {
        std::ifstream input(argv[i], std::ios::binary);
        if (!input) {
            std::cerr << "parser_shadow_probe: cannot read " << argv[i] << '\n';
            return 2;
        }
        std::ostringstream text;
        text << input.rdbuf();
        std::cout << argv[i] << '\t';
        report(text.str());
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    test_support::initialize_shell(shell);
    const int status = run(argc, argv);
    // Destroy the shell before the static objects that its destructor uses.
    shell.reset();
    return status;
}
