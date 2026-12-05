/*
  tree_executor.cpp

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

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "grammar_rules.h"
#include "interpreter.h"
#include "interpreter_utils.h"
#include "shell_env.h"
#include "syntax_parser.h"
#include "syntax_tree.h"

// The syntax tree decides where each complete command ends. A complete command
// that has only simple commands runs on the tree path. Any other complete command
// runs on the legacy path, as a whole, from its source text.

namespace {

bool only_simple_commands(const syntax::List& list) {
    for (const auto& item : list.items) {
        for (const auto& pipeline : item.and_or.pipelines) {
            for (const auto& command : pipeline.commands) {
                if (command.kind != syntax::CommandKind::Simple) {
                    return false;
                }
            }
        }
    }
    return true;
}

// Append the path of one complete command to the file in CJSH_EXECUTION_PATH_LOG.
// The share of the tree path is measured from these lines.
void log_execution_path(const char* path) {
    const char* log = std::getenv("CJSH_EXECUTION_PATH_LOG");
    if (log == nullptr || *log == '\0') {
        return;
    }
    const int fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) {
        return;
    }
    const std::string line = std::string(path) + "\n";
    (void)!write(fd, line.data(), line.size());
    (void)close(fd);
}

}  // namespace

int ShellScriptInterpreter::execute_legacy_text(const std::string& text, size_t line_base) {
    log_execution_path("legacy");
    std::vector<std::string> lines = parse_into_lines(text);
    next_block_line_base = line_base;
    return execute_block(lines, false, false);
}

int ShellScriptInterpreter::execute_source(const std::string& source) {
    syntax::GrammarRules rules = syntax::current_grammar_rules();
    size_t base = 0;  // the offset in source of the text that the parser reads
    std::optional<syntax::Parser> tree;
    tree.emplace(std::string_view(source), rules);
    size_t begin = 0;
    size_t line = 0;  // the number of source lines before begin
    int status = 0;
    for (;;) {
        std::optional<syntax::List> command;
        try {
            command = tree->next_complete_command();
        } catch (const syntax::SyntaxError&) {
            // The legacy path reports the error, or runs what it accepts.
            return execute_legacy_text(source.substr(begin), line);
        }
        if (!command) {
            return status;
        }
        const size_t end = base + tree->offset();
        const std::string text = source.substr(begin, end - begin);
        const size_t text_line = line;
        line += static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
        begin = end;
        if (only_simple_commands(*command)) {
            log_execution_path("tree");
            std::vector<std::string> lines = parse_into_lines(text);
            next_block_line_base = text_line;
            status = execute_block(lines, false, false);
        } else {
            status = execute_legacy_text(text, text_line);
        }
        if (control_flow.pending() || cjsh_env::exit_requested() ||
            shell_script_interpreter::detail::is_terminating_signal_exit_code(status) ||
            parameter_expansion_failed()) {
            return status;
        }
        // A command such as set -o posix or shopt -s extglob changes the grammar.
        const syntax::GrammarRules current = syntax::current_grammar_rules();
        if (std::memcmp(&current, &rules, sizeof(rules)) != 0) {
            rules = current;
            base = begin;
            tree.emplace(std::string_view(source).substr(base), rules);
        }
    }
}
