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

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "shell_env.h"

namespace {

inline bool same_inode(const struct stat& st1, const struct stat& st2) {
    return st1.st_ino == st2.st_ino && st1.st_dev == st2.st_dev;
}

char* logical_getcwd() {
    static thread_local std::string cached_pwd;
    if (!cjsh_env::shell_variable_is_set("PWD")) {
        return nullptr;
    }
    cached_pwd = cjsh_env::get_shell_variable_value("PWD");
    const char* wd = cached_pwd.c_str();

    if (wd[0] != '/') {
        return nullptr;
    }

    const char* p = wd;
    while ((p = std::strstr(p, "/."))) {
        if (!p[2] || p[2] == '/' || (p[2] == '.' && (!p[3] || p[3] == '/'))) {
            return nullptr;
        }
        p++;
    }

    struct stat st1, st2;
    if (stat(wd, &st1) == 0 && stat(".", &st2) == 0 && same_inode(st1, st2)) {
        return const_cast<char*>(wd);
    }

    return nullptr;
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

    bool logical = true;

    size_t start_index = 1;
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        args, start_index, "pwd", [](char option) { return option == 'L' || option == 'P'; },
        [](char) { return false; }, parsed_options, true, true);
    if (!options_ok) {
        return 1;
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
            return 1;
        } else {
            print_error({ErrorType::INVALID_ARGUMENT,
                         ErrorSeverity::WARNING,
                         "pwd",
                         "ignoring non-option arguments",
                         {"pwd does not accept path operands."}});
        }
    }

    std::string path;

    if (logical) {
        char* wd = logical_getcwd();
        if (wd) {
            std::cout << wd << '\n';
            (void)std::cout.flush();
            return 0;
        }
    }

    std::unique_ptr<char, decltype(&free)> cwd(getcwd(nullptr, 0), free);
    if (cwd) {
        std::cout << cwd.get() << '\n';
        (void)std::cout.flush();
        return 0;
    }

    const int cwd_errno = errno;
    std::string fallback = cjsh_filesystem::safe_current_directory();
    if (!fallback.empty()) {
        std::cout << fallback << '\n';
        (void)std::cout.flush();
        return 0;
    }

    const auto error_text = std::system_category().message(cwd_errno);
    print_error(
        {ErrorType::RUNTIME_ERROR, "pwd", "cannot determine current directory: " + error_text, {}});
    return 1;
}
