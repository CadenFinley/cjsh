/*
  getopts_command.cpp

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

#include "getopts_command.h"

#include "builtin_help.h"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>
#include "error_out.h"
#include "flags.h"
#include "interpreter.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_env.h"

namespace {

// A readonly result variable keeps its value and makes getopts return status 2.
bool g_readonly_destination = false;

void set_special_var(Shell* shell, const std::string& key, const std::string& value,
                     bool name_destination = false) {
    if (!readonly_manager_can_assign(key, "getopts")) {
        g_readonly_destination = g_readonly_destination || name_destination || key == "OPTARG";
        return;
    }
    (void)cjsh_env::set_shell_or_local_variable_value(shell, key, value);
}

void set_special_var(Shell* shell, const std::string& key, int value) {
    set_special_var(shell, key, std::to_string(value));
}

void unset_special_var(Shell* shell, const std::string& key) {
    if (readonly_manager_can_assign(key, "getopts")) {
        (void)cjsh_env::unset_shell_or_local_variable_value(shell, key);
    } else {
        g_readonly_destination = true;
    }
}

void set_getopts_pos(int value) {
    (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", std::to_string(value));
}

}  // namespace

int getopts_parse(const std::vector<std::string>& args, Shell* shell);

int getopts_command(const std::vector<std::string>& args, Shell* shell) {
    g_readonly_destination = false;
    const int status = getopts_parse(args, shell);
    return std::exchange(g_readonly_destination, false) ? 2 : status;
}

int getopts_parse(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args,
                            {"Usage: getopts OPTSTRING NAME [ARG ...]",
                             "Parse positional parameters as options, storing results in NAME.",
                             "With no ARG values, uses the shell's positional parameters."})) {
        return 0;
    }
    if (!shell) {
        print_error({ErrorType::FATAL_ERROR, "getopts", "shell not initialized properly", {}});
        return 1;
    }

    if (args.size() < 3) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "getopts",
                     "missing OPTSTRING or NAME operand",
                     {"Usage: getopts OPTSTRING NAME [ARG ...]"}});
        return 2;
    }

    const std::string& optstring = args[1];
    const std::string& name = args[2];
    if (!is_valid_identifier(name)) {
        print_error({ErrorType::INVALID_ARGUMENT, "getopts", name + ": invalid identifier", {}});
        return 2;
    }

    std::vector<std::string> argv_list;
    if (args.size() > 3) {
        for (size_t i = 3; i < args.size(); ++i) {
            argv_list.push_back(args[i]);
        }
    } else {
        argv_list = flags::get_positional_parameters();
    }

    int optind = 1;
    std::string optind_source;
    if (auto* interpreter = shell->get_interpreter()) {
        optind_source = interpreter->get_variable_value("OPTIND");
    }
    if (optind_source.empty() && cjsh_env::shell_variable_is_set("OPTIND")) {
        optind_source = cjsh_env::get_shell_variable_value("OPTIND");
    }
    if (!optind_source.empty()) {
        try {
            optind = std::stoi(optind_source);
        } catch (...) {
            optind = 1;
        }
    }

    if (optind <= 0) {
        optind = 1;
    }

    if (argv_list.empty() || optind > static_cast<int>(argv_list.size())) {
        set_special_var(shell, "OPTIND", optind);
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
        return 1;
    }

    std::string current_arg = argv_list[static_cast<size_t>(optind - 1)];

    if (current_arg.size() < 2 || current_arg[0] != '-') {
        set_special_var(shell, "OPTIND", optind);
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
        return 1;
    }

    if (current_arg == "--") {
        set_special_var(shell, "OPTIND", optind + 1);
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
        return 1;
    }

    int char_index = 1;
    if (cjsh_env::shell_variable_is_set("GETOPTS_POS")) {
        std::string optarg_env = cjsh_env::get_shell_variable_value("GETOPTS_POS");
        try {
            char_index = std::stoi(optarg_env);
        } catch (...) {
            char_index = 1;
        }
    }
    if (char_index < 1) {
        char_index = 1;
    }

    if (char_index >= static_cast<int>(current_arg.size())) {
        optind++;
        set_special_var(shell, "OPTIND", optind);
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
        return getopts_parse(args, shell);
    }

    char opt = current_arg[static_cast<size_t>(char_index)];
    char_index++;

    const bool silent_errors = !optstring.empty() && optstring.front() == ':';
    const size_t opt_pos = opt == ':' ? std::string::npos : optstring.find(opt);
    if (opt_pos == std::string::npos) {
        set_special_var(shell, name, "?", true);

        if (silent_errors) {
            set_special_var(shell, "OPTARG", std::string(1, opt));
        } else {
            unset_special_var(shell, "OPTARG");
        }

        if (char_index >= static_cast<int>(current_arg.size())) {
            optind++;
            char_index = 1;
        }
        set_special_var(shell, "OPTIND", optind);
        set_getopts_pos(char_index);

        if (silent_errors) {
            set_special_var(shell, name, "?", true);
            return 0;
        }

        print_error(
            {ErrorType::INVALID_ARGUMENT, "getopts", std::string("illegal option -- ") + opt, {}});
        return 0;
    }

    std::string opt_val(1, opt);
    set_special_var(shell, name, opt_val, true);

    if (opt_pos + 1 < optstring.size() && optstring[opt_pos + 1] == ':') {
        std::string optarg;

        if (char_index < static_cast<int>(current_arg.size())) {
            optarg = current_arg.substr(static_cast<size_t>(char_index));
            optind++;
            char_index = 1;
        } else {
            optind++;
            if (optind <= static_cast<int>(argv_list.size())) {
                optarg = argv_list[static_cast<size_t>(optind - 1)];
                optind++;
            } else {
                if (silent_errors) {
                    set_special_var(shell, name, ":", true);
                    set_special_var(shell, "OPTARG", opt_val);
                } else {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "getopts",
                                 std::string("option requires an argument -- ") + opt,
                                 {}});
                    set_special_var(shell, name, "?", true);
                    unset_special_var(shell, "OPTARG");
                }
                set_special_var(shell, "OPTIND", optind);
                (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
                return 0;
            }
            char_index = 1;
        }

        set_special_var(shell, "OPTARG", optarg);
    } else {
        unset_special_var(shell, "OPTARG");

        if (char_index >= static_cast<int>(current_arg.size())) {
            optind++;
            char_index = 1;
        }
    }

    set_special_var(shell, "OPTIND", optind);
    set_getopts_pos(char_index);

    return 0;
}
