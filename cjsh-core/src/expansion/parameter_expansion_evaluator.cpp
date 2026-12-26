/*
  parameter_expansion_evaluator.cpp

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

#include "parameter_expansion_evaluator.h"
#include "arithmetic_evaluator.h"
#include "interpreter.h"
#include "parser_utils.h"
#include "pattern_matcher.h"
#include "prompt.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
constexpr auto kPatternMetaFlags = [] {
    std::array<std::uint8_t, 256> flags{};
    for (const char ch : {'*', '?', '[', '\\', '"', '\'', '(', ')', '|'}) {
        flags[static_cast<unsigned char>(ch)] = 1U;
    }
    return flags;
}();

bool is_literal_pattern(std::string_view pattern) {
    // Quoted, escaped and glob patterns still need the shell pattern matcher.
    return std::all_of(pattern.begin(), pattern.end(), [](char ch) {
        return kPatternMetaFlags[static_cast<unsigned char>(ch)] == 0;
    });
}

enum class ParamOp : std::uint8_t {
    None,
    ColonMinus,
    Minus,
    ColonAssign,
    Assign,
    ColonError,
    Error,
    ColonPlus,
    Plus,
    PrefixShort,
    PrefixLong,
    SuffixShort,
    SuffixLong,
    ReplaceFirst,
    ReplaceAll,
    UpperFirst,
    UpperAll,
    LowerFirst,
    LowerAll,
    ToggleFirst,
    ToggleAll,
};

bool is_ascii_safe_for_byte_glob(std::string_view text) {
    if (MB_CUR_MAX == 1) {
        return true;
    }
    return std::all_of(text.begin(), text.end(),
                       [](char ch) { return ch != '\0' && static_cast<unsigned char>(ch) < 128; });
}

void append_utf8_codepoint(std::string& out, unsigned int cp) {
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0x10FFFFU) {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

std::string decode_ansi_c_escapes(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    auto hex_value = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') {
            return ch - '0';
        }
        if (ch >= 'a' && ch <= 'f') {
            return 10 + (ch - 'a');
        }
        if (ch >= 'A' && ch <= 'F') {
            return 10 + (ch - 'A');
        }
        return -1;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 >= text.size()) {
            out.push_back(text[i]);
            continue;
        }
        const char next = text[++i];
        switch (next) {
            case 'a':
                out.push_back('\a');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'e':
            case 'E':
                out.push_back('\x1B');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'v':
                out.push_back('\v');
                break;
            case '\\':
            case '\'':
            case '"':
            case '?':
                out.push_back(next);
                break;
            case 'c':
                if (i + 1 < text.size()) {
                    const unsigned char ctrl = static_cast<unsigned char>(text[++i]);
                    out.push_back(static_cast<char>(ctrl == '?' ? 0x7F : (ctrl & 0x1FU)));
                }
                break;
            case 'x': {
                unsigned int val = 0;
                int digits = 0;
                while (digits < 2 && i + 1 < text.size()) {
                    const int hv = hex_value(text[i + 1]);
                    if (hv < 0) {
                        break;
                    }
                    val = (val << 4U) | static_cast<unsigned int>(hv);
                    ++i;
                    ++digits;
                }
                if (digits > 0) {
                    out.push_back(static_cast<char>(val & 0xFFU));
                } else {
                    out.append("\\x");
                }
                break;
            }
            case 'u':
            case 'U': {
                const int max_digits = next == 'u' ? 4 : 8;
                unsigned int cp = 0;
                int digits = 0;
                while (digits < max_digits && i + 1 < text.size()) {
                    const int hv = hex_value(text[i + 1]);
                    if (hv < 0) {
                        break;
                    }
                    cp = (cp << 4U) | static_cast<unsigned int>(hv);
                    ++i;
                    ++digits;
                }
                if (digits > 0) {
                    append_utf8_codepoint(out, cp);
                } else {
                    out.push_back('\\');
                    out.push_back(next);
                }
                break;
            }
            default:
                if (next >= '0' && next <= '7') {
                    unsigned int val = static_cast<unsigned int>(next - '0');
                    for (int d = 1; d < 3 && i + 1 < text.size(); ++d) {
                        const char oct = text[i + 1];
                        if (oct < '0' || oct > '7') {
                            break;
                        }
                        val = (val << 3U) | static_cast<unsigned int>(oct - '0');
                        ++i;
                    }
                    out.push_back(static_cast<char>(val & 0xFFU));
                } else {
                    out.push_back('\\');
                    out.push_back(next);
                }
                break;
        }
    }
    return out;
}

std::string render_patsub_replacement(const std::string& replacement, std::string_view matched,
                                      bool patsub_enabled) {
    if (!patsub_enabled) {
        return replacement;
    }
    if (replacement.find('&') == std::string::npos &&
        replacement.find('\x1F') == std::string::npos) {
        return replacement;
    }
    std::string out;
    out.reserve(replacement.size() + matched.size());
    for (size_t i = 0; i < replacement.size(); ++i) {
        if (replacement[i] == '\x1F' && i + 1 < replacement.size()) {
            out.push_back(replacement[++i]);
        } else if (replacement[i] == '&') {
            out.append(matched);
        } else {
            out.push_back(replacement[i]);
        }
    }
    return out;
}
}  // namespace

ParameterExpansionEvaluator::ParameterExpansionEvaluator(
    VariableReader var_reader, VariableWriter var_writer, VariableChecker var_checker,
    PatternMatcher pattern_matcher, ArrayLengthReader array_length_reader,
    ArrayKeysReader array_keys_reader, WordExpander word_expander, IndirectReader indirect_reader,
    PatternEndpoints pattern_endpoints, WordExpander pattern_word_expander)
    : read_variable(std::move(var_reader)),
      write_variable(std::move(var_writer)),
      is_variable_set(std::move(var_checker)),
      matches_pattern(std::move(pattern_matcher)),
      read_array_length(std::move(array_length_reader)),
      read_array_keys(std::move(array_keys_reader)),
      expand_word(std::move(word_expander)),
      expand_pattern_word(std::move(pattern_word_expander)),
      read_indirect(std::move(indirect_reader)),
      find_pattern_endpoints(std::move(pattern_endpoints)) {
}

std::string ParameterExpansionEvaluator::expand(const std::string& param_expr, size_t name_end) {
    if (param_expr.empty()) {
        return "";
    }

    const bool posix = config::is_posix_mode();
    if (!posix && param_expr.size() >= 3 && param_expr[param_expr.size() - 2] == '@') {
        const std::string name = param_expr.substr(0, param_expr.size() - 2);
        const bool is_length_prefix = name.size() > 1 && name[0] == '#';
        if (!is_length_prefix &&
            (posix_parameter_name_end(name) == name.size() || name_end == name.size())) {
            const char transform = param_expr.back();
            if (transform == 'Q' || transform == 'P' || transform == 'a' || transform == 'U' ||
                transform == 'u' || transform == 'L' || transform == 'E' || transform == 'A' ||
                transform == 'K' || transform == 'k') {
                // The order of the letters is the order that Bash uses.
                auto collect_attributes = [&](const std::string& var_name) {
                    std::string attrs;
                    std::uint8_t flags = 0;
                    auto* interpreter = shell != nullptr ? shell->get_interpreter() : nullptr;
                    if (interpreter != nullptr) {
                        const auto& manager = interpreter->get_variable_manager();
                        flags = manager.get_variable_attributes(var_name);
                        if (manager.is_indexed_array(var_name)) {
                            attrs.push_back('a');
                        } else if (manager.is_associative_array(var_name)) {
                            attrs.push_back('A');
                        }
                        if ((flags & VariableManager::AttrInteger) != 0) {
                            attrs.push_back('i');
                        }
                    }
                    if (readonly_manager_is(var_name)) {
                        attrs.push_back('r');
                    }
                    bool exported = std::getenv(var_name.c_str()) != nullptr;
                    if (!exported) {
                        const auto exported_names = cjsh_env::exported_variable_names();
                        exported = std::find(exported_names.begin(), exported_names.end(),
                                             var_name) != exported_names.end();
                    }
                    if (exported) {
                        attrs.push_back('x');
                    }
                    for (const auto& [flag, letter] :
                         {std::pair(VariableManager::AttrCapitalize, 'c'),
                          std::pair(VariableManager::AttrLowercase, 'l'),
                          std::pair(VariableManager::AttrUppercase, 'u')}) {
                        if ((flags & flag) != 0) {
                            attrs.push_back(letter);
                        }
                    }
                    return attrs;
                };
                // An array element has the attributes of its array.
                std::string base = name.substr(0, name.find('['));
                if (shell && shell->get_interpreter() != nullptr) {
                    base = shell->get_interpreter()->get_variable_manager().write_target_name(base);
                }
                if (transform == 'a') {
                    if (!is_variable_set(name) && shell &&
                        shell->get_shell_option(ShellOption::Nounset)) {
                        throw std::runtime_error(name + ": parameter not set");
                    }
                    return is_valid_identifier(base) ? collect_attributes(base) : std::string{};
                }
                if (is_variable_set(name)) {
                    const auto value = read_variable(name);
                    switch (transform) {
                        case 'P':
                            return prompt::decode_bash_prompt(value);
                        case 'Q':
                        case 'K':
                        case 'k':
                            return cjsh_env::quote_single_value(value);
                        case 'U':
                            return case_convert(value, "", CaseChange::Upper, true);
                        case 'u':
                            return case_convert(value, "", CaseChange::Upper, false);
                        case 'L':
                            return case_convert(value, "", CaseChange::Lower, true);
                        case 'E':
                            return decode_ansi_c_escapes(value);
                        case 'A': {
                            if (!is_valid_identifier(base)) {
                                return {};
                            }
                            const std::string attrs = collect_attributes(base);
                            const std::string quoted_val = cjsh_env::quote_single_value(value);
                            if (attrs.empty()) {
                                return base + "=" + quoted_val;
                            }
                            return "declare -" + attrs + " " + base + "=" + quoted_val;
                        }
                        default:
                            break;
                    }
                }
                if (shell && shell->get_shell_option(ShellOption::Nounset)) {
                    throw std::runtime_error(name + ": parameter not set");
                }
                return {};
            }
            throw std::runtime_error("parameter expansion error: unsupported transformation: ${" +
                                     param_expr + "}");
        }
    }

    const size_t end =
        posix || param_expr[0] == '#' ? posix_parameter_name_end(param_expr) : std::string::npos;
    const bool length = param_expr[0] == '#' && param_expr.size() > 1 && end != 1;
    if (posix && end == std::string::npos) {
        throw std::runtime_error("parameter expansion error: ${" + param_expr +
                                 "} is disabled in POSIX mode");
    }
    if ((posix || length) && end == param_expr.size() && shell &&
        shell->get_shell_option(ShellOption::Nounset)) {
        const std::string name = param_expr.substr(length ? 1 : 0);
        if (name != "@" && name != "*" && !is_variable_set(name)) {
            throw std::runtime_error(name + ": parameter not set");
        }
    }
    if (posix && param_expr.size() == 1) {
        return read_variable(param_expr);
    }

    if (param_expr[0] == '!' && name_end == 0) {
        if (read_array_keys) {
            std::string array_expr = param_expr.substr(1);
            size_t lb = array_expr.find('[');
            if (lb != std::string::npos && !array_expr.empty() && array_expr.back() == ']') {
                std::string index = array_expr.substr(lb + 1, array_expr.length() - lb - 2);
                if (index == "@" || index == "*") {
                    return read_array_keys(array_expr);
                }
            }
        }

        if (!posix && param_expr.size() >= 3 &&
            (param_expr.back() == '@' || param_expr.back() == '*') &&
            param_expr.find('[') == std::string::npos && shell != nullptr &&
            shell->get_interpreter() != nullptr) {
            const std::string prefix = param_expr.substr(1, param_expr.size() - 2);
            if (is_valid_identifier(prefix)) {
                const auto& manager = shell->get_interpreter()->get_variable_manager();
                std::vector<std::string> matches;
                for (const auto& candidate : manager.get_variable_names()) {
                    if (candidate.rfind(prefix, 0) == 0 && cjsh_env::is_valid_env_name(candidate) &&
                        (manager.variable_is_set(candidate) ||
                         manager.is_indexed_array(candidate) ||
                         manager.is_associative_array(candidate))) {
                        matches.push_back(candidate);
                    }
                }
                std::sort(matches.begin(), matches.end());
                std::string ifs_storage;
                const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
                const std::string sep =
                    param_expr.back() == '*'
                        ? (ifs.empty() ? std::string() : std::string(1, ifs.front()))
                        : std::string(" ");
                std::string joined;
                for (size_t idx = 0; idx < matches.size(); ++idx) {
                    if (idx > 0) {
                        joined += sep;
                    }
                    joined += matches[idx];
                }
                return joined;
            }
        }

        size_t ref_end = 1;
        if (ref_end < param_expr.size()) {
            if (is_valid_identifier_start(param_expr[ref_end])) {
                while (ref_end < param_expr.size() &&
                       is_valid_identifier_char(param_expr[ref_end])) {
                    ++ref_end;
                }
            } else if (std::isdigit(static_cast<unsigned char>(param_expr[ref_end])) != 0) {
                while (ref_end < param_expr.size() &&
                       std::isdigit(static_cast<unsigned char>(param_expr[ref_end])) != 0) {
                    ++ref_end;
                }
            } else {
                ++ref_end;
            }
        }

        if (ref_end < param_expr.size() &&
            std::string_view(":#%/^,-=?+@").find(param_expr[ref_end]) != std::string_view::npos) {
            const std::string ref_name = param_expr.substr(1, ref_end - 1);
            const std::string suffix = param_expr.substr(ref_end);
            const std::string target_name = read_variable(ref_name);
            if (target_name.empty()) {
                return expand(param_expr, ref_end);
            }
            return expand(target_name + suffix, target_name.size());
        }

        std::string var_name = param_expr.substr(1);
        if (read_indirect) {
            return read_indirect(var_name);
        }
        std::string indirect_name = read_variable(var_name);
        return read_variable(indirect_name);
    }

    if (length) {
        std::string var_name = param_expr.substr(1);
        bool valid_length_target = (end == param_expr.size());
        if (!valid_length_target && !posix) {
            const size_t lb = var_name.find('[');
            if (lb != std::string::npos && lb > 0 && var_name.back() == ']' &&
                lb + 2 <= var_name.size() && is_valid_identifier(var_name.substr(0, lb))) {
                size_t depth = 0;
                char quote = '\0';
                bool escaped = false;
                size_t close_pos = std::string::npos;
                for (size_t i = lb; i < var_name.size(); ++i) {
                    const char ch = var_name[i];
                    if (escaped) {
                        escaped = false;
                        continue;
                    }
                    if (ch == '\\' && quote != '\'') {
                        escaped = true;
                        continue;
                    }
                    if (quote != '\0') {
                        if (ch == quote) {
                            quote = '\0';
                        }
                        continue;
                    }
                    if (ch == '\'' || ch == '"') {
                        quote = ch;
                    } else if (ch == '[') {
                        ++depth;
                    } else if (ch == ']' && --depth == 0) {
                        close_pos = i;
                        break;
                    }
                }
                valid_length_target = (close_pos == var_name.size() - 1);
            }
        }
        if (!valid_length_target) {
            throw std::runtime_error("parameter expansion error: bad substitution: ${" +
                                     param_expr + "}");
        }
        if (read_array_length) {
            std::optional<size_t> array_length = read_array_length(var_name);
            if (array_length.has_value()) {
                return std::to_string(*array_length);
            }
        }
        std::string value = read_variable(var_name);
        return std::to_string(string_utils::character_count(value));
    }

    size_t op_pos = std::string::npos;
    ParamOp op = ParamOp::None;
    size_t op_len = 0;

    for (size_t i = std::max<size_t>(name_end, 1); i < param_expr.length(); ++i) {
        switch (param_expr[i]) {
            case ':':
            case '#':
            case '%':
            case '/':
            case '^':
            case ',':
            case '~':
            case '-':
            case '=':
            case '?':
            case '+':
                op_pos = i;
                break;
            default:
                continue;
        }
        break;
    }

    if (op_pos != std::string::npos) {
        const char op_char = param_expr[op_pos];
        const char next = (op_pos + 1 < param_expr.length()) ? param_expr[op_pos + 1] : '\0';
        switch (op_char) {
            case ':': {
                if (op_pos + 1 < param_expr.length()) {
                    if (next == '-') {
                        op = ParamOp::ColonMinus;
                        op_len = 2;
                        break;
                    }
                    if (next == '=') {
                        op = ParamOp::ColonAssign;
                        op_len = 2;
                        break;
                    }
                    if (next == '?') {
                        op = ParamOp::ColonError;
                        op_len = 2;
                        break;
                    }
                    if (next == '+') {
                        op = ParamOp::ColonPlus;
                        op_len = 2;
                        break;
                    }
                    std::string substring_result;
                    if (try_evaluate_substring(param_expr, op_pos, substring_result)) {
                        return substring_result;
                    }
                }
                break;
            }
            case '#':
                op = (next == '#') ? ParamOp::PrefixLong : ParamOp::PrefixShort;
                op_len = (next == '#') ? 2 : 1;
                break;
            case '%':
                op = (next == '%') ? ParamOp::SuffixLong : ParamOp::SuffixShort;
                op_len = (next == '%') ? 2 : 1;
                break;
            case '/':
                op = (next == '/') ? ParamOp::ReplaceAll : ParamOp::ReplaceFirst;
                op_len = (next == '/') ? 2 : 1;
                break;
            case '^':
                op = (next == '^') ? ParamOp::UpperAll : ParamOp::UpperFirst;
                op_len = (next == '^') ? 2 : 1;
                break;
            case ',':
                op = (next == ',') ? ParamOp::LowerAll : ParamOp::LowerFirst;
                op_len = (next == ',') ? 2 : 1;
                break;
            case '~':
                op = (next == '~') ? ParamOp::ToggleAll : ParamOp::ToggleFirst;
                op_len = (next == '~') ? 2 : 1;
                break;
            case '-':
                op = ParamOp::Minus;
                op_len = 1;
                break;
            case '=':
                op = ParamOp::Assign;
                op_len = 1;
                break;
            case '?':
                op = ParamOp::Error;
                op_len = 1;
                break;
            case '+':
                op = ParamOp::Plus;
                op_len = 1;
                break;
            default:
                break;
        }
    }

    if (op == ParamOp::None) {
        op_pos = std::string::npos;
    }

    std::string var_name = param_expr.substr(0, op_pos);
    std::string var_value = read_variable(var_name);

    // The operators after Plus read the value. The others test it first.
    if (op == ParamOp::None || op > ParamOp::Plus) {
        const bool array_join =
            var_name.size() >= 3 && (var_name.compare(var_name.size() - 3, 3, "[@]") == 0 ||
                                     var_name.compare(var_name.size() - 3, 3, "[*]") == 0);
        if (shell && shell->get_shell_option(ShellOption::Nounset) && var_name != "@" &&
            var_name != "*" && var_name != "-" && !array_join && !is_variable_set(var_name)) {
            throw std::runtime_error("parameter expansion error: " + var_name +
                                     ": parameter not set");
        }
        if (op == ParamOp::None) {
            return var_value;
        }
    }

    const size_t operand_offset = op_pos + op_len;
    const auto make_operand = [&]() -> std::string { return param_expr.substr(operand_offset); };
    const auto expand_operand = [&](bool pattern = false) -> std::string {
        std::string operand = make_operand();
        if (pattern && expand_pattern_word) {
            return expand_pattern_word(operand);
        }
        return expand_word ? expand_word(operand) : operand;
    };

    switch (op) {
        case ParamOp::ColonMinus:
            return (is_variable_set(var_name) && !var_value.empty()) ? var_value : expand_operand();
        case ParamOp::Minus:
            return is_variable_set(var_name) ? var_value : expand_operand();
        case ParamOp::ColonAssign:
            if (!is_variable_set(var_name) || var_value.empty()) {
                std::string expanded_operand = expand_operand();
                write_variable(var_name, expanded_operand);
                return expanded_operand;
            }
            return var_value;
        case ParamOp::Assign:
            if (!is_variable_set(var_name)) {
                std::string expanded_operand = expand_operand();
                write_variable(var_name, expanded_operand);
                return expanded_operand;
            }
            return var_value;
        case ParamOp::ColonError:
            if (!is_variable_set(var_name) || var_value.empty()) {
                const std::string operand = make_operand();
                std::string expanded_operand =
                    operand.empty() ? operand : (expand_word ? expand_word(operand) : operand);
                std::string error_msg =
                    var_name + ": " +
                    (expanded_operand.empty() ? "parameter null or not set" : expanded_operand);
                throw std::runtime_error("parameter expansion error: " + error_msg + " in ${" +
                                         var_name + ":?" + operand + "}");
            }
            return var_value;
        case ParamOp::Error:
            if (!is_variable_set(var_name)) {
                const std::string operand = make_operand();
                std::string expanded_operand =
                    operand.empty() ? operand : (expand_word ? expand_word(operand) : operand);
                std::string error_msg =
                    var_name + ": " +
                    (expanded_operand.empty() ? "parameter not set" : expanded_operand);
                throw std::runtime_error("parameter expansion error: " + error_msg + " in ${" +
                                         var_name + "?" + operand + "}");
            }
            return var_value;
        case ParamOp::ColonPlus:
            return (is_variable_set(var_name) && !var_value.empty()) ? expand_operand()
                                                                     : std::string{};
        case ParamOp::Plus:
            return is_variable_set(var_name) ? expand_operand() : std::string{};
        case ParamOp::PrefixShort:
            return pattern_match_prefix(var_value, expand_operand(true), false);
        case ParamOp::PrefixLong:
            return pattern_match_prefix(var_value, expand_operand(true), true);
        case ParamOp::SuffixShort:
            return pattern_match_suffix(var_value, expand_operand(true), false);
        case ParamOp::SuffixLong:
            return pattern_match_suffix(var_value, expand_operand(true), true);
        case ParamOp::ReplaceFirst:
        case ParamOp::ReplaceAll:
            // An empty value can match, but an unset parameter has no value.
            return var_value.empty() && !is_variable_set(var_name)
                       ? var_value
                       : pattern_substitute(var_value, make_operand(), op == ParamOp::ReplaceAll);
        case ParamOp::UpperFirst:
        case ParamOp::UpperAll:
            return case_convert(var_value, expand_operand(true), CaseChange::Upper,
                                op == ParamOp::UpperAll);
        case ParamOp::LowerFirst:
        case ParamOp::LowerAll:
            return case_convert(var_value, expand_operand(true), CaseChange::Lower,
                                op == ParamOp::LowerAll);
        case ParamOp::ToggleFirst:
        case ParamOp::ToggleAll:
            return case_convert(var_value, expand_operand(true), CaseChange::Toggle,
                                op == ParamOp::ToggleAll);
        case ParamOp::None:
            return var_value;
    }

    return var_value;
}

bool ParameterExpansionEvaluator::matches_removal_limit(const std::string& value,
                                                        const std::string& pattern,
                                                        bool longest) const {
    return longest ? matches_pattern(value, pattern) : matches_pattern({}, pattern);
}

std::string ParameterExpansionEvaluator::pattern_match_prefix(const std::string& value,
                                                              const std::string& pattern,
                                                              bool longest) {
    if (value.empty() || pattern.empty()) {
        return value;
    }

    // A literal has only one possible match length, for both # and ##.
    if (is_literal_pattern(pattern)) {
        return value.compare(0, pattern.size(), pattern) == 0 ? value.substr(pattern.size())
                                                              : value;
    }

    // Fast path for *<literal> and *<lit1>*<lit2> prefix removal (e.g. ${p##*/} and ${p##*/*/}).
    if (pattern[0] == '*' && pattern.size() > 1) {
        const std::string_view tail(pattern.data() + 1, pattern.size() - 1);
        if (is_literal_pattern(tail) && is_ascii_safe_for_byte_glob(tail) &&
            is_ascii_safe_for_byte_glob(value)) {
            const size_t pos = longest ? value.rfind(tail) : value.find(tail);
            return pos == std::string::npos ? value : value.substr(pos + tail.size());
        }
        const size_t star = tail.find('*');
        if (star != std::string_view::npos && star > 0 && star + 1 < tail.size()) {
            const std::string_view first_lit = tail.substr(0, star);
            const std::string_view second_lit = tail.substr(star + 1);
            if (is_literal_pattern(first_lit) && is_literal_pattern(second_lit) &&
                is_ascii_safe_for_byte_glob(first_lit) && is_ascii_safe_for_byte_glob(second_lit) &&
                is_ascii_safe_for_byte_glob(value)) {
                const size_t p1 = value.find(first_lit);
                if (p1 == std::string::npos) {
                    return value;
                }
                const size_t min_p2 = p1 + first_lit.size();
                const size_t p2 =
                    longest ? value.rfind(second_lit) : value.find(second_lit, min_p2);
                if (p2 == std::string::npos || p2 < min_p2) {
                    return value;
                }
                return value.substr(p2 + second_lit.size());
            }
        }
    }

    if (find_pattern_endpoints) {
        if (matches_removal_limit(value, pattern, longest)) {
            return longest ? std::string{} : value;
        }
        if (auto endpoints = find_pattern_endpoints(value, pattern, longest)) {
            return (*endpoints)[0] == std::string::npos ? value : value.substr((*endpoints)[0]);
        }
    }

    const auto offsets = string_utils::character_offsets(value);
    for (size_t step = 0; step < offsets.size(); ++step) {
        const size_t i = offsets[longest ? offsets.size() - step - 1 : step];
        std::string prefix = value.substr(0, i);
        if (matches_pattern(prefix, pattern)) {
            return value.substr(i);
        }
    }

    return value;
}

