/*
  bash_compat_commands.cpp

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

#include "bash_compat_commands.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "arithmetic_evaluator.h"
#include "builtin.h"
#include "builtin_help.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "exit_command.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "parser_utils.h"
#include "read_command.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_env.h"

int let_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: let ARG [ARG ...]", "Evaluate arithmetic expressions.",
                   "Returns 0 if the last expression evaluates to non-zero, otherwise 1."})) {
        return 0;
    }

    size_t start = 1;
    if (start < args.size() && args[start] == "--") {
        ++start;
    }
    if (start >= args.size()) {
        print_error({ErrorType::INVALID_ARGUMENT, "let", "expression expected", {}});
        return 1;
    }

    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        print_error({ErrorType::RUNTIME_ERROR, "let", "shell interpreter not available", {}});
        return 1;
    }

    auto* interpreter = shell->get_interpreter();
    long long last_value = 0;
    for (size_t i = start; i < args.size(); ++i) {
        try {
            last_value = interpreter->evaluate_arithmetic_expression(args[i]);
        } catch (const ArithmeticError& e) {
            print_error({ErrorType::INVALID_ARGUMENT, "let", std::string(e.what()), {}});
            return 1;
        }
    }
    return last_value == 0 ? 1 : 0;
}

int mapfile_command(const std::vector<std::string>& args, Shell* shell) {
    const std::string command_name = args.empty() ? "mapfile" : args[0];
    if (builtin_handle_help(
            args,
            {"Usage: mapfile [-d delim] [-n count] [-O origin] [-s count] [-t] [-u fd] [array]",
             "Read lines from standard input or a file descriptor into an indexed array.",
             "  -d DELIM   Terminate records with DELIM (default newline)",
             "  -n COUNT   Read at most COUNT records (0 means all)",
             "  -O ORIGIN  Begin assigning at index ORIGIN",
             "  -s COUNT   Discard the first COUNT records",
             "  -t         Remove a trailing DELIM from each record",
             "  -u FD      Read from file descriptor FD instead of stdin"})) {
        return 0;
    }

    char delimiter = '\n';
    long long max_count = 0;
    bool has_origin = false;
    long long origin = 0;
    long long skip_count = 0;
    bool strip_delim = false;
    int input_fd = STDIN_FILENO;
    std::string callback;
    long long quantum = 5000;

    size_t i = 1;
    for (; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            break;
        }
        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            auto take_opt_arg = [&](std::string& out) -> bool {
                if (j + 1 < arg.size()) {
                    out = arg.substr(j + 1);
                    j = arg.size();
                    return true;
                }
                if (i + 1 < args.size()) {
                    out = args[++i];
                    j = arg.size();
                    return true;
                }
                print_error({ErrorType::INVALID_ARGUMENT,
                             command_name,
                             std::string("-") + opt + ": option requires an argument",
                             {}});
                return false;
            };
            switch (opt) {
                case 't':
                    strip_delim = true;
                    break;
                case 'd': {
                    std::string val;
                    if (!take_opt_arg(val)) {
                        return 2;
                    }
                    delimiter = val.empty() ? '\0' : val[0];
                    break;
                }
                case 'n': {
                    std::string val;
                    if (!take_opt_arg(val)) {
                        return 2;
                    }
                    long parsed = 0;
                    if (!numeric_utils::parse_long_strict(val, parsed) || parsed < 0) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     command_name,
                                     val + ": invalid line count",
                                     {}});
                        return 1;
                    }
                    max_count = parsed;
                    break;
                }
                case 'O': {
                    std::string val;
                    if (!take_opt_arg(val)) {
                        return 2;
                    }
                    long parsed = 0;
                    if (!numeric_utils::parse_long_strict(val, parsed) || parsed < 0) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     command_name,
                                     val + ": invalid array origin",
                                     {}});
                        return 1;
                    }
                    has_origin = true;
                    origin = parsed;
                    break;
                }
                case 's': {
                    std::string val;
                    if (!take_opt_arg(val)) {
                        return 2;
                    }
                    long parsed = 0;
                    if (!numeric_utils::parse_long_strict(val, parsed) || parsed < 0) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     command_name,
                                     val + ": invalid line count",
                                     {}});
                        return 1;
                    }
                    skip_count = parsed;
                    break;
                }
                case 'u': {
                    std::string val;
                    if (!take_opt_arg(val)) {
                        return 2;
                    }
                    int parsed = 0;
                    if (!numeric_utils::parse_int_strict(val, parsed) || parsed < 0) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     command_name,
                                     val + ": invalid file descriptor",
                                     {}});
                        return 1;
                    }
                    input_fd = parsed;
                    break;
                }
                case 'C': {
                    if (!take_opt_arg(callback)) {
                        return 2;
                    }
                    break;
                }
                case 'c': {
                    std::string val;
                    if (!take_opt_arg(val)) {
                        return 2;
                    }
                    long parsed = 0;
                    if (!numeric_utils::parse_long_strict(val, parsed) || parsed <= 0) {
                        print_error({ErrorType::INVALID_ARGUMENT,
                                     command_name,
                                     val + ": invalid callback quantum",
                                     {}});
                        return 1;
                    }
                    quantum = parsed;
                    break;
                }
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 command_name,
                                 std::string("invalid option: -") + opt,
                                 {}});
                    return 2;
            }
        }
    }

    std::string target_name = "MAPFILE";
    if (i < args.size()) {
        target_name = args[i];
        if (i + 1 < args.size()) {
            print_error({ErrorType::INVALID_ARGUMENT, command_name, "too many arguments", {}});
            return 2;
        }
    }

    if (!is_valid_identifier(target_name)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command_name,
                     "'" + target_name + "': not a valid identifier",
                     {}});
        return 1;
    }

    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        print_error(
            {ErrorType::RUNTIME_ERROR, command_name, "shell interpreter not available", {}});
        return 1;
    }

    auto& variables = shell->get_interpreter()->get_variable_manager();
    if (!readonly_manager_can_assign(target_name, command_name) ||
        !variables.writable(target_name, command_name.c_str())) {
        return 1;
    }
    if (variables.is_associative_array(target_name)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     command_name,
                     target_name + ": cannot assign to associative array",
                     {}});
        return 1;
    }

    if (!has_origin) {
        if (!variables.set_indexed_array_elements(target_name, {})) {
            return 1;
        }
    } else if (!variables.is_indexed_array(target_name)) {
        (void)variables.declare_array_attribute(target_name, false,
                                                variables.is_local_variable(target_name), false);
    }

    long long skipped = 0;
    long long stored = 0;
    long long next_index = origin;
    std::string record;
    // The read builtin can hold buffered bytes of this descriptor. Return them first.
    read_command_flush_buffer();
    struct stat input_stat{};
    const bool seekable = fstat(input_fd, &input_stat) == 0 && S_ISREG(input_stat.st_mode) &&
                          lseek(input_fd, 0, SEEK_CUR) >= 0;
    char buffer[8192];
    // Bytes read past an early stop must stay available to the next reader. Only a
    // seekable file can return them, so other inputs read one byte when mapfile can stop
    // early or a callback can read the same descriptor.
    const size_t chunk_size =
        (seekable || (max_count == 0 && callback.empty())) ? sizeof(buffer) : 1;
    size_t pos = 0;
    size_t len = 0;
    auto give_back_unread = [&] {
        if (seekable && pos < len) {
            (void)lseek(input_fd, -static_cast<off_t>(len - pos), SEEK_CUR);
        }
        pos = 0;
        len = 0;
    };

    auto flush_record = [&](bool had_delim) -> bool {
        if (skipped < skip_count) {
            ++skipped;
            record.clear();
            return true;
        }
        if (strip_delim && had_delim && !record.empty() && record.back() == delimiter) {
            record.pop_back();
        }
        // Like Bash, an element ends at a NUL byte.
        record.resize(std::min(record.find('\0'), record.size()));
        const std::string target_elem = target_name + "[" + std::to_string(next_index) + "]";
        if (!variables.assign_variable(target_elem, record, false)) {
            return false;
        }
        ++stored;
        if (!callback.empty() && quantum > 0 && (stored % quantum) == 0) {
            const std::string cb_cmd = callback + " " + std::to_string(next_index) + " " +
                                       cjsh_env::quote_shell_value(record);
            give_back_unread();
            (void)shell->execute(cb_cmd);
            // A read builtin in the callback can buffer bytes that mapfile must read next.
            read_command_flush_buffer();
        }
        ++next_index;
        record.clear();
        return true;
    };

    int status = 0;
    for (;;) {
        if (max_count > 0 && stored >= max_count) {
            break;
        }
        if (pos == len) {
            const ssize_t n = read(input_fd, buffer, chunk_size);
            if (n < 0) {
                if (errno == EINTR || cjsh_filesystem::retry_blocking_read(input_fd)) {
                    continue;
                }
                print_error_errno({ErrorType::RUNTIME_ERROR, command_name, "read error", {}});
                status = 1;
                break;
            }
            if (n == 0) {
                if (!record.empty() && !flush_record(false)) {
                    status = 1;
                }
                break;
            }
            pos = 0;
            len = static_cast<size_t>(n);
        }
        const char* start = buffer + pos;
        const void* hit = std::memchr(start, static_cast<unsigned char>(delimiter), len - pos);
        if (hit == nullptr) {
            record.append(start, len - pos);
            pos = len;
            continue;
        }
        const size_t take = static_cast<size_t>(static_cast<const char*>(hit) - start) + 1;
        record.append(start, take);
        pos += take;
        if (!flush_record(true)) {
            status = 1;
            break;
        }
    }

    give_back_unread();
    return status;
}

int caller_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: caller [EXPR]", "Return the context of the current subroutine call."})) {
        return 0;
    }

    size_t arg_index = 1;
    if (arg_index < args.size() && args[arg_index] == "--") {
        ++arg_index;
    }

    if (shell == nullptr || shell->get_interpreter() == nullptr) {
        return 1;
    }

    const auto& stack = shell->get_interpreter()->get_call_stack();
    if (stack.empty()) {
        return 1;
    }

    bool with_expr = false;
    long frame_index = 0;
    if (arg_index < args.size()) {
        if (arg_index + 1 < args.size()) {
            print_error({ErrorType::INVALID_ARGUMENT, "caller", "too many arguments", {}});
            return 2;
        }
        with_expr = true;
        if (!numeric_utils::parse_long_strict(args[arg_index], frame_index) || frame_index < 0) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "caller", args[arg_index] + ": invalid number", {}});
            return 2;
        }
    }

    const size_t idx = static_cast<size_t>(frame_index);
    if (idx >= stack.size()) {
        return 1;
    }

    const auto& frame = stack[stack.size() - 1 - idx];
    if (with_expr) {
        // Match Bash: `caller N` prints "<lineno> <subroutine> <filename>".
        const std::string& caller_func =
            (idx + 1 < stack.size()) ? stack[stack.size() - 2 - idx].funcname : "main";
        std::cout << frame.call_line << ' ' << caller_func << ' ' << frame.source << '\n';
    } else {
        std::cout << frame.call_line << ' ' << frame.source << '\n';
    }
    return 0;
}

int logout_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(args, {"Usage: logout [N]", "Exit a login shell."})) {
        return 0;
    }
    if (!config::login_mode) {
        print_error({ErrorType::INVALID_ARGUMENT, "logout", "not login shell: use `exit'", {}});
        return 1;
    }
    return exit_command(args);
}

int enable_command(const std::vector<std::string>& args, Built_ins* builtins) {
    if (builtin_handle_help(
            args, {"Usage: enable [-anps] [NAME ...]", "Enable and disable shell builtins.",
                   "  -a  Print a list of builtins showing enabled status",
                   "  -n  Disable each NAME or display disabled builtins",
                   "  -p  Print a list of shell builtins in reusable format",
                   "  -s  Restrict output to POSIX special builtins"})) {
        return 0;
    }

    if (builtins == nullptr) {
        return 1;
    }

    bool list_all = false;
    bool disable_flag = false;
    bool print_flag = false;
    bool special_only = false;

    size_t i = 1;
    for (; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            break;
        }
        for (size_t j = 1; j < arg.size(); ++j) {
            switch (arg[j]) {
                case 'a':
                    list_all = true;
                    break;
                case 'n':
                    disable_flag = true;
                    break;
                case 'p':
                    print_flag = true;
                    break;
                case 's':
                    special_only = true;
                    break;
                case 'd':
                case 'f':
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "enable",
                                 "dynamic loading of builtins is not supported",
                                 {}});
                    return 1;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "enable",
                                 std::string("invalid option: -") + arg[j],
                                 {}});
                    return 2;
            }
        }
    }

    const bool has_names = i < args.size();
    if (!has_names || print_flag) {
        auto entries = builtins->list_builtins_with_status(special_only);
        for (const auto& [name, enabled] : entries) {
            if (list_all) {
                std::cout << "enable " << (enabled ? "" : "-n ") << name << '\n';
            } else if (disable_flag) {
                if (!enabled) {
                    std::cout << "enable -n " << name << '\n';
                }
            } else if (enabled) {
                std::cout << "enable " << name << '\n';
            }
        }
        if (!has_names) {
            return 0;
        }
    }

    int status = 0;
    for (; i < args.size(); ++i) {
        const std::string& name = args[i];
        if (!builtins->has_builtin_entry(name)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "enable", name + ": not a shell builtin", {}});
            status = 1;
            continue;
        }
        if (disable_flag) {
            builtins->disable_builtin(name);
        } else {
            builtins->enable_builtin(name);
        }
    }
    return status;
}
