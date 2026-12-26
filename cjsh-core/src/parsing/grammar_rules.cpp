/*
  grammar_rules.cpp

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

#include "grammar_rules.h"

#include <algorithm>
#include <iterator>
#include <string_view>

#include "shell_dialect.h"
#include "shell_env.h"

namespace syntax {

static GrammarRules enable_native_extensions(GrammarRules rules) {
    rules.double_bracket_test = true;
    rules.function_keyword = true;
    rules.arithmetic_command = true;
    rules.brace_loop_body = true;
    rules.select_loop = true;
    rules.coprocess = true;
    rules.array_assignment = true;
    rules.here_string = true;
    rules.pipe_stderr = true;
    rules.redirect_output_and_error = true;
    rules.process_substitution = true;
    rules.case_continue_matching = true;
    rules.repeated_bang = true;
    rules.any_function_name = true;
    // The POSIX runtime validator needs the operator to report POSIX012.
    rules.auto_background = rules.dialect != config::ShellDialect::Bash;
    rules.bash_parameter_operators = true;
    rules.reject_special_builtin_function = false;
    rules.reject_local_options = false;
    return rules;
}

GrammarRules grammar_rules(config::ShellDialect dialect, bool extended_glob) {
    GrammarRules rules{dialect};
    rules.arithmetic_subshell_with_separator = true;
    if (dialect == config::ShellDialect::Posix) {
        return rules;
    }
    rules.reject_in_loop_variable = (dialect == config::ShellDialect::Cjsh);
    rules.extended_glob = extended_glob;
    rules.condition_extended_glob = extended_glob && dialect == config::ShellDialect::Bash;
    rules.time_keyword = true;
    rules.named_descriptor = true;
    rules.quotes_in_double_quoted_parameter = true;
    rules.bracket_arithmetic = true;
    rules.control_escape_takes_quote = false;
    return enable_native_extensions(rules);
}

GrammarRules with_runtime_extensions(GrammarRules rules) {
    rules.arithmetic_subshell_with_separator = true;
    if (rules.dialect == config::ShellDialect::Cjsh) {
        rules.background_separator = true;
        rules.empty_compound_list = true;
    }
    rules.time_keyword = rules.dialect != config::ShellDialect::Posix;
    // Execution reads extglob groups in both dialects. Expansion checks the option.
    rules.extended_glob = true;
    rules = enable_native_extensions(rules);
    if (rules.dialect == config::ShellDialect::Posix) {
        rules.redirect_output_and_error = false;
        rules.ampersand_ends_command = true;
        rules.repeated_bang = false;
        rules.any_function_name = false;
        rules.coprocess = false;
    }
    // Bash accepts the operand only after a declaration command or another assignment builtin.
    rules.array_literal_operand =
        rules.array_assignment && rules.dialect != config::ShellDialect::Bash;
    return rules;
}

GrammarRules current_grammar_rules() {
    return grammar_rules(config::shell_dialect(), config::extglob_enabled);
}

bool is_condition_unary_operator(std::string_view word) {
    return word.size() == 2 && word[0] == '-' &&
           std::string_view("abcdefghknoprstuvwxzGLOSNR").find(word[1]) != std::string_view::npos;
}

bool is_condition_binary_operator(std::string_view word) {
    static constexpr std::string_view kOperators[] = {"=",   "==",  "!=",  "=~",  "<",
                                                      ">",   "-nt", "-ot", "-ef", "-eq",
                                                      "-ne", "-lt", "-le", "-gt", "-ge"};
    return std::find(std::begin(kOperators), std::end(kOperators), word) != std::end(kOperators);
}

bool is_reserved_word(std::string_view word, const GrammarRules& rules) {
    static constexpr std::string_view kPosixReservedWords[] = {
        "!",    "{",  "}",   "case", "do", "done", "elif",  "else",
        "esac", "fi", "for", "if",   "in", "then", "until", "while"};
    for (std::string_view reserved : kPosixReservedWords) {
        if (word == reserved) {
            return true;
        }
    }
    return (rules.double_bracket_test && (word == "[[" || word == "]]")) ||
           (rules.function_keyword && word == "function") ||
           (rules.select_loop && rules.dialect != config::ShellDialect::Posix && word == "select");
}

bool is_keyword(std::string_view word, const GrammarRules& rules) {
    return is_reserved_word(word, rules) || (rules.time_keyword && word == "time") ||
           (rules.coprocess && word == "coproc");
}

}  // namespace syntax
