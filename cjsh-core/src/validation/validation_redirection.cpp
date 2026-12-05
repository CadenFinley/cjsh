/*
  validation_redirection.cpp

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

#include "interpreter.h"

#include "error_out.h"
#include "parser_utils.h"
#include "redirection_utils.h"
#include "shell_dialect.h"
#include "string_utils.h"
#include "syntax_tree.h"
#include "validation_common.h"
#include "word_scanner.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

using namespace shell_validation::internal;
using ErrorCategory = ShellScriptInterpreter::ErrorCategory;

namespace {

bool check_pipe_missing_command(const std::string& line, size_t pipe_pos) {
    size_t after_pipe = pipe_pos + 1;
    while (after_pipe < line.length() && std::isspace(line[after_pipe])) {
        after_pipe++;
    }
    return after_pipe >= line.length() || line[after_pipe] == '|' || line[after_pipe] == '&';
}

ShellScriptInterpreter::SyntaxError create_pipe_error(size_t display_line, size_t start_pos,
                                                      size_t end_pos, const std::string& line,
                                                      const std::string& message,
                                                      const std::string& suggestion) {
    return ShellScriptInterpreter::SyntaxError({display_line, start_pos, end_pos},
                                               ErrorSeverity::ERROR, ErrorCategory::REDIRECTION,
                                               "PIPE001", message, line, suggestion);
}

}  // namespace

std::vector<ShellScriptInterpreter::SyntaxError>
ShellScriptInterpreter::validate_redirection_syntax(const std::vector<std::string>& lines) {
    // One scan for each line. The callback sees the bytes of one line in order.
    const std::string* scanned_line = nullptr;
    std::optional<syntax::QuoteMap> quotes;
    std::vector<size_t> ends;
    return validate_default_char_iteration_with_context(lines, [&](CharIterationContext& ctx) {
        const auto& [line_errors, line, display_line, i, c, state, next_index] = ctx;

        if (state.in_quotes) {
            return;
        }

        if (c == '<' || c == '>' || c == '&' || c == '2') {
            auto parsed = redirection_utils::parse_operator_at(line, i);
            if (parsed.has_value()) {
                size_t redir_start = i;
                const auto redir_op_kind = parsed->op;
                const std::string redir_op = redirection_utils::operator_spelling(redir_op_kind);
                next_index = i + parsed->length - 1;

                if (config::is_posix_mode()) {
                    if ((redir_op_kind == redirection_utils::RedirectionOperator::Input ||
                         redir_op_kind == redirection_utils::RedirectionOperator::Output) &&
                        next_index + 1 < line.length() && line[next_index + 1] == '(') {
                        line_errors.push_back(
                            SyntaxError({display_line, redir_start, redir_start + 2},
                                        ErrorSeverity::ERROR, ErrorCategory::SYNTAX, "POSIX003",
                                        "Process substitution is disabled in POSIX mode", line,
                                        "Use a pipeline or temporary file instead"));
                        return;
                    }

                    if (redir_op_kind == redirection_utils::RedirectionOperator::HereString) {
                        line_errors.push_back(
                            SyntaxError({display_line, redir_start, redir_start + 3},
                                        ErrorSeverity::ERROR, ErrorCategory::SYNTAX, "POSIX004",
                                        "Here-strings are disabled in POSIX mode", line,
                                        "Use a here-document (<<) instead"));
                        return;
                    }
                }

                size_t check_pos = next_index + 1;
                while (check_pos < line.length() &&
                       (std::isspace(static_cast<unsigned char>(line[check_pos])) != 0)) {
                    check_pos++;
                }

                if (check_pos < line.length()) {
                    char next_char = line[check_pos];
                    if ((redir_op_kind == redirection_utils::RedirectionOperator::Output &&
                         next_char == '>') ||
                        (redir_op_kind == redirection_utils::RedirectionOperator::Input &&
                         next_char == '<') ||
                        (redir_op_kind == redirection_utils::RedirectionOperator::Append &&
                         next_char == '>') ||
                        (redir_op_kind == redirection_utils::RedirectionOperator::HereDoc &&
                         next_char == '<')) {
                        line_errors.push_back(SyntaxError(
                            {display_line, redir_start, check_pos + 1}, ErrorSeverity::ERROR,
                            ErrorCategory::REDIRECTION, "RED005",
                            "Invalid redirection syntax '" + redir_op + " " + next_char + "'", line,
                            "Use single redirection operator"));
                        return;
                    }
                }

                if (redirection_utils::requires_operand(redir_op_kind)) {
                    size_t target_start = next_index + 1;
                    while (target_start < line.length() &&
                           (std::isspace(static_cast<unsigned char>(line[target_start])) != 0)) {
                        target_start++;
                    }

                    if (target_start >= line.length()) {
                        line_errors.push_back(
                            SyntaxError({display_line, redir_start, next_index + 1},
                                        ErrorSeverity::ERROR, ErrorCategory::REDIRECTION, "RED001",
                                        "Redirection '" + redir_op + "' missing target", line,
                                        "Add filename or file descriptor after " + redir_op));
                        return;
                    }

                    // The target ends at a blank that the lexer reads as unquoted, and
                    // not inside a substitution.
                    if (scanned_line != &line) {
                        quotes.emplace(line);
                        ends = substitution_ends(*quotes);
                        scanned_line = &line;
                    }
                    size_t target_end = target_start;
                    while (target_end < line.length()) {
                        if (ends[target_end] > target_end) {
                            target_end = ends[target_end];
                        } else if (!quotes->quoted(target_end) &&
                                   std::isspace(static_cast<unsigned char>(line[target_end])) !=
                                       0) {
                            break;
                        } else {
                            target_end++;
                        }
                    }
                    target_end = std::min(target_end, line.length());

                    const std::string target = line.substr(target_start, target_end - target_start);

                    if (redir_op_kind == redirection_utils::RedirectionOperator::DupInput ||
                        redir_op_kind == redirection_utils::RedirectionOperator::DupOutput) {
                        const bool expanded_descriptor = !target.empty() && target.front() == '$';
                        if (target.empty() ||
                            (!std::isdigit(static_cast<unsigned char>(target[0])) &&
                             target != "-" && !expanded_descriptor)) {
                            line_errors.push_back(SyntaxError(
                                {display_line, target_start, target_end}, ErrorSeverity::ERROR,
                                ErrorCategory::REDIRECTION, "RED002",
                                "File descriptor redirection requires digit, variable, or '-'",
                                line, "Use format like 2>&1, 2>&$fd, or 2>&-"));
                        }
                    } else if ((redir_op_kind == redirection_utils::RedirectionOperator::HereDoc ||
                                redir_op_kind ==
                                    redirection_utils::RedirectionOperator::HereDocStrip) &&
                               target.empty()) {
                        line_errors.push_back(SyntaxError(
                            {display_line, target_start, target_end}, ErrorSeverity::ERROR,
                            ErrorCategory::REDIRECTION, "RED003", "Here document missing delimiter",
                            line, "Provide delimiter like: << EOF"));
                    }

                    next_index = target_end - 1;
                }
            }
        }
    });
}

std::vector<ShellScriptInterpreter::SyntaxError> ShellScriptInterpreter::validate_pipeline_syntax(
    const std::vector<std::string>& lines) {
    return process_lines_for_validation(
        lines,
        [](const std::string& line, const std::string& trimmed_line, size_t display_line,
           size_t first_non_space) -> std::vector<SyntaxError> {
            std::vector<SyntaxError> line_errors;

            size_t eq = trimmed_line.find('=');
            if (eq != std::string::npos) {
                std::string lhs = trimmed_line.substr(0, eq);
                lhs = string_utils::trim_right_ascii_whitespace_copy(lhs);

                size_t lb = lhs.find('[');
                size_t rb = lhs.rfind(']');
                if (lb != std::string::npos && rb != std::string::npos && rb > lb &&
                    rb == lhs.size() - 1) {
                    std::string name = lhs.substr(0, lb);
                    bool name_ok = is_valid_identifier(name);
                    std::string index_text = lhs.substr(lb + 1, rb - lb - 1);
                    std::string issue;
                    if (name_ok && !validate_array_index_expression(index_text, issue)) {
                        line_errors.push_back(SyntaxError(
                            {display_line, first_non_space + lb, first_non_space + rb + 1},
                            ErrorSeverity::ERROR, ErrorCategory::VARIABLES, "VAR005",
                            issue + " for array '" + name + "'", line,
                            "Use a valid numeric or arithmetic expression index"));
                    }
                }
            }

            if (!trimmed_line.empty() && trimmed_line[0] == '|' &&
                (trimmed_line.size() <= 1 || trimmed_line[1] != '|')) {
                line_errors.push_back(
                    SyntaxError({display_line, first_non_space, first_non_space + 1},
                                ErrorSeverity::ERROR, ErrorCategory::REDIRECTION, "PIPE002",
                                "Pipeline cannot start with pipe operator", line,
                                "Remove leading pipe or add command before pipe"));
            }

            for_each_effective_char(
                line, false, false,
                [&](size_t i, char c, const QuoteState& state,
                    size_t& next_index) -> IterationAction {
                    if (!state.in_quotes && c == '|' && i + 1 < line.length()) {
                        if (line[i + 1] == '|' && (i + 2 >= line.length() || line[i + 2] != '|')) {
                            size_t after_logical = i + 2;
                            while (after_logical < line.length() &&
                                   std::isspace(line[after_logical])) {
                                after_logical++;
                            }

                            if (after_logical < line.length() && line[after_logical] == '|') {
                                line_errors.push_back(SyntaxError(
                                    {display_line, i, after_logical + 1}, ErrorSeverity::ERROR,
                                    ErrorCategory::REDIRECTION, "PIPE001",
                                    "Invalid pipeline syntax", line, "Check pipe operator usage"));
                            }
                            next_index = i + 1;
                        } else if ((line[i + 1] != '|') && check_pipe_missing_command(line, i)) {
                            line_errors.push_back(create_pipe_error(
                                display_line, i, i + 1, line, "Pipe missing command after '|'",
                                "Add command after pipe"));
                        }
                    }

                    return IterationAction::Continue;
                });

            return line_errors;
        });
}

std::vector<ShellScriptInterpreter::SyntaxError> ShellScriptInterpreter::validate_heredoc_syntax(
    const std::vector<std::string>& lines) {
    std::vector<SyntaxError> errors;

    struct HeredocFrame {
        std::string delimiter;
        bool strip_tabs;
        size_t line;
    };

    std::vector<HeredocFrame> heredoc_stack;

    auto normalize_delimiter_line = [](const std::string& value, bool strip_tabs) {
        (void)strip_tabs;
        return string_utils::trim_ascii_whitespace_copy(value);
    };

    for (size_t line_num = 0; line_num < lines.size(); ++line_num) {
        const std::string& line = lines[line_num];
        size_t display_line = line_num + 1;

        if (!heredoc_stack.empty()) {
            const auto& active = heredoc_stack.back();
            std::string trimmed_line = normalize_delimiter_line(line, active.strip_tabs);

            if (trimmed_line == active.delimiter) {
                heredoc_stack.pop_back();
                continue;
            }
        }

        // The lexer finds each here-document delimiter word. It skips quotes,
        // comments, <<<, and shifts in arithmetic.
        const syntax::QuoteMap quotes(line);
        for (const syntax::Region& region : quotes.scan().regions) {
            if (region.kind != syntax::RegionKind::HereDocumentDelimiter) {
                continue;
            }
            size_t operator_end = region.span.begin;
            while (operator_end > 0 &&
                   std::isspace(static_cast<unsigned char>(line[operator_end - 1])) != 0) {
                --operator_end;
            }
            const bool strip_tabs =
                operator_end >= 3 && line.compare(operator_end - 3, 3, "<<-") == 0;
            if (!strip_tabs && (operator_end < 2 || line.compare(operator_end - 2, 2, "<<") != 0)) {
                continue;  // the line that ends a body on this line
            }
            const size_t heredoc_pos = operator_end - (strip_tabs ? 3 : 2);
            const size_t delim_end = region.span.end;
            std::string delimiter = line.substr(region.span.begin, delim_end - region.span.begin);

            if ((delimiter.front() == '"' && delimiter.back() == '"') ||
                (delimiter.front() == '\'' && delimiter.back() == '\'')) {
                delimiter = delimiter.substr(1, delimiter.length() - 2);
            }

            if (!heredoc_stack.empty()) {
                errors.push_back(
                    SyntaxError({display_line, heredoc_pos, delim_end}, ErrorSeverity::WARNING,
                                ErrorCategory::SYNTAX, "SYN011",
                                "Nested heredoc detected - may cause parsing issues", line,
                                "Consider closing previous heredoc '" +
                                    heredoc_stack.back().delimiter + "' before starting new one"));
            }

            heredoc_stack.push_back({delimiter, strip_tabs, display_line});
        }
    }

    while (!heredoc_stack.empty()) {
        auto& unclosed = heredoc_stack.back();
        errors.push_back(
            SyntaxError({unclosed.line, 0, 0}, ErrorSeverity::ERROR, ErrorCategory::SYNTAX,
                        "SYN010", "Unclosed here document - missing '" + unclosed.delimiter + "'",
                        "", "Add closing delimiter: " + unclosed.delimiter));
        heredoc_stack.pop_back();
    }

    return errors;
}
