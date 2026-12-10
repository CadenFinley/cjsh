/*
  validation_fuzzer.cpp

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
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "grammar_rules.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "syntax_parser.h"
#include "syntax_tree.h"
#include "word_scanner.h"

std::unique_ptr<Shell> shell;

// Build the shell once. Each input only validates text and never runs it.
extern "C" int LLVMFuzzerInitialize(int* /*argc*/, char*** /*argv*/) {
    cjsh_env::reset_shell_state();
    cjsh_env::set_startup_active(false);
    config::interactive_mode = false;
    config::force_interactive = false;
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
    // Destroy the shell before the static objects that its destructor uses.
    (void)std::atexit([] { shell.reset(); });
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 4096 || shell == nullptr) {
        return 0;
    }

    // Run the syntax tree parser behind `cjsh -n` and the legacy validation that
    // execution uses, for both dialects.
    const std::string input =
        size == 0 ? std::string{} : std::string(reinterpret_cast<const char*>(data), size);
    auto* interpreter = shell->get_interpreter();
    for (const auto dialect : {config::ShellDialect::Cjsh, config::ShellDialect::Posix}) {
        config::set_shell_dialect(dialect);
        std::istringstream source(input);
        std::vector<std::string> lines;
        for (std::string line; std::getline(source, line);) {
            lines.push_back(std::move(line));
        }
        const auto rules = syntax::current_grammar_rules();
        const auto scan = syntax::scan_words(input, rules);
        const auto check_span = [size](syntax::Span span) {
            if (span.begin > span.end || span.end > size) {
                std::abort();
            }
        };
        for (const auto& token : scan.tokens) {
            check_span(token.span);
        }
        for (const auto& region : scan.regions) {
            check_span(region.span);
        }

        syntax::CompletenessCheck fresh;
        const bool complete = fresh.complete(input, rules);
        const auto newline = input.find('\n');
        if (newline != std::string::npos && newline + 1 < size) {
            syntax::CompletenessCheck incremental;
            const auto prefix = std::string_view(input).substr(0, newline + 1);
            if (!incremental.complete(prefix, rules) &&
                incremental.complete(input, rules) != complete) {
                std::abort();
            }
        }
        (void)interpreter->validate_comprehensive_syntax(lines);
        try {
            (void)syntax::parse_program(input, rules);
        } catch (const syntax::SyntaxError&) {
        }
    }
    return 0;
}
