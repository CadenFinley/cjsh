/*
  echo_command.cpp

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

#include "echo_command.h"
#include "shell_env.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"

namespace {

bool is_octal_digit(char c) {
    return c >= '0' && c <= '7';
}

bool is_valid_echo_option(const std::string& option) {
    if (option.length() <= 1 || option[0] != '-') {
        return false;
    }

    for (size_t i = 1; i < option.length(); ++i) {
        char c = option[i];
        if (c != 'e' && c != 'E' && c != 'n') {
            return false;
        }
    }

    return true;
}

void apply_echo_option(const std::string& option, bool& interpret_escapes, bool& append_newline) {
    for (size_t i = 1; i < option.length(); ++i) {
        switch (option[i]) {
            case 'e':
                interpret_escapes = true;
                break;
            case 'E':
                interpret_escapes = false;
                break;
            case 'n':
                append_newline = false;
                break;
        }
    }
}

unsigned int consume_octal_digits(const std::string& text, size_t& i, unsigned int value,
                                  size_t max_digits) {
    size_t digits = 0;
    while (digits < max_digits && i + 1 < text.length() && is_octal_digit(text[i + 1])) {
        ++i;
        value = value * 8U + static_cast<unsigned int>(text[i] - '0');
        ++digits;
    }
    return value;
}

bool parse_hex_byte(const std::string& text, size_t& i, unsigned int& value) {
    if (i + 1 >= text.length() || !is_hex_digit(text[i + 1])) {
        return false;
    }

    ++i;
    int high = from_hex_digit(text[i]);
    if (high < 0) {
        return false;
    }
    value = static_cast<unsigned int>(high);

    if (i + 1 < text.length() && is_hex_digit(text[i + 1])) {
        ++i;
        int low = from_hex_digit(text[i]);
        if (low < 0) {
            return false;
        }
        value = value * 16U + static_cast<unsigned int>(low);
    }

    return true;
}

bool append_with_escapes(std::string& out, const std::string& input) {
    size_t i = 0;
    while (i < input.length()) {
        if (input[i] != '\\') {
            const size_t escape = input.find('\\', i);
            out.append(input, i, escape - i);
            if (escape == std::string::npos) {
                break;
            }
            i = escape;
        }
        if (++i == input.size()) {
            out += '\\';
            break;
        }
        const auto c = static_cast<unsigned char>(input[i]);

        switch (c) {
            case 'a':
                out += '\a';
                break;
            case 'b':
                out += '\b';
                break;
            case 'c':
                return false;
            case 'e':
                out += '\x1B';
                break;
            case 'E':
                out += config::is_posix_mode() ? "\\E" : "\x1B";
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'v':
                out += '\v';
                break;
            case 'x': {
                unsigned int value = 0;
                if (parse_hex_byte(input, i, value)) {
                    out += static_cast<char>(static_cast<unsigned char>(value));
                } else {
                    out += "\\x";
                }
                break;
            }
            case 'u':
            case 'U': {
                const size_t max_digits = (c == 'u') ? 4U : 8U;
                uint32_t codepoint = 0;
                size_t digits = 0;
                while (digits < max_digits && i + 1 < input.length() &&
                       is_hex_digit(input[i + 1])) {
                    ++i;
                    codepoint = codepoint * 16U + static_cast<uint32_t>(from_hex_digit(input[i]));
                    ++digits;
                }
                if (digits == 0) {
                    out += '\\';
                    out += static_cast<char>(c);
                } else {
                    append_utf8(out, codepoint);
                }
                break;
            }
            case '0': {
                unsigned int value = consume_octal_digits(input, i, 0U, 3);
                out += static_cast<char>(static_cast<unsigned char>(value));
                break;
            }
            case '1':
            case '2':
            case '3':
            case '4':
            case '5':
            case '6':
            case '7': {
                if (!config::is_posix_mode()) {
                    // Bash and zsh accept an octal value only after a zero.
                    out += '\\';
                    out += static_cast<char>(c);
                    break;
                }
                unsigned int value =
                    consume_octal_digits(input, i, static_cast<unsigned int>(c - '0'), 2);
                out += static_cast<char>(static_cast<unsigned char>(value));
                break;
            }
            case '\\':
                out += '\\';
                break;
            default:
                out += '\\';
                out += static_cast<char>(c);
                break;
        }

        ++i;
    }

    return true;
}

}  // namespace

std::string format_echo(const std::vector<std::string>& args) {
    static const std::string kPosixlyCorrect = "POSIXLY_CORRECT";
    bool append_newline = true;
    bool interpret_escapes = false;
    bool posixly_correct = cjsh_env::shell_variable_is_set(kPosixlyCorrect);
    if (shell && shell->get_shell_option(ShellOption::XpgEcho)) {
        interpret_escapes = true;
    }
    const bool escapes_only = interpret_escapes && (posixly_correct || config::is_posix_mode());
    bool allow_options =
        !escapes_only && (!posixly_correct || (args.size() > 1 && args[1] == "-n"));

    size_t arg_idx = 1;
    if (allow_options) {
        while (arg_idx < args.size() && is_valid_echo_option(args[arg_idx])) {
            apply_echo_option(args[arg_idx], interpret_escapes, append_newline);
            ++arg_idx;
        }
    }
    interpret_escapes = interpret_escapes || posixly_correct;

    std::string out;
    size_t size = args.size() - arg_idx + 1;
    for (size_t i = arg_idx; i < args.size(); ++i) {
        size += args[i].size();
    }
    out.reserve(size);
    for (size_t i = arg_idx; i < args.size(); ++i) {
        if (i > arg_idx) {
            out += ' ';
        }
        if (!interpret_escapes) {
            out += args[i];
        } else if (!append_with_escapes(out, args[i])) {
            return out;
        }
    }
    if (append_newline) {
        out += '\n';
    }
    return out;
}

int echo_command(const std::vector<std::string>& args) {
    const std::string out = format_echo(args);
    const size_t written = std::fwrite(out.data(), 1, out.size(), stdout);
    // A pipe reader can wait for these bytes before it sends the shell more input.
    return std::fflush(stdout) == 0 && written == out.size() ? 0 : 1;
}