std::string ParameterExpansionEvaluator::pattern_match_suffix(const std::string& value,
                                                              const std::string& pattern,
                                                              bool longest) {
    if (value.empty() || pattern.empty()) {
        return value;
    }

    if (is_literal_pattern(pattern)) {
        if (pattern.size() <= value.size() &&
            value.compare(value.size() - pattern.size(), pattern.size(), pattern) == 0) {
            return value.substr(0, value.size() - pattern.size());
        }
        return value;
    }

    // Fast path for <literal>* suffix removal such as ${p%/*} and ${p%%/*}.
    if (pattern.back() == '*' && pattern.size() > 1) {
        const std::string_view head(pattern.data(), pattern.size() - 1);
        if (is_literal_pattern(head) && is_ascii_safe_for_byte_glob(head) &&
            is_ascii_safe_for_byte_glob(value)) {
            const size_t pos = longest ? value.find(head) : value.rfind(head);
            return pos == std::string::npos ? value : value.substr(0, pos);
        }
    }

    if (find_pattern_endpoints) {
        if (matches_removal_limit(value, pattern, longest)) {
            return longest ? std::string{} : value;
        }
        // A suffix must reach the end of the value, regardless of which matching
        // suffix length the caller requests.
        if (auto endpoints = find_pattern_endpoints(value, pattern, true)) {
            for (size_t step = 0; step <= value.size(); ++step) {
                const size_t begin = longest ? step : value.size() - step;
                if ((*endpoints)[begin] == value.size()) {
                    return value.substr(0, begin);
                }
            }
            return value;
        }
    }

    const auto offsets = string_utils::character_offsets(value);
    for (size_t step = 0; step < offsets.size(); ++step) {
        const size_t begin = offsets[longest ? step : offsets.size() - step - 1];
        std::string suffix = value.substr(begin);
        if (matches_pattern(suffix, pattern)) {
            return value.substr(0, begin);
        }
    }

    return value;
}

