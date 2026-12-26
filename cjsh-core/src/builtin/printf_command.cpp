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

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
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
// The string that receives the output of `printf -v`, or null for standard output.
static std::string* capture = nullptr;

class ScopedPrintfCapture {
   public:
    explicit ScopedPrintfCapture(std::string& output) : previous_(capture) {
        capture = &output;
    }
    ~ScopedPrintfCapture() {
        capture = previous_;
    }

   private:
    std::string* previous_;
};

static void printf_write(std::string_view text) {
    if (capture != nullptr) {
        capture->append(text);
    } else {
        (void)fwrite(text.data(), 1, text.size(), stdout);
    }
}

static void printf_putchar(int value) {
    if (capture != nullptr) {
        capture->push_back(static_cast<char>(value));
    } else {
        (void)fputc(value, stdout);
    }
}

static void printf_write_spaces(size_t count) {
    static constexpr char kSpaces[64] = {
        ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
        ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
        ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
        ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    while (count > 0) {
        const size_t chunk = std::min(count, sizeof(kSpaces));
        printf_write({kSpaces, chunk});
        count -= chunk;
    }
}

constexpr long long kMaxPrintfFieldWidth = 1'000'000;
constexpr long long kMaxPrintfPrecision = 1'000'000;
constexpr long long kMaxPrintfPositionalIndex = 1024;

std::time_t shell_start_time() {
    static const std::time_t kStart = std::time(nullptr);
    return kStart;
}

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

static void verify_numeric(const char* s, char* end, const char* original) {
    if (s == end) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "printf",
                     std::string("expected a numeric value: ") + original,
                     {}});
        exit_status = 1;
    } else if (errno != 0) {
        print_error({ErrorType::INVALID_ARGUMENT, "printf", std::string(original), {}});
        exit_status = 1;
    } else if (*end != '\0') {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "printf",
                     std::string("value not completely converted: ") + original,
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
    if ((s[0] >= '1' && s[0] <= '9') || (s[0] == '0' && s[1] == '\0')) {
        intmax_t value = 0;
        const auto parsed = std::from_chars(s, s + std::strlen(s), value);
        if (parsed.ec == std::errc() && *parsed.ptr == '\0') {
            return value;
        }
    }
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
            printf_putchar('\a');
            break;
        case 'b':
            printf_putchar('\b');
            break;
        case 'c':
            output_stopped = true;
            break;
        case 'e':
        case 'E':
            printf_putchar('\x1B');
            break;
        case 'f':
            printf_putchar('\f');
            break;
        case 'n':
            printf_putchar('\n');
            break;
        case 'r':
            printf_putchar('\r');
            break;
        case 't':
            printf_putchar('\t');
            break;
        case 'v':
            printf_putchar('\v');
            break;
        default:
            printf_putchar(c);
            break;
    }
}

static void print_unicode_char(uint32_t code) {
    if (code <= 0x7F) {
        printf_putchar(static_cast<int>(code));
    } else if (code <= 0x7FF) {
        printf_putchar(static_cast<int>(0xC0 | (code >> 6)));
        printf_putchar(static_cast<int>(0x80 | (code & 0x3F)));
    } else if (code <= 0xFFFF) {
        printf_putchar(static_cast<int>(0xE0 | (code >> 12)));
        printf_putchar(static_cast<int>(0x80 | ((code >> 6) & 0x3F)));
        printf_putchar(static_cast<int>(0x80 | (code & 0x3F)));
    } else if (code <= 0x10FFFF) {
        printf_putchar(static_cast<int>(0xF0 | (code >> 18)));
        printf_putchar(static_cast<int>(0x80 | ((code >> 12) & 0x3F)));
        printf_putchar(static_cast<int>(0x80 | ((code >> 6) & 0x3F)));
        printf_putchar(static_cast<int>(0x80 | (code & 0x3F)));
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
        printf_putchar(esc_value);
    } else if (is_octal_digit(*p)) {
        for (esc_length = 0, p += octal_0 && *p == '0'; esc_length < 3 && is_octal_digit(*p);
             ++esc_length, ++p) {
            esc_value = esc_value * 8 + from_octal(*p);
        }
        printf_putchar(esc_value);
    } else if (*p != '\0' &&
               (strchr("\\abEefnrtv", *p) != nullptr || *p == (octal_0 ? 'c' : '"'))) {
        // Only a %b operand stops the output with \c, as in Bash and dash. Only the format
        // reads \" as a quote, as in Bash.
        print_esc_char(*p++);
    } else if (*p == 'u' || *p == 'U') {
        char esc_char = *p;
        uint32_t uni_value = 0;
        const int max_digits = esc_char == 'u' ? 4 : 8;

        for (esc_length = 0, ++p; esc_length < max_digits && is_hex_digit(*p); ++esc_length, ++p) {
            uni_value = uni_value * 16 + static_cast<uint32_t>(from_hex_digit(*p));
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

        if (uni_value >= 0xD800 && uni_value <= 0xDFFF) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "printf", "invalid universal character name", {}});
            exit_status = 1;
            output_stopped = true;
            return static_cast<int>(p - escstart - 1);
        }

        print_unicode_char(uni_value);
    } else {
        printf_putchar('\\');
        if (*p) {
            printf_putchar(*p);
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
            printf_putchar(*str);
        }
    }
}

