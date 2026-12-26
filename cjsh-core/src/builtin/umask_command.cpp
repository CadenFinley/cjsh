/*
  umask_command.cpp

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

#include "umask_command.h"
#include "builtin_help.h"
#include "builtin_option_parser.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "error_out.h"
#include "shell_dialect.h"

namespace {

std::string format_octal_mode(mode_t mode) {
    std::ostringstream oss;
    oss << std::setfill('0') << std::setw(4) << std::oct << mode;
    return oss.str();
}

std::string format_symbolic_mode(mode_t mask) {
    mode_t perms = (~mask) & 0777;
    std::ostringstream oss;

    oss << "u=";
    if (perms & S_IRUSR) {
        oss << "r";
    }
    if (perms & S_IWUSR) {
        oss << "w";
    }
    if (perms & S_IXUSR) {
        oss << "x";
    }

    oss << ",g=";
    if (perms & S_IRGRP) {
        oss << "r";
    }
    if (perms & S_IWGRP) {
        oss << "w";
    }
    if (perms & S_IXGRP) {
        oss << "x";
    }

    oss << ",o=";
    if (perms & S_IROTH) {
        oss << "r";
    }
    if (perms & S_IWOTH) {
        oss << "w";
    }
    if (perms & S_IXOTH) {
        oss << "x";
    }

    return oss.str();
}

bool parse_octal_mode(const std::string& str, mode_t& result) {
    if (str.empty()) {
        return false;
    }

    for (char c : str) {
        if (c < '0' || c > '7') {
            return false;
        }
    }

    try {
        unsigned long mode = std::stoul(str, nullptr, 8);
        // The file type bits are valid in a mask, as in dash and Bash. The system drops
        // the bits that it does not keep.
        if (mode > 07777) {
            return false;
        }
        result = static_cast<mode_t>(mode);
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_symbolic_mode(const std::string& str, mode_t current_mask, mode_t& result) {
    mode_t new_perms = (~current_mask) & 0777;
    constexpr std::string_view copy_sources = "ogu";

    size_t pos = 0;

    while (pos < str.length()) {
        mode_t who_mask = 0;
        bool has_who = false;

        while (pos < str.length() &&
               (str[pos] == 'u' || str[pos] == 'g' || str[pos] == 'o' || str[pos] == 'a')) {
            has_who = true;
            if (str[pos] == 'u') {
                who_mask |= S_IRWXU;
            } else if (str[pos] == 'g') {
                who_mask |= S_IRWXG;
            } else if (str[pos] == 'o') {
                who_mask |= S_IRWXO;
            } else if (str[pos] == 'a') {
                who_mask = S_IRWXU | S_IRWXG | S_IRWXO;
            }
            pos++;
        }

        if (!has_who) {
            who_mask = S_IRWXU | S_IRWXG | S_IRWXO;
        }

        if (pos >= str.length()) {
            return false;
        }

        // one clause may chain operators, as in u=r+w. each keeps the clause's who.
        do {
            char op = str[pos];
            if (op != '=' && op != '+' && op != '-') {
                return false;
            }
            pos++;

            mode_t class_bits = 0;
            const auto source = copy_sources.find(str[pos]);
            if (source != std::string_view::npos) {
                class_bits = (new_perms >> (3 * source)) & S_IRWXO;
                pos++;
            } else {
                for (; pos < str.length(); ++pos) {
                    if (str[pos] == 'r') {
                        class_bits |= S_IROTH;
                    } else if (str[pos] == 'w') {
                        class_bits |= S_IWOTH;
                    } else if (str[pos] == 'x') {
                        class_bits |= S_IXOTH;
                    } else if (str[pos] == 'X') {
                        class_bits |= (new_perms & (S_IXUSR | S_IXGRP | S_IXOTH)) ? S_IXOTH : 0;
                    } else if (str[pos] != 's' && str[pos] != 't') {
                        break;  // The mask has no set-id or sticky bits.
                    }
                }
            }
            const mode_t perm_bits =
                ((class_bits << 6) | (class_bits << 3) | class_bits) & who_mask;

            if (op == '=') {
                new_perms = (new_perms & ~who_mask) | perm_bits;
            } else if (op == '+') {
                new_perms |= perm_bits;
            } else {
                new_perms &= ~perm_bits;
            }
        } while (pos < str.length() && str[pos] != ',');

        if (pos < str.length() && str[pos] == ',') {
            pos++;
            if (pos >= str.length()) {
                return false;  // a trailing comma starts no clause
            }
        }
    }

    result = (~new_perms) & 0777;
    return true;
}

}  // namespace

int umask_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(
            args,
            {"Usage: umask [-p] [-S] [MODE]", "Display or set the file mode creation mask.", "",
             "  -p        output in a form that can be reused as input",
             "  -S        display in symbolic form (default is octal)", "",
             "MODE can be:", "  Octal:    like 0022 (blocks write for group and others)",
             "  Symbolic: like u=rwx,g=rx,o=rx", "",
             "If MODE is omitted, prints the current mask value.",
             "The mask specifies which permission bits are NOT set on newly created files."},
            BuiltinHelpScanMode::AnyArgument)) {
        return 0;
    }

    mode_t current_mask = umask(0);
    (void)umask(current_mask);

    bool symbolic_output = false;
    bool posix_output = false;
    size_t mode_index = 1;

    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--version") {
            return 0;
        }
    }

    const bool options_ok = builtin_parse_short_options(
        args, mode_index, "umask",
        [&](char option) {
            switch (option) {
                case 'S':
                    symbolic_output = true;
                    return true;
                case 'p':
                    posix_output = true;
                    return true;
                default:
                    return false;
            }
        },
        false);
    if (!options_ok) {
        return 2;
    }

    if (mode_index >= args.size()) {
        if (posix_output) {
            std::cout << (symbolic_output ? "umask -S " : "umask ");
            if (symbolic_output) {
                std::cout << format_symbolic_mode(current_mask);
            } else {
                std::cout << format_octal_mode(current_mask);
            }
            std::cout << '\n';
        } else if (symbolic_output) {
            std::cout << format_symbolic_mode(current_mask) << '\n';
        } else {
            std::cout << format_octal_mode(current_mask) << '\n';
        }
        return 0;
    }

    const std::string& mode_str = args[mode_index];
    mode_t new_mask;

    if (mode_str.find_first_of("=+-") != std::string::npos) {
        if (!parse_symbolic_mode(mode_str, current_mask, new_mask)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "umask", "invalid symbolic mode: " + mode_str, {}});
            return 1;
        }
    } else {
        if (!parse_octal_mode(mode_str, new_mask)) {
            print_error({ErrorType::INVALID_ARGUMENT, "umask", "invalid mode: " + mode_str, {}});
            return 1;
        }
    }

    (void)umask(new_mask);
    // Bash prints the new mask when -S comes with a mode. dash prints nothing.
    if (symbolic_output && config::is_bash_mode()) {
        std::cout << format_symbolic_mode(new_mask) << '\n';
    }

    return 0;
}
