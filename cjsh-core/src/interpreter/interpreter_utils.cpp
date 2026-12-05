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
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "exec.h"
#include "interpreter.h"
#include "numeric_utils.h"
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

std::vector<std::string> split_ampersand(const std::string& s) {
    if (s.find('&') == std::string::npos) {
        std::string part = trim(s);
        if (part.empty()) {
            return {};
        }
        return {std::move(part)};
    }
    std::vector<std::string> parts;
    bool in_quotes = false;
    char q = '\0';
    int arith_depth = 0;
    int bracket_depth = 0;
    std::string cur;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if ((c == '"' || c == '\'') && (i == 0 || s[i - 1] != '\\')) {
            if (!in_quotes) {
                in_quotes = true;
                q = c;
            } else if (q == c) {
                in_quotes = false;
                q = '\0';
            }
            cur += c;
        } else if (!in_quotes) {
            if (is_char_escaped(s, i)) {
                cur += c;
                continue;
            }
            if (i >= 2 && s[i - 2] == '$' && s[i - 1] == '(' && s[i] == '(') {
                arith_depth++;
                cur += c;
            }

            else if (i + 1 < s.size() && s[i] == ')' && s[i + 1] == ')' && arith_depth > 0) {
                arith_depth--;
                cur += c;
                cur += s[i + 1];
                i++;
            }

            else if (i + 1 < s.size() && s[i] == '[' && s[i + 1] == '[') {
                bracket_depth++;
                cur += c;
                cur += s[i + 1];
                i++;
            }

            else if (i + 1 < s.size() && s[i] == ']' && s[i + 1] == ']' && bracket_depth > 0) {
                bracket_depth--;
                cur += c;
                cur += s[i + 1];
                i++;
            }

            else if (c == '&' && arith_depth == 0 && bracket_depth == 0) {
                if (i + 1 < s.size() && s[i + 1] == '&') {
                    cur += c;
                    cur += s[i + 1];
                    ++i;
                } else if (i + 1 < s.size() && s[i + 1] == '^') {
                    cur += c;
                    cur += s[i + 1];
                    if (i + 2 < s.size() && s[i + 2] == '!') {
                        cur += s[i + 2];
                        i += 2;
                    } else {
                        ++i;
                    }
                } else if (i > 0 && (s[i - 1] == '>' || s[i - 1] == '<')) {
                    // Descriptor duplication targets may be expanded (for example,
                    // >&${COPROC[1]}).  Keep the ampersand attached to the
                    // redirection and let the parser validate the expanded target.
                    cur += c;
                } else if (i + 1 < s.size() && s[i + 1] == '>') {
                    cur += c;
                } else {
                    std::string seg = trim(cur);
                    if (!seg.empty() && seg.back() != '&') {
                        seg += " &";
                    }
                    if (!seg.empty()) {
                        parts.push_back(seg);
                    }
                    cur.clear();
                }
            } else {
                cur += c;
            }
        } else {
            cur += c;
        }
    }
    std::string tail = trim(cur);
    if (!tail.empty()) {
        parts.push_back(tail);
    }
    return parts;
}

bool is_readable_file(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(path.c_str(), R_OK) == 0;
}

bool control_flow_pending() {
    return shell && shell->get_interpreter() &&
           shell->get_interpreter()->control_flow_state().pending();
}

namespace {
// true when errexit ignores the status of the last command list member, as after
// `!` or a failed && list member.
bool g_last_errexit_exempt = false;
bool g_last_err_trap_handled = false;
}  // namespace

void set_last_errexit_exempt(bool exempt) {
    g_last_errexit_exempt = exempt;
}

void set_last_err_trap_handled(bool handled) {
    g_last_err_trap_handled = handled;
}

// run the ERR trap for a failed command in a context where errexit would apply.
void run_err_trap(int exit_code) {
    if (exit_code != 0 && shell && !shell->errexit_suppressed()) {
        trap_manager_execute_err_trap(exit_code);
    }
}

// true when errexit applies to a failed status. errexit then also ends a
// non-interactive shell.
bool errexit_stops(int exit_code) {
    if (exit_code == 0 || g_last_errexit_exempt || !shell ||
        !shell->should_abort_on_nonzero_exit(exit_code)) {
        return false;
    }
    (void)cjsh_env::script_error_exit(exit_code);
    return true;
}

