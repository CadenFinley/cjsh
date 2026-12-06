/*
  syntax_validation_probe.cpp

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

#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "interpreter.h"
#include "shell.h"
#include "shell_env.h"
#include "syntax_parser.h"

std::unique_ptr<Shell> shell;

int main(int argc, char** argv) {
    cjsh_env::reset_shell_state();
    cjsh_env::set_startup_active(false);
    config::interactive_mode = false;
    config::force_interactive = false;
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
    auto* interpreter = shell->get_interpreter();
    for (int i = 1; i < argc; ++i) {
        std::istringstream input(argv[i]);
        std::vector<std::string> lines;
        for (std::string line; std::getline(input, line);) {
            lines.push_back(std::move(line));
        }
        std::cout << "INPUT " << std::quoted(argv[i]) << '\n';
        for (const auto& line : lines) {
            std::cout << "LINE " << std::quoted(line) << '\n';
        }
        syntax::CompletenessCheck completeness;
        const std::string source(argv[i]);
        bool needs_more = !completeness.complete(source + "\n", syntax::current_grammar_rules());
        if (!needs_more && (source.find("\nif ") != std::string::npos ||
                            source.find("\nif\t") != std::string::npos)) {
            needs_more = interpreter->needs_additional_input(lines);
        }
        std::cout << "MORE " << needs_more << '\n';
        std::vector<ShellScriptInterpreter::SyntaxError> errors;
        try {
            if (std::string(argv[i]).find('\n') == std::string::npos) {
                errors = interpreter->validate_comprehensive_syntax(lines, false, false);
            } else {
                syntax::Parser parser(argv[i], syntax::current_grammar_rules());
                while (parser.next_complete_command()) {
                }
                errors = interpreter->validate_variable_usage(lines);
            }
        } catch (const syntax::SyntaxError& error) {
            syntax::Parser parser(argv[i], syntax::current_grammar_rules());
            const size_t line_number = parser.line_of(error.offset());
            const std::string line = line_number > 0 && line_number <= lines.size()
                                         ? lines[line_number - 1]
                                         : std::string{};
            errors.emplace_back(line_number, error.what(), line);
        }
        for (const auto& error : errors) {
            std::cout << "ERROR " << error.error_code << ' ' << error.position.line_number << ' '
                      << std::quoted(error.message) << '\n';
        }
    }
    shell.reset();
}
