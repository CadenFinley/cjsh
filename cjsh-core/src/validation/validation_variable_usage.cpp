/*
  validation_variable_usage.cpp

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
#include <iterator>
#include "error_out.h"
#include "interpreter.h"

#include "interpreter_utils.h"
#include "parser_utils.h"
#include "syntax_tree.h"
#include "validation_common.h"
#include "word_scanner.h"

#include <cctype>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

using shell_script_interpreter::detail::should_skip_line;
using shell_script_interpreter::detail::strip_inline_comment;
using shell_script_interpreter::detail::trim;
using namespace shell_validation::internal;

namespace {

using VariableLines = std::map<std::string, std::vector<size_t>>;

enum class SeparatorToken : std::uint8_t {
    Newline,
    Semicolon,
    DoubleSemicolon,
    Pipe,
    Or,
    Amp,
    AmpCaret,
    AmpCaretBang,
    And,
    LParen,
    RParen,
    LBrace,
    RBrace,
    Do,
    Then,
    Elif,
    Fi,
    Done
};

const char* separator_token_text(SeparatorToken token) {
    switch (token) {
        case SeparatorToken::Newline:
            return "\n";
        case SeparatorToken::Semicolon:
            return ";";
        case SeparatorToken::DoubleSemicolon:
            return ";;";
        case SeparatorToken::Pipe:
            return "|";
        case SeparatorToken::Or:
            return "||";
        case SeparatorToken::Amp:
            return "&";
        case SeparatorToken::AmpCaret:
            return "&^";
        case SeparatorToken::AmpCaretBang:
            return "&^!";
        case SeparatorToken::And:
            return "&&";
        case SeparatorToken::LParen:
            return "(";
        case SeparatorToken::RParen:
            return ")";
        case SeparatorToken::LBrace:
            return "{";
        case SeparatorToken::RBrace:
            return "}";
        case SeparatorToken::Do:
            return "do";
        case SeparatorToken::Then:
            return "then";
        case SeparatorToken::Elif:
            return "elif";
        case SeparatorToken::Fi:
            return "fi";
        case SeparatorToken::Done:
            return "done";
    }
    return "";
}

struct TokenInfo {
    std::string text;
    size_t start;
};

std::vector<TokenInfo> tokenize_shell_segment(const std::string& text, size_t start, size_t end) {
    std::vector<TokenInfo> tokens;
    if (start >= end || start >= text.size()) {
        return tokens;
    }

    const syntax::QuoteMap quotes(text);
    const std::vector<size_t> ends = substitution_ends(quotes);
    size_t i = start;
    while (i < end) {
        while (i < end && text[i] != '\n' &&
               (std::isspace(static_cast<unsigned char>(text[i])) != 0)) {
            ++i;
        }
        if (i >= end) {
            break;
        }

        if (i + 3 <= end) {
            const std::string three_chars = text.substr(i, 3);
            if (three_chars == "&^!") {
                tokens.push_back({three_chars, i});
                i += 3;
                continue;
            }
        }

        if (i + 2 <= end) {
            const std::string two_chars = text.substr(i, 2);
            if (two_chars == "&&" || two_chars == "||" || two_chars == ";;" || two_chars == "&^") {
                tokens.push_back({two_chars, i});
                i += 2;
                continue;
            }
        }

        if (text[i] == '\n' || text[i] == ';' || text[i] == '|' || text[i] == '&' ||
            text[i] == '(' || text[i] == ')' || text[i] == '{' || text[i] == '}') {
            tokens.push_back({std::string(1, text[i]), i});
            ++i;
            continue;
        }

        size_t token_start = i;
        while (i < end) {
            const char c = text[i];
            const syntax::Quote quote = quotes.quote(i);
            // Expansions are part of a word; their operators cannot start a new command here.
            if (!quotes.escaped(i) && !quotes.mark(i) && quote != syntax::Quote::Single &&
                quote != syntax::Quote::DollarSingle && c == '$' && i + 1 < end &&
                (text[i + 1] == '(' || text[i + 1] == '{')) {
                const size_t close = text[i + 1] == '(' ? find_matching_paren(text, i + 1)
                                                        : find_matching_brace(text, i + 1);
                i = close == std::string::npos ? end : std::min(close + 1, end);
                continue;
            }
            // A backquote is part of a word, as $( ) is.
            if (c == '`' && ends[i] > i) {
                i = std::min(ends[i], end);
                continue;
            }
            if (!quotes.quoted(i) &&
                (std::isspace(static_cast<unsigned char>(c)) != 0 || c == ';' || c == '|' ||
                 c == '&' || c == '(' || c == ')' || c == '{' || c == '}')) {
                break;
            }
            ++i;
        }
        tokens.push_back({text.substr(token_start, i - token_start), token_start});
    }

    return tokens;
}

bool is_command_separator_token(const std::string& token) {
    static const SeparatorToken separators[] = {
        SeparatorToken::Newline,  SeparatorToken::Semicolon,    SeparatorToken::DoubleSemicolon,
        SeparatorToken::Pipe,     SeparatorToken::Or,           SeparatorToken::Amp,
        SeparatorToken::AmpCaret, SeparatorToken::AmpCaretBang, SeparatorToken::And,
        SeparatorToken::LParen,   SeparatorToken::RParen,       SeparatorToken::LBrace,
        SeparatorToken::RBrace,   SeparatorToken::Do,           SeparatorToken::Then,
        SeparatorToken::Elif,     SeparatorToken::Fi,           SeparatorToken::Done};
    return std::any_of(std::begin(separators), std::end(separators),
                       [&](const auto sep) { return token == separator_token_text(sep); });
}

bool is_special_shell_variable(const std::string& name) {
    static const std::unordered_set<std::string> kSpecialVars = {
        "IFS",        "PATH",     "HOME",        "PWD",           "OLDPWD",     "MAIL",
        "MAILPATH",   "PS1",      "PS2",         "PS3",           "PS4",        "PS5",
        "PS6",        "LANG",     "LC_ALL",      "LC_CTYPE",      "LC_COLLATE", "LC_MESSAGES",
        "LC_NUMERIC", "OPTIND",   "OPTARG",      "SECONDS",       "RANDOM",     "LINENO",
        "HISTFILE",   "HISTSIZE", "HISTCONTROL", "PROMPT_COMMAND"};
    return kSpecialVars.find(name) != kSpecialVars.end();
}

bool is_assignment_token(const std::string& token) {
    return !token.empty() && token[0] != '$' && looks_like_assignment(token);
}

std::string normalize_assignment_identifier(const std::string& token) {
    std::string lhs;
    std::string rhs;
    if (!parse_assignment(token, lhs, rhs, false)) {
        return "";
    }

    lhs = trim_whitespace(lhs);

    if (!lhs.empty() && lhs.back() == '+') {
        lhs.pop_back();
    }

    size_t bracket_pos = lhs.find('[');
    if (bracket_pos != std::string::npos) {
        lhs = lhs.substr(0, bracket_pos);
    }

    return lhs;
}

struct DefinitionLine {
    const std::string& source;
    size_t number;
    VariableLines& definitions;

    void record(const std::string& name, size_t offset) const {
        if (is_valid_identifier(name)) {
            definitions[name].push_back(adjust_display_line(source, number, offset));
        }
    }
};

void collect_leading_assignments_from_tokens(const std::vector<TokenInfo>& tokens,
                                             const DefinitionLine& line) {
    bool command_started = false;
    bool in_double_bracket_test = false;

    for (const auto& token : tokens) {
        if (token.text.empty()) {
            continue;
        }

        if (in_double_bracket_test) {
            if (token.text == "]]") {
                in_double_bracket_test = false;
            }
            continue;
        }

        if (token.text == "\n" || token.text == ";" || token.text == ";;" || token.text == "|" ||
            token.text == "||" || token.text == "&" || token.text == "&^" || token.text == "&^!" ||
            token.text == "&&" || token.text == "(" || token.text == ")") {
            command_started = false;
            continue;
        }

        if (!command_started) {
            // Reserved words introduce commands only at command positions, never as arguments.
            if (token.text == "if" || token.text == "elif" || token.text == "else" ||
                token.text == "while" || token.text == "until" || token.text == "then" ||
                token.text == "do" || token.text == "!" || token.text == "{") {
                continue;
            }
            if (is_assignment_token(token.text)) {
                std::string var_name = normalize_assignment_identifier(token.text);
                line.record(var_name, token.start);
                continue;
            }
            in_double_bracket_test = token.text == "[[";
            command_started = true;
        }
    }
}

bool read_option_consumes_argument(const std::string& option) {
    if (option.size() < 2 || option[0] != '-') {
        return false;
    }

    char flag = option[1];
    switch (flag) {
        case 'p':
        case 'u':
        case 't':
        case 'd':
        case 'N':
        case 'n':
        case 'i':
        case 'k':
            return option.size() == 2;
        default:
            return false;
    }
}

bool declaration_option_contains(const std::string& option_token, char target_option) {
    if (option_token.size() < 2 || (option_token[0] != '-' && option_token[0] != '+')) {
        return false;
    }
    return option_token.find(target_option, 1) != std::string::npos;
}

bool is_declaration_command(const std::string& command_name) {
    return command_name == "export" || command_name == "local" || command_name == "declare" ||
           command_name == "typeset" || command_name == "readonly";
}

void collect_declaration_definitions(const std::vector<TokenInfo>& tokens,
                                     const DefinitionLine& line) {
    size_t idx = 0;
    while (idx < tokens.size()) {
        const auto& token = tokens[idx];
        if (token.text.empty()) {
            ++idx;
            continue;
        }

        if (is_command_separator_token(token.text)) {
            ++idx;
            continue;
        }

        if (is_assignment_token(token.text)) {
            ++idx;
            continue;
        }

        if (!is_declaration_command(token.text)) {
            ++idx;
            while (idx < tokens.size() && !is_command_separator_token(tokens[idx].text)) {
                ++idx;
            }
            continue;
        }

        const bool is_export = token.text == "export";
        bool print_mode = false;
        bool function_mode = false;

        ++idx;
        while (idx < tokens.size()) {
            const std::string& option = tokens[idx].text;
            if (is_command_separator_token(option)) {
                break;
            }

            if (option == "--") {
                ++idx;
                break;
            }

            if (option.size() > 1 && (option[0] == '-' || option[0] == '+')) {
                if (declaration_option_contains(option, 'p')) {
                    print_mode = true;
                }
                if (declaration_option_contains(option, 'f') ||
                    declaration_option_contains(option, 'F')) {
                    function_mode = true;
                }
                ++idx;
                continue;
            }

            break;
        }

        while (idx < tokens.size()) {
            const auto& operand = tokens[idx];
            if (is_command_separator_token(operand.text)) {
                break;
            }

            if (operand.text.empty()) {
                ++idx;
                continue;
            }

            if (is_export && !operand.text.empty() && operand.text[0] == '-') {
                ++idx;
                continue;
            }

            if (print_mode || function_mode) {
                ++idx;
                continue;
            }

            if (operand.text == "(" || operand.text == ")") {
                ++idx;
                continue;
            }

            std::string declared_name = is_assignment_token(operand.text)
                                            ? normalize_assignment_identifier(operand.text)
                                            : extract_identifier_from_token(operand.text);

            line.record(declared_name, operand.start);

            ++idx;
        }
    }
}

void collect_read_variable_definitions(const std::vector<TokenInfo>& tokens,
                                       const DefinitionLine& line) {
    size_t idx = 0;
    while (idx < tokens.size()) {
        if (tokens[idx].text != "read") {
            ++idx;
            continue;
        }

        size_t j = idx + 1;
        while (j < tokens.size()) {
            const auto& current = tokens[j];
            if (is_command_separator_token(current.text)) {
                break;
            }

            if (!current.text.empty() && current.text[0] == '-') {
                bool consumes_next = read_option_consumes_argument(current.text);
                ++j;
                if (consumes_next && j < tokens.size() &&
                    !is_command_separator_token(tokens[j].text) && !tokens[j].text.empty() &&
                    tokens[j].text[0] != '-') {
                    ++j;
                }
                continue;
            }

            if (!current.text.empty() && (current.text[0] == '<' || current.text[0] == '>')) {
                ++j;
                continue;
            }

            std::string var_name = extract_identifier_from_token(current.text);
            line.record(var_name, current.start);
            ++j;
        }

        idx = j;
    }
}

void collect_arithmetic_variables(std::string_view text, size_t expr_start, size_t expr_end,
                                  size_t display_line, const std::string& source,
                                  const std::vector<size_t>& arithmetic_ends,
                                  VariableLines& definitions, VariableLines& usages) {
    size_t pos = expr_start;
    while (pos < expr_end) {
        if (arithmetic_ends[pos] > pos) {
            pos = arithmetic_ends[pos];
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
            const size_t number_start = pos;
            while (pos < expr_end && std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
                ++pos;
            }
            if (pos < expr_end && text[pos] == '#') {
                ++pos;
                while (pos < expr_end &&
                       (std::isalnum(static_cast<unsigned char>(text[pos])) != 0 ||
                        text[pos] == '_')) {
                    ++pos;
                }
            } else if (number_start + 1 < expr_end && text[number_start] == '0' &&
                       (text[number_start + 1] == 'x' || text[number_start + 1] == 'X')) {
                pos = number_start + 2;
                while (pos < expr_end &&
                       (std::isxdigit(static_cast<unsigned char>(text[pos])) != 0 ||
                        text[pos] == '_')) {
                    ++pos;
                }
            }
            continue;
        }
        if (!is_valid_identifier_start(text[pos])) {
            ++pos;
            continue;
        }

        const size_t start = pos++;
        while (pos < expr_end && is_valid_identifier_char(text[pos])) {
            ++pos;
        }
        const std::string name(text.substr(start, pos - start));
        if (!is_valid_identifier(name)) {
            continue;
        }

        const size_t line = adjust_display_line(source, display_line, start);
        size_t op = pos;
        while (op < expr_end && std::isspace(static_cast<unsigned char>(text[op])) != 0) {
            ++op;
        }
        const bool plain_assignment =
            op < expr_end && text[op] == '=' && (op + 1 == expr_end || text[op + 1] != '=') &&
            (op == expr_start ||
             std::string_view("=!<>").find(text[op - 1]) == std::string_view::npos);
        const bool compound_assignment =
            op + 1 < expr_end && text[op + 1] == '=' &&
            std::string_view("+-*/%").find(text[op]) != std::string_view::npos;
        size_t prefix = start;
        while (prefix > expr_start &&
               std::isspace(static_cast<unsigned char>(text[prefix - 1])) != 0) {
            --prefix;
        }
        const bool prefix_increment =
            prefix >= expr_start + 2 &&
            (text.substr(prefix - 2, 2) == "++" || text.substr(prefix - 2, 2) == "--");
        size_t postfix = pos;
        while (postfix < expr_end && std::isspace(static_cast<unsigned char>(text[postfix])) != 0) {
            ++postfix;
        }
        const bool postfix_increment = postfix + 1 < expr_end && (text.substr(postfix, 2) == "++" ||
                                                                  text.substr(postfix, 2) == "--");
        const bool increment = prefix_increment || postfix_increment;
        if (!plain_assignment || compound_assignment || increment) {
            usages[name].push_back(line);
        }
        if (plain_assignment || compound_assignment || increment) {
            definitions[name].push_back(line);
        }
    }
}

}  // namespace

