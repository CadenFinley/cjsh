/*
  double_bracket_command.cpp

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

#include "double_bracket_command.h"

#include "error_out.h"
#include "interpreter.h"
#include "pattern_matcher.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"
#include "test_expression_utils.h"

#include <regex.h>
#include <cstring>
#include <string>
#include <vector>

namespace {

PatternMatcher g_pattern_matcher;

bool has_pattern_syntax(const std::string& pattern) {
    if (pattern.find('*') != std::string::npos || pattern.find('?') != std::string::npos ||
        pattern.find('[') != std::string::npos) {
        return true;
    }
    return pattern.find("+(") != std::string::npos || pattern.find("@(") != std::string::npos ||
           pattern.find("!(") != std::string::npos || pattern.find("?(") != std::string::npos ||
           pattern.find("*(") != std::string::npos;
}

int evaluate_expression(const std::vector<std::string>& tokens) {
    if (tokens.empty()) {
        print_error({ErrorType::SYNTAX_ERROR, "[[", "conditional expression expected", {}});
        return 2;
    }

    if (tokens.size() == 1) {
        return tokens[0].empty() ? 1 : 0;
    }

    if (tokens.size() == 2) {
        const std::string& op = tokens[0];
        const std::string& arg = tokens[1];

        if (op == "-o") {
            if (arg == "history") {
                return config::interactive_mode && config::history_enabled ? 0 : 1;
            }
            const auto option = parse_shell_option(arg);
            return option && shell && shell->get_shell_option(*option) ? 0 : 1;
        }
        if (op == "-v") {
            if (shell != nullptr && shell->get_interpreter() != nullptr) {
                return shell->get_interpreter()->get_variable_manager().variable_is_set(arg) ? 0
                                                                                             : 1;
            }
            return cjsh_env::shell_variable_is_set(arg) ? 0 : 1;
        }
        if (test_expression_utils::is_unary_operator(op)) {
            return test_expression_utils::evaluate_unary_operator(op, arg) ? 0 : 1;
        } else if (op == "!") {
            return arg.empty() ? 0 : 1;
        }
    }

    if (tokens.size() == 3) {
        if (tokens[0] == "!") {
            std::vector<std::string> sub_tokens(tokens.begin() + 1, tokens.end());
            return evaluate_expression(sub_tokens) == 0 ? 1 : 0;
        }

        const std::string& arg1 = tokens[0];
        const std::string& op = tokens[1];
        const std::string& arg2 = tokens[2];
        const bool nocasematch =
            shell != nullptr && shell->get_shell_option(ShellOption::Nocasematch);

        if (op == "=" || op == "==") {
            const std::string lhs = nocasematch ? string_utils::to_lower_copy(arg1) : arg1;
            const std::string rhs = nocasematch ? string_utils::to_lower_copy(arg2) : arg2;
            if (!has_pattern_syntax(rhs)) {
                return lhs == rhs ? 0 : 1;
            }
            const bool saved_extglob = config::extglob_enabled;
            config::extglob_enabled = true;
            const bool matched = g_pattern_matcher.matches_pattern(lhs, rhs);
            config::extglob_enabled = saved_extglob;
            return matched ? 0 : 1;
        } else if (op == "!=") {
            const std::string lhs = nocasematch ? string_utils::to_lower_copy(arg1) : arg1;
            const std::string rhs = nocasematch ? string_utils::to_lower_copy(arg2) : arg2;
            if (!has_pattern_syntax(rhs)) {
                return lhs != rhs ? 0 : 1;
            }
            const bool saved_extglob = config::extglob_enabled;
            config::extglob_enabled = true;
            const bool matched = g_pattern_matcher.matches_pattern(lhs, rhs);
            config::extglob_enabled = saved_extglob;
            return matched ? 1 : 0;
        } else if (op == "<") {
            return std::strcoll(arg1.c_str(), arg2.c_str()) < 0 ? 0 : 1;
        } else if (op == ">") {
            return std::strcoll(arg1.c_str(), arg2.c_str()) > 0 ? 0 : 1;
        } else if (op == "=~") {
            auto* interpreter = shell ? shell->get_interpreter() : nullptr;
            if (interpreter) {
                (void)interpreter->get_variable_manager().unset_variable("BASH_REMATCH");
            }
            struct RegexGuard {
                regex_t value{};
                bool compiled = false;
                ~RegexGuard() {
                    if (compiled) {
                        regfree(&value);
                    }
                }
            } regex;
            const int regex_flags = REG_EXTENDED | (nocasematch ? REG_ICASE : 0);
            if (regcomp(&regex.value, arg2.c_str(), regex_flags) != 0) {
                if (config::is_bash_mode()) {
                    print_error(
                        {ErrorType::INVALID_ARGUMENT, "[[", "invalid regular expression", {}});
                }
                return 2;
            }
            regex.compiled = true;
            std::vector<regmatch_t> matches(regex.value.re_nsub + 1);
            const int matched =
                regexec(&regex.value, arg1.c_str(), matches.size(), matches.data(), 0);
            if (matched == 0 && interpreter) {
                std::vector<std::string> captures;
                captures.reserve(matches.size());
                for (const auto& match : matches) {
                    captures.push_back(
                        match.rm_so < 0
                            ? std::string()
                            : arg1.substr(static_cast<size_t>(match.rm_so),
                                          static_cast<size_t>(match.rm_eo - match.rm_so)));
                }
                (void)interpreter->get_variable_manager().set_indexed_array_elements(
                    "BASH_REMATCH", captures, true);
            }
            return matched == 0 ? 0 : 1;
        }

        if (auto file_result = test_expression_utils::evaluate_file_comparison(arg1, op, arg2)) {
            return *file_result ? 0 : 1;
        }
        auto numeric_result = test_expression_utils::evaluate_numeric_comparison(arg1, op, arg2);
        if (numeric_result.has_value()) {
            return *numeric_result ? 0 : 1;
        }
    }

    if (tokens.size() == 4 && tokens[0] == "!") {
        std::vector<std::string> sub_tokens(tokens.begin() + 1, tokens.end());
        return evaluate_expression(sub_tokens) == 0 ? 1 : 0;
    }

    return 1;
}

bool is_binary_op(const std::string& op) {
    return op == "=" || op == "==" || op == "!=" || op == "<" || op == ">" || op == "=~" ||
           op == "-eq" || op == "-ne" || op == "-lt" || op == "-le" || op == "-gt" || op == "-ge" ||
           op == "-ef" || op == "-nt" || op == "-ot";
}

}  // namespace

int double_bracket_predicate(const std::vector<std::string>& tokens) {
    if ((tokens.size() == 1 && is_binary_op(tokens[0])) ||
        (tokens.size() == 2 && is_binary_op(tokens[1]))) {
        print_error({ErrorType::SYNTAX_ERROR, "[[", "missing operand", {}});
        return 2;
    }

    return evaluate_expression(tokens);
}
