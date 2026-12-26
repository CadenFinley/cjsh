/*
  read_command.cpp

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

#include "read_command.h"

#include "builtin_help.h"
#include "builtin_option_parser.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>  // IWYU pragma: keep
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>
#include <algorithm>
#include <array>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "error_out.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "trap_command.h"

#ifdef __APPLE__
// The standard select rejects a descriptor above FD_SETSIZE. This variant accepts a set of any
// size. The system headers select it with _DARWIN_UNLIMITED_SELECT.
extern "C" int select_any_size(int nfds, fd_set* readable, fd_set* writable, fd_set* errors,
                               struct timeval* timeout) __asm("_select$DARWIN_EXTSN");
#endif

namespace {

constexpr const char* kReadCommandName = "read";
constexpr const char* kDefaultReplyVariable = "REPLY";
constexpr const char* kDefaultDelimiter = "\n";

enum class ReadInputStatus : std::uint8_t {
    Success,
    TimeoutNoData,
    Timeout,
    EndOfFileNoData,
    EndOfFile,
    Error,
};

struct ReadOptions {
    bool raw_mode = false;
    bool exact_nchars = false;
    bool silent = false;
    bool use_readline = false;
    int nchars = -1;
    std::string prompt;
    std::string initial_text;
    std::optional<std::string> array_name;
    std::string delim = kDefaultDelimiter;
    bool has_timeout = false;
    double timeout_seconds = 0.0;
    int input_fd = STDIN_FILENO;
};

class ScopedReadTerminalMode {
   public:
    ScopedReadTerminalMode(int fd, bool silent, bool unbuffered) : fd_(fd) {
        if ((!silent && !unbuffered) || isatty(fd_) == 0 || tcgetattr(fd_, &saved_) != 0) {
            return;
        }
        struct termios updated = saved_;
        if (silent) {
            updated.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        }
        if (unbuffered) {
            updated.c_lflag &= ~static_cast<tcflag_t>(ICANON);
            updated.c_cc[VMIN] = 1;
            updated.c_cc[VTIME] = 0;
        }
        if (tcsetattr(fd_, TCSANOW, &updated) == 0) {
            active_ = true;
        }
    }

    ~ScopedReadTerminalMode() {
        if (active_) {
            (void)tcsetattr(fd_, TCSANOW, &saved_);
        }
    }

    ScopedReadTerminalMode(const ScopedReadTerminalMode&) = delete;
    ScopedReadTerminalMode& operator=(const ScopedReadTerminalMode&) = delete;

   private:
    int fd_{-1};
    struct termios saved_{};
    bool active_{false};
};

const std::vector<std::string>& read_help_lines() {
    static const std::vector<std::string> kHelpLines = {
        "Usage: read [-ers] [-a array] [-d delim] [-i text] [-n nchars] [-N nchars] [-p prompt] "
        "[-t timeout] [-u fd] [name ...]",
        "Read a line from standard input and split it into fields.",
        "With no name or array, assign the record to REPLY without splitting it.",
        "",
        "Options:",
        "  -r            do not allow backslashes to escape any characters",
        "  -s            do not echo input coming from a terminal",
        "  -e            accept for Bash scripts, the terminal supplies the line editing",
        "  -i text       accept for Bash scripts, but fail with -e on a terminal",
        "  -a array      assign each field to an array element",
        "  -p prompt     output PROMPT without a trailing newline before reading",
        "  -n nchars     read up to NCHARS characters before the delimiter",
        "  -N nchars     read exactly NCHARS characters, ignoring the delimiter",
        "  -d delim      continue until the first character of DELIM is read, rather than "
        "newline",
        "  -t timeout    time out after TIMEOUT seconds (fractional allowed)",
        "                A timeout of zero checks readiness without reading input.",
        "  -u fd         read from file descriptor FD instead of standard input"};
    return kHelpLines;
}

void clear_input_stream_state() {
    std::cin.clear();
    clearerr(stdin);
}

// Return 0, or the exit status of `read` for the first error.
int parse_read_options(const std::vector<std::string>& args, size_t& start_index,
                       ReadOptions& options) {
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        args, start_index, kReadCommandName,
        [](char option) {
            return option == 'r' || option == 's' || option == 'e' || option == 'i' ||
                   option == 'a' || option == 'n' || option == 'N' || option == 'p' ||
                   option == 'd' || option == 't' || option == 'u';
        },
        [](char option) {
            return option == 'a' || option == 'i' || option == 'n' || option == 'N' ||
                   option == 'p' || option == 'd' || option == 't' || option == 'u';
        },
        parsed_options);
    if (!options_ok) {
        return 2;
    }

    for (const auto& option : parsed_options) {
        if (config::is_posix_mode() && option.option != 'r' && option.option != 'd') {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "read",
                         "option is disabled in POSIX mode: -" + std::string(1, option.option),
                         {}});
            return 1;
        }
        const std::string option_value = option.value.value_or("");
        switch (option.option) {
            case 'a':
                if (!is_valid_identifier(option_value)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 kReadCommandName,
                                 "invalid identifier: " + option_value,
                                 {}});
                    return 1;
                }
                options.array_name = option_value;
                break;
            case 'r':
                options.raw_mode = true;
                break;
            case 's':
                options.silent = true;
                break;
            case 'e':
                options.use_readline = true;
                break;
            case 'i':
                options.initial_text = option_value;
                break;
            case 'n':
            case 'N':
                if (!numeric_utils::parse_int_strict(option_value, options.nchars) ||
                    options.nchars < 0) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 kReadCommandName,
                                 "invalid number of characters: " + option_value,
                                 {}});
                    return 1;
                }
                options.exact_nchars = (option.option == 'N');
                break;
            case 'p':
                options.prompt = option_value;
                break;
            case 'd':
                options.delim =
                    option_value.empty() ? std::string(1, '\0') : option_value.substr(0, 1);
                break;
            case 't': {
                // like bash, accept digits with one optional fraction. stod would also
                // accept nan, inf, exponents, and trailing text, and a nan or infinite
                // deadline is undefined when converted to a clock duration.
                const bool valid_syntax =
                    !option_value.empty() && option_value != "." &&
                    option_value.find_first_not_of("0123456789.") == std::string::npos &&
                    std::count(option_value.begin(), option_value.end(), '.') <= 1;
                double seconds = 0.0;
                try {
                    seconds = valid_syntax ? std::stod(option_value) : -1.0;
                } catch (const std::exception&) {
                    seconds = -1.0;
                }
                if (seconds < 0.0 || !std::isfinite(seconds)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 kReadCommandName,
                                 "invalid timeout: " + option_value,
                                 {}});
                    return 1;
                }
                // a billion seconds is longer than any session and fits the clock.
                options.timeout_seconds = std::min(seconds, 1e9);
                options.has_timeout = true;
                break;
            }
            case 'u':
                if (!numeric_utils::parse_int_strict(option_value, options.input_fd) ||
                    options.input_fd < 0 || fcntl(options.input_fd, F_GETFD) < 0) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 kReadCommandName,
                                 "invalid file descriptor: " + option_value,
                                 {}});
                    return 1;
                }
                break;
            default:
                break;
        }
    }

    // Without the editor, the result would silently lose the initial text.
    if (options.use_readline && !options.initial_text.empty() && isatty(options.input_fd) != 0) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     kReadCommandName,
                     "-i: initial text is not supported on a terminal",
                     {}});
        return 1;
    }

    return 0;
}

// Ctrl-C ends the read of an interactive shell, as in bash and zsh. A SIGINT trap does not.
bool interrupt_ends_read() {
    return config::interactive_mode && SignalHandler::interrupt_pending() &&
           !trap_manager_has_trap(SIGINT);
}

bool read_interrupted() {
    return SignalHandler::has_pending_termination_signal() ||
           (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) ||
           interrupt_ends_read();
}

int poll_input_events(int input_fd, int timeout_ms) {
    struct pollfd pfd{input_fd, POLLIN, 0};
    int poll_result = 0;
    do {
        poll_result = poll(&pfd, 1, timeout_ms);
    } while (poll_result < 0 && errno == EINTR && !read_interrupted());
    return poll_result > 0 ? pfd.revents : 0;
}

bool input_is_ready(int input_fd) {
    const int events = poll_input_events(input_fd, 0);
#ifdef __APPLE__
    // macOS poll reports POLLNVAL for an open device such as /dev/null. select accepts the device.
    if ((events & POLLNVAL) != 0) {
        // The set has the size that the descriptor needs. Each word holds 32 descriptors.
        std::vector<std::uint32_t> readable(static_cast<size_t>(input_fd) / 32 + 1);
        readable[static_cast<size_t>(input_fd) / 32] |= std::uint32_t{1} << (input_fd % 32);
        struct timeval timeout{};
        return select_any_size(input_fd + 1, reinterpret_cast<fd_set*>(readable.data()), nullptr,
                               nullptr, &timeout) > 0;
    }
#endif
    return (events & (POLLIN | POLLHUP)) != 0;
}

bool wait_for_input(const std::optional<std::chrono::steady_clock::time_point>& deadline,
                    int input_fd) {
    if (!deadline.has_value()) {
        return true;
    }

    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline.value()) {
        return false;
    }

    const auto remaining_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline.value() - now).count();
    if (remaining_ms < 0) {
        return false;
    }

    const int timeout_ms =
        static_cast<int>(std::min<long long>(remaining_ms, std::numeric_limits<int>::max()));

    return poll_input_events(input_fd, timeout_ms) != 0;
}

struct ReadFileCache {
    int fd = -1;
    size_t pos = 0;
    size_t len = 0;
    char data[8192];
};

ReadFileCache g_read_cache;

ReadInputStatus collect_input(const ReadOptions& options, std::string& input) {
    std::optional<std::chrono::steady_clock::time_point> deadline;
    if (options.has_timeout) {
        deadline = std::chrono::steady_clock::now() +
                   std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                       std::chrono::duration<double>(options.timeout_seconds));
    }

    if (options.has_timeout || g_read_cache.fd != options.input_fd) {
        read_command_flush_buffer();
    }

    ScopedReadTerminalMode terminal_mode(options.input_fd, options.silent, options.nchars > 0);

    bool timed_out = false;
    bool reached_eof = false;
    int read_error = 0;
    bool buffered_file = (g_read_cache.fd == options.input_fd);
    if (!buffered_file && !options.has_timeout) {
        struct stat input_stat{};
        // Pipes and terminals must leave subsequent readers' bytes in the kernel.
        // Only seekable regular files can safely restore unread buffered bytes.
        if (fstat(options.input_fd, &input_stat) == 0 && S_ISREG(input_stat.st_mode) &&
            lseek(options.input_fd, 0, SEEK_CUR) >= 0) {
            g_read_cache.fd = options.input_fd;
            g_read_cache.pos = 0;
            g_read_cache.len = 0;
            buffered_file = true;
        }
    }

    if (buffered_file && options.raw_mode && options.nchars < 0 && options.delim.size() == 1) {
        const char delim_char = options.delim[0];
        while (!read_interrupted()) {
            if (g_read_cache.pos == g_read_cache.len) {
                ssize_t count = 0;
                do {
                    count = read(options.input_fd, g_read_cache.data, sizeof(g_read_cache.data));
                } while (count < 0 && errno == EINTR && !read_interrupted());
                if (count == 0) {
                    reached_eof = true;
                    break;
                }
                if (count < 0) {
                    read_error = errno;
                    break;
                }
                g_read_cache.pos = 0;
                g_read_cache.len = static_cast<size_t>(count);
            }
            const char* chunk = g_read_cache.data + g_read_cache.pos;
            const size_t avail = g_read_cache.len - g_read_cache.pos;
            const void* hit = std::memchr(chunk, static_cast<unsigned char>(delim_char), avail);
            if (hit != nullptr) {
                const size_t line_len = static_cast<const char*>(hit) - chunk;
                input.append(chunk, line_len);
                g_read_cache.pos += line_len + 1;
                break;
            }
            input.append(chunk, avail);
            g_read_cache.pos = g_read_cache.len;
        }
        if (delim_char != '\0') {
            (void)input.erase(std::remove(input.begin(), input.end(), '\0'), input.end());
        }
    } else {
        auto read_char = [&](char& out) -> bool {
            if (read_interrupted()) {
                return false;
            }
            if (!wait_for_input(deadline, options.input_fd)) {
                timed_out = true;
                return false;
            }
            if (buffered_file) {
                if (g_read_cache.pos < g_read_cache.len) {
                    out = g_read_cache.data[g_read_cache.pos++];
                    return true;
                }
                ssize_t count = 0;
                do {
                    count = read(options.input_fd, g_read_cache.data, sizeof(g_read_cache.data));
                } while (count < 0 && errno == EINTR && !read_interrupted());
                reached_eof = count == 0;
                if (count <= 0) {
                    if (count < 0) {
                        read_error = errno;
                    }
                    return false;
                }
                g_read_cache.pos = 1;
                g_read_cache.len = static_cast<size_t>(count);
                out = g_read_cache.data[0];
                return true;
            }
            char byte = 0;
            ssize_t count = 0;
            do {
                count = read(options.input_fd, &byte, 1);
            } while (count < 0 &&
                     (errno == EINTR ? !read_interrupted()
                                     : cjsh_filesystem::retry_blocking_read(options.input_fd)));
            reached_eof = count == 0;
            if (count <= 0) {
                if (count < 0) {
                    read_error = errno;
                }
                return false;
            }
            out = byte;
            return true;
        };

        char c = 0;
        int remaining = options.nchars;
        bool escaped = false;
        while (remaining != 0 && read_char(c)) {
            if (!options.exact_nchars && !escaped && options.delim.find(c) != std::string::npos) {
                break;
            }
            // A variable cannot hold a NUL byte, so ignore the byte as Bash and dash do.
            if (c == '\0') {
                continue;
            }
            input += c;
            if (!escaped && !options.raw_mode && c == '\\') {
                escaped = true;
                continue;
            }
            if (remaining > 0 && (!escaped || c != '\n')) {
                --remaining;
            }
            escaped = false;
        }
        if (reached_eof && escaped) {
            input.pop_back();
        }
    }

    if (read_error != 0) {
        read_command_flush_buffer();
        print_error({ErrorType::RUNTIME_ERROR,
                     kReadCommandName,
                     "read error: " + std::string(std::strerror(read_error)),
                     {}});
        return ReadInputStatus::Error;
    }

    if (timed_out) {
        return input.empty() ? ReadInputStatus::TimeoutNoData : ReadInputStatus::Timeout;
    }

    if (reached_eof && input.empty()) {
        return ReadInputStatus::EndOfFileNoData;
    }
    if (reached_eof) {
        return ReadInputStatus::EndOfFile;
    }

    return ReadInputStatus::Success;
}

bool assign_single_variable(const std::string& var_name, const std::string& value, Shell* shell) {
    if (!readonly_manager_can_assign(var_name, kReadCommandName)) {
        return false;
    }
    if (!cjsh_env::set_shell_or_local_variable_value(shell, var_name, value)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     kReadCommandName,
                     var_name + ": cannot assign variable",
                     {}});
        return false;
    }
    return true;
}

bool assign_read_fields(const std::vector<std::string>& args, size_t var_begin, size_t var_count,
                        const std::string& raw, const ReadOptions& options, Shell* shell) {
    std::string unescaped;
    std::vector<bool> quoted;
    const std::string* input_ptr = &raw;
    if (!options.raw_mode) {
        unescaped.reserve(raw.size());
        quoted.reserve(raw.size());
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '\\' && i + 1 < raw.size()) {
                if (raw[++i] != '\n') {
                    unescaped += raw[i];
                    quoted.push_back(true);
                }
            } else {
                unescaped += raw[i];
                quoted.push_back(false);
            }
        }
        input_ptr = &unescaped;
    }
    const std::string& input = *input_ptr;

    if (var_count == 0 && !options.array_name) {
        static const std::string kReplyVar(kDefaultReplyVariable);
        return assign_single_variable(kReplyVar, input, shell);
    }
    if (options.exact_nchars && !options.array_name) {
        for (size_t i = 0; i < var_count; ++i) {
            const std::string& val = (i == 0) ? input : std::string{};
            if (!assign_single_variable(args[var_begin + i], val, shell)) {
                return false;
            }
        }
        return true;
    }
    std::string ifs_storage;
    const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
    if (ifs.empty() && var_count == 1 && !options.array_name) {
        return assign_single_variable(args[var_begin], input, shell);
    }

    std::array<std::pair<size_t, size_t>, 16> stack_fields{};
    std::vector<std::pair<size_t, size_t>> heap_fields;
    size_t field_count = 0;
    auto push_field = [&](size_t begin, size_t end) {
        if (heap_fields.empty() && field_count < stack_fields.size()) {
            stack_fields[field_count++] = {begin, end};
            return;
        }
        if (heap_fields.empty()) {
            heap_fields.reserve(32);
            heap_fields.insert(heap_fields.end(), stack_fields.begin(), stack_fields.end());
        }
        heap_fields.emplace_back(begin, end);
        ++field_count;
    };
    auto get_field = [&](size_t index) -> std::pair<size_t, size_t> {
        return heap_fields.empty() ? stack_fields[index] : heap_fields[index];
    };

    const bool raw_mode = options.raw_mode;
    const size_t input_size = input.size();
    const char* const input_data = input.data();
    const bool multibyte_ifs =
        MB_CUR_MAX > 1 &&
        std::any_of(ifs.begin(), ifs.end(), [](unsigned char ch) { return ch >= 0x80; });

    size_t end = input_size;
    if (!multibyte_ifs) {
        std::array<std::uint8_t, 256> ifs_flags{};
        for (const char ch : ifs) {
            const auto uc = static_cast<unsigned char>(ch);
            ifs_flags[uc] = (ch == ' ' || ch == '\t' || ch == '\n') ? 3U : 1U;
        }
        auto delimiter = [&](size_t pos) {
            return pos < input_size && (raw_mode || !quoted[pos]) &&
                   (ifs_flags[static_cast<unsigned char>(input_data[pos])] & 1U) != 0;
        };
        auto whitespace = [&](size_t pos) {
            return pos < input_size && (raw_mode || !quoted[pos]) &&
                   (ifs_flags[static_cast<unsigned char>(input_data[pos])] & 2U) != 0;
        };

        size_t pos = 0;
        while (whitespace(pos)) {
            ++pos;
        }
        size_t start = pos;
        while (pos < input_size) {
            if (!delimiter(pos)) {
                ++pos;
                continue;
            }
            push_field(start, pos);
            if (whitespace(pos)) {
                while (whitespace(pos)) {
                    ++pos;
                }
                if (delimiter(pos)) {
                    ++pos;
                }
            } else {
                ++pos;
            }
            while (whitespace(pos)) {
                ++pos;
            }
            start = pos;
        }
        if (start < input_size) {
            push_field(start, input_size);
        }
        while (end > 0 && whitespace(end - 1)) {
            --end;
        }
    } else {
        std::vector<std::string_view> ifs_chars;
        std::string_view ifs_remaining = ifs;
        std::mbstate_t ifs_state{};
        while (!ifs_remaining.empty()) {
            const size_t len = string_utils::character_length(ifs_remaining, ifs_state);
            ifs_chars.push_back(ifs_remaining.substr(0, len));
            ifs_remaining.remove_prefix(len);
        }

        struct CharSpan {
            size_t offset;
            size_t length;
            bool is_delimiter;
            bool is_whitespace;
        };
        std::vector<CharSpan> chars;
        chars.reserve(input_size);
        std::mbstate_t input_state{};
        const std::string_view input_view(input_data, input_size);
        for (size_t offset = 0; offset < input_size;) {
            const size_t len =
                string_utils::character_length(input_view.substr(offset), input_state);
            bool char_quoted = false;
            if (!raw_mode) {
                for (size_t b = 0; b < len; ++b) {
                    if (quoted[offset + b]) {
                        char_quoted = true;
                        break;
                    }
                }
            }
            const std::string_view ch = input_view.substr(offset, len);
            const bool is_delim = !char_quoted && std::find(ifs_chars.begin(), ifs_chars.end(),
                                                            ch) != ifs_chars.end();
            const bool is_ws = is_delim && (ch == " " || ch == "\t" || ch == "\n");
            chars.push_back({offset, len, is_delim, is_ws});
            offset += len;
        }

        size_t idx = 0;
        while (idx < chars.size() && chars[idx].is_whitespace) {
            ++idx;
        }
        size_t start_offset = idx < chars.size() ? chars[idx].offset : input_size;
        while (idx < chars.size()) {
            if (!chars[idx].is_delimiter) {
                ++idx;
                continue;
            }
            push_field(start_offset, chars[idx].offset);
            if (chars[idx].is_whitespace) {
                while (idx < chars.size() && chars[idx].is_whitespace) {
                    ++idx;
                }
                if (idx < chars.size() && chars[idx].is_delimiter) {
                    ++idx;
                }
            } else {
                ++idx;
            }
            while (idx < chars.size() && chars[idx].is_whitespace) {
                ++idx;
            }
            start_offset = idx < chars.size() ? chars[idx].offset : input_size;
        }
        if (start_offset < input_size) {
            push_field(start_offset, input_size);
        }
        size_t trim_idx = chars.size();
        while (trim_idx > 0 && chars[trim_idx - 1].is_whitespace) {
            --trim_idx;
        }
        end = trim_idx < chars.size() ? chars[trim_idx].offset : input_size;
    }

    if (options.array_name) {
        const std::string& name = *options.array_name;
        if (!readonly_manager_can_assign(name, kReadCommandName)) {
            return false;
        }
        std::vector<std::string> values;
        values.reserve(field_count);
        for (size_t i = 0; i < field_count; ++i) {
            const auto [begin, field_end] = get_field(i);
            values.emplace_back(input_data + begin, field_end - begin);
        }
        return shell->get_interpreter()->get_variable_manager().set_indexed_array_elements(
            name, values, false);
    }
    std::string field_value;
    for (size_t i = 0; i < var_count; ++i) {
        const std::string& var_name = args[var_begin + i];
        if (i < field_count) {
            const auto [begin, field_stop] = get_field(i);
            const size_t slice_end = (i + 1 == var_count && i + 1 < field_count) ? end : field_stop;
            field_value.assign(input_data + begin, slice_end - begin);
        } else {
            field_value.clear();
        }
        if (!assign_single_variable(var_name, field_value, shell)) {
            return false;
        }
    }
    return true;
}

}  // namespace

void read_command_flush_buffer() {
    if (g_read_cache.fd < 0) {
        return;
    }
    if (g_read_cache.pos < g_read_cache.len) {
        const off_t unread = static_cast<off_t>(g_read_cache.len - g_read_cache.pos);
        (void)lseek(g_read_cache.fd, -unread, SEEK_CUR);
    }
    g_read_cache.fd = -1;
    g_read_cache.pos = 0;
    g_read_cache.len = 0;
}

int read_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, read_help_lines(), BuiltinHelpScanMode::FirstArgument)) {
        return 0;
    }

    if (shell == nullptr) {
        print_error(
            {ErrorType::FATAL_ERROR, kReadCommandName, "shell not initialized properly", {}});
        return 1;
    }

    // POSIX keeps status 1 for the end of input. An error gives a greater status.
    const int error_status = config::is_posix_mode() ? 2 : 1;
    clear_input_stream_state();

    ReadOptions options;
    size_t start_index = 1;
    if (args.size() >= 2 && args[1] == "-r" &&
        (args.size() == 2 || args[2].empty() || args[2][0] != '-')) {
        options.raw_mode = true;
        start_index = 2;
    } else if (args.size() >= 2 && !args[1].empty() && args[1][0] == '-') {
        const int option_status = parse_read_options(args, start_index, options);
        if (option_status != 0) {
            return option_status;
        }
    }
    if (options.has_timeout && options.timeout_seconds == 0.0) {
        read_command_flush_buffer();
        return input_is_ready(options.input_fd) ? 0 : 1;
    }

    const size_t var_count =
        options.array_name || start_index >= args.size() ? 0 : args.size() - start_index;
    for (size_t i = 0; i < var_count; ++i) {
        const std::string& name = args[start_index + i];
        const size_t bracket = name.find('[');
        const bool valid_indexed = !config::is_posix_mode() && bracket != std::string::npos &&
                                   name.back() == ']' && bracket > 0 && bracket + 2 < name.size() &&
                                   is_valid_identifier(name.substr(0, bracket));
        if (!is_valid_identifier(name) && !valid_indexed) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, kReadCommandName, "invalid identifier: " + name, {}});
            return error_status;
        }
    }

    if (!options.prompt.empty() && isatty(options.input_fd) != 0) {
        std::cerr << options.prompt << std::flush;
    }

    std::string input;
    const ReadInputStatus read_status = collect_input(options, input);
    if ((SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) ||
        interrupt_ends_read()) {
        return 128 + SIGINT;
    }
    if (read_status != ReadInputStatus::Success) {
        if (read_status == ReadInputStatus::EndOfFile ||
            read_status == ReadInputStatus::EndOfFileNoData ||
            read_status == ReadInputStatus::Timeout ||
            read_status == ReadInputStatus::TimeoutNoData) {
            const bool assigned =
                assign_read_fields(args, start_index, var_count, input, options, shell);
            // In POSIX mode, an assignment error counts more than the end of input, as in dash.
            if (!assigned && config::is_posix_mode()) {
                return error_status;
            }
        }
        if (read_status == ReadInputStatus::Timeout ||
            read_status == ReadInputStatus::TimeoutNoData) {
            return 128 + SIGALRM;
        }
        return 1;
    }

    return assign_read_fields(args, start_index, var_count, input, options, shell) ? 0
                                                                                   : error_status;
}