std::vector<ShellScriptInterpreter::SyntaxError> ShellScriptInterpreter::validate_variable_usage(
    const std::vector<std::string>& lines, bool include_usage) {
    std::vector<SyntaxError> errors;
    VariableLines defined_vars;
    VariableLines used_vars;
    std::string complete_source;
    std::vector<size_t> line_offsets;
    std::vector<size_t> parameter_ends;
    std::vector<bool> parameter_closed;
    const bool any_braced_param = std::any_of(lines.begin(), lines.end(), [](const std::string& l) {
        return l.find("${") != std::string::npos;
    });
    if (any_braced_param) {
        size_t total_len = lines.size();
        for (const auto& l : lines) {
            total_len += l.size();
        }
        complete_source.reserve(total_len);
        line_offsets.reserve(lines.size());
        for (size_t i = 0; i < lines.size(); ++i) {
            line_offsets.push_back(complete_source.size());
            complete_source += lines[i];
            if (i + 1 < lines.size()) {
                complete_source.push_back('\n');
            }
        }
        const syntax::WordScan complete_scan = syntax::scan_words(complete_source);
        parameter_ends.assign(complete_source.size() + 1, 0);
        parameter_closed.assign(complete_source.size() + 1, false);
        for (const syntax::Region& region : complete_scan.regions) {
            if (region.kind == syntax::RegionKind::Parameter &&
                region.span.begin < parameter_ends.size()) {
                parameter_ends[region.span.begin] = region.span.end;
                parameter_closed[region.span.begin] = region.closed;
            }
        }
    }

    for (size_t line_num = 0; line_num < lines.size(); ++line_num) {
        const std::string& original_line = lines[line_num];
        size_t display_line = line_num + 1;

        // Unclosed ${...} is the only blocking diagnostic in this validator.
        if (!include_usage && original_line.find("${") == std::string::npos) {
            continue;
        }

        if (should_skip_line(original_line)) {
            continue;
        }

        std::string line_without_comments = strip_inline_comment(original_line);
        std::string trimmed_line = trim(line_without_comments);
        if (trimmed_line.empty()) {
            continue;
        }

        if (include_usage) {
            const DefinitionLine line{original_line, display_line, defined_vars};
            if (starts_with_keyword_token(trimmed_line, "for")) {
                auto tokens = tokenize_whitespace(trimmed_line);
                if (tokens.size() >= 2) {
                    std::string loop_var = extract_identifier_from_token(tokens[1]);
                    const size_t offset = line_without_comments.find(loop_var);
                    line.record(loop_var, offset == std::string::npos ? 0 : offset);
                }
            }

            const auto tokens =
                tokenize_shell_segment(line_without_comments, 0, line_without_comments.size());
            collect_declaration_definitions(tokens, line);

            collect_leading_assignments_from_tokens(tokens, line);

            collect_read_variable_definitions(tokens, line);
        }

        const bool has_dollar = line_without_comments.find('$') != std::string::npos;
        const bool has_arith =
            include_usage && line_without_comments.find("((") != std::string::npos;
        if (!has_dollar && !has_arith) {
            continue;
        }

        const syntax::QuoteMap quotes(line_without_comments);
        std::vector<size_t> arithmetic_ends;
        if (has_arith) {
            arithmetic_ends.assign(line_without_comments.size() + 1, 0);
            for (const syntax::Region& region : quotes.scan().regions) {
                if (region.kind != syntax::RegionKind::Arithmetic || !region.closed ||
                    region.span.begin >= arithmetic_ends.size()) {
                    continue;
                }
                const size_t opening = line_without_comments[region.span.begin] == '$' ? 3 : 2;
                if (region.span.end < region.span.begin + opening + 2) {
                    continue;
                }
                arithmetic_ends[region.span.begin] = region.span.end;
            }
            for (const syntax::Region& region : quotes.scan().regions) {
                if (region.kind != syntax::RegionKind::Arithmetic || !region.closed ||
                    arithmetic_ends[region.span.begin] != region.span.end) {
                    continue;
                }
                const size_t opening = line_without_comments[region.span.begin] == '$' ? 3 : 2;
                collect_arithmetic_variables(line_without_comments, region.span.begin + opening,
                                             region.span.end - 2, display_line, original_line,
                                             arithmetic_ends, defined_vars, used_vars);
            }
        }
        if (!has_dollar) {
            continue;
        }
        for (size_t i = 0; i < line_without_comments.length(); ++i) {
            char c = line_without_comments[i];

            if (!arithmetic_ends.empty() && arithmetic_ends[i] > i) {
                i = arithmetic_ends[i] - 1;
                continue;
            }

            if (!is_effective_char(quotes, line_without_comments, i, true)) {
                continue;
            }

            if (c == '$' && i + 1 < line_without_comments.length()) {
                std::string var_name;
                size_t var_start = i + 1;
                size_t var_end = var_start;

                if (line_without_comments[var_start] == '{') {
                    const size_t parameter_start = line_offsets[line_num] + i;
                    const size_t region_end = parameter_ends[parameter_start];
                    const size_t close =
                        region_end == 0 ? find_matching_brace(complete_source, parameter_start + 1)
                                        : region_end - 1;
                    const bool closed = region_end == 0 ? close != std::string::npos
                                                        : parameter_closed[parameter_start];
                    if (!closed) {
                        errors.push_back(
                            SyntaxError({display_line, i, i + 2}, ErrorSeverity::CRITICAL, "SYN008",
                                        "Unclosed variable expansion ${", "Add closing brace '}'"));
                        continue;
                    }
                    size_t name_start = parameter_start + 2;
                    if (name_start < close && complete_source[name_start] == '#') {
                        ++name_start;
                    }
                    if (name_start < close && complete_source[name_start] == '!') {
                        ++name_start;
                    }
                    var_end = name_start;
                    if (var_end < close && is_valid_identifier_start(complete_source[var_end])) {
                        ++var_end;
                        while (var_end < close &&
                               is_valid_identifier_char(complete_source[var_end])) {
                            ++var_end;
                        }
                        if (include_usage) {
                            var_name = complete_source.substr(name_start, var_end - name_start);
                        }
                    }
                } else if (include_usage &&
                           is_valid_identifier_start(line_without_comments[var_start])) {
                    while (var_end < line_without_comments.length() &&
                           is_valid_identifier_char(line_without_comments[var_end])) {
                        var_end++;
                    }
                    var_name = line_without_comments.substr(var_start, var_end - var_start);
                }

                if (!var_name.empty()) {
                    used_vars[var_name].push_back(
                        adjust_display_line(original_line, display_line, i));
                }
            }
        }
    }

    for (const auto& [var_name, usage_lines] : used_vars) {
        if (defined_vars.find(var_name) == defined_vars.end() &&
            std::isdigit(static_cast<unsigned char>(var_name[0])) == 0 &&
            !variable_is_set(var_name)) {
            for (size_t line : usage_lines) {
                errors.push_back(
                    SyntaxError({line, 0, 0}, ErrorSeverity::WARNING, "VAR002",
                                "Variable '" + var_name + "' used but not defined in this script",
                                "Define the variable before use: " + var_name + "=value"));
            }
        }
    }

    for (const auto& [var_name, def_lines] : defined_vars) {
        if (is_special_shell_variable(var_name)) {
            continue;
        }
        if (used_vars.find(var_name) == used_vars.end()) {
            for (size_t line : def_lines) {
                errors.push_back(SyntaxError({line, 0, 0}, ErrorSeverity::INFO, "VAR003",
                                             "Variable '" + var_name + "' defined but never used",
                                             "Remove unused variable or add usage"));
            }
        }
    }

    return errors;
}
