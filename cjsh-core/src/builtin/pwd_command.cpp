/*
  pwd_command.cpp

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

#include "pwd_command.h"

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "builtin.h"
#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

// The directory that cd keeps comes first, as in Bash and dash. An assignment to PWD
// does not change the answer.
std::optional<std::string> logical_getcwd() {
    if (shell != nullptr && shell->get_builtins() != nullptr) {
        std::string tracked = shell->get_builtins()->get_current_directory();
        if (cjsh_filesystem::names_current_directory(tracked)) {
            return tracked;
        }
    }
    if (cjsh_env::shell_variable_is_set("PWD")) {
        std::string pwd = cjsh_env::get_shell_variable_value("PWD");
        if (cjsh_filesystem::names_current_directory(pwd)) {
            return pwd;
        }
    }
    return std::nullopt;
}

}  // namespace

int pwd_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(
            args,
            {"Usage: pwd [OPTION]...", "Print the current working directory.", "",
             "  -L, --logical   use PWD from environment, even if it contains symlinks",
             "  -P, --physical  avoid all symlinks", "  --version       print version information",
             "", "If no option is specified, -L is assumed."})) {
        return 0;
    }

    bool logical = !(shell != nullptr && shell->get_shell_option(ShellOption::Physical));

    size_t start_index = 1;
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        args, start_index, "pwd", [](char option) { return option == 'L' || option == 'P'; },
        [](char) { return false; }, parsed_options, true, true);
    if (!options_ok) {
        return 2;
    }

    for (const auto& option : parsed_options) {
        if (option.option == 'L') {
            logical = true;
        } else if (option.option == 'P') {
            logical = false;
        }
    }

    for (size_t i = start_index; i < args.size(); ++i) {
        const std::string& arg = args[i];

        if (arg == "--logical") {
            logical = true;
        } else if (arg == "--physical") {
            logical = false;
        } else if (arg == "--version") {
            std::cout << "pwd (cjsh builtin)\n";
            return 0;
        } else if (arg == "--") {
            break;
        } else if (arg[0] == '-' && arg.length() > 1) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "pwd",
                         "invalid option -- '" + arg + "'",
                         {"Try 'pwd --help' for more information."}});
            return 2;
        } else {
            print_error({ErrorType::INVALID_ARGUMENT,
                         ErrorSeverity::WARNING,
                         "pwd",
                         "ignoring non-option arguments",
                         {"pwd does not accept path operands."}});
        }
    }

    if (logical) {
        if (const auto wd = logical_getcwd()) {
            std::cout << *wd << '\n';
            (void)std::cout.flush();
            return 0;
        }
    }

    errno = 0;
    std::unique_ptr<char, decltype(&free)> cwd(getcwd(nullptr, 0), free);
    if (cwd) {
        std::cout << cwd.get() << '\n';
        (void)std::cout.flush();
        return 0;
    }

    const int saved_errno = errno != 0 ? errno : ENOENT;
    if (logical && !config::is_posix_mode()) {
        if (shell != nullptr && shell->get_builtins() != nullptr) {
            const std::string tracked = shell->get_builtins()->get_current_directory();
            if (!tracked.empty()) {
                std::cout << tracked << '\n';
                (void)std::cout.flush();
                return 0;
            }
        }
        if (cjsh_env::shell_variable_is_set("PWD")) {
            const std::string pwd = cjsh_env::get_shell_variable_value("PWD");
            if (!pwd.empty() && pwd.front() == '/') {
                std::cout << pwd << '\n';
                (void)std::cout.flush();
                return 0;
            }
        }
    }

    errno = saved_errno;
    print_error_errno(
        {ErrorType::RUNTIME_ERROR, "pwd", "error retrieving current directory: getcwd", {}});
    return 1;
}