// a failed command runs the ERR trap. it ends a command list early only when errexit
// applies to it.
bool errexit_applies(int exit_code) {
    if (!g_last_errexit_exempt && !g_last_err_trap_handled) {
        run_err_trap(exit_code);
    }
    return errexit_stops(exit_code);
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
std::optional<int> collect_pending_signal_exit_code() {
    if (!shell) {
        return std::nullopt;
    }

    SignalProcessingResult pending = shell->process_pending_signals();
    int exit_code = pending_signal_exit_code(pending);
    if (cjsh_env::exit_requested()) {
        return numeric_utils::parse_exit_status_or(cjsh_env::get_shell_variable_value("EXIT_CODE"),
                                                   exit_code < 0 ? 0 : exit_code, false);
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
    if (g_shell_interrupted || SignalHandler::interrupt_pending()) {
        return true;
    }
    return config::interactive_mode && shell && shell->is_job_control_enabled() &&
           shell->executor && shell->executor->foreground_job_interrupted();
}

namespace {

// the keywords that open and close the compound command that TEXT starts with.
bool compound_keywords(const std::string& text, std::vector<std::string>& openers,
                       std::string& closer) {
    openers = {"for", "select", "while", "until"};
    closer = "done";
    if (parser_starts_with_keyword_token(text, "if")) {
        openers = {"if"};
        closer = "fi";
    } else if (parser_starts_with_keyword_token(text, "case")) {
        openers = {"case"};
        closer = "esac";
    }
    return std::any_of(openers.begin(), openers.end(), [&](const std::string& keyword) {
        return parser_starts_with_keyword_token(text, keyword);
    });
}

// true when a pipe, not || or |&, is the next token at POS.
bool pipe_follows(const std::string& text, size_t pos) {
    const size_t next = text.find_first_not_of(" \t", pos);
    return next != std::string::npos && text[next] == '|' &&
           (next + 1 == text.size() || (text[next + 1] != '|' && text[next + 1] != '&'));
}

}  // namespace

// end of a leading compound command when a pipe follows its closing keyword, else npos.
size_t compound_pipeline_stage_end(const std::string& text) {
    const size_t start = text.find_first_not_of(" \t\r\n");
    std::vector<std::string> openers;
    std::string closer;
    if (start == std::string::npos || !compound_keywords(text.substr(start), openers, closer)) {
        return std::string::npos;
    }
    int depth = 0;
    const size_t close = parser_find_block_end(text.substr(start), openers, closer, depth);
    if (close == std::string::npos || !pipe_follows(text, start + close + closer.size())) {
        return std::string::npos;
    }
    return start + close + closer.size();
}

namespace {

// when the compound command that starts at LINES[START] is followed by a pipe, return its
// lines through the closing keyword's line and set END to that line. else nullopt.
std::optional<std::string> piped_compound_text(const std::vector<std::string>& lines, size_t start,
                                               size_t& end) {
    std::vector<std::string> openers;
    std::string closer;
    if (start >= lines.size() || !compound_keywords(trim(lines[start]), openers, closer)) {
        return std::nullopt;
    }
    int depth = 0;
    std::string text;
    for (size_t i = start; i < lines.size(); ++i) {
        const std::string line = strip_inline_comment(lines[i]);
        text += i == start ? "" : "\n";
        text += line;
        const size_t close = parser_find_block_end(line, openers, closer, depth);
        if (close == std::string::npos) {
            continue;
        }
        if (!pipe_follows(line, close + closer.size())) {
            return std::nullopt;
        }
        end = i;
        return text;
    }
    return std::nullopt;
}

}  // namespace

// run the compound command at LINES[IDX] as the first stage of a pipeline when a pipe
// follows it, and move IDX to its last line. RUN gives the text to the pipeline path.
// returns nullopt when no pipe follows, or when the text is already on that path.
std::optional<int> run_piped_compound(const std::vector<std::string>& lines, size_t& idx,
                                      const std::function<int(const std::string&)>& run) {
    thread_local std::string routing;
    size_t end = idx;
    const auto text = piped_compound_text(lines, idx, end);
    if (!text || !run || routing == *text) {
        return std::nullopt;
    }
    std::string saved = std::exchange(routing, *text);
    const int status = run(*text);
    routing = std::move(saved);
    idx = end;
    return status;
}

bool should_skip_line(const std::string& line) {
    return line == "fi" || line == "then" || line == "else" || line == "done" || line == "esac" ||
           line == "}" || line == ";;";
}

bool contains_token(const std::string& text, const std::string& token) {
    if (text.empty()) {
        return false;
    }
    std::string normalized;
    normalized.reserve(text.size());
    for (char ch : text) {
        normalized.push_back((ch == ';') ? ' ' : ch);
    }
    std::istringstream iss(normalized);
    std::string word;
    while (iss >> word) {
        if (word == token) {
            return true;
        }
    }
    return false;
}

}  // namespace shell_script_interpreter::detail