std::string ParameterExpansionEvaluator::pattern_substitute(const std::string& value,
                                                            const std::string& replacement_expr,
                                                            bool global) {
    if (replacement_expr.empty()) {
        return value;
    }

    size_t slash_pos = std::string::npos;
    bool escaped = false;
    char quote = '\0';
    size_t parentheses = 0;
    size_t braces = 0;
    // In ${x////y}, the slash after // is the pattern.
    for (size_t i = global && replacement_expr[0] == '/' ? 1 : 0; i < replacement_expr.size();
         ++i) {
        const char ch = replacement_expr[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (ch == '\\' && quote != '\'') {
            escaped = true;
            continue;
        }
        if (quote != '\0') {
            if (ch == quote) {
                quote = '\0';
            }
            continue;
        }
        if (ch == '\'' || ch == '"') {
            quote = ch;
            continue;
        }
        if (ch == '$' && i + 1 < replacement_expr.size() && replacement_expr[i + 1] == '(') {
            ++parentheses;
            ++i;
            continue;
        }
        if (ch == '$' && i + 1 < replacement_expr.size() && replacement_expr[i + 1] == '{') {
            ++braces;
            ++i;
            continue;
        }
        if (ch == '(') {
            ++parentheses;
        } else if (ch == ')' && parentheses > 0) {
            --parentheses;
        } else if (ch == '{') {
            ++braces;
        } else if (ch == '}' && braces > 0) {
            --braces;
        }
        if (ch == '/' && parentheses == 0 && braces == 0) {
            slash_pos = i;
            break;
        }
    }

    std::string pattern = replacement_expr.substr(0, slash_pos);
    std::string replacement =
        slash_pos == std::string::npos ? std::string{} : replacement_expr.substr(slash_pos + 1);

    const bool patsub_enabled = !config::is_posix_mode() && shell != nullptr &&
                                shell->get_shell_option(ShellOption::PatsubReplacement);
    const bool nocasematch = !config::is_posix_mode() && shell != nullptr &&
                             shell->get_shell_option(ShellOption::Nocasematch);
    auto unescape_slashes = [](std::string text) {
        for (size_t position = 0; (position = text.find('\\', position)) != std::string::npos &&
                                  ++position < text.size();
             ++position) {
            if (text[position] == '/') {
                (void)text.erase(--position, 1);
            }
        }
        return text;
    };
    if (expand_word &&
        (patsub_enabled || replacement.find_first_of(R"($`\"'~)") != std::string::npos)) {
        replacement = expand_word(replacement);
    } else if (replacement.find('\\') != std::string::npos) {
        if (patsub_enabled) {
            std::string normalized;
            normalized.reserve(replacement.size());
            for (size_t i = 0; i < replacement.size(); ++i) {
                if (replacement[i] == '\\' && i + 1 < replacement.size()) {
                    const char escaped_ch = replacement[++i];
                    if (escaped_ch == '&' || escaped_ch == '\x1F') {
                        normalized.push_back('\x1F');
                    }
                    normalized.push_back(escaped_ch);
                } else {
                    normalized.push_back(replacement[i]);
                }
            }
            replacement = std::move(normalized);
        } else {
            replacement = unescape_slashes(std::move(replacement));
        }
    }

    if (pattern.empty()) {
        return value;
    }

    bool anchor_prefix = false;
    bool anchor_suffix = false;
    if (!global && !pattern.empty() && (pattern[0] == '#' || pattern[0] == '%')) {
        anchor_prefix = pattern[0] == '#';
        anchor_suffix = pattern[0] == '%';
    }

    if (expand_pattern_word) {
        pattern = expand_pattern_word(pattern);
    }
    if (pattern.find('\\') != std::string::npos) {
        pattern = unescape_slashes(std::move(pattern));
    }
    if (anchor_prefix || anchor_suffix) {
        (void)pattern.erase(0, 1);
    }
    if (pattern.empty()) {
        const std::string rendered = render_patsub_replacement(replacement, "", patsub_enabled);
        if (anchor_prefix) {
            return rendered + value;
        }
        if (anchor_suffix) {
            return value + rendered;
        }
        return value;
    }

    const std::string match_value = nocasematch ? string_utils::to_lower_copy(value) : value;
    const std::string match_pattern = nocasematch ? string_utils::to_lower_copy(pattern) : pattern;
    const bool literal_pattern = is_literal_pattern(match_pattern);
    if (!literal_pattern && !::PatternMatcher::can_match_substitution(match_pattern)) {
        return value;
    }

    if (anchor_prefix) {
        std::string remainder = pattern_match_prefix(match_value, match_pattern, true);
        if (remainder.length() != match_value.length()) {
            const size_t matched_len = match_value.length() - remainder.length();
            return render_patsub_replacement(replacement,
                                             std::string_view(value).substr(0, matched_len),
                                             patsub_enabled) +
                   value.substr(matched_len);
        }
        return value;
    }

    if (anchor_suffix) {
        std::string prefix = pattern_match_suffix(match_value, match_pattern, true);
        if (prefix.length() != match_value.length()) {
            const size_t prefix_len = prefix.length();
            return value.substr(0, prefix_len) +
                   render_patsub_replacement(
                       replacement, std::string_view(value).substr(prefix_len), patsub_enabled);
        }
        return value;
    }

    // Quoted, escaped and glob patterns still use the matcher. A plain literal
    // has only one possible match length, so there is no need to try substrings.
    if (literal_pattern) {
        if (!nocasematch && !patsub_enabled && global && pattern.size() == 1) {
            const char target = pattern[0];
            size_t first = value.find(target);
            if (first == std::string::npos) {
                return value;
            }
            if (replacement.empty()) {
                std::string filtered;
                filtered.reserve(value.size());
                filtered.append(value, 0, first);
                for (size_t i = first + 1; i < value.size(); ++i) {
                    if (value[i] != target) {
                        filtered.push_back(value[i]);
                    }
                }
                return filtered;
            }
            if (replacement.size() == 1) {
                const char rep = replacement[0];
                std::string replaced = value;
                for (size_t i = first; i < replaced.size(); ++i) {
                    if (replaced[i] == target) {
                        replaced[i] = rep;
                    }
                }
                return replaced;
            }
        }
        size_t pos = match_value.find(match_pattern);
        if (pos == std::string::npos) {
            return value;
        }
        std::string result;
        result.reserve(value.size() + replacement.size());
        size_t cursor = 0;
        do {
            result.append(value, cursor, pos - cursor);
            result += render_patsub_replacement(
                replacement, std::string_view(value).substr(pos, match_pattern.size()),
                patsub_enabled);
            cursor = pos + match_pattern.size();
            if (!global) {
                break;
            }
            pos = match_value.find(match_pattern, cursor);
        } while (pos != std::string::npos);
        result.append(value, cursor, std::string::npos);
        return result;
    }

    struct MatchSpan {
        size_t begin;
        size_t end;
    };
    std::optional<std::vector<size_t>> endpoints;
    if (!literal_pattern && find_pattern_endpoints) {
        // Preserve the cheap common case where the first candidate consumes the
        // whole value. Otherwise reuse endpoints across every replacement.
        if (matches_pattern(match_value, match_pattern)) {
            return render_patsub_replacement(replacement, value, patsub_enabled);
        }
        endpoints = find_pattern_endpoints(match_value, match_pattern, true);
    }
    auto find_leftmost_longest = [&](size_t search_begin) -> std::optional<MatchSpan> {
        if (literal_pattern) {
            const size_t begin = match_value.find(match_pattern, search_begin);
            if (begin == std::string::npos) {
                return std::nullopt;
            }
            return MatchSpan{begin, begin + match_pattern.size()};
        }
        if (endpoints) {
            for (size_t begin = search_begin; begin <= match_value.size(); ++begin) {
                if ((*endpoints)[begin] != std::string::npos) {
                    return MatchSpan{begin, (*endpoints)[begin]};
                }
            }
            return std::nullopt;
        }
        for (size_t begin = search_begin; begin <= match_value.size(); ++begin) {
            std::string candidate = match_value.substr(begin);
            for (;;) {
                if (matches_pattern(candidate, match_pattern)) {
                    return MatchSpan{begin, begin + candidate.size()};
                }
                if (candidate.empty()) {
                    break;
                }
                candidate.pop_back();
            }
        }
        return std::nullopt;
    };

    std::string result;
    result.reserve(value.size() + replacement.size());
    size_t cursor = 0;

    while (cursor <= value.size()) {
        auto match = find_leftmost_longest(cursor);
        if (!match.has_value()) {
            result.append(value, cursor, std::string::npos);
            break;
        }

        result.append(value, cursor, match->begin - cursor);
        result += render_patsub_replacement(
            replacement, std::string_view(value).substr(match->begin, match->end - match->begin),
            patsub_enabled);

        if (!global) {
            result.append(value, match->end, std::string::npos);
            break;
        }

        if (match->end == match->begin) {
            if (match->end >= value.size()) {
                break;
            }
            result.push_back(value[match->end]);
            cursor = match->end + 1;
        } else {
            cursor = match->end;
            if (cursor >= value.size()) {
                break;
            }
        }
    }

    return result;
}

bool ParameterExpansionEvaluator::try_evaluate_substring(const std::string& param_expr,
                                                         size_t colon_pos, std::string& result) {
    auto is_digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };

    size_t pos = colon_pos + 1;
    while (pos < param_expr.length() && std::isspace(static_cast<unsigned char>(param_expr[pos]))) {
        pos++;
    }

    if (pos >= param_expr.length()) {
        return false;
    }

    char marker = param_expr[pos];
    if (!is_digit(marker) && ((marker != '+' && marker != '-') || pos + 1 >= param_expr.length() ||
                              !is_digit(param_expr[pos + 1]))) {
        return false;
    }

    std::string var_name = param_expr.substr(0, colon_pos);
    const bool array_join =
        var_name.size() >= 3 && (var_name.compare(var_name.size() - 3, 3, "[@]") == 0 ||
                                 var_name.compare(var_name.size() - 3, 3, "[*]") == 0);
    if (shell && shell->get_shell_option(ShellOption::Nounset) && var_name != "@" &&
        var_name != "*" && var_name != "-" && !array_join && !is_variable_set(var_name)) {
        throw std::runtime_error("parameter expansion error: " + var_name + ": parameter not set");
    }
    std::string var_value = read_variable(var_name);

    int offset_sign = 1;
    if (pos < param_expr.length() && (param_expr[pos] == '+' || param_expr[pos] == '-')) {
        offset_sign = (param_expr[pos] == '-') ? -1 : 1;
        pos++;
    }

    const char* start_ptr = param_expr.c_str() + pos;
    char* endptr_raw = nullptr;
    long offset_value = std::strtol(start_ptr, &endptr_raw, 10);
    const char* endptr = endptr_raw;
    if (start_ptr == endptr) {
        offset_value = 0;
        endptr = start_ptr;
    }
    size_t consumed = static_cast<size_t>(endptr - param_expr.c_str());
    pos = consumed;
    offset_value *= offset_sign;

    while (pos < param_expr.length() && std::isspace(static_cast<unsigned char>(param_expr[pos]))) {
        pos++;
    }

    bool length_specified = false;
    long length_value = 0;
    if (pos < param_expr.length() && param_expr[pos] == ':') {
        length_specified = true;
        pos++;
        while (pos < param_expr.length() &&
               std::isspace(static_cast<unsigned char>(param_expr[pos]))) {
            pos++;
        }

        int length_sign = 1;
        if (pos < param_expr.length() && (param_expr[pos] == '+' || param_expr[pos] == '-')) {
            length_sign = (param_expr[pos] == '-') ? -1 : 1;
            pos++;
        }

        const char* length_ptr = param_expr.c_str() + pos;
        char* length_endptr = nullptr;
        length_value = std::strtol(length_ptr, &length_endptr, 10);
        if (length_ptr == length_endptr) {
            length_value = 0;
        }
        length_value *= length_sign;
    }

    if (offset_value >= 0 && (!length_specified || length_value >= 0)) {
        std::mbstate_t state{};
        size_t byte_offset = 0;
        const auto advance = [&](long count) {
            while (count > 0 && byte_offset < var_value.size()) {
                const std::string_view rest = std::string_view(var_value).substr(byte_offset);
                const size_t run = string_utils::single_byte_run(
                    rest.substr(0, static_cast<size_t>(count)), state);
                byte_offset += run > 0 ? run : string_utils::character_length(rest, state);
                count -= run > 0 ? static_cast<long>(run) : 1;
            }
            return byte_offset;
        };
        const size_t first = advance(offset_value);
        const size_t end = length_specified ? advance(length_value) : var_value.size();
        result = var_value.substr(first, end - first);
        return true;
    }

    const auto offsets = string_utils::character_offsets(var_value);
    const auto value_len = static_cast<long>(offsets.size() - 1);
    const long start = offset_value < 0 ? value_len + offset_value : offset_value;
    if (start < 0 || start > value_len) {
        result.clear();
        return true;
    }

    long end = value_len;
    if (length_specified) {
        end = length_value < 0 ? value_len + length_value
                               : start + std::min(length_value, value_len - start);
        if (end < start) {
            throw ArithmeticError(std::to_string(length_value) + ": substring expression < 0");
        }
    }
    const size_t first_byte = offsets[static_cast<size_t>(start)];
    result = var_value.substr(first_byte, offsets[static_cast<size_t>(end)] - first_byte);
    return true;
}

