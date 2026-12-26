/*
  complete_command.cpp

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
#include <iostream>
#include <string>
#include <vector>

#include "bash_commands.h"
#include "builtin_help.h"
#include "compspec.h"
#include "error_out.h"

namespace {

std::string format_compspec(const bash_completion::CompSpec& spec, const std::string& target,
                            const char* special_flag = nullptr) {
    std::string line = "complete";
    for (const char* opt : bash_completion::kCompOptNames) {
        if (std::find(spec.options.begin(), spec.options.end(), opt) != spec.options.end()) {
            line.append(" -o ");
            line.append(opt);
        }
    }
    for (const auto& [name, flag] : bash_completion::kActions) {
        if (std::find(spec.actions.begin(), spec.actions.end(), name) == spec.actions.end()) {
            continue;
        }
        if (flag != 0) {
            line.append(" -").push_back(flag);
        } else {
            line.append(" -A ").append(name);
        }
    }
    if (!spec.glob_pattern.empty()) {
        line.append(" -G ");
        line.append(bash_completion::shell_quote_arg(spec.glob_pattern));
    }
    if (!spec.wordlist.empty()) {
        line.append(" -W ");
        line.append(bash_completion::shell_quote_arg(spec.wordlist));
    }
    if (!spec.prefix.empty()) {
        line.append(" -P ");
        line.append(bash_completion::shell_quote_arg(spec.prefix));
    }
    if (!spec.suffix.empty()) {
        line.append(" -S ");
        line.append(bash_completion::shell_quote_arg(spec.suffix));
    }
    if (!spec.filter_pattern.empty()) {
        line.append(" -X ");
        line.append(bash_completion::shell_quote_arg(spec.filter_pattern));
    }
    if (!spec.command_string.empty()) {
        line.append(" -C ");
        line.append(bash_completion::shell_quote_arg(spec.command_string));
    }
    if (!spec.function_name.empty()) {
        line.append(" -F ");
        line.append(spec.function_name);
    }
    if (special_flag != nullptr) {
        line.push_back(' ');
        line.append(special_flag);
    } else if (!target.empty()) {
        line.push_back(' ');
        line.append(bash_completion::quote_operand(target));
    }
    return line;
}

}  // namespace

int complete_command(const std::vector<std::string>& args, Shell*) {
    if (builtin_handle_help(
            args,
            {"Usage: complete [-abcdefgjksuv] [-pr] [-DEI] [-o option] [-A action] [-G globpat] "
             "[-W wordlist] [-F function] [-C command] [-X filterpat] [-P prefix] [-S suffix] "
             "[name ...]",
             "Specify how arguments are completed for each NAME."})) {
        return 0;
    }

    bash_completion::ParsedCompArgs parsed;
    if (!bash_completion::parse_comp_args(args, true, "complete", parsed)) {
        return 2;
    }

    auto& reg = bash_completion::completion_registry();

    if (parsed.remove_mode && !parsed.print_mode) {
        int status = 0;
        if (parsed.default_flag) {
            reg.default_spec.reset();
        }
        if (parsed.empty_flag) {
            reg.empty_spec.reset();
        }
        if (parsed.initial_flag) {
            reg.initial_spec.reset();
        }
        if (!parsed.default_flag && !parsed.empty_flag && !parsed.initial_flag &&
            parsed.operands.empty()) {
            reg.commands.clear();
            reg.default_spec.reset();
            reg.empty_spec.reset();
            reg.initial_spec.reset();
            return 0;
        }
        for (const auto& name : parsed.operands) {
            if (reg.commands.erase(name) == 0) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "complete",
                             name + ": no completion specification",
                             {}});
                status = 1;
            }
        }
        return status;
    }

    const bool implicit_print = !parsed.has_spec_flags && !parsed.default_flag &&
                                !parsed.empty_flag && !parsed.initial_flag &&
                                parsed.operands.empty();
    if (parsed.print_mode || implicit_print) {
        if (parsed.operands.empty() && !parsed.default_flag && !parsed.empty_flag &&
            !parsed.initial_flag) {
            for (const auto& [name, spec] : reg.commands) {
                std::cout << format_compspec(spec, name) << '\n';
            }
            if (reg.default_spec.has_value()) {
                std::cout << format_compspec(*reg.default_spec, {}, "-D") << '\n';
            }
            if (reg.empty_spec.has_value()) {
                std::cout << format_compspec(*reg.empty_spec, {}, "-E") << '\n';
            }
            if (reg.initial_spec.has_value()) {
                std::cout << format_compspec(*reg.initial_spec, {}, "-I") << '\n';
            }
            return 0;
        }

        int status = 0;
        const auto report_missing = [&](const std::string& target) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "complete",
                         target + ": no completion specification",
                         {}});
            status = 1;
        };
        if (parsed.default_flag) {
            if (reg.default_spec.has_value()) {
                std::cout << format_compspec(*reg.default_spec, {}, "-D") << '\n';
            } else {
                report_missing("-D");
            }
        }
        if (parsed.empty_flag) {
            if (reg.empty_spec.has_value()) {
                std::cout << format_compspec(*reg.empty_spec, {}, "-E") << '\n';
            } else {
                report_missing("-E");
            }
        }
        if (parsed.initial_flag) {
            if (reg.initial_spec.has_value()) {
                std::cout << format_compspec(*reg.initial_spec, {}, "-I") << '\n';
            } else {
                report_missing("-I");
            }
        }
        for (const auto& name : parsed.operands) {
            const auto it = reg.commands.find(name);
            if (it == reg.commands.end()) {
                report_missing(name);
            } else {
                std::cout << format_compspec(it->second, name) << '\n';
            }
        }
        return status;
    }

    if (!parsed.default_flag && !parsed.empty_flag && !parsed.initial_flag &&
        parsed.operands.empty()) {
        print_error({ErrorType::INVALID_ARGUMENT, "complete", "no command names specified", {}});
        return 2;
    }

    if (parsed.default_flag) {
        reg.default_spec = parsed.spec;
    }
    if (parsed.empty_flag) {
        reg.empty_spec = parsed.spec;
    }
    if (parsed.initial_flag) {
        reg.initial_spec = parsed.spec;
    }
    for (const auto& name : parsed.operands) {
        reg.commands[name] = parsed.spec;
    }
    return 0;
}
