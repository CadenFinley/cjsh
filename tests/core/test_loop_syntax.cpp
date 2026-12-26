/*
  test_loop_syntax.cpp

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
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "grammar_rules.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"
#include "syntax_parser.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

namespace {

bool is_complete(const std::string& source) {
    syntax::CompletenessCheck check;
    return check.complete(source + "\n", syntax::current_grammar_rules());
}

size_t checks = 0;
size_t failures = 0;

void expect(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        (void)std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    }
}

void test_validation_and_continuation() {
    auto* interpreter = shell->get_interpreter();
    const std::vector<std::vector<std::string>> invalid = {
        {"for in in {1..10};", "do", "echo $i", "done"},
        {"select in in one; do :; done"},
        {"for i n {1..1000}; do", "echo $i", "done"},
        {"for i n one; do :; done"},
        {"for bad-name in one", "do", ":", "done"},
        {"for \"i\" in one; do :; done"},
        {"for i \"in\" one; do :; done"},
        {"select i n one; do", ":", "done"},
        {"select 1i in one; do :; done"},
        {"select $name in one; do :; done"},
        {"for ((i=0; i<2; i++)) extra; do :; done"},
        {"for ((i=0; i<2)); do :; done"},
    };
    for (const auto& lines : invalid) {
        expect(!interpreter->validate_loop_syntax(lines).empty(),
               "validator rejects " + lines.front());
        expect(shell->execute(string_utils::join_strings(lines, "\n")) == 2,
               "execution validation blocks " + lines.front());
        cjsh_env::clear_exit_request();
        expect(is_complete(string_utils::join_strings(lines, "\n")),
               "completed invalid loop does not keep requesting input: " + lines.front());
    }

    const std::vector<std::vector<std::string>> valid = {
        {"for i; do :; done"},
        {"for i", "do", ":", "done"},
        {"for i # comment", "do", ":", "done"},
        {"for i", "in one two", "do", ":", "done"},
        {"for i in ; do :; done"},
        {"for i in", "do", ":", "done"},
        {"for i in do done then; do :; done"},
        {"for _i2 in \"one two\" \"\"; do :; done"},
        {"select i; do :; done"},
        {"select i in; do :; done"},
        {"select i # comment", "do", ":", "done"},
        {"select i", "in one two", "do", ":", "done"},
        {"select i in do done then; do :; done"},
        {"select i in $empty; do :; done"},
        {"for ((i=0; i<2; i++)); do :; done"},
        {"for ((i=0; i<2; i++)) # comment", "do", ":", "done"},
    };
    for (const auto& lines : valid) {
        expect(interpreter->validate_loop_syntax(lines).empty(),
               "validator accepts " + lines.front());
        expect(is_complete(string_utils::join_strings(lines, "\n")),
               "complete valid loop does not request input: " + lines.front());
    }

    for (const std::string header :
         {"for i", "for i in one; do", "select i", "select i in one; do"}) {
        expect(!is_complete(header), "unfinished loop still requests input: " + header);
    }

    config::set_shell_dialect(config::ShellDialect::Posix);
    const std::string posix_loop = "for in in one two; do :; done";
    expect(shell->execute(posix_loop) == 0, "POSIX mode accepts in as a loop variable");
    config::set_shell_dialect(config::ShellDialect::Cjsh);
    expect(shell->execute(posix_loop) == 2,
           "normal mode rejects in as a loop variable after switching from POSIX mode");
    cjsh_env::clear_exit_request();
}

void test_input_completeness_and_execution() {
    const std::string loop = "for item in one two; do PREPARED_RESULT=$item; done";
    expect(is_complete(loop), "loop is complete");
    expect(
        shell->execute(loop) == 0 && cjsh_env::get_shell_variable_value("PREPARED_RESULT") == "two",
        "loop executes its final iteration");

    const std::string substituted_loop =
        "for item in $(printf 'three four'); do PREPARED_RESULT=$item; done";
    expect(is_complete(substituted_loop), "loop with command substitution is complete");
    expect(shell->execute(substituted_loop) == 0 &&
               cjsh_env::get_shell_variable_value("PREPARED_RESULT") == "four",
           "loop expands command substitution before iterating");

    const std::string heredoc = "read PREPARED_RESULT <<EOF\noriginal\nEOF\n";
    expect(is_complete(heredoc), "here-document is complete");
    expect(shell->execute("read HOOK_RESULT <<EOF\nhook\nEOF") == 0,
           "intervening hook executes a different heredoc");
    expect(shell->execute(heredoc) == 0 &&
               cjsh_env::get_shell_variable_value("PREPARED_RESULT") == "original",
           "intervening parsing cannot replace the command's here-document");

    const std::string expansion = "read PREPARED_RESULT <<EOF\n$PREPARED_SOURCE\nEOF\n";
    (void)cjsh_env::set_shell_variable_value("PREPARED_SOURCE", "before");
    expect(is_complete(expansion), "here-document is complete before value expansion");
    (void)cjsh_env::set_shell_variable_value("PREPARED_SOURCE", "after");
    expect(shell->execute(expansion) == 0 &&
               cjsh_env::get_shell_variable_value("PREPARED_RESULT") == "after",
           "here-document expands the current variable value");

    const std::vector<std::string> extension = {"function prepared_fn() { :; }"};
    config::set_shell_dialect(config::ShellDialect::Cjsh);
    expect(is_complete(extension.front()), "native function input is complete");
    config::set_shell_dialect(config::ShellDialect::Posix);
    expect(shell->execute(extension.front()) == 2,
           "POSIX execution rejects a native function definition");
    cjsh_env::clear_exit_request();
    config::set_shell_dialect(config::ShellDialect::Cjsh);
}

void test_cli_rejects_malformed_loop_without_running_body() {
    const std::vector<std::string> headers = {"for in in one",
                                              "select in in one",
                                              "for i n one",
                                              "for i n $(echo one)",
                                              "for 1i in one",
                                              "for \"i\" in one",
                                              "for i \"in\" one",
                                              "for",
                                              "for ((i=0; i<2))",
                                              "for ((i=0; i<2; i++)) extra",
                                              "select i n one",
                                              "select i n $(echo one)",
                                              "select 1i in one",
                                              "select $name in one",
                                              "select"};
    for (const auto& header : headers) {
        cjsh_env::unset_shell_variable_value("PREPARED_LOOP_BODY");
        cjsh_env::unset_shell_variable_value("PREPARED_LOOP_TRAILING");
        std::ostringstream errors;
        auto* previous = std::cerr.rdbuf(errors.rdbuf());
        const int status = shell->execute(header +
                                          "; do PREPARED_LOOP_BODY=ran; done; "
                                          "PREPARED_LOOP_TRAILING=ran");
        std::cerr.rdbuf(previous);
        expect(status == 2, "CLI syntax status for " + header);
        expect(errors.str().find("syntax error") != std::string::npos ||
                   errors.str().find("runtime error") != std::string::npos,
               "CLI syntax diagnostic for " + header);
        expect(cjsh_env::get_shell_variable_value("PREPARED_LOOP_BODY").empty(),
               "invalid loop body does not run: " + header);
        expect(cjsh_env::get_shell_variable_value("PREPARED_LOOP_TRAILING").empty(),
               "commands after invalid loop do not run: " + header);
        cjsh_env::clear_exit_request();
    }
}

}  // namespace

int main() {
    test_support::initialize_shell(shell);

    test_validation_and_continuation();
    test_cli_rejects_malformed_loop_without_running_body();
    test_input_completeness_and_execution();
    shell.reset();
    std::printf("Loop syntax: %zu checks, %zu failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