static std::string shell_escape(const std::string& str) {
    if (config::is_bash_mode()) {
        return cjsh_env::quote_backslash_value(str);
    }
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

    std::string result;
    result.reserve(str.size() + 2);
    result += '\'';
    for (char c : str) {
        if (c == '\'') {
            result += "'\\''";
        } else {
            result += c;
        }
    }
    result += '\'';
    return result;
}

template <typename T>
static void printf_value(const char* fmt, T value) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
    if (capture == nullptr) {
        (void)fprintf(stdout, fmt, value);
    } else {
        std::array<char, 256> buffer{};
        const int length = snprintf(buffer.data(), buffer.size(), fmt, value);
        if (length >= static_cast<int>(buffer.size())) {
            const size_t start = capture->size();
            capture->resize(start + static_cast<size_t>(length) + 1);
            (void)snprintf(capture->data() + start, static_cast<size_t>(length) + 1, fmt, value);
            capture->pop_back();
        } else if (length > 0) {
            capture->append(buffer.data(), static_cast<size_t>(length));
        }
    }
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}

static void print_direc(std::string_view flags, char conversion, std::optional<int> field_width,
                        std::optional<int> precision, const char* argument) {
    if (flags.empty() && !field_width && !precision) {
        if (conversion == 's') {
            printf_write(argument ? argument : "");
            return;
        }
        if (conversion == 'd' || conversion == 'i') {
            const long long val = argument ? vstrtoimax(argument) : 0;
            char digits[32];
            const auto parsed = std::to_chars(digits, digits + sizeof(digits), val);
            if (parsed.ec == std::errc()) {
                printf_write({digits, static_cast<size_t>(parsed.ptr - digits)});
                return;
            }
        }
    }

    char stack_fmt[64];
    std::string heap_fmt;
    const char* fmt_ptr = nullptr;
    if (flags.size() <= 24) {
        char* p = stack_fmt;
        *p++ = '%';
        for (char flag : flags) {
            if (flag != '0' || conversion != 's') {
                *p++ = flag;
            }
        }
        if (field_width) {
            p = std::to_chars(p, stack_fmt + sizeof(stack_fmt) - 6, *field_width).ptr;
        }
        if (precision) {
            *p++ = '.';
            p = std::to_chars(p, stack_fmt + sizeof(stack_fmt) - 5, *precision).ptr;
        }
        if (conversion == 'd' || conversion == 'i' || conversion == 'o' || conversion == 'u' ||
            conversion == 'x' || conversion == 'X') {
            *p++ = 'l';
            *p++ = 'l';
            *p++ = conversion;
        } else if (conversion == 'a' || conversion == 'A' || conversion == 'e' ||
                   conversion == 'E' || conversion == 'f' || conversion == 'F' ||
                   conversion == 'g' || conversion == 'G') {
            *p++ = 'L';
            *p++ = conversion;
        } else {
            *p++ = 's';
        }
        *p = '\0';
        fmt_ptr = stack_fmt;
    } else {
        heap_fmt.reserve(flags.size() + 32);
        heap_fmt += '%';
        for (char flag : flags) {
            if (flag != '0' || conversion != 's') {
                heap_fmt += flag;
            }
        }
        if (field_width) {
            heap_fmt += std::to_string(*field_width);
        }
        if (precision) {
            heap_fmt += '.';
            heap_fmt += std::to_string(*precision);
        }
        if (conversion == 'd' || conversion == 'i' || conversion == 'o' || conversion == 'u' ||
            conversion == 'x' || conversion == 'X') {
            heap_fmt += "ll";
            heap_fmt += conversion;
        } else if (conversion == 'a' || conversion == 'A' || conversion == 'e' ||
                   conversion == 'E' || conversion == 'f' || conversion == 'F' ||
                   conversion == 'g' || conversion == 'G') {
            heap_fmt += 'L';
            heap_fmt += conversion;
        } else {
            heap_fmt += 's';
        }
        fmt_ptr = heap_fmt.c_str();
    }

    switch (conversion) {
        case 'd':
        case 'i':
        case 'o':
        case 'u':
        case 'x':
        case 'X': {
            if (conversion == 'd' || conversion == 'i') {
                long long val = argument ? vstrtoimax(argument) : 0;
                printf_value(fmt_ptr, val);
            } else {
                unsigned long long val = argument ? vstrtoumax(argument) : 0;
                printf_value(fmt_ptr, val);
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
            long double val = argument ? vstrtold(argument) : 0.0;
            printf_value(fmt_ptr, val);
            break;
        }
        case 'c': {
            // POSIX: %c writes the first byte of its operand, also for a multibyte character.
            // The operand is not a character code. dash, Bash, and zsh do the same.
            const std::string first(argument != nullptr ? argument : "", 0, 1);
            if (first.empty()) {
                // dash, Bash, ksh, and zsh print a null byte for an empty or absent operand.
                const int width = field_width.value_or(0);
                const bool left = width < 0 || flags.find('-') != std::string_view::npos;
                const std::string padding(static_cast<size_t>(std::max(std::abs(width) - 1, 0)),
                                          ' ');
                printf_write(left ? std::string_view() : padding);
                printf_putchar('\0');
                printf_write(left ? padding : std::string_view());
                break;
            }
            printf_value(fmt_ptr, first.c_str());
            break;
        }
        case 's': {
            const char* val = argument ? argument : "";
            printf_value(fmt_ptr, val);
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

static void get_curr_arg(int pos, arg_cursor& ac) {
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
                return;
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
}

static int print_formatted(const char* format, int argc, char** argv) {
    if (argv == nullptr) {
        argc = 0;  // the caller passes no array when it has no operands
    }
    arg_cursor ac;
    ac.curr_arg = ac.curr_s_arg = ac.end_arg = ac.direc_arg = -1;
    ac.error = false;
    ac.error_msg.clear();
    bool ok[256] = {false};

    for (ac.f = format; *ac.f && !output_stopped; ac.f++) {
        if (*ac.f == '%') {
            ac.f++;

            if (*ac.f == '%') {
                printf_putchar('%');
                continue;
            }

            get_curr_arg(0, ac);
            if (ac.error) {
                report_format_error(ac.error_msg);
                return -1;
            }

            if (*ac.f == 'q') {
                get_curr_arg(3, ac);
                if (ac.error) {
                    report_format_error(ac.error_msg);
                    return -1;
                }
                if (ac.curr_arg >= 0 && ac.curr_arg < argc) {
                    printf_write(shell_escape(argv[ac.curr_arg]));
                }
                continue;
            }

            (void)memset(ok, 0, sizeof(ok));
            ok['a'] = ok['A'] = ok['b'] = ok['c'] = ok['d'] = ok['e'] = ok['E'] = ok['f'] =
                ok['F'] = ok['g'] = ok['G'] = ok['i'] = ok['o'] = ok['q'] = ok['s'] = ok['u'] =
                    ok['x'] = ok['X'] = true;

            const char* flags_start = ac.f;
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

            const std::string_view flags(flags_start, static_cast<size_t>(ac.f - flags_start));
            std::optional<int> field_width;
            if (*ac.f == '*') {
                ac.f++;
                get_curr_arg(1, ac);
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
                if (width_overflow) {
                    report_format_error("field width too large");
                    return -1;
                }
                if (ac.f != width_start) {
                    field_width = static_cast<int>(literal_width);
                }
            }

            std::optional<int> precision;
            if (*ac.f == '.') {
                ok['c'] = false;
                ac.f++;
                if (*ac.f == '*') {
                    ac.f++;
                    get_curr_arg(2, ac);
                    if (ac.error) {
                        report_format_error(ac.error_msg);
                        return -1;
                    }
                    long long precision_value = 0;
                    if (ac.curr_arg >= 0 && ac.curr_arg < argc) {
                        precision_value = vstrtoimax(argv[ac.curr_arg]);
                    }
                    if (precision_value > kMaxPrintfPrecision) {
                        report_format_error("precision too large");
                        return -1;
                    }
                    if (precision_value >= 0) {
                        precision = static_cast<int>(precision_value);
                    }
                } else {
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
                    if (precision_overflow) {
                        report_format_error("precision too large");
                        return -1;
                    }
                    precision = static_cast<int>(literal_precision);
                }
            }

            while (*ac.f && strchr("hlLjzt", *ac.f)) {
                ac.f++;
            }

            if (!config::is_posix_mode() && *ac.f == '(') {
                const char* fmt_start = ac.f + 1;
                const char* close_paren = std::strchr(fmt_start, ')');
                if (close_paren == nullptr || close_paren[1] != 'T') {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "printf",
                                 "invalid conversion specification",
                                 {}});
                    return -1;
                }
                const std::string time_fmt =
                    (close_paren == fmt_start)
                        ? std::string("%X")
                        : std::string(fmt_start, static_cast<size_t>(close_paren - fmt_start));
                ac.f = close_paren + 1;
                get_curr_arg(3, ac);
                if (ac.error) {
                    report_format_error(ac.error_msg);
                    return -1;
                }
                std::time_t epoch = 0;
                if (ac.curr_arg < 0 || ac.curr_arg >= argc || argv[ac.curr_arg][0] == '\0') {
                    epoch = std::time(nullptr);
                } else {
                    const long long raw_val = vstrtoimax(argv[ac.curr_arg]);
                    if (raw_val == -1) {
                        epoch = std::time(nullptr);
                    } else if (raw_val == -2) {
                        epoch = shell_start_time();
                    } else {
                        epoch = static_cast<std::time_t>(raw_val);
                    }
                }
                tzset();
                std::tm local_tm{};
                std::string formatted;
                if (localtime_r(&epoch, &local_tm) != nullptr) {
                    // Guard against empty strftime output so a valid empty format does not loop.
                    const std::string guarded_fmt = time_fmt + "\x01";
                    size_t cap = std::max<size_t>(64, guarded_fmt.size() * 4);
                    for (int attempt = 0; attempt < 8; ++attempt) {
                        std::string buf(cap, '\0');
                        const size_t n =
                            std::strftime(buf.data(), buf.size(), guarded_fmt.c_str(), &local_tm);
                        if (n > 0) {
                            formatted.assign(buf.data(), n - 1);
                            break;
                        }
                        cap *= 2;
                    }
                }
                print_direc(flags, 's', field_width, precision, formatted.c_str());
                continue;
            }

            unsigned char conversion = static_cast<unsigned char>(*ac.f);
            if (!ok[conversion]) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "printf",
                             "invalid conversion specification",
                             {}});
                return -1;
            }

            get_curr_arg(3, ac);
            if (ac.error) {
                report_format_error(ac.error_msg);
                return -1;
            }

            if (conversion == 'b') {
                const char* raw_arg =
                    ac.curr_arg >= 0 && ac.curr_arg < argc ? argv[ac.curr_arg] : "";
                if (flags.empty() && !field_width && !precision) {
                    if (*raw_arg != '\0') {
                        print_esc_string(raw_arg);
                    }
                    if (output_stopped) {
                        break;
                    }
                    continue;
                }
                std::string decoded;
                {
                    const ScopedPrintfCapture scoped_decode(decoded);
                    if (*raw_arg != '\0') {
                        print_esc_string(raw_arg);
                    }
                }
                // Apply byte-based precision and width after escape decoding, as in Bash.
                const size_t out_len =
                    precision ? std::min(decoded.size(), static_cast<size_t>(*precision))
                              : decoded.size();
                const int width = field_width.value_or(0);
                const bool left = width < 0 || flags.find('-') != std::string_view::npos;
                const size_t min_width = static_cast<size_t>(std::abs(width));
                const size_t pad = min_width > out_len ? (min_width - out_len) : 0;
                if (!left && pad > 0) {
                    printf_write_spaces(pad);
                }
                if (out_len > 0) {
                    printf_write({decoded.data(), out_len});
                }
                if (left && pad > 0) {
                    printf_write_spaces(pad);
                }
                if (output_stopped) {
                    break;
                }
            } else if (conversion == 'q') {
                const char* raw_arg =
                    ac.curr_arg >= 0 && ac.curr_arg < argc ? argv[ac.curr_arg] : "";
                const std::string escaped = shell_escape(raw_arg);
                print_direc(flags, 's', field_width, precision, escaped.c_str());
            } else {
                print_direc(flags, static_cast<char>(conversion), field_width, precision,
                            ac.curr_arg >= 0 && ac.curr_arg < argc ? argv[ac.curr_arg] : nullptr);
            }

        } else if (*ac.f == '\\') {
            ac.f += print_esc(ac.f, false);
        } else {
            const char* literal_start = ac.f;
            while (ac.f[1] != '\0' && ac.f[1] != '%' && ac.f[1] != '\\') {
                ++ac.f;
            }
            printf_write({literal_start, static_cast<size_t>(ac.f - literal_start + 1)});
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
             "  \\e, \\E   escape",
             "  \\f       form feed",
             "  \\n       new line",
             "  \\r       carriage return",
             "  \\t       horizontal tab",
             "  \\v       vertical tab",
             "  \\NNN     byte with octal value NNN (1 to 3 digits)",
             "  \\xHH     byte with hexadecimal value HH (1 to 2 digits)",
             "  \\uHHHH   Unicode character with hex value HHHH (1 to 4 digits)",
             "  \\UHHHHHHHH Unicode character with hex value HHHHHHHH (1 to 8 digits)",
             "",
             "  %%       a single %",
             "  %b       ARGUMENT as a string with '\\' escapes interpreted",
             "           In ARGUMENT, \\c stops the output and \\\" is not a sequence.",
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
        if (args.size() < 3) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "printf", "invalid or missing variable name", {}});
            return 2;
        }
        variable = args[2];
        const size_t open_bracket = variable.find('[');
        const bool is_array_target = open_bracket != std::string::npos && variable.back() == ']' &&
                                     open_bracket > 0 && open_bracket + 1 < variable.size() - 1;
        const std::string base_name = is_array_target ? variable.substr(0, open_bracket) : variable;
        if (!is_valid_identifier(base_name)) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, "printf", "invalid or missing variable name", {}});
            return 2;
        }
        if (!readonly_manager_can_assign(base_name, "printf")) {
            return 1;
        }
        format_index = args.size() > 3 && args[3] == "--" ? 4 : 3;
    } else if (args.size() > 1 && args[1] == "--") {
        format_index = 2;
    } else if (args.size() > 1 && args[1].size() > 1 && args[1][0] == '-') {
        print_error({ErrorType::INVALID_ARGUMENT, "printf", "invalid option: " + args[1], {}});
        return 2;
    }
    if (args.size() <= format_index) {
        print_error({ErrorType::INVALID_ARGUMENT, "printf", "missing operand", {}});
        return 2;
    }

    const auto format_output = [&] {
        exit_status = 0;
        output_stopped = false;
        const std::string& format = args[format_index];
        const size_t operand_count = args.size() - (format_index + 1);
        std::array<char*, 16> small_argv{};
        std::vector<char*> large_argv;
        char** argv = nullptr;
        if (operand_count > 0) {
            if (operand_count <= small_argv.size()) {
                for (size_t i = 0; i < operand_count; ++i) {
                    small_argv[i] = const_cast<char*>(args[format_index + 1 + i].c_str());
                }
                argv = small_argv.data();
            } else {
                large_argv.reserve(operand_count);
                for (size_t i = format_index + 1; i < args.size(); ++i) {
                    large_argv.push_back(const_cast<char*>(args[i].c_str()));
                }
                argv = large_argv.data();
            }
        }
        int argc = static_cast<int>(operand_count);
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
        if (capture == nullptr) {
            (void)fflush(stdout);
        }
        return exit_status;
    };

    if (variable.empty()) {
        return format_output();
    }

    int status = 1;
    std::string value;
    try {
        const ScopedPrintfCapture scoped_capture(value);
        status = format_output();
    } catch (const std::bad_alloc&) {
        // Release the partial value first, because the error report allocates memory.
        value = std::string();
        print_error({ErrorType::RUNTIME_ERROR, "printf", "cannot capture formatted output", {}});
        return 1;
    }
    if (!cjsh_env::set_shell_or_local_variable_value(shell.get(), variable, value)) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, "printf", variable + ": cannot assign variable", {}});
        return 1;
    }
    return status;
}