std::string ParameterExpansionEvaluator::case_convert(const std::string& value,
                                                      const std::string& pattern, CaseChange change,
                                                      bool all_chars) {
    if (value.empty()) {
        return value;
    }

    const std::string effective_pattern = pattern.empty() ? "?" : pattern;
    const auto offsets = string_utils::character_offsets(value);
    std::string result;
    result.reserve(value.size());
    for (size_t i = 0; i + 1 < offsets.size(); ++i) {
        const auto character = value.substr(offsets[i], offsets[i + 1] - offsets[i]);
        const bool selected =
            (all_chars || i == 0) && matches_pattern(character, effective_pattern);
        if (!selected) {
            result += character;
            continue;
        }

        std::mbstate_t input_state{};
        wchar_t wide = 0;
        const size_t consumed =
            std::mbrtowc(&wide, character.data(), character.size(), &input_state);
        if (consumed == static_cast<size_t>(-1) || consumed == static_cast<size_t>(-2) ||
            consumed == 0) {
            for (const unsigned char ch : character) {
                const bool upper = change == CaseChange::Upper ||
                                   (change == CaseChange::Toggle && std::isupper(ch) == 0);
                result += static_cast<char>(upper ? std::toupper(ch) : std::tolower(ch));
            }
            continue;
        }

        const auto wide_character = static_cast<wint_t>(wide);
        const bool upper = change == CaseChange::Upper ||
                           (change == CaseChange::Toggle && std::iswupper(wide_character) == 0);
        const wchar_t converted = static_cast<wchar_t>(upper ? std::towupper(wide_character)
                                                             : std::towlower(wide_character));
        char buffer[MB_LEN_MAX];
        std::mbstate_t output_state{};
        const size_t written = std::wcrtomb(buffer, converted, &output_state);
        if (written == static_cast<size_t>(-1)) {
            result += character;
        } else {
            result.append(buffer, written);
        }
    }
    return result;
}
