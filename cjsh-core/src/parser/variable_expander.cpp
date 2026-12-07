/*
  variable_expander.cpp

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

#include "variable_expander.h"

#include <cctype>
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "exec.h"
#include "flags.h"
#include "interpreter.h"
#include "parameter_utils.h"
#include "parser.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

namespace {

std::string trim_command_output(std::string value) {
    return string_utils::trim_trailing_line_endings_copy(std::move(value));
}

}  // namespace

PromptLiterals::PromptLiterals(std::string_view source) {
    while (source.find(prefix_) != std::string_view::npos) {
        prefix_.append(prefix_.size(), '_');
    }
}

void PromptLiterals::append(std::string& source, std::string value) {
    source += prefix_ + std::to_string(values_.size()) + '\x1e';
    values_.push_back(std::move(value));
}

bool PromptLiterals::contains(std::string_view source) const {
    return source.find(prefix_) != std::string_view::npos;
}

const std::string* PromptLiterals::consume(std::string_view source, size_t& offset) const {
    if (source.compare(offset, prefix_.size(), prefix_) != 0) {
        return nullptr;
    }
    size_t index = 0;
    const char* end = source.data() + source.size();
    const auto parsed = std::from_chars(source.data() + offset + prefix_.size(), end, index);
    if (parsed.ec != std::errc{} || parsed.ptr == end || *parsed.ptr != '\x1e' ||
        index >= values_.size()) {
        return nullptr;
    }
    offset = static_cast<size_t>(parsed.ptr - source.data());
    return &values_[index];
}

std::string PromptLiterals::render(std::string_view source, bool arithmetic) const {
    std::string result;
    for (size_t i = 0; i < source.size(); ++i) {
        if (const auto* value = consume(source, i)) {
            if (arithmetic) {
                // Accept only whole integers so path bytes cannot introduce operators.
                long long number = 0;
                const auto end = value->data() + value->size();
                const auto parsed = std::from_chars(value->data(), end, number);
                result +=
                    parsed.ec == std::errc{} && parsed.ptr == end ? std::to_string(number) : "0";
            } else {
                result += *value;
            }
        } else {
            result += source[i];
        }
    }
    return result;
}

VariableExpander::VariableExpander(Shell* shell,
                                   const std::unordered_map<std::string, std::string>& env_vars)
    : shell(shell), env_vars(env_vars) {
}

std::string VariableExpander::get_variable_value(const std::string& var_name) {
    if ((shell != nullptr) && (shell->get_interpreter() != nullptr)) {
        std::string result = shell->get_interpreter()->get_variable_value(var_name);
        return result;
    }

    return cjsh_env::get_shell_variable_value(var_name);
}

std::string VariableExpander::get_exported_variable_value(const std::string& var_name) {
    if (parameter_utils::is_named_special_parameter_name(var_name) &&
        ((shell != nullptr) && (shell->get_interpreter() != nullptr))) {
        return shell->get_interpreter()->get_variable_value(var_name);
    }

    if ((var_name.length() == 1 && (isdigit(var_name[0]) != 0)) &&
        ((shell != nullptr) && (shell->get_interpreter() != nullptr))) {
        return shell->get_interpreter()->get_variable_value(var_name);
    }

    return cjsh_env::get_shell_variable_value(var_name);
}

std::string VariableExpander::resolve_parameter_value(const std::string& var_name) {
    if (var_name.empty()) {
        return "";
    }

    std::string special_value = parameter_utils::get_special_parameter_value(var_name, shell);
    if (!special_value.empty() || var_name == "-" ||
        parameter_utils::is_named_special_parameter_name(var_name)) {
        return special_value;
    }

    if (!var_name.empty() && (std::isdigit(static_cast<unsigned char>(var_name[0])) != 0) &&
        var_name.length() == 1) {
        std::string value = get_variable_value(var_name);
        if (!value.empty()) {
            return value;
        }

        auto params = flags::get_positional_parameters();
        int param_num = var_name[0] - '0';
        if (param_num > 0) {
            size_t param_index = static_cast<size_t>(param_num - 1);
            if (param_index < params.size()) {
                return params[param_index];
            }
        }

        auto it = env_vars.find(var_name);
        if (it != env_vars.end()) {
            return it->second;
        }
        if (config::is_posix_mode() && shell && shell->get_shell_option(ShellOption::Nounset)) {
            throw std::runtime_error(var_name + ": parameter not set");
        }
        return "";
    }

    std::string value = get_variable_value(var_name);
    if (value.empty()) {
        bool is_set_in_interpreter = false;
        if ((shell != nullptr) && (shell->get_interpreter() != nullptr)) {
            is_set_in_interpreter =
                shell->get_interpreter()->get_variable_manager().variable_is_set(var_name);
        }

        if (is_set_in_interpreter) {
            return value;
        }
        auto it = env_vars.find(var_name);
        if (it != env_vars.end()) {
            value = it->second;
        } else if (shell != nullptr && shell->get_shell_option(ShellOption::Nounset)) {
            std::string error_msg = var_name + ": parameter not set";
            throw std::runtime_error(error_msg);
        }
    }
    return value;
}

void VariableExpander::expand_env_vars(std::string& arg, const PromptLiterals* literals,
                                       bool pattern) {
    if (!literals && arg.find('$') == std::string::npos) {
        return;
    }
    std::string result;

    result.reserve(arg.length() * 2);
    bool in_var = false;
    std::string var_name;
    var_name.reserve(64);

    for (size_t i = 0; i < arg.length(); ++i) {
        if (literals) {
            if (const auto* literal = literals->consume(arg, i)) {
                if (in_var) {
                    result += resolve_parameter_value(var_name);
                    in_var = false;
                }
                for (const char ch : *literal) {
                    if (pattern &&
                        std::string_view("/*?[]\\\"'+@!()|").find(ch) != std::string_view::npos) {
                        result += '\\';
                    }
                    result += ch;
                }
                continue;
            }
        }
        const size_t before = result.size();
        if (try_append_arithmetic_expansion(
                arg, i, result,
                [&](std::string& expr) {
                    if (literals && literals->contains(expr)) {
                        expr = literals->render(expr, true);
                    }
                    expand_env_vars(expr);
                },
                false)) {
            // Invalid arithmetic returns template text. Restore its literal parts once.
            const auto appended = std::string_view(result).substr(before);
            if (literals && literals->contains(appended)) {
                result.replace(before, appended.size(), literals->render(appended, false));
            }
            continue;
        }

        if (arg[i] == '$' && i > 0 && arg[i - 1] == '\\') {
            if (!result.empty() && result.back() == '\\') {
                result.pop_back();
            }
            result += '$';
            continue;
        }

        if (arg[i] == '$' && i + 1 < arg.length() && arg[i + 1] == '{') {
            size_t start = i + 2;
            size_t end = 0;
            if (parser_find_matching_parameter_expansion_end(arg, i + 1, end)) {
                std::string param_expr = arg.substr(start, end - start);
                std::string value;

                const bool has_literals = literals && literals->contains(param_expr);
                if (!has_literals && !config::is_posix_mode() &&
                    (param_expr.find(':') != std::string::npos ||
                     param_expr.find('-') != std::string::npos)) {
                    value = expand_parameter_with_default(
                        param_expr,
                        [this](const std::string& name) { return get_variable_value(name); },
                        [this, literals, pattern](std::string& val) {
                            expand_env_vars(val, literals, pattern);
                        });
                } else {
                    if ((shell != nullptr) && (shell->get_interpreter() != nullptr)) {
                        try {
                            auto* interpreter = shell->get_interpreter();
                            if (has_literals) {
                                auto expand = [&](std::string word, bool as_pattern) {
                                    expand_env_vars(word, literals, as_pattern);
                                    return word;
                                };
                                value = interpreter->expand_parameter_expression(
                                    param_expr, false,
                                    [&](const std::string& word) { return expand(word, pattern); },
                                    1, [&](const std::string& word) { return expand(word, true); });
                            } else {
                                value = interpreter->expand_parameter_expression(param_expr);
                            }
                        } catch (...) {
                            if (config::is_posix_mode()) {
                                throw;
                            }
                            value = get_variable_value(param_expr);
                        }
                    } else {
                        value = get_variable_value(param_expr);
                    }
                }

                result += value;
                i = end;
                continue;
            }
        }

        if (in_var) {
            if (!var_name.empty() &&
                ((std::isdigit(static_cast<unsigned char>(var_name.front())) != 0) ||
                 parameter_utils::is_special_parameter_char(var_name.front()) || var_name == "-")) {
                in_var = false;
                result += resolve_parameter_value(var_name);
                --i;
                continue;
            }

            if (is_valid_identifier_char(arg[i]) ||
                (var_name.empty() &&
                 (parameter_utils::is_special_parameter_char(arg[i]) || arg[i] == '-'))) {
                var_name += arg[i];
            } else {
                in_var = false;
                std::string value = resolve_parameter_value(var_name);
                result += value;

                if (arg[i] != '$') {
                    result += arg[i];
                } else {
                    i--;
                }
            }
        } else if (arg[i] == '$' && (i + 1 < arg.length()) &&
                   (is_valid_identifier_start(arg[i + 1]) ||
                    (std::isdigit(static_cast<unsigned char>(arg[i + 1])) != 0) ||
                    parameter_utils::is_special_parameter_char(arg[i + 1]) || arg[i + 1] == '-')) {
            in_var = true;
            var_name.clear();
            continue;
        } else {
            result += arg[i];
        }
    }

    if (in_var) {
        result += resolve_parameter_value(var_name);
    }

    arg = result;
}

void VariableExpander::expand_exported_env_vars_only(std::string& arg) {
    std::string result;
    result.reserve(arg.length() + arg.length() / 2);
    bool in_var = false;
    std::string var_name;
    var_name.reserve(64);

    for (size_t i = 0; i < arg.length(); ++i) {
        if (try_append_arithmetic_expansion(
                arg, i, result, [this](std::string& s) { expand_exported_env_vars_only(s); },
                true)) {
            continue;
        }

        if (arg[i] == '$' && !in_var) {
            in_var = true;
            var_name.clear();
        } else if (in_var) {
            if (!var_name.empty() &&
                ((std::isdigit(static_cast<unsigned char>(var_name.front())) != 0) ||
                 parameter_utils::is_special_parameter_char(var_name.front()) || var_name == "-")) {
                result += get_exported_variable_value(var_name);
                in_var = false;
                var_name.clear();
                --i;
                continue;
            }

            if (arg[i] == '{') {
                size_t brace_start = i + 1;
                size_t brace_end = brace_start;
                int brace_depth = 1;

                while (brace_end < arg.length() && brace_depth > 0) {
                    if (arg[brace_end] == '{') {
                        brace_depth++;
                    } else if (arg[brace_end] == '}') {
                        brace_depth--;
                    }
                    if (brace_depth > 0) {
                        brace_end++;
                    }
                }

                if (brace_depth == 0) {
                    std::string param_expr = arg.substr(brace_start, brace_end - brace_start);
                    std::string value;

                    if (param_expr.find(":-") != std::string::npos ||
                        param_expr.find(":=") != std::string::npos) {
                        value = expand_parameter_with_default(
                            param_expr,
                            [this](const std::string& name) {
                                return get_exported_variable_value(name);
                            },
                            [this](std::string& val) { expand_exported_env_vars_only(val); });
                    } else {
                        value = get_exported_variable_value(param_expr);
                    }

                    result += value;
                    i = brace_end;
                    in_var = false;
                } else {
                    result += arg[i];
                }
            } else if ((std::isalnum(arg[i]) != 0) || arg[i] == '_' || arg[i] == '?' ||
                       arg[i] == '$' || arg[i] == '#' || arg[i] == '*' || arg[i] == '@' ||
                       arg[i] == '!' || arg[i] == '-' || (std::isdigit(arg[i]) != 0)) {
                var_name += arg[i];
            } else {
                std::string value = get_exported_variable_value(var_name);
                result += value;

                if (arg[i] != '$' &&
                    (arg[i] != ':' || i + 1 >= arg.length() || arg[i + 1] != '-') &&
                    arg[i] != '-') {
                    result += arg[i];
                } else if (arg[i] == '$') {
                    i--;
                }
                in_var = false;
                var_name.clear();
            }
        } else {
            result += arg[i];
        }
    }

    if (in_var) {
        std::string value = get_exported_variable_value(var_name);
        result += value;
    }

    arg = result;
}

bool VariableExpander::try_append_arithmetic_expansion(
    const std::string& arg, size_t& i, std::string& result,
    const std::function<void(std::string&)>& expand_func, bool default_zero_on_empty) {
    auto [handled, arith_result] =
        try_expand_arithmetic_expression(arg, i, expand_func, [this](const std::string& s) {
            if (shell != nullptr) {
                if (auto* interpreter = shell->get_interpreter()) {
                    return interpreter->evaluate_arithmetic_expression(s);
                }
                if (auto* parser = shell->get_parser()) {
                    return parser->evaluate_arithmetic(s);
                }
            }
            return 0LL;
        });

    if (!handled) {
        return false;
    }

    if (default_zero_on_empty && arith_result.empty()) {
        result += '0';
    } else {
        result += arith_result;
    }
    return true;
}

void VariableExpander::expand_command_paths_with_home(Command& cmd, const std::string& home) {
    (void)home;
    std::string cwd;
    std::string previous_directory;
    bool directories_resolved = false;

    auto expand_path = [&](std::string& path) {
        if (path.empty() || path.front() != '~') {
            return;
        }

        if (!directories_resolved) {
            cwd = cjsh_filesystem::safe_current_directory();
            previous_directory =
                (shell != nullptr) ? shell->get_previous_directory() : std::string{};
            directories_resolved = true;
        }
        std::filesystem::path expanded =
            cjsh_filesystem::expand_shell_path_token(path, cwd, previous_directory);
        if (!expanded.empty()) {
            path = expanded.string();
        }
    };

    for (auto& redirection : cmd.redirection_order) {
        expand_path(redirection.value);
    }
}

void VariableExpander::expand_command_redirection_paths(Command& cmd) {
    auto expand_vars_in_path = [this](std::string& path) {
        if (!path.empty()) {
            expand_env_vars(path);
        }
    };

    for (auto& redirection : cmd.redirection_order) {
        expand_vars_in_path(redirection.value);
    }
}

bool VariableExpander::get_use_exported_vars_only() const {
    return use_exported_vars_only;
}
