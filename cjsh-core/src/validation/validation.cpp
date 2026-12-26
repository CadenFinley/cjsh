/*
  validation.cpp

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

#include "function_evaluator.h"
#include "grammar_rules.h"
#include "interpreter.h"
#include "interpreter_utils.h"
#include "parser_utils.h"
#include "quote_state.h"
#include "shell_dialect.h"

#include "syntax_parser.h"
#include "syntax_tree.h"
#include "validation_common.h"
#include "word_scanner.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "error_out.h"

using shell_script_interpreter::detail::process_line_for_validation;
using shell_script_interpreter::detail::strip_inline_comment;
using shell_script_interpreter::detail::trim;
namespace validation_internal = shell_validation::internal;

using validation_internal::analyze_case_syntax;
using validation_internal::extract_trimmed_line;
using validation_internal::for_each_effective_char;
using validation_internal::is_effective_char;
using validation_internal::IterationAction;
using validation_internal::quote_state_at;
using validation_internal::QuoteState;
using validation_internal::sanitize_command_substitutions_for_validation;
using validation_internal::source_lines;
using validation_internal::starts_with_keyword_token;
using validation_internal::tokenize_whitespace;

namespace {

enum class ControlToken : std::uint8_t {
    If,
    Then,
    Elif,
    Else,
    Fi,
    While,
    Until,
    For,
    Select,
    Do,
    Done,
    Case,
    CaseHeader,
    In,
    Esac,
    Function,
    BraceOpen,
    BraceClose
};

const char* control_token_name(ControlToken token) {
    switch (token) {
        case ControlToken::If:
            return "if";
        case ControlToken::Then:
            return "then";
        case ControlToken::Elif:
            return "elif";
        case ControlToken::Else:
            return "else";
        case ControlToken::Fi:
            return "fi";
        case ControlToken::While:
            return "while";
        case ControlToken::Until:
            return "until";
        case ControlToken::For:
            return "for";
        case ControlToken::Select:
            return "select";
        case ControlToken::Do:
            return "do";
        case ControlToken::Done:
            return "done";
        case ControlToken::Case:
            return "case";
        case ControlToken::CaseHeader:
            return "case-header";
        case ControlToken::In:
            return "in";
        case ControlToken::Esac:
            return "esac";
        case ControlToken::Function:
            return "function";
        case ControlToken::BraceOpen:
            return "{";
        case ControlToken::BraceClose:
            return "}";
    }
    return "";
}

std::optional<ControlToken> parse_control_token(std::string_view token) {
    if (token == "if") {
        return ControlToken::If;
    }
    if (token == "then") {
        return ControlToken::Then;
    }
    if (token == "elif") {
        return ControlToken::Elif;
    }
    if (token == "else") {
        return ControlToken::Else;
    }
    if (token == "fi") {
        return ControlToken::Fi;
    }
    if (token == "while") {
        return ControlToken::While;
    }
    if (token == "until") {
        return ControlToken::Until;
    }
    if (token == "for") {
        return ControlToken::For;
    }
    if (token == "select") {
        return ControlToken::Select;
    }
    if (token == "do") {
        return ControlToken::Do;
    }
    if (token == "done") {
        return ControlToken::Done;
    }
    if (token == "case") {
        return ControlToken::Case;
    }
    if (token == "in") {
        return ControlToken::In;
    }
    if (token == "esac") {
        return ControlToken::Esac;
    }
    if (token == "function") {
        return ControlToken::Function;
    }
    if (token == "{") {
        return ControlToken::BraceOpen;
    }
    if (token == "}") {
        return ControlToken::BraceClose;
    }
    return std::nullopt;
}

bool starts_with_token_keyword(const std::string& text, ControlToken token) {
    const char* keyword = control_token_name(token);
    if (keyword == nullptr || *keyword == '\0') {
        return false;
    }
    return starts_with_keyword_token(text, keyword);
}

using SyntaxError = ShellScriptInterpreter::SyntaxError;

bool is_control_keyword_boundary(char c) {
    return (std::isspace(static_cast<unsigned char>(c)) != 0) || c == ';' || c == '&' || c == '|' ||
           c == '(' || c == ')' || c == '{' || c == '}';
}

bool is_control_scanner_keyword(std::string_view word) {
    if (word.size() < 2 || word.size() > 6) {
        return false;
    }
    switch (word[0]) {
        case 'i':
            return word == "if" || word == "in";
        case 'e':
            return word == "elif" || word == "else" || word == "esac";
        case 't':
            return word == "then";
        case 'f':
            return word == "fi" || word == "for";
        case 's':
            return word == "select";
        case 'w':
            return word == "while";
        case 'u':
            return word == "until";
        case 'd':
            return word == "do" || word == "done";
        case 'c':
            return word == "case";
        default:
            return false;
    }
}

bool keyword_starts_command(std::string_view word) {
    switch (word[0]) {
        case 'i':
            return word == "if";
        case 't':
            return word == "then";
        case 'e':
            return word == "elif" || word == "else";
        case 'w':
            return word == "while";
        case 'u':
            return word == "until";
        case 'd':
            return word == "do";
        default:
            return false;
    }
}

bool line_has_command_substitution(std::string_view text) {
    return text.find("$(") != std::string_view::npos || text.find('`') != std::string_view::npos;
}

bool line_may_define_function(std::string_view text) {
    return text.find('(') != std::string_view::npos ||
           text.find("function") != std::string_view::npos;
}

// Preserve keyword order across lines. Case patterns and expressions contain literal words.
class ControlKeywordScanner {
    struct CaseState {
        bool pattern = true;
        int group_depth = 0;
        bool awaiting_in = false;
    };
    std::vector<CaseState> cases;

   public:
    std::vector<std::pair<size_t, std::string>> scan(const std::string& line,
                                                     bool already_sanitized = false) {
        std::vector<std::pair<size_t, std::string>> keywords;
        std::string source_storage;
        const bool needs_sanitize = !already_sanitized && line_has_command_substitution(line);
        const std::string* active = &line;
        if (needs_sanitize) {
            source_storage = sanitize_command_substitutions_for_validation(line);
            active = &source_storage;
        }
        if (active->find("[[") != std::string::npos || active->find("((") != std::string::npos) {
            if (active != &source_storage) {
                source_storage = *active;
                active = &source_storage;
            }
            size_t test_start = std::string::npos;
            for_each_effective_char(
                source_storage, false, false,
                [&](size_t index, char, const QuoteState& state, size_t& next) {
                    if (state.in_quotes) {
                        return IterationAction::Continue;
                    }
                    if (test_start != std::string::npos) {
                        if (source_storage.compare(index, 2, "]]") == 0) {
                            std::fill(source_storage.begin() + test_start,
                                      source_storage.begin() + index + 2, ' ');
                            test_start = std::string::npos;
                            next = index + 1;
                        }
                        return IterationAction::Continue;
                    }
                    if (source_storage.compare(index, 2, "[[") == 0 &&
                        parser_find_keyword_token(source_storage, "[[", index) == index) {
                        test_start = index;
                        next = index + 1;
                        return IterationAction::Continue;
                    }
                    if (source_storage.compare(index, 2, "((") == 0) {
                        size_t start = 0;
                        size_t end = 0;
                        size_t after = 0;
                        if (parser_find_balanced_double_parens(source_storage, index, start, end,
                                                               after)) {
                            std::fill(source_storage.begin() + index,
                                      source_storage.begin() + after, ' ');
                            next = after - 1;
                        }
                    }
                    return IterationAction::Continue;
                });
            if (test_start != std::string::npos) {
                std::fill(source_storage.begin() + test_start, source_storage.end(), ' ');
            }
        }
        if (active->find('#') != std::string::npos) {
            source_storage = strip_inline_comment(*active);
            active = &source_storage;
        }
        const std::string& source = *active;

        auto advance_case_pattern = [&](size_t from, size_t to) {
            if (cases.empty() || from >= to) {
                return;
            }
            const auto segment = source.substr(from, to - from);
            for_each_effective_char(
                segment, false, false,
                [&](size_t index, char c, const QuoteState& state, size_t& next) {
                    if (state.in_quotes) {
                        return IterationAction::Continue;
                    }
                    if (c == '$' && index + 1 < segment.size() && segment[index + 1] == '(') {
                        const size_t end = find_matching_paren(segment, index + 1);
                        if (end != std::string::npos) {
                            next = end;
                        }
                        return IterationAction::Continue;
                    }
                    auto& current = cases.back();
                    if (current.pattern) {
                        if (c == '(' &&
                            (current.group_depth > 0 ||
                             (index > 0 && std::string_view("?*+@!").find(segment[index - 1]) !=
                                               std::string_view::npos))) {
                            ++current.group_depth;
                        } else if (c == ')') {
                            if (current.group_depth > 0) {
                                --current.group_depth;
                            } else {
                                current.pattern = false;
                            }
                        }
                    } else if (segment.compare(index, 2, ";;") == 0 ||
                               segment.compare(index, 2, ";&") == 0) {
                        current.pattern = true;
                        next = index + 1;
                    }
                    return IterationAction::Continue;
                });
        };

        utils::QuoteState quote_state;
        bool command_start = true;
        size_t case_cursor = 0;
        const size_t size = source.size();
        for (size_t i = 0; i < size; ++i) {
            const char c = source[i];
            if (quote_state.consume_forward(c) == utils::QuoteAdvanceResult::Continue ||
                quote_state.inside_quotes()) {
                command_start = false;
                continue;
            }
            if (c == '$' && i + 1 < size && (source[i + 1] == '(' || source[i + 1] == '{')) {
                const size_t end = source[i + 1] == '(' ? find_matching_paren(source, i + 1)
                                                        : find_matching_brace(source, i + 1);
                if (end != std::string::npos) {
                    i = end;
                }
                command_start = false;
                continue;
            }
            if (c == '\n' || c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '{' ||
                c == '}') {
                command_start = true;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(c)) != 0) {
                continue;
            }
            size_t end = i;
            while (end < size && (std::isalnum(static_cast<unsigned char>(source[end])) != 0 ||
                                  source[end] == '_')) {
                ++end;
            }
            if (end > i) {
                const std::string_view word(source.data() + i, end - i);
                const bool boundary = (i == 0 || is_control_keyword_boundary(source[i - 1])) &&
                                      (end >= size || is_control_keyword_boundary(source[end]));
                const bool at_start = command_start && boundary;
                if (at_start && is_control_scanner_keyword(word)) {
                    if (!cases.empty()) {
                        advance_case_pattern(case_cursor, i);
                        case_cursor = end;
                    }
                    const size_t after = source.find_first_not_of(" \t", end);
                    // Keywords used as case patterns or brace-expansion words are literals. esac
                    // before a pipe closes the case, as in bash and dash.
                    const bool case_in = word == "in" && !cases.empty() && cases.back().awaiting_in;
                    const bool filtered = (!cases.empty() && cases.back().pattern && !case_in &&
                                           (word != "esac" || (after != std::string::npos &&
                                                               source[after] == ')'))) ||
                                          (i > 0 && source[i - 1] == '{' &&
                                           !parser_is_command_group_brace(source, i - 1));
                    if (!filtered) {
                        if (word == "case") {
                            const auto header =
                                analyze_case_syntax(tokenize_whitespace(source.substr(i)));
                            cases.push_back({true, 0, header.missing_in_keyword});
                        } else if (case_in) {
                            cases.back().awaiting_in = false;
                        } else if (word == "esac" && !cases.empty()) {
                            cases.pop_back();
                        }
                        keywords.emplace_back(i, std::string(word));
                    }
                    command_start = keyword_starts_command(word);
                } else {
                    command_start = at_start && keyword_starts_command(word);
                }
                i = end - 1;
            } else {
                command_start = false;
            }
        }
        if (!cases.empty()) {
            advance_case_pattern(case_cursor, size);
        }
        return keywords;
    }
};

std::optional<SyntaxError> find_unexpected_then(const std::vector<std::string>& lines) {
    // Diagnose an invalid conditional header before its closing keyword.
    if (std::none_of(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("then") != std::string::npos;
        })) {
        return std::nullopt;
    }
    std::vector<bool> awaiting_then;
    ControlKeywordScanner scanner;
    for (size_t line_index = 0; line_index < lines.size(); ++line_index) {
        const auto& line = lines[line_index];
        std::string sanitized_storage;
        const std::string* source_ptr = &line;
        bool exact_columns = true;
        if (line_has_command_substitution(line)) {
            sanitized_storage = sanitize_command_substitutions_for_validation(line);
            exact_columns = sanitized_storage == line;
            source_ptr = &sanitized_storage;
        }
        const std::string& source = *source_ptr;
        for (const auto& [position, keyword] : scanner.scan(source, true)) {
            const size_t cursor = position + keyword.size();
            if (keyword == "if") {
                awaiting_then.push_back(true);
            } else if (keyword == "elif") {
                if (!awaiting_then.empty()) {
                    awaiting_then.back() = true;
                }
            } else if (keyword == "fi") {
                if (!awaiting_then.empty()) {
                    awaiting_then.pop_back();
                }
            } else if (keyword != "then") {
                continue;
            } else if (!awaiting_then.empty() && awaiting_then.back()) {
                awaiting_then.back() = false;
            } else {
                size_t start = position;
                size_t end = cursor;
                std::string message = "'then' without matching 'if' or 'elif'";
                std::string suggestion = "Start the conditional with 'if condition; then'";
                const size_t first = source.find_first_not_of(" \t");
                if (first != std::string::npos && source.compare(first, 1, "f") == 0 &&
                    first + 1 < source.size() &&
                    std::isspace(static_cast<unsigned char>(source[first + 1])) != 0) {
                    start = first;
                    end = first + 1;
                    message += "; possible typo 'f' instead of 'if'";
                    suggestion = "Replace 'f' with 'if'";
                }
                return SyntaxError(
                    {line_index + 1, exact_columns ? start : 0, exact_columns ? end : 0},
                    ErrorSeverity::CRITICAL, "SYN004", message, suggestion);
            }
        }
    }
    return std::nullopt;
}

void push_function_context(
    const std::string& trimmed_line, size_t display_line,
    std::vector<std::tuple<ControlToken, ControlToken, size_t>>& control_stack) {
    std::string remaining = trimmed_line;
    while (const auto header = function_evaluator::parse_function_header(remaining)) {
        if (header->opening == 'k') {
            const size_t end = function_evaluator::find_function_body_end(remaining, *header);
            if (end != std::string::npos) {
                return;
            }
            break;
        }
        // A body that closes on this line must not leave a continuation context.
        // Count nested delimiters, ignoring quoted and escaped literal braces.
        int depth = 0;
        size_t body_close = std::string::npos;
        for_each_effective_char(
            remaining, false, false,
            [&](size_t index, char c, const QuoteState& state, size_t&) -> IterationAction {
                if (index < header->body_start || state.in_quotes) {
                    return IterationAction::Continue;
                }
                if (c == header->opening) {
                    ++depth;
                } else if (c == header->closing && --depth == 0) {
                    body_close = index;
                    return IterationAction::Break;
                }
                return IterationAction::Continue;
            });
        if (body_close == std::string::npos) {
            break;
        }
        const size_t next_function =
            validation_internal::find_control_keyword(remaining, "function", body_close + 1);
        if (next_function == std::string::npos) {
            return;
        }
        remaining.erase(0, next_function);
    }

    const ControlToken context = !remaining.empty() && remaining.back() == '{'
                                     ? ControlToken::BraceOpen
                                     : ControlToken::Function;
    control_stack.push_back({context, context, display_line});
}

}  // namespace

std::vector<ShellScriptInterpreter::SyntaxError> ShellScriptInterpreter::validate_input(
    const std::string& source) {
    const auto lines = source_lines(source);
    try {
        if (source.find('\n') == std::string::npos) {
            return validate_comprehensive_syntax(lines);
        }
        syntax::Parser parser(source, syntax::current_grammar_rules());
        while (parser.next_complete_command()) {
        }
        return validate_variable_usage(lines);
    } catch (const syntax::SyntaxError& error) {
        syntax::Parser parser(source, syntax::current_grammar_rules());
        const size_t line = parser.line_of(error.offset());
        return {SyntaxError(line, error.what())};
    }
}

std::vector<ShellScriptInterpreter::SyntaxError> ShellScriptInterpreter::validate_script_syntax(
    const std::vector<std::string>& lines) {
    std::vector<SyntaxError> errors;
    if (auto error = find_unexpected_then(lines)) {
        errors.push_back(std::move(*error));
        return errors;
    }

    std::vector<std::tuple<ControlToken, ControlToken, size_t>> control_stack;
    bool encountered_unclosed_quote = false;
    ControlKeywordScanner control_scanner;

    auto expected_close_for_entry =
        [](const std::tuple<ControlToken, ControlToken, size_t>& entry) -> ControlToken {
        const ControlToken current_state = std::get<0>(entry);
        const ControlToken opening_statement = std::get<1>(entry);

        if (opening_statement == ControlToken::If || current_state == ControlToken::Then ||
            current_state == ControlToken::Elif || current_state == ControlToken::Else) {
            return ControlToken::Fi;
        }
        if (opening_statement == ControlToken::While || opening_statement == ControlToken::Until ||
            opening_statement == ControlToken::For || opening_statement == ControlToken::Select ||
            current_state == ControlToken::Do) {
            return ControlToken::Done;
        }
        if (opening_statement == ControlToken::Case) {
            return ControlToken::Esac;
        }
        return ControlToken::BraceClose;
    };

    auto report_unclosed_entry = [&](const std::tuple<ControlToken, ControlToken, size_t>& entry) {
        const ControlToken current_state = std::get<0>(entry);
        const ControlToken opening_statement = std::get<1>(entry);
        size_t opening_line = std::get<2>(entry);
        ControlToken expected_close = expected_close_for_entry(entry);

        if (current_state == ControlToken::CaseHeader) {
            return;
        }

        if (opening_statement == current_state &&
            (opening_statement == ControlToken::For || opening_statement == ControlToken::While ||
             opening_statement == ControlToken::Until ||
             opening_statement == ControlToken::Select || opening_statement == ControlToken::If)) {
            return;
        }

        std::string msg = "Unclosed '";
        msg += control_token_name(opening_statement);
        msg += "' from line ";
        msg += std::to_string(opening_line);
        msg += " - missing ";
        msg += '\'';
        msg += control_token_name(expected_close);
        msg += '\'';
        SyntaxError syn_err(opening_line, msg);

        if (opening_statement == ControlToken::BraceOpen ||
            opening_statement == ControlToken::Function) {
            syn_err.error_code = "SYN007";
            syn_err.suggestion =
                "Add closing '}' to match the opening on line " + std::to_string(opening_line);
        } else {
            syn_err.error_code = "SYN001";
            std::string close_name = control_token_name(expected_close);
            syn_err.suggestion = "Add '" + close_name + "' to close the '" +
                                 std::string(control_token_name(opening_statement)) +
                                 "' that started on line " + std::to_string(opening_line);
        }

        syn_err.severity = ErrorSeverity::CRITICAL;
        errors.push_back(std::move(syn_err));
    };

    auto unwind_until_allowed = [&](std::initializer_list<ControlToken> allowed_states,
                                    ControlToken closing_keyword) {
        while (!control_stack.empty()) {
            const auto& top = control_stack.back();
            ControlToken current_state = std::get<0>(top);

            for (const auto allowed : allowed_states) {
                if (current_state == allowed) {
                    return true;
                }
            }

            ControlToken expected_close = expected_close_for_entry(top);
            if (expected_close == closing_keyword) {
                break;
            }

            report_unclosed_entry(top);
            control_stack.pop_back();
        }
        return false;
    };

    for (size_t line_num = 0; line_num < lines.size(); ++line_num) {
        const std::string& line = lines[line_num];
        size_t display_line = line_num + 1;

        std::string trimmed;
        size_t first_non_space = 0;
        if (!extract_trimmed_line(line, trimmed, first_non_space)) {
            continue;
        }

        std::string line_without_comments_storage;
        const bool has_hash = line.find('#') != std::string::npos;
        const std::string& line_without_comments =
            has_hash ? (line_without_comments_storage = strip_inline_comment(line)) : line;
        std::string sanitized_storage;
        const bool has_subst = line_has_command_substitution(line_without_comments);
        const std::string& sanitized_line_without_comments =
            has_subst ? (sanitized_storage =
                             sanitize_command_substitutions_for_validation(line_without_comments))
                      : line_without_comments;
        const bool posix_mode = config::is_posix_mode();
        const bool needs_line_quotes = posix_mode || sanitized_line_without_comments.find_first_of(
                                                         "'\"`\\$()") != std::string::npos;
        std::optional<syntax::QuoteMap> line_quotes_opt;
        if (needs_line_quotes) {
            line_quotes_opt.emplace(sanitized_line_without_comments);
            // The innermost quote that the line leaves open, also around an open $(.
            char missing = '\0';
            for (const syntax::Region& region : line_quotes_opt->scan().regions) {
                if (!region.closed && (region.kind == syntax::RegionKind::SingleQuoted ||
                                       region.kind == syntax::RegionKind::DollarSingleQuoted)) {
                    missing = '\'';
                } else if (!region.closed && region.kind == syntax::RegionKind::DoubleQuoted) {
                    missing = '"';
                }
            }

            if (missing != '\0') {
                std::string message = "Unclosed quote: missing closing ";
                message.push_back(missing);
                std::string suggestion = "Close the opening ";
                suggestion.push_back(missing);
                suggestion += " or remove the stray quote";

                SyntaxError quote_error({display_line, 0, 0}, ErrorSeverity::CRITICAL, "SYN001",
                                        message, suggestion);
                errors.push_back(std::move(quote_error));
                encountered_unclosed_quote = true;
                control_stack.clear();
                break;
            }
        }

        const bool may_be_function = line_may_define_function(line_without_comments);
        if (may_be_function) {
            if (const auto header =
                    function_evaluator::parse_function_header(line_without_comments)) {
                const size_t end =
                    function_evaluator::find_function_body_end(line_without_comments, *header);
                const size_t close = end == std::string::npos ? end : end - 1;
                if (close != std::string::npos) {
                    const bool keyword_body = header->opening == 'k';
                    const size_t begin = header->body_start + (keyword_body ? 0 : 1);
                    const std::string body =
                        line_without_comments.substr(begin, end - begin - (keyword_body ? 0 : 1));
                    auto body_lines = source_lines(body);
                    if (body_lines.empty() && !body.empty()) {
                        body_lines.push_back(body);
                    }
                    const size_t line_offset =
                        line_num +
                        std::count(line_without_comments.begin(),
                                   line_without_comments.begin() + header->body_start + 1, '\n');
                    body_lines.insert(body_lines.begin(), line_offset, "");
                    auto body_errors = validate_script_syntax(body_lines);
                    errors.insert(errors.end(), body_errors.begin(), body_errors.end());
                }
            }
        }

        if (line_quotes_opt &&
            sanitized_line_without_comments.find_first_of("()") != std::string::npos) {
            bool in_case_block = false;
            const bool has_close_paren = trimmed.find(')') != std::string::npos;
            if (has_close_paren) {
                for (const auto& stack_item : control_stack) {
                    if (std::get<0>(stack_item) == ControlToken::Case) {
                        in_case_block = true;
                        break;
                    }
                }
            }
            const bool line_has_case = has_close_paren &&
                                       trimmed.find("case ") != std::string::npos &&
                                       trimmed.find(" in ") != std::string::npos;
            const bool looks_like_case_pattern =
                has_close_paren && (in_case_block || line_has_case);
            if (!looks_like_case_pattern) {
                int paren_balance = 0;
                const syntax::QuoteMap& line_quotes = *line_quotes_opt;
                for (size_t i = 0; i < sanitized_line_without_comments.length(); ++i) {
                    char c = sanitized_line_without_comments[i];

                    if (!is_effective_char(line_quotes, sanitized_line_without_comments, i, false,
                                           false)) {
                        continue;
                    }

                    if (!quote_state_at(line_quotes, i).in_quotes) {
                        if (c == '(') {
                            paren_balance++;
                        } else if (c == ')') {
                            paren_balance--;
                        }
                    }
                }

                if (paren_balance != 0) {
                    if (paren_balance > 0) {
                        errors.push_back({display_line, "Unmatched opening parenthesis"});
                    } else {
                        errors.push_back({display_line, "Unmatched closing parenthesis"});
                    }
                }
            }
        }

        std::string trimmed_for_parsing = has_hash ? trim(line_without_comments) : trimmed;

        if (!trimmed_for_parsing.empty() && trimmed_for_parsing.back() == ';') {
            trimmed_for_parsing.pop_back();
            trimmed_for_parsing = trim(trimmed_for_parsing);
        }

        if (!trimmed_for_parsing.empty() && trimmed_for_parsing.front() == ';') {
            std::string after_semicolon = trim(trimmed_for_parsing.substr(1));
            if (!after_semicolon.empty() &&
                (starts_with_token_keyword(after_semicolon, ControlToken::Then) ||
                 starts_with_token_keyword(after_semicolon, ControlToken::Elif) ||
                 starts_with_token_keyword(after_semicolon, ControlToken::Else) ||
                 starts_with_token_keyword(after_semicolon, ControlToken::Fi))) {
                trimmed_for_parsing = std::move(after_semicolon);
            }
        }

        if (posix_mode) {
            const syntax::QuoteMap& line_quotes = *line_quotes_opt;
            auto add_posix_error = [&](const std::string& code, size_t start, size_t end,
                                       const std::string& message, const std::string& suggestion) {
                errors.push_back(SyntaxError({display_line, start, end}, ErrorSeverity::ERROR, code,
                                             message, suggestion));
            };

            bool reported_double_bracket = false;
            bool reported_pipe_amp = false;
            bool reported_amp_caret = false;
            bool reported_amp_gt = false;
            bool reported_case_fallthrough = false;

            for (const auto& token : line_quotes.scan().tokens) {
                if (token.kind == syntax::ScanTokenKind::Arithmetic) {
                    add_posix_error(
                        "POSIX015", token.span.begin, token.span.begin + 2,
                        "Arithmetic commands and C-style loops are disabled in POSIX mode",
                        "Use arithmetic expansion and a POSIX loop");
                }
            }

            for (size_t i = 0; i + 1 < sanitized_line_without_comments.size(); ++i) {
                if (!is_effective_char(line_quotes, sanitized_line_without_comments, i, false,
                                       false) ||
                    quote_state_at(line_quotes, i).in_quotes) {
                    continue;
                }

                if (sanitized_line_without_comments.compare(i, 3, "$((") == 0) {
                    size_t start = 0, end = 0, after = 0;
                    if (parser_find_balanced_double_parens(sanitized_line_without_comments, i + 1,
                                                           start, end, after)) {
                        i = after - 1;
                        continue;
                    }
                }
                if (!reported_double_bracket &&
                    sanitized_line_without_comments.compare(i, 2, "[[") == 0 &&
                    (i == 0 ||
                     std::isspace(
                         static_cast<unsigned char>(sanitized_line_without_comments[i - 1])) ||
                     std::string(";|&(").find(sanitized_line_without_comments[i - 1]) !=
                         std::string::npos) &&
                    (i + 2 == sanitized_line_without_comments.size() ||
                     std::isspace(
                         static_cast<unsigned char>(sanitized_line_without_comments[i + 2])))) {
                    add_posix_error("POSIX001", i, i + 2,
                                    "'[[' conditionals are disabled in POSIX mode",
                                    "Use '[' or 'test' instead");
                    reported_double_bracket = true;
                }

                if (!reported_pipe_amp &&
                    sanitized_line_without_comments.compare(i, 2, "|&") == 0) {
                    add_posix_error("POSIX007", i, i + 2,
                                    "'|&' pipelines are disabled in POSIX mode",
                                    "Redirect stderr explicitly then pipe: 2>&1 | cmd");
                    reported_pipe_amp = true;
                }

                if (!reported_amp_caret &&
                    sanitized_line_without_comments.compare(i, 2, "&^") == 0) {
                    size_t end_pos = i + 2;
                    if (end_pos < sanitized_line_without_comments.size() &&
                        sanitized_line_without_comments[end_pos] == '!') {
                        ++end_pos;
                    }
                    add_posix_error("POSIX012", i, end_pos,
                                    "'&^' auto-background operators are disabled in POSIX mode",
                                    "Use '&' for background execution");
                    reported_amp_caret = true;
                }

                if (!reported_amp_gt && sanitized_line_without_comments[i] == '&' &&
                    sanitized_line_without_comments[i + 1] == '>') {
                    size_t end_pos = i + 2;
                    if (end_pos < sanitized_line_without_comments.size() &&
                        sanitized_line_without_comments[end_pos] == '>') {
                        ++end_pos;
                    }
                    add_posix_error("POSIX008", i, end_pos,
                                    "'&>' redirections are disabled in POSIX mode",
                                    "Redirect stdout and stderr separately (e.g., '>file 2>&1')");
                    reported_amp_gt = true;
                }

                if (!reported_case_fallthrough && i + 2 < sanitized_line_without_comments.size() &&
                    sanitized_line_without_comments.compare(i, 3, ";;&") == 0) {
                    add_posix_error("POSIX013", i, i + 3,
                                    "case pattern continuation (;;&) is disabled in POSIX mode",
                                    "Use ';;' to terminate or ';&' to fall through");
                    reported_case_fallthrough = true;
                }
            }

            if (starts_with_token_keyword(trimmed_for_parsing, ControlToken::Function)) {
                add_posix_error("POSIX002", first_non_space,
                                first_non_space + std::strlen("function"),
                                "The 'function' keyword is disabled in POSIX mode",
                                "Define functions as 'name() { ... }'");
            }

            if (starts_with_token_keyword(trimmed_for_parsing, ControlToken::Select)) {
                add_posix_error("POSIX016", first_non_space, first_non_space + 6,
                                "'select' is disabled in POSIX mode", "Use a POSIX loop with read");
            }

            auto posix_tokens = tokenize_whitespace(trimmed_for_parsing);
            if (!posix_tokens.empty()) {
                const std::string& first_tok = posix_tokens.front();
                if (first_tok == "source") {
                    add_posix_error("POSIX009", first_non_space, first_non_space + first_tok.size(),
                                    "'source' is disabled in POSIX mode",
                                    "Use '.' to read a file in the current shell");
                } else if (first_tok == "local" && posix_tokens.size() > 1 &&
                           (posix_tokens[1].front() == '-' || posix_tokens[1].front() == '+')) {
                    add_posix_error("POSIX010", first_non_space, first_non_space + first_tok.size(),
                                    "'local' options are disabled in POSIX mode",
                                    "Use 'local NAME' or 'local NAME=VALUE'");
                } else if (first_tok == "declare" || first_tok == "typeset") {
                    add_posix_error("POSIX011", first_non_space, first_non_space + first_tok.size(),
                                    "'" + first_tok + "' is disabled in POSIX mode",
                                    "Use assignment, 'export', or 'readonly' as needed");
                }
            }
        }

        auto keywords = control_scanner.scan(trimmed_for_parsing, !has_subst);
        // Preserve each group or function body. Process keywords after its closing delimiter.
        size_t scope_end = 0;
        if (may_be_function) {
            if (const auto header =
                    function_evaluator::parse_function_header(trimmed_for_parsing, true)) {
                scope_end =
                    function_evaluator::find_function_body_end(trimmed_for_parsing, *header);
            }
        }
        if (scope_end == 0 && !trimmed_for_parsing.empty() &&
            (trimmed_for_parsing.front() == '(' || trimmed_for_parsing.front() == '{')) {
            const size_t close = trimmed_for_parsing.front() == '('
                                     ? find_matching_paren(trimmed_for_parsing, 0)
                                     : find_matching_brace(trimmed_for_parsing, 0);
            scope_end = close == std::string::npos ? close : close + 1;
        }
        keywords.erase(std::remove_if(keywords.begin(), keywords.end(),
                                      [&](const auto& entry) { return entry.first < scope_end; }),
                       keywords.end());
        if (keywords.empty()) {
            keywords.emplace_back(0, "");
        }
        for (size_t keyword_index = 0; keyword_index < keywords.size(); ++keyword_index) {
            const auto& [position, keyword] = keywords[keyword_index];
            const size_t end = keyword_index + 1 < keywords.size()
                                   ? keywords[keyword_index + 1].first
                                   : trimmed_for_parsing.size();
            std::string segment = trim(trimmed_for_parsing.substr(position, end - position));
            if (!segment.empty() && segment.back() == ';') {
                segment.pop_back();
            }
            auto tokens = tokenize_whitespace(segment);

            if (!tokens.empty()) {
                const std::string& first_token = tokens[0];
                auto first_control = parse_control_token(keyword.empty() ? first_token : keyword);
                if (keyword.empty() && first_control != ControlToken::Function &&
                    first_control != ControlToken::BraceOpen &&
                    first_control != ControlToken::BraceClose) {
                    first_control.reset();
                }

                auto add_unmatched_control_error = [&](const std::string& message) {
                    errors.push_back(SyntaxError({display_line, 0, 0}, ErrorSeverity::CRITICAL,
                                                 "SYN001", message));
                };

                auto require_top = [&](std::initializer_list<ControlToken> allowed,
                                       const std::string& message) {
                    if (control_stack.empty()) {
                        add_unmatched_control_error(message);
                        return false;
                    }
                    const ControlToken top = std::get<0>(control_stack.back());
                    for (const auto value : allowed) {
                        if (top == value) {
                            return true;
                        }
                    }
                    add_unmatched_control_error(message);
                    return false;
                };

                if (first_control == ControlToken::If) {
                    control_stack.push_back({ControlToken::If, ControlToken::If, display_line});
                } else if (first_control == ControlToken::Then) {
                    if (require_top({ControlToken::If, ControlToken::Elif},
                                    "'then' without matching 'if'")) {
                        std::get<0>(control_stack.back()) = ControlToken::Then;
                    }
                } else if (first_control == ControlToken::Elif) {
                    if (require_top({ControlToken::Then, ControlToken::Elif},
                                    "'elif' without matching 'if...then'")) {
                        std::get<0>(control_stack.back()) = ControlToken::Elif;

                        if (tokens.size() == 1) {
                            errors.push_back({{display_line, 0, 0},
                                              ErrorSeverity::CRITICAL,
                                              "SYN012",
                                              "'elif' without condition",
                                              "Add a condition after 'elif'"});
                        }
                    }
                } else if (first_control == ControlToken::Else) {
                    if (require_top({ControlToken::Then, ControlToken::Elif},
                                    "'else' without matching 'if...then'")) {
                        std::get<0>(control_stack.back()) = ControlToken::Else;
                    }
                } else if (first_control == ControlToken::Fi) {
                    if (require_top({ControlToken::Then, ControlToken::Elif, ControlToken::Else},
                                    "'fi' without matching 'if'")) {
                        control_stack.pop_back();
                    }
                }

                else if (first_control == ControlToken::While ||
                         first_control == ControlToken::Until ||
                         first_control == ControlToken::For ||
                         first_control == ControlToken::Select) {
                    control_stack.push_back({*first_control, *first_control, display_line});
                } else if (first_control == ControlToken::Do) {
                    if (require_top({ControlToken::While, ControlToken::Until, ControlToken::For,
                                     ControlToken::Select},
                                    "'do' without matching 'while', 'until', 'for', or 'select'")) {
                        std::get<0>(control_stack.back()) = ControlToken::Do;
                    }
                } else if (first_control == ControlToken::Done) {
                    if (unwind_until_allowed({ControlToken::Do}, ControlToken::Done)) {
                        control_stack.pop_back();
                    } else if (require_top({ControlToken::Do}, "'done' without matching 'do'")) {
                        control_stack.pop_back();
                    }
                }

                else if (first_control == ControlToken::Case) {
                    const auto case_check = analyze_case_syntax(tokens);
                    const bool header_complete =
                        !case_check.incomplete && !case_check.missing_in_keyword;
                    control_stack.push_back(
                        {header_complete ? ControlToken::Case : ControlToken::CaseHeader,
                         ControlToken::Case, display_line});
                }

                else if (first_control == ControlToken::In) {
                    if (!control_stack.empty()) {
                        auto& top = control_stack.back();
                        if (std::get<1>(top) == ControlToken::Case &&
                            std::get<0>(top) == ControlToken::CaseHeader) {
                            std::get<0>(top) = ControlToken::Case;
                        }
                    }
                } else if (first_control == ControlToken::Esac) {
                    if (require_top({ControlToken::Case}, "'esac' without matching 'case'")) {
                        control_stack.pop_back();
                    }
                }

                else if (first_control == ControlToken::Function) {
                    if (tokens.size() < 2) {
                        errors.push_back({display_line, "'function' missing function name"});
                    }
                    push_function_context(trimmed_for_parsing, display_line, control_stack);
                } else if (function_evaluator::parse_function_header(trimmed_for_parsing, true)) {
                    push_function_context(trimmed_for_parsing, display_line, control_stack);
                }

                else if (first_control == ControlToken::BraceOpen) {
                    if (trimmed == "{" && !control_stack.empty() &&
                        std::get<0>(control_stack.back()) == ControlToken::Function) {
                        continue;
                    }
                    if (find_matching_brace(trimmed_for_parsing, 0) == std::string::npos) {
                        control_stack.push_back(
                            {ControlToken::BraceOpen, ControlToken::BraceOpen, display_line});
                    }
                } else if ((first_control == ControlToken::BraceClose) &&
                           require_top({ControlToken::BraceOpen, ControlToken::Function},
                                       "Unmatched closing brace '}'")) {
                    control_stack.pop_back();
                }
            }
        }
    }

    if (encountered_unclosed_quote) {
        return errors;
    }

    while (!control_stack.empty()) {
        report_unclosed_entry(control_stack.back());
        control_stack.pop_back();
    }

    return errors;
}

std::vector<ShellScriptInterpreter::SyntaxError>
ShellScriptInterpreter::validate_comprehensive_syntax(const std::vector<std::string>& lines) {
    std::vector<SyntaxError> all_errors;

    auto add_errors = [&all_errors](const std::vector<SyntaxError>& new_errors) {
        (void)all_errors.insert(all_errors.end(), new_errors.begin(), new_errors.end());
    };

    add_errors(validate_script_syntax(lines));
    add_errors(validate_variable_usage(lines));
    add_errors(validate_redirection_syntax(lines));
    add_errors(validate_arithmetic_expressions(lines));
    add_errors(validate_parameter_expansions(lines));
    add_errors(validate_pipeline_syntax(lines));
    add_errors(validate_function_syntax(lines));
    add_errors(validate_loop_syntax(lines));
    add_errors(validate_conditional_syntax(lines));
    add_errors(validate_array_syntax(lines));
    add_errors(validate_heredoc_syntax(lines));

    return all_errors;
}
