/*
  set_command.cpp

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

#include "set_command.h"

#include "builtin_help.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "error_out.h"
#include "flags.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

namespace {

constexpr size_t kOptionNamePadding = 15;

// set checks every option first and applies the changes only when all are valid.
using OptionChanges = std::vector<std::function<void()>>;

std::string pad_option_name(const std::string& name) {
    if (name.size() >= kOptionNamePadding) {
        return name;
    }
    std::string padded = name;
    (void)padded.append(kOptionNamePadding - name.size(), ' ');
    return padded;
}

void print_option_status(Shell* shell, bool reusable = false) {
    std::map<std::string_view, bool> options{{"posix", config::is_posix_mode()}};
    for (const auto& opt : get_shell_option_descriptors()) {
        if (opt.shopt || (config::is_posix_mode() && (opt.option == ShellOption::BraceExpand ||
                                                      opt.option == ShellOption::HistExpand ||
                                                      opt.option == ShellOption::Errtrace))) {
            continue;
        }
        options.emplace(opt.name, shell->get_shell_option(opt.option));
    }
    for (const auto& [name, enabled] : options) {
        if (reusable) {
            std::cout << "set " << (enabled ? "-o " : "+o ") << name << '\n';
        } else {
            std::cout << pad_option_name(std::string(name)) << '\t' << (enabled ? "on" : "off")
                      << '\n';
        }
    }
    if (config::shell_dialect() == config::ShellDialect::Cjsh) {
        if (reusable) {
            std::cout << "set -o errexit_severity=" << shell->get_errexit_severity() << '\n';
        } else {
            std::cout << pad_option_name("errexit_severity") << '\t'
                      << shell->get_errexit_severity() << '\n';
        }
    }
}

bool add_short_flag(char flag, bool enable, Shell* shell, OptionChanges& changes) {
    auto option = parse_shell_option_short(flag);
    if (!option.has_value()) {
        return false;
    }
    if (config::is_posix_mode() &&
        (*option == ShellOption::BraceExpand || *option == ShellOption::HistExpand ||
         *option == ShellOption::Errtrace)) {
        return false;
    }

    changes.emplace_back([shell, option, enable] { shell->set_shell_option(*option, enable); });
    return true;
}

std::string normalize_option_key(std::string key) {
    if (key.empty()) {
        return key;
    }

    size_t first_non_dash = key.find_first_not_of('-');
    if (first_non_dash == std::string::npos) {
        key.clear();
    } else if (first_non_dash > 0) {
        (void)key.erase(0, first_non_dash);
    }

    key = string_utils::to_lower_copy(key);
    std::replace(key.begin(), key.end(), '-', '_');
    return key;
}

bool handle_named_option(const std::string& raw_option, bool enable, Shell* shell,
                         OptionChanges& changes) {
    size_t eq_pos = raw_option.find('=');
    std::string option_key =
        (eq_pos == std::string::npos) ? raw_option : raw_option.substr(0, eq_pos);
    std::string option_value = (eq_pos == std::string::npos || eq_pos + 1 >= raw_option.size())
                                   ? ""
                                   : raw_option.substr(eq_pos + 1);

    std::string normalized_key = normalize_option_key(option_key);
    if (normalized_key.empty()) {
        return false;
    }

    if (normalized_key == "errexit_severity") {
        changes.emplace_back([shell, option_value] { shell->set_errexit_severity(option_value); });
        return true;
    }

    if (eq_pos != std::string::npos) {
        return false;
    }

    if (normalized_key == "posix") {
        changes.emplace_back([enable] { config::set_posix_mode(enable); });
        return true;
    }

    auto option = parse_shell_option(normalized_key);
    if (option.has_value()) {
        changes.emplace_back([shell, option, enable] { shell->set_shell_option(*option, enable); });
        return true;
    }

    return false;
}

bool handle_long_errexit_severity(const std::vector<std::string>& args, size_t& index, Shell* shell,
                                  OptionChanges& changes) {
    const std::string& arg = args[index];
    const std::string hyphenated_prefix = "--errexit-severity";
    const std::string underscored_prefix = "--errexit_severity";

    auto matches_prefix = [&](const std::string& prefix) {
        if (arg.rfind(prefix, 0) != 0) {
            return false;
        }

        std::string value;
        if (arg.size() > prefix.size() && arg[prefix.size()] == '=') {
            value = arg.substr(prefix.size() + 1);
        } else if (arg.size() == prefix.size()) {
            if (index + 1 < args.size()) {
                value = args[++index];
            } else {
                value.clear();
            }
        } else {
            return false;
        }

        changes.emplace_back([shell, value] { shell->set_errexit_severity(value); });
        return true;
    };

    return matches_prefix(hyphenated_prefix) || matches_prefix(underscored_prefix);
}

int report_invalid_option(const std::string& context) {
    print_error({ErrorType::INVALID_ARGUMENT, "set", "option '" + context + "' not supported", {}});
    // An invalid option is a usage error in Bash and dash. Native mode keeps status 1.
    return config::is_bash_mode() || config::is_posix_mode() ? 2 : 1;
}

bool option_is_non_posix(ShellOption option) {
    return option == ShellOption::BraceExpand || option == ShellOption::HistExpand ||
           option == ShellOption::Errtrace;
}

}  // namespace

int set_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: set [-+abBCEefhHmnuvx] [-+o [option]] [--|-] [ARG ...]",
                   "Set or unset shell options and positional parameters.",
                   "",
                   "Options:",
                   "  -a              Auto-export modified variables (allexport)",
                   "  -b              Report background job status immediately (notify)",
                   "  -B              Enable brace expansion (braceexpand)",
                   "  -C              Prevent file overwriting (noclobber)",
                   "  -E              Inherit the ERR trap in functions and subshells (errtrace)",
                   "  -e              Exit on error (errexit)",
                   "  -f              Disable pathname expansion (noglob)",
                   "  -h              Cache command locations during lookup (hashall)",
                   "  -H              Enable ! style history expansion (histexpand)",
                   "  -m              Enable job-control monitor mode (monitor)",
                   "  -n              Read commands without executing them (noexec)",
                   "  -u              Treat unset variables as errors (nounset)",
                   "  -v              Print shell input lines as they are read (verbose)",
                   "  -x              Print commands before execution (xtrace)",
                   "  -o [option]     Enable option by name (or list current settings)",
                   "  +o [option]     Disable option by name (or print reusable commands)",
                   "                  Named options include pipefail, ignoreeof, nolog, vi, emacs",
                   "                  Use shopt for globstar, huponexit, extglob, and glob options",
                   "  +<option>       Disable the specified short option",
                   "  -               Disable -x and -v, then set positional parameters if given",
                   "  --              End options, then set positional parameters $1, $2, ...",
                   "",
                   "With no arguments, print all shell variables in reusable format.",
                   "",
                   "Special options:",
                   "  --errexit-severity=LEVEL  Set errexit sensitivity level"})) {
        return 0;
    }
    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, "set", "shell not initialized properly", {}});
        return 1;
    }

    if (args.size() == 1) {
        auto& manager = shell->get_interpreter()->get_variable_manager();
        auto names = manager.get_variable_names();
        std::sort(names.begin(), names.end());
        for (const auto& name : names) {
            if (!cjsh_env::is_valid_env_name(name)) {
                continue;
            }
            if (manager.is_nameref(name)) {
                // The list shows the name that a reference holds, as in Bash.
                if (const std::string target = manager.get_nameref_target(name); !target.empty()) {
                    std::cout << name << '=' << cjsh_env::quote_reusable_value(target) << '\n';
                }
                continue;
            }
            if (!config::is_posix_mode() &&
                (manager.is_indexed_array(name) || manager.is_associative_array(name))) {
                std::cout << name << '='
                          << cjsh_env::format_array_assignment(manager.get_array_entries(name),
                                                               manager.is_associative_array(name))
                          << '\n';
                continue;
            }
            if (!manager.variable_is_set(name)) {
                continue;
            }
            const std::string value = manager.get_variable_value(name);
            std::cout << name << '=';
            if (config::is_posix_mode()) {
                std::cout << cjsh_env::quote_shell_value(value);
            } else if (!value.empty()) {
                std::cout << cjsh_env::quote_reusable_value(value);
            }
            std::cout << '\n';
        }
        if (config::is_bash_mode()) {
            auto functions = shell->get_interpreter()->get_function_names();
            std::sort(functions.begin(), functions.end());
            for (const auto& name : functions) {
                std::cout << shell->get_interpreter()->get_function_definition_text(name).value_or(
                                 name)
                          << '\n';
            }
        }
        return 0;
    }

    bool parsing_options = true;
    bool positional_specified = false;
    std::vector<std::string> positional_params;
    positional_params.reserve(args.size());
    OptionChanges changes;
    auto apply_changes = [&changes] {
        for (const auto& change : changes) {
            change();
        }
    };

    // check the option name of -o or +o. returns 0 when it is valid, else the error status.
    auto handle_o = [&](const std::string& option_name, const std::string& context,
                        bool enable_option, size_t& i) -> int {
        if (option_name.empty()) {
            return report_invalid_option(context);
        }

        std::string normalized_key = normalize_option_key(option_name);
        bool inline_value = option_name.find('=') != std::string::npos;

        if (config::is_bash_mode() && normalized_key.rfind("errexit_severity", 0) == 0) {
            return report_invalid_option(option_name);
        }
        if (config::is_posix_mode()) {
            if (normalized_key.rfind("errexit_severity", 0) == 0) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "set",
                             "errexit severity is disabled in POSIX mode",
                             {}});
                return 2;
            }
            auto requested_option = parse_shell_option(normalized_key);
            if (requested_option.has_value() && option_is_non_posix(*requested_option)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "set",
                             "option '" + option_name + "' is not available in POSIX mode",
                             {"Use POSIX options only or run without --posix"}});
                return 1;
            }
        }

        if (normalized_key == "errexit_severity" && !inline_value) {
            std::string severity_value;
            if (i + 1 < args.size()) {
                severity_value = args[++i];
            }
            changes.emplace_back(
                [shell, severity_value] { shell->set_errexit_severity(severity_value); });
            return 0;
        }

        if (!handle_named_option(option_name, enable_option, shell, changes)) {
            return report_invalid_option(option_name);
        }
        return 0;
    };

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];

        if (parsing_options) {
            if (arg == "--") {
                parsing_options = false;
                positional_specified = true;
                continue;
            }
            // set - turns off -x and -v, and any later operands set the positional
            // parameters, as in bash and dash.
            if (arg == "-") {
                (void)add_short_flag('x', false, shell, changes);
                (void)add_short_flag('v', false, shell, changes);
                parsing_options = false;
                positional_specified = i + 1 < args.size();
                continue;
            }
            // A lone '+' is ignored as an empty option flag (POSIX/Bash/Dash).
            if (arg == "+") {
                continue;
            }

            if (config::is_posix_mode() && (arg.rfind("--errexit-severity", 0) == 0 ||
                                            arg.rfind("--errexit_severity", 0) == 0)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "set",
                             "errexit severity is disabled in POSIX mode",
                             {}});
                return 2;
            }
            if (!config::is_bash_mode() && !arg.empty() && arg[0] == '-' &&
                handle_long_errexit_severity(args, i, shell, changes)) {
                continue;
            }

            if (arg.rfind("--", 0) == 0) {
                return report_invalid_option(arg);
            }

            if (arg.size() > 1 && (arg[0] == '-' || arg[0] == '+')) {
                const bool enable = arg[0] == '-';
                if (arg[1] == 'o' && arg.size() > 2) {
                    if (const int status = handle_o(arg.substr(2), arg, enable, i)) {
                        return status;
                    }
                    continue;
                }
                // each o in a flag cluster takes the next argument as an option name.
                for (char flag : arg.substr(1)) {
                    if (flag != 'o') {
                        if (!add_short_flag(flag, enable, shell, changes)) {
                            return report_invalid_option(std::string(1, arg[0]) + flag);
                        }
                    } else if (i + 1 >= args.size()) {
                        apply_changes();
                        print_option_status(shell, !enable);
                        return 0;
                    } else {
                        ++i;
                        if (const int status = handle_o(args[i], arg, enable, i)) {
                            return status;
                        }
                    }
                }
                continue;
            }
        }

        parsing_options = false;
        positional_specified = true;
        positional_params.push_back(arg);
    }

    apply_changes();
    if (positional_specified) {
        flags::set_positional_parameters(positional_params);
    }

    return 0;
}

int shift_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: shift [--] [N]",
                                   "Discard the first N positional parameters (default 1)."})) {
        return 0;
    }
    if (shell == nullptr) {
        print_error({ErrorType::FATAL_ERROR, "shift", "shell not initialized properly", {}});
        return 1;
    }

    const size_t first = (args.size() > 1 && args[1] == "--") ? 2 : 1;
    if (args.size() > first + 1) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "shift",
                     "too many arguments",
                     {"Usage: shift [--] [N]"}});
        if (config::is_posix_mode()) {
            return 2;
        }
        shell->get_interpreter()->drop_line();
        return 1;
    }

    int shift_count = 1;
    const bool report_range =
        !config::is_bash_mode() || shell->get_shell_option(ShellOption::ShiftVerbose);

    if (args.size() > first) {
        if (!numeric_utils::parse_int_strict(args[first], shift_count)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "shift", "invalid shift count: " + args[first], {}});
            return 2;
        }
        if (shift_count < 0) {
            if (report_range) {
                print_error({ErrorType::INVALID_ARGUMENT, "shift", "negative shift count", {}});
            }
            return 1;
        }
    }

    size_t param_count = flags::get_positional_parameter_count();
    if (shift_count > static_cast<int>(param_count)) {
        if (report_range) {
            print_error({ErrorType::INVALID_ARGUMENT, "shift", "shift count out of range", {}});
        }
        return 1;
    }

    return flags::shift_positional_parameters(shift_count);
}
