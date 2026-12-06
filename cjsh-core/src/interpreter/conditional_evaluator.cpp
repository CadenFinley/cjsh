/*
  conditional_evaluator.cpp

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

#include "conditional_evaluator.h"

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "interpreter_utils.h"
#include "parser_utils.h"
#include "shell_env.h"

using shell_script_interpreter::detail::control_flow_pending;
using shell_script_interpreter::detail::trim;

namespace conditional_evaluator {
namespace {

bool handle_quote_char(char c, bool& in_quotes, char& quote_char, std::string* output) {
    if (!in_quotes) {
        if (c == '"' || c == '\'' || c == '`') {
            in_quotes = true;
            quote_char = c;
            if (output) {
                output->push_back(c);
            }
            return true;
        }
        return false;
    }
    if (c == quote_char) {
        in_quotes = false;
        quote_char = '\0';
    }
    if (output) {
        output->push_back(c);
    }
    return true;
}

void update_group_depths(const std::string& text, size_t position, int& bracket_depth,
                         int& paren_depth, int& brace_depth, int& parameter_brace_depth) {
    const char c = text[position];
    if (c == '[') {
        ++bracket_depth;
    } else if (c == ']') {
        --bracket_depth;
    } else if (c == '(') {
        ++paren_depth;
    } else if (c == ')') {
        --paren_depth;
    } else if (c == '{') {
        const bool starts_parameter_expansion =
            position > 0 && text[position - 1] == '$' && !is_char_escaped(text, position - 1);
        if (parameter_brace_depth > 0 || starts_parameter_expansion) {
            ++parameter_brace_depth;
        } else if (parser_is_command_group_brace(text, position)) {
            ++brace_depth;
        }
    } else if (c == '}') {
        if (parameter_brace_depth > 0) {
            --parameter_brace_depth;
        } else if (brace_depth > 0 && parser_is_command_group_brace(text, position)) {
            --brace_depth;
        }
    }
}

bool is_arithmetic_command_form_condition(const std::string& condition) {
    bool negate_status = false;
    std::string expression;
    return parser_parse_arithmetic_command_form(condition, negate_status, expression);
}

std::string simplify_parentheses_in_condition(
    const std::string& condition, const std::function<int(const std::string&)>& evaluator) {
    std::string result = condition;

    while (true) {
        size_t start = std::string::npos;
        size_t end = std::string::npos;
        int depth = 0;
        bool in_quotes = false;
        char quote_char = '\0';
        bool escaped = false;

        for (size_t i = 0; i < result.length(); ++i) {
            char c = result[i];

            if (escaped) {
                escaped = false;
                continue;
            }

            if (c == '\\') {
                escaped = true;
                continue;
            }

            if (!in_quotes) {
                if (c == '$' && i + 1 < result.length() && result[i + 1] == '(') {
                    size_t j = i + 1;
                    int nested = 0;
                    bool sub_in_quotes = false;
                    char sub_quote = '\0';
                    bool sub_escaped = false;

                    for (; j < result.length(); ++j) {
                        char sc = result[j];

                        if (sub_escaped) {
                            sub_escaped = false;
                            continue;
                        }

                        if (sc == '\\') {
                            sub_escaped = true;
                            continue;
                        }

                        if (!sub_in_quotes) {
                            if (sc == '"' || sc == '\'' || sc == '`') {
                                sub_in_quotes = true;
                                sub_quote = sc;
                                continue;
                            }
                            if (sc == '(') {
                                nested++;
                                continue;
                            }
                            if (sc == ')') {
                                if (nested == 0) {
                                    i = j;
                                    break;
                                }
                                nested--;
                                continue;
                            }
                        } else {
                            if (sc == sub_quote) {
                                sub_in_quotes = false;
                                sub_quote = '\0';
                            }
                            continue;
                        }
                    }

                    if (j == result.length()) {
                        break;
                    }

                    continue;
                }

                if (c == '"' || c == '\'' || c == '`') {
                    in_quotes = true;
                    quote_char = c;
                    continue;
                }
                if (c == '(') {
                    if (depth == 0) {
                        start = i;
                    }
                    depth++;
                } else if ((c == ')') && (depth > 0)) {
                    depth--;
                    if (depth == 0 && start != std::string::npos) {
                        end = i;
                        break;
                    }
                }

            } else {
                if (c == quote_char) {
                    in_quotes = false;
                    quote_char = '\0';
                }
            }
        }

        if (start == std::string::npos || end == std::string::npos) {
            break;
        }

        std::string inner = result.substr(start + 1, end - start - 1);
        int inner_result = evaluator(inner);
        std::string replacement = (inner_result == 0) ? "true" : "false";

        std::string temp = result.substr(0, start);
        (void)temp.append(replacement);
        (void)temp.append(result.substr(end + 1));
        result = std::move(temp);
    }

    return result;
}


}  // namespace

int evaluate_logical_condition(const std::string& condition,
                               const std::function<int(const std::string&)>& executor) {
    // condition evaluator used by if and elif headers
    std::string cond = trim(condition);
    if (cond.empty()) {
        return 1;
    }

    if (is_arithmetic_command_form_condition(cond)) {
        return executor(cond);
    }

    std::function<int(const std::string&)> self_eval = [&](const std::string& inner) -> int {
        return evaluate_logical_condition(inner, executor);
    };

    if (!parser_contains_arithmetic_command_form(cond)) {
        cond = simplify_parentheses_in_condition(cond, self_eval);
    }

    bool has_logical_ops = false;
    bool in_quotes = false;
    char quote_char = '\0';
    bool escaped = false;
    int bracket_depth = 0;
    int paren_depth = 0;
    int brace_depth = 0;
    int parameter_brace_depth = 0;

    for (size_t i = 0; i + 1 < cond.length(); ++i) {
        char c = cond[i];

        if (escaped) {
            escaped = false;
            continue;
        }

        if (c == '\\') {
            escaped = true;
            continue;
        }

        if (handle_quote_char(c, in_quotes, quote_char, nullptr)) {
            continue;
        }
        update_group_depths(cond, i, bracket_depth, paren_depth, brace_depth,
                            parameter_brace_depth);

        if ((!in_quotes && bracket_depth == 0 && paren_depth == 0 && brace_depth == 0 &&
             parameter_brace_depth == 0) &&
            ((cond[i] == '&' && cond[i + 1] == '&') || (cond[i] == '|' && cond[i + 1] == '|'))) {
            has_logical_ops = true;
            break;
        }
    }

    if (!has_logical_ops) {
        // simple condition with no top-level && or ||
        return executor(cond);
    }

    // split top-level && and || segments while preserving quoted and nested group content
    std::vector<std::pair<std::string, std::string>> parts;
    std::string current_part;
    in_quotes = false;
    quote_char = '\0';
    escaped = false;
    bracket_depth = 0;
    paren_depth = 0;
    brace_depth = 0;
    parameter_brace_depth = 0;

    for (size_t i = 0; i < cond.length(); ++i) {
        char c = cond[i];

        if (escaped) {
            current_part += c;
            escaped = false;
            continue;
        }

        if (c == '\\') {
            escaped = true;
            current_part += c;
            continue;
        }

        if (handle_quote_char(c, in_quotes, quote_char, &current_part)) {
            continue;
        }
        update_group_depths(cond, i, bracket_depth, paren_depth, brace_depth,
                            parameter_brace_depth);

        if (!in_quotes && bracket_depth == 0 && paren_depth == 0 && brace_depth == 0 &&
            parameter_brace_depth == 0 && i + 1 < cond.length()) {
            if (cond[i] == '&' && cond[i + 1] == '&') {
                parts.push_back({trim(current_part), "&&"});
                current_part.clear();
                ++i;
                continue;
            }
            if (cond[i] == '|' && cond[i + 1] == '|') {
                parts.push_back({trim(current_part), "||"});
                current_part.clear();
                ++i;
                continue;
            }
        }

        current_part += c;
    }

    if (!current_part.empty()) {
        parts.push_back({trim(current_part), ""});
    }

    if (parts.empty()) {
        return 1;
    }

    int result = executor(parts[0].first);

    // apply shell short-circuit semantics between condition segments
    for (size_t i = 1; i < parts.size(); ++i) {
        if (control_flow_pending() || cjsh_env::exit_requested()) {
            break;
        }
        const std::string& op = parts[i - 1].second;
        const std::string& cond_part = parts[i].first;

        if (op == "&&") {
            if (result != 0) {
                break;
            }
        } else if ((op == "||") && (result == 0)) {
            break;
        }

        result = executor(cond_part);
    }

    return result;
}


}  // namespace conditional_evaluator
