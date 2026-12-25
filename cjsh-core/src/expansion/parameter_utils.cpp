/*
  parameter_utils.cpp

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

#include "parameter_utils.h"

#include <sys/types.h>
#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <utility>

#include "flags.h"
#include "job_control.h"
#include "pipeline_status_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

namespace parameter_utils {

bool is_special_parameter_char(char c) {
    return c == '?' || c == '$' || c == '#' || c == '*' || c == '@' || c == '!';
}

bool is_special_parameter_name(const std::string& name) {
    if (name.size() != 1) {
        return false;
    }

    const unsigned char c = static_cast<unsigned char>(name[0]);
    return (std::isdigit(c) != 0) || is_special_parameter_char(name[0]);
}

bool is_named_special_parameter_name(const std::string& name) {
    return name.size() == 1 && (is_special_parameter_char(name[0]) || name[0] == '-');
}

bool is_special_parameter_reference(const std::string& name) {
    if (name.size() != 2 || name[0] != '$') {
        return false;
    }

    return is_special_parameter_name(name.substr(1, 1));
}

namespace {

std::string join_positional_parameters() {
    const auto& params = flags::get_positional_parameters();
    if (params.empty()) {
        return "";
    }

    const std::string ifs = cjsh_env::get_ifs_delimiters();
    const auto separator = string_utils::first_character(ifs);

    size_t total_length = 0;
    for (const auto& param : params) {
        total_length += param.size();
    }
    if (params.size() > 1) {
        total_length += separator.size() * (params.size() - 1);
    }

    std::string joined;
    joined.reserve(total_length);

    for (size_t i = 0; i < params.size(); ++i) {
        if (i > 0) {
            joined += separator;
        }
        joined += params[i];
    }
    return joined;
}

std::string get_last_background_pid_string() {
    pid_t last_pid = JobManager::instance().get_last_background_pid();
    if (last_pid > 0) {
        return std::to_string(last_pid);
    }
    return "";
}

}  // namespace

std::string get_special_parameter_value(const std::string& var_name, const Shell* owner) {
    if (owner == nullptr) {
        owner = shell.get();
    }
    if (var_name == "-") {
        std::string flags;
        auto append_flag = [&](char flag, bool enabled) {
            if (enabled && flags.find(flag) == std::string::npos) {
                flags.push_back(flag);
            }
        };

        append_flag(
            'h', owner ? owner->get_shell_option(ShellOption::Hashall) : !config::is_posix_mode());
        append_flag('B', owner ? owner->get_shell_option(ShellOption::BraceExpand)
                               : !config::is_posix_mode());

        if (owner != nullptr) {
            append_flag('i', owner->get_interactive_mode());
            append_flag('m', owner->get_shell_option(ShellOption::Monitor));
            for (const auto& descriptor : get_shell_option_descriptors()) {
                if (descriptor.short_flag == 0) {
                    continue;
                }
                append_flag(descriptor.short_flag, owner->get_shell_option(descriptor.option));
            }
        }
        // The order of Bash: lowercase flags, uppercase flags, and the source of the input.
        std::sort(flags.begin(), flags.end(), [](unsigned char left, unsigned char right) {
            return std::make_pair(std::isupper(left) != 0, left) <
                   std::make_pair(std::isupper(right) != 0, right);
        });
        append_flag('c', !config::is_posix_mode() && config::execute_command);
        append_flag('s', config::commands_from_stdin);
        return flags;
    }
    if (var_name == "?") {
        return std::to_string(pipeline_status_utils::last_status());
    }
    if (var_name == "$") {
        return std::to_string(owner != nullptr ? owner->get_shell_pid() : getpid());
    }
    if (var_name == "#") {
        return std::to_string(flags::get_positional_parameter_count());
    }
    if (var_name == "*" || var_name == "@") {
        return join_positional_parameters();
    }
    if (var_name == "!") {
        return get_last_background_pid_string();
    }
    return "";
}

}  // namespace parameter_utils
