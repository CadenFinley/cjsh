/*
  interpreter_utils.cpp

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

#include "interpreter_utils.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstddef>
#include <optional>
#include <string>

#include "exec.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "trap_command.h"

namespace shell_script_interpreter::detail {

std::string trim(const std::string& s) {
    return string_utils::trim_ascii_whitespace_copy(s);
}

namespace {

size_t find_inline_comment_start(const std::string& s, size_t start, size_t end) {
    if (start >= s.size()) {
        return std::string::npos;
    }
    end = std::min(end, s.size());

    bool in_quotes = false;
    bool in_brace_expansion = false;
    char quote = '\0';

    for (size_t i = start; i < end; ++i) {
        char c = s[i];

        if (!in_quotes && c == '$' && i + 1 < end && s[i + 1] == '{') {
            in_brace_expansion = true;
        } else if (in_brace_expansion && c == '}') {
            in_brace_expansion = false;
        }

        if (!in_quotes && !in_brace_expansion && c == '$' && i + 1 < end) {
            char next = s[i + 1];
            if (next == '#' || next == '?' || next == '$' || next == '*' || next == '@' ||
                next == '!' || (std::isdigit(static_cast<unsigned char>(next)) != 0)) {
                ++i;
                continue;
            }
        }

        if (c == '"' || c == '\'') {
            if (!is_char_escaped(s, i)) {
                if (!in_quotes) {
                    in_quotes = true;
                    quote = c;
                } else if (quote == c) {
                    in_quotes = false;
                    quote = '\0';
                }
            }
        } else if (!in_quotes && !in_brace_expansion && c == '#' && !is_char_escaped(s, i) &&
                   (i == start ||
                    (!is_char_escaped(s, i - 1) &&
                     (std::isspace(static_cast<unsigned char>(s[i - 1])) ||
                      std::string_view(";&|()<>").find(s[i - 1]) != std::string_view::npos)))) {
            return i;
        }
    }
    return std::string::npos;
}

}  // namespace

std::string strip_inline_comment(const std::string& s) {
    if (s.find('#') == std::string::npos) {
        return s;
    }
    std::string result = s;
    size_t comment_start = find_inline_comment_start(result, 0, std::string::npos);
    while (comment_start != std::string::npos) {
        const size_t newline = result.find('\n', comment_start);
        if (newline == std::string::npos) {
            result.erase(comment_start);
            break;
        }
        // Keep offsets and later lines intact when the input contains a whole group.
        result.replace(comment_start, newline - comment_start, newline - comment_start, ' ');
        comment_start = find_inline_comment_start(result, newline + 1, std::string::npos);
    }
    return result;
}

std::string process_line_for_validation(const std::string& line) {
    return trim(strip_inline_comment(line));
}

bool is_readable_file(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(path.c_str(), R_OK) == 0;
}

// run the ERR trap for a failed command in a context where errexit would apply.
void run_err_trap(int exit_code) {
    if (exit_code != 0 && shell && !shell->errexit_suppressed()) {
        trap_manager_execute_err_trap(exit_code);
    }
}

namespace {
// Each interactive command starts with a fresh interrupt state.
bool g_shell_interrupted = false;
}  // namespace

void clear_shell_interrupt() {
    g_shell_interrupted = false;
    if (shell && shell->executor) {
        shell->executor->clear_foreground_interrupt();
    }
}

int pending_signal_exit_code(const SignalProcessingResult& result) {
#ifdef SIGTERM
    if (result.sigterm) {
        return 128 + SIGTERM;
    }
#endif
#ifdef SIGHUP
    if (result.sighup) {
        return 128 + SIGHUP;
    }
#endif
#ifdef SIGINT
    if (result.sigint ||
        (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap())) {
        g_shell_interrupted = true;
        return 128 + SIGINT;
    }
#endif
    return -1;
}

// dispatch pending signals at evaluation boundaries and preserve an explicit exit
// override. no value means evaluation may continue, not a successful command result.
std::optional<int> collect_pending_signal_exit_code_slow() {
    if (!shell) {
        return std::nullopt;
    }

    SignalProcessingResult pending = shell->process_pending_signals();
    int exit_code = pending_signal_exit_code(pending);
    if (cjsh_env::exit_requested()) {
        return cjsh_env::get_exit_code().value_or(exit_code < 0 ? 0 : exit_code);
    }
    if (exit_code < 0) {
        return std::nullopt;
    }
    return exit_code;
}

bool is_terminating_signal_exit_code(int exit_code) {
    if (exit_code != 128 + SIGINT) {
        return false;
    }
    if (g_shell_interrupted) {
        return true;
    }
    // After a trapped or ignored SIGINT, the commands continue.
    if (trap_manager_has_trap(SIGINT)) {
        return false;
    }
    return SignalHandler::interrupt_pending() ||
           (config::interactive_mode && shell && shell->is_job_control_enabled() &&
            shell->executor && shell->executor->foreground_job_interrupted());
}

bool should_skip_line(const std::string& line) {
    return line == "fi" || line == "then" || line == "else" || line == "done" || line == "esac" ||
           line == "}" || line == ";;";
}

}  // namespace shell_script_interpreter::detail
