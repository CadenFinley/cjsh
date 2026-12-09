/*
  printf_command.cpp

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

#include "printf_command.h"

#include "builtin_help.h"

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <sstream>
#include <string>
#include <vector>

#include "error_out.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

static int exit_status = 0;
static bool output_stopped = false;
static FILE* output_file = stdout;

class ScopedPrintfOutput {
   public:
    explicit ScopedPrintfOutput(FILE* output) : previous_(output_file) {
        output_file = output;
    }
    ~ScopedPrintfOutput() {
        output_file = previous_;
    }

   private:
    FILE* previous_;
};

static int printf_putchar(int value) {
    return fputc(value, output_file);
}

constexpr long long kMaxPrintfFieldWidth = 1'000'000;
constexpr long long kMaxPrintfPrecision = 1'000'000;
constexpr long long kMaxPrintfPositionalIndex = 1024;

static void report_format_error(const std::string& message) {
    print_error({ErrorType::INVALID_ARGUMENT, "printf", message, {}});
    exit_status = 1;
}

static void report_character_constant_warning() {
    print_error({ErrorType::INVALID_ARGUMENT,
                 ErrorSeverity::WARNING,
                 "printf",
                 "character(s) following character constant have been ignored",
                 {}});
}

static inline bool is_octal_digit(char c) {
    return c >= '0' && c <= '7';
}

static inline int from_octal(char c) {
    return c - '0';
}

static void verify_numeric(const char* s, char* end, const std::string& original) {
    if (s == end) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, "printf", "expected a numeric value: " + original, {}});
        exit_status = 1;
    } else if (errno != 0) {
        print_error({ErrorType::INVALID_ARGUMENT, "printf", original, {}});
        exit_status = 1;
    } else if (*end != '\0') {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "printf",
                     "value not completely converted: " + original,
                     {}});
        exit_status = 1;
    }
}

template <typename Numeric, typename Parser>
Numeric parse_printf_numeric(const char* s, Parser parse) {
    if (!s || !*s) {
        return Numeric{};
    }

    char* end = nullptr;
    Numeric val{};

    if (*s == '"' || *s == '\'') {
        if (s[1] == '\0') {
            return Numeric{};
        }
        char quote = *s;
        unsigned char ch = static_cast<unsigned char>(*++s);
        val = static_cast<Numeric>(ch);

        if (MB_CUR_MAX > 1 && *(s + 1) && *(s + 1) != quote) {
            mbstate_t mbstate;
            (void)memset(&mbstate, 0, sizeof(mbstate));
            wchar_t wc;
            size_t slen = strlen(s);
            size_t bytes = mbrtowc(&wc, s, slen, &mbstate);
            if (bytes > 0 && bytes != (size_t)-1 && bytes != (size_t)-2) {
                val = static_cast<Numeric>(wc);
                s += bytes - 1;
            }
        }

        ++s;
        if (*s != '\0' && *s != quote) {
            report_character_constant_warning();
        }
    } else {
        errno = 0;
        val = static_cast<Numeric>(parse(s, &end));
        verify_numeric(s, end, s);
    }
    return val;
}

static intmax_t vstrtoimax(const char* s) {
    return parse_printf_numeric<intmax_t>(
        s, [](const char* value, char** end) { return strtoll(value, end, 0); });
}

static uintmax_t vstrtoumax(const char* s) {
    return parse_printf_numeric<uintmax_t>(
        s, [](const char* value, char** end) { return strtoull(value, end, 0); });
}

static long double vstrtold(const char* s) {
    return parse_printf_numeric<long double>(
        s, [](const char* value, char** end) { return strtold(value, end); });
}

static void print_esc_char(char c) {
    switch (c) {
        case 'a':
            (void)printf_putchar('\a');
            break;
        case 'b':
            (void)printf_putchar('\b');
            break;
        case 'c':
            output_stopped = true;
            break;
        case 'e':
            (void)printf_putchar('\x1B');
            break;
        case 'f':
            (void)printf_putchar('\f');
            break;
        case 'n':
            (void)printf_putchar('\n');
            break;
        case 'r':
            (void)printf_putchar('\r');
            break;
        case 't':
            (void)printf_putchar('\t');
            break;
        case 'v':
            (void)printf_putchar('\v');
            break;
        default:
            (void)printf_putchar(c);
            break;
    }
}

static void print_unicode_char(uint32_t code) {
    if (code <= 0x7F) {
        (void)printf_putchar(static_cast<int>(code));
    } else if (code <= 0x7FF) {
        (void)printf_putchar(static_cast<int>(0xC0 | (code >> 6)));
        (void)printf_putchar(static_cast<int>(0x80 | (code & 0x3F)));
    } else if (code <= 0xFFFF) {
        (void)printf_putchar(static_cast<int>(0xE0 | (code >> 12)));
        (void)printf_putchar(static_cast<int>(0x80 | ((code >> 6) & 0x3F)));
        (void)printf_putchar(static_cast<int>(0x80 | (code & 0x3F)));
    } else if (code <= 0x10FFFF) {
        (void)printf_putchar(static_cast<int>(0xF0 | (code >> 18)));
        (void)printf_putchar(static_cast<int>(0x80 | ((code >> 12) & 0x3F)));
        (void)printf_putchar(static_cast<int>(0x80 | ((code >> 6) & 0x3F)));
        (void)printf_putchar(static_cast<int>(0x80 | (code & 0x3F)));
    }
}

static int print_esc(const char* escstart, bool octal_0) {
    const char* p = escstart + 1;
    int esc_value = 0;
    int esc_length;

    if (*p == 'x') {
        for (esc_length = 0, ++p; esc_length < 2 && is_hex_digit(*p); ++esc_length, ++p) {
            esc_value = esc_value * 16 + from_hex_digit(*p);
        }
        if (esc_length == 0) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "printf",
                         "missing hexadecimal number in escape",
                         {}});
            exit_status = 1;
            output_stopped = true;
            return static_cast<int>(p - escstart - 1);
        }
        (void)printf_putchar(esc_value);
    } else if (is_octal_digit(*p)) {
        for (esc_length = 0, p += octal_0 && *p == '0'; esc_length < 3 && is_octal_digit(*p);
             ++esc_length, ++p) {
            esc_value = esc_value * 8 + from_octal(*p);
        }
        (void)printf_putchar(esc_value);
    } else if (*p && strchr("\"\\abcefnrtv", *p)) {
        print_esc_char(*p++);
    } else if (*p == 'u' || *p == 'U') {
        char esc_char = *p;
        uint32_t uni_value = 0;

        for (esc_length = (esc_char == 'u' ? 4 : 8), ++p; esc_length > 0; --esc_length, ++p) {
            if (!is_hex_digit(*p)) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "printf",
                             "missing hexadecimal number in escape",
                             {}});
                exit_status = 1;
                output_stopped = true;
                return static_cast<int>(p - escstart - 1);
            }
            uni_value = uni_value * 16 + static_cast<uint32_t>(from_hex_digit(*p));
        }

        if (uni_value >= 0xD800 && uni_value <= 0xDFFF) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "printf", "invalid universal character name", {}});
            exit_status = 1;
            output_stopped = true;
            return static_cast<int>(p - escstart - 1);
        }

        print_unicode_char(uni_value);
    } else {
        (void)printf_putchar('\\');
        if (*p) {
            (void)printf_putchar(*p);
            p++;
        }
    }
    return static_cast<int>(p - escstart - 1);
}

static void print_esc_string(const char* str) {
    for (; *str && !output_stopped; str++) {
        if (*str == '\\') {
            str += print_esc(str, true);
        } else {
            (void)printf_putchar(*str);
        }
    }
}

static std::string shell_escape(const std::string& str) {
    std::ostringstream result;
    bool needs_quotes = false;

    for (char c : str) {
        if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '/' &&
            c != '.' && c != ',') {
            needs_quotes = true;
            break;
        }
    }

    if (!needs_quotes && !str.empty()) {
        return str;
    }

    result << "'";
    for (char c : str) {
        if (c == '\'') {
            result << "'\\''";
        } else {
            result << c;
        }
    }
    result << "'";
    return result.str();
}

template <typename T>
static void printf_value(const std::string& fmt, T value) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
    (void)fprintf(output_file, fmt.c_str(), value);
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}

static void print_direc(const char* start, char conversion, bool have_field_width, int field_width,
                        bool have_precision, int precision, const char* argument) {
    std::ostringstream fmt;
    const char* p = start;

    fmt << "%";
    ++p;

    // skip an n$ argument position. C printf must not read it as a field width.
    const char* digits_end = p;
    while (*digits_end >= '0' && *digits_end <= '9') {
        ++digits_end;
    }
    if (digits_end > p && *digits_end == '$') {
        p = digits_end + 1;
    }

    while (*p && strchr("-+ #0'", *p)) {
        if (*p != '0' || conversion != 's') {
            fmt << *p;
        }
        ++p;
    }

    if (have_field_width) {
        fmt << field_width;

        if (*p == '*') {
            ++p;
        } else {
            while (*p && *p >= '0' && *p <= '9') {
                ++p;
            }
        }
    } else {
        while (*p && *p >= '0' && *p <= '9') {
            fmt << *p++;
        }
    }

    if (*p == '.') {
        if (have_precision) {
            fmt << "." << precision;
            ++p;

            if (*p == '*') {
                ++p;
            } else {
                while (*p && *p >= '0' && *p <= '9') {
                    ++p;
                }
            }
        } else if (p[1] == '*') {
            p += 2;  // a negative * precision counts as omitted
            while (*p && *p >= '0' && *p <= '9') {
                ++p;
            }
            if (*p == '$') {
                ++p;
            }
        } else {
            fmt << *p++;
            while (*p && *p >= '0' && *p <= '9') {
                fmt << *p++;
            }
        }
    }

    while (*p && strchr("hlLjzt", *p)) {
        ++p;
    }

    switch (conversion) {
        case 'd':
        case 'i':
        case 'o':
        case 'u':
        case 'x':
        case 'X': {
            fmt << "ll" << conversion;
            if (conversion == 'd' || conversion == 'i') {
                long long val = argument ? vstrtoimax(argument) : 0;
                printf_value(fmt.str(), val);
            } else {
                unsigned long long val = argument ? vstrtoumax(argument) : 0;
                printf_value(fmt.str(), val);
            }
            break;
        }
        case 'a':
        case 'A':
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G': {
            fmt << "L" << conversion;
            long double val = argument ? vstrtold(argument) : 0.0;
            printf_value(fmt.str(), val);
            break;
        }
        case 'c': {
            // POSIX: %c prints the first character of its operand, not a character code.
            fmt << "s";
            std::string first;
            if (argument != nullptr && argument[0] != '\0') {
                const auto lead = static_cast<unsigned char>(argument[0]);
                const size_t length = lead >= 0xF0 && lead <= 0xF4   ? 4
                                      : lead >= 0xE0 && lead <= 0xEF ? 3
                                      : lead >= 0xC2 && lead <= 0xDF ? 2
                                                                     : 1;
                size_t available = 1;
                while (available < length &&
                       (static_cast<unsigned char>(argument[available]) & 0xC0) == 0x80) {
                    ++available;
                }
                first.assign(argument, available == length ? length : 1);
            }
            printf_value(fmt.str(), first.c_str());
            break;
        }
        case 's': {
            fmt << "s";
            const char* val = argument ? argument : "";
            printf_value(fmt.str(), val);
            break;
        }
    }
}

struct arg_cursor {
    const char* f;
    int curr_arg;
    int curr_s_arg;
    int end_arg;
    int direc_arg;
    bool error;
    std::string error_msg;
};

static arg_cursor get_curr_arg(int pos, arg_cursor ac) {
    ac.error = false;
    ac.error_msg.clear();
    int arg = 0;
    const char* f = ac.f;

    if (pos < 3 && std::isdigit(static_cast<unsigned char>(*f)) != 0) {
        long long value = 0;
        bool overflow = false;
        const char* digit_ptr = f;

        do {
            int digit = *digit_ptr - '0';
            if (!overflow) {
                if (value > (kMaxPrintfPositionalIndex - digit) / 10) {
                    overflow = true;
                } else {
                    value = value * 10 + digit;
                }
            }
            ++digit_ptr;
        } while (std::isdigit(static_cast<unsigned char>(*digit_ptr)) != 0);

        if (*digit_ptr == '$') {
            if (overflow || value <= 0 || value > kMaxPrintfPositionalIndex) {
                ac.error = true;
                ac.error_msg = "positional argument index too large";
                return ac;
            }
            arg = static_cast<int>(value);
            f = digit_ptr;
        }
    }

    if (arg > 0) {
        arg--;
        ac.f = f + 1;
        if (pos == 0) {
            ac.direc_arg = arg;
        }
    } else {
        arg = (pos == 0                      ? (ac.direc_arg = -1)
               : pos < 3 || ac.direc_arg < 0 ? ++ac.curr_s_arg
                                             : ac.direc_arg);
    }

    if (arg >= 0) {
        ac.curr_arg = arg;
        if (arg > ac.end_arg) {
            ac.end_arg = arg;
        }
    }
    return ac;
}

static int print_formatted(const char* format, int argc, char** argv) {
    if (argv == nullptr) {
        argc = 0;  // the caller passes no array when it has no operands
    }
    arg_cursor ac;
    ac.curr_arg = ac.curr_s_arg = ac.end_arg = ac.direc_arg = -1;
    ac.error = false;
    ac.error_msg.clear();
    const char* direc_start;
    bool have_field_width;
    int field_width = 0;
    bool have_precision;
    int precision = 0;
    bool ok[256] = {false};

    for (ac.f = format; *ac.f && !output_stopped; ac.f++) {
        if (*ac.f == '%') {
            direc_start = ac.f;
            ac.f++;
            have_field_width = have_precision = false;

            if (*ac.f == '%') {
                (void)printf_putchar('%');
                continue;
            }

            ac = get_curr_arg(0, ac);
            if (ac.error) {
                report_format_error(ac.error_msg);
                return -1;
            }

            if (*ac.f == 'b') {
                ac = get_curr_arg(3, ac);
                if (ac.error) {
                    report_format_error(ac.error_msg);
                    return -1;
                }
                if (ac.curr_arg >= 0 && ac.curr_arg < argc) {
                    print_esc_string(argv[ac.curr_arg]);
                }
                if (output_stopped) {
                    break;
                }
                continue;
            }

            if (*ac.f == 'q') {
                ac = get_curr_arg(3, ac);
                if (ac.error) {
                    report_format_error(ac.error_msg);
                    return -1;
                }
                if (ac.curr_arg >= 0 && ac.curr_arg < argc) {
                    (void)fputs(shell_escape(argv[ac.curr_arg]).c_str(), output_file);
                }
                continue;
            }

            (void)memset(ok, 0, sizeof(ok));
            ok['a'] = ok['A'] = ok['c'] = ok['d'] = ok['e'] = ok['E'] = ok['f'] = ok['F'] =
                ok['g'] = ok['G'] = ok['i'] = ok['o'] = ok['s'] = ok['u'] = ok['x'] = ok['X'] =
                    true;

            while (*ac.f && strchr("-+ #0'", *ac.f)) {
                switch (*ac.f) {
                    case '\'':
                        ok['a'] = ok['A'] = ok['c'] = ok['e'] = ok['E'] = ok['o'] = ok['s'] =
                            ok['x'] = ok['X'] = false;
                        break;
                    case '#':
                        ok['c'] = ok['d'] = ok['i'] = ok['s'] = ok['u'] = false;
                        break;
                    case '0':
                        ok['c'] = false;
                        break;
                }
                ac.f++;
            }

            if (*ac.f == '*') {
                ac.f++;
                ac = get_curr_arg(1, ac);
                if (ac.error) {
                    report_format_error(ac.error_msg);
                    return -1;
                }
                long long width_value = 0;
                if (ac.curr_arg >= 0 && ac.curr_arg < argc) {
                    width_value = vstrtoimax(argv[ac.curr_arg]);
                }
                // std::llabs(LLONG_MIN) overflows, so compare both bounds.
                if (width_value > kMaxPrintfFieldWidth || width_value < -kMaxPrintfFieldWidth) {
                    report_format_error("field width too large");
                    return -1;
                }
                field_width = static_cast<int>(width_value);
                have_field_width = true;
            } else {
                const char* width_start = ac.f;
                long long literal_width = 0;
                bool width_overflow = false;
                while (std::isdigit(static_cast<unsigned char>(*ac.f)) != 0) {
                    int digit = *ac.f - '0';
                    if (!width_overflow) {
                        if (literal_width > (kMaxPrintfFieldWidth - digit) / 10) {
                            width_overflow = true;
                        } else {
                            literal_width = literal_width * 10 + digit;
                        }
                    }
                    ++ac.f;
                }
                if ((ac.f > width_start) &&
                    (width_overflow || literal_width > kMaxPrintfFieldWidth)) {
                    report_format_error("field width too large");
                    return -1;
                }
            }

            if (*ac.f == '.') {
                ok['c'] = false;
                ac.f++;
                if (*ac.f == '*') {
                    ac.f++;
                    ac = get_curr_arg(2, ac);
                    if (ac.error) {
                        report_format_error(ac.error_msg);
                        return -1;
                    }
                    long long precision_value = 0;
                    if (ac.curr_arg >= 0 && ac.curr_arg < argc) {
                        precision_value = vstrtoimax(argv[ac.curr_arg]);
                        if (precision_value < 0) {
                            precision_value = -1;
                        }
                    }
                    if (precision_value >= 0 && precision_value > kMaxPrintfPrecision) {
                        report_format_error("precision too large");
                        return -1;
                    }
                    precision = static_cast<int>(precision_value);
                    have_precision = precision_value >= 0;
                } else {
                    const char* precision_start = ac.f;
                    long long literal_precision = 0;
                    bool precision_overflow = false;
                    while (std::isdigit(static_cast<unsigned char>(*ac.f)) != 0) {
                        int digit = *ac.f - '0';
                        if (!precision_overflow) {
                            if (literal_precision > (kMaxPrintfPrecision - digit) / 10) {
                                precision_overflow = true;
                            } else {
                                literal_precision = literal_precision * 10 + digit;
                            }
                        }
                        ++ac.f;
                    }
                    if ((ac.f > precision_start) &&
                        (precision_overflow || literal_precision > kMaxPrintfPrecision)) {
                        report_format_error("precision too large");
                        return -1;
                    }
                }
            }

            while (*ac.f && strchr("hlLjzt", *ac.f)) {
                ac.f++;
            }

            unsigned char conversion = static_cast<unsigned char>(*ac.f);
            if (!ok[conversion]) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "printf",
                             "invalid conversion specification",
                             {}});
                return -1;
            }

            ac = get_curr_arg(3, ac);
            if (ac.error) {
                report_format_error(ac.error_msg);
                return -1;
            }

            print_direc(direc_start, static_cast<char>(conversion), have_field_width, field_width,
                        have_precision, precision,
                        ac.curr_arg >= 0 && ac.curr_arg < argc ? argv[ac.curr_arg] : nullptr);

        } else if (*ac.f == '\\') {
            ac.f += print_esc(ac.f, false);
        } else {
            (void)printf_putchar(*ac.f);
        }
    }

    return ac.end_arg + 1;
}

}  // namespace

int printf_command(const std::vector<std::string>& args) {
    if (builtin_handle_help(
            args,
            {"Usage: printf [-v VAR] [--] FORMAT [ARGUMENT]...",
             "Format and print ARGUMENT(s) according to FORMAT.",
             "",
             "  -v VAR   store output in VAR without writing to standard output",
             "FORMAT controls the output as in C printf. Interpreted sequences:",
             "  \\\"       double quote",
             "  \\\\       backslash",
             "  \\a       alert (BEL)",
             "  \\b       backspace",
             "  \\c       produce no further output",
             "  \\e       escape",
             "  \\f       form feed",
             "  \\n       new line",
             "  \\r       carriage return",
             "  \\t       horizontal tab",
             "  \\v       vertical tab",
             "  \\NNN     byte with octal value NNN (1 to 3 digits)",
             "  \\xHH     byte with hexadecimal value HH (1 to 2 digits)",
             "  \\uHHHH   Unicode character with hex value HHHH (4 digits)",
             "  \\UHHHHHHHH Unicode character with hex value HHHHHHHH (8 digits)",
             "",
             "  %%       a single %",
             "  %b       ARGUMENT as a string with '\\' escapes interpreted",
             "  %q       ARGUMENT is printed in shell-quoted format",
             "",
             "All C format specifications ending with diouxXfeEgGaAcs are supported,",
             "with ARGUMENTs converted to proper type first. Variable widths are handled."})) {
        return 0;
    }

    size_t format_index = 1;
    std::string variable;
    if (args.size() > 1 && args[1] == "-v") {
        if (config::is_posix_mode()) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "printf", "-v is not available in POSIX mode", {}});
            return 2;
        }
        if (args.size() < 3 || !is_valid_identifier(args[2])) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "printf", "invalid or missing variable name", {}});
            return 2;
        }
        variable = args[2];
        if (!readonly_manager_can_assign(variable, "printf")) {
            return 1;
        }
        format_index = args.size() > 3 && args[3] == "--" ? 4 : 3;
    } else if (args.size() > 1 && args[1] == "--") {
        format_index = 2;
    }
    if (args.size() <= format_index) {
        print_error({ErrorType::INVALID_ARGUMENT, "printf", "missing operand", {}});
        return 1;
    }

    const auto format_output = [&] {
        exit_status = 0;
        output_stopped = false;
        const std::string& format = args[format_index];
        std::vector<std::string> argv_storage;
        std::vector<char*> argv_ptrs;
        for (size_t i = format_index + 1; i < args.size(); ++i) {
            argv_storage.push_back(args[i]);
        }
        argv_ptrs.reserve(argv_storage.size());
        for (const auto& stored_arg : argv_storage) {
            argv_ptrs.push_back(const_cast<char*>(stored_arg.c_str()));
        }
        int argc = static_cast<int>(argv_ptrs.size());
        char** argv = argv_ptrs.empty() ? nullptr : argv_ptrs.data();
        int args_used;
        do {
            args_used = print_formatted(format.c_str(), argc, argv);
            if (args_used < 0) {
                return 1;
            }
            // Missing operands count as format slots, but do not advance past argv.
            if (output_stopped || args_used >= argc) {
                break;
            }
            argc -= args_used;
            argv += args_used;
        } while (args_used > 0 && argc > 0);
        (void)fflush(output_file);
        return exit_status;
    };

    if (variable.empty()) {
        return format_output();
    }

    FILE* capture = tmpfile();
    if (capture == nullptr) {
        print_error({ErrorType::RUNTIME_ERROR, "printf", "cannot capture formatted output", {}});
        return 1;
    }

    int status = 1;
    {
        ScopedPrintfOutput scoped_output(capture);
        status = format_output();
    }
    if (fflush(capture) != 0 || ferror(capture)) {
        (void)fclose(capture);
        print_error({ErrorType::RUNTIME_ERROR, "printf", "cannot capture formatted output", {}});
        return 1;
    }
    if (fseek(capture, 0, SEEK_SET) != 0) {
        (void)fclose(capture);
        print_error({ErrorType::RUNTIME_ERROR, "printf", "cannot read formatted output", {}});
        return 1;
    }
    std::string value;
    char buffer[4096];
    size_t count = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), capture)) != 0) {
        value.append(buffer, count);
    }
    const bool read_failed = ferror(capture) != 0;
    (void)fclose(capture);
    if (read_failed) {
        print_error({ErrorType::RUNTIME_ERROR, "printf", "cannot read formatted output", {}});
        return 1;
    }
    if (!cjsh_env::set_shell_or_local_variable_value(shell.get(), variable, value)) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, "printf", variable + ": cannot assign variable", {}});
        return 1;
    }
    return status;
}
