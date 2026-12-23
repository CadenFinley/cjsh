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
#include <unistd.h>
#include <algorithm>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "error_out.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"

namespace {

constexpr const char* kReadCommandName = "read";
constexpr const char* kDefaultReplyVariable = "REPLY";
constexpr const char* kDefaultDelimiter = "\n";

enum class ReadInputStatus : std::uint8_t {
    Success,
    TimeoutNoData,
    EndOfFileNoData,
    EndOfFile,
    Error,
};

struct ReadOptions {
    bool raw_mode = false;
    int nchars = -1;
    std::string prompt;
    std::optional<std::string> array_name;
    std::string delim = kDefaultDelimiter;
    bool has_timeout = false;
    double timeout_seconds = 0.0;
    int input_fd = STDIN_FILENO;
};

const std::vector<std::string>& read_help_lines() {
    static const std::vector<std::string> kHelpLines = {
        "Usage: read [-r] [-a array] [-p prompt] [-n nchars] [-d delim] [-t timeout] [-u fd] [name "
        "...]",
        "Read a line from standard input and split it into fields.",
        "With no name or array, assign the record to REPLY without splitting it.",
        "",
        "Options:",
        "  -r            do not allow backslashes to escape any characters",
        "  -a array      assign each field to an array element",
        "  -p prompt     output PROMPT without a trailing newline before reading",
        "  -n nchars     read up to NCHARS characters before the delimiter",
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

bool parse_read_options(const std::vector<std::string>& args, size_t& start_index,
                        ReadOptions& options) {
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        args, start_index, kReadCommandName,
        [](char option) {
            return option == 'r' || option == 'a' || option == 'n' || option == 'p' ||
                   option == 'd' || option == 't' || option == 'u';
        },
        [](char option) {
            return option == 'a' || option == 'n' || option == 'p' || option == 'd' ||
                   option == 't' || option == 'u';
        },
        parsed_options);
    if (!options_ok) {
        return false;
    }

    for (const auto& option : parsed_options) {
        if (config::is_posix_mode() && option.option != 'r' && option.option != 'd') {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "read",
                         "option is disabled in POSIX mode: -" + std::string(1, option.option),
                         {}});
            return false;
        }
        const std::string option_value = option.value.value_or("");
        switch (option.option) {
            case 'a':
                if (!is_valid_identifier(option_value)) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 kReadCommandName,
                                 "invalid identifier: " + option_value,
                                 {}});
                    return false;
                }
                options.array_name = option_value;
                break;
            case 'r':
                options.raw_mode = true;
                break;
            case 'n':
                if (!numeric_utils::parse_int_strict(option_value, options.nchars) ||
                    options.nchars < 0) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 kReadCommandName,
                                 "invalid number of characters: " + option_value,
                                 {}});
                    return false;
                }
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
                    return false;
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
                    return false;
                }
                break;
            default:
                break;
        }
    }

    return true;
}

bool read_interrupted() {
    return SignalHandler::has_pending_termination_signal() ||
           (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap());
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
    // macOS can report POLLNVAL for an open device such as /dev/null.
    // shortcut: high descriptors use poll only, extend the fallback if a device needs select.
    if ((events & POLLNVAL) != 0 && input_fd < FD_SETSIZE) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(input_fd, &readable);
        struct timeval timeout{};
        return select(input_fd + 1, &readable, nullptr, nullptr, &timeout) > 0;
    }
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

ReadInputStatus collect_input(const ReadOptions& options, std::string& input) {
    std::optional<std::chrono::steady_clock::time_point> deadline;
    if (options.has_timeout) {
        deadline = std::chrono::steady_clock::now() +
                   std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                       std::chrono::duration<double>(options.timeout_seconds));
    }

    bool timed_out = false;
    bool reached_eof = false;
    int read_error = 0;
    char buffer[4096];
    size_t buffered = 0;
    size_t consumed = 0;
    struct stat input_stat{};
    // Pipes and terminals must leave subsequent readers' bytes in the kernel.
    // Only seekable regular files can safely restore unread buffered bytes.
    const bool buffered_file = !options.has_timeout && fstat(options.input_fd, &input_stat) == 0 &&
                               S_ISREG(input_stat.st_mode) &&
                               lseek(options.input_fd, 0, SEEK_CUR) >= 0;
    if (buffered_file && options.raw_mode && options.nchars < 0 && options.delim.size() == 1) {
        const char delim_char = options.delim[0];
        while (!read_interrupted()) {
            ssize_t count = 0;
            do {
                count = read(options.input_fd, buffer, sizeof(buffer));
            } while (count < 0 && errno == EINTR && !read_interrupted());
            if (count == 0) {
                reached_eof = true;
                break;
            }
            if (count < 0) {
                read_error = errno;
                break;
            }
            buffered = static_cast<size_t>(count);
            const void* hit = std::memchr(buffer, static_cast<unsigned char>(delim_char), buffered);
            if (hit != nullptr) {
                const size_t line_len = static_cast<const char*>(hit) - buffer;
                input.append(buffer, line_len);
                consumed = line_len + 1;
                break;
            }
            input.append(buffer, buffered);
            consumed = buffered;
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
            if (consumed < buffered) {
                out = buffer[consumed++];
                return true;
            }
            ssize_t count = 0;
            do {
                count = read(options.input_fd, buffer, buffered_file ? sizeof(buffer) : 1);
            } while (count < 0 && errno == EINTR && !read_interrupted());
            reached_eof = count == 0;
            if (count <= 0) {
                if (count < 0) {
                    read_error = errno;
                }
                return false;
            }
            buffered = static_cast<size_t>(count);
            consumed = 1;
            out = buffer[0];
            return true;
        };

        char c = 0;
        int remaining = options.nchars;
        bool escaped = false;
        while (remaining != 0 && read_char(c)) {
            if (!escaped && options.delim.find(c) != std::string::npos) {
                break;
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

    if (consumed < buffered &&
        lseek(options.input_fd, -static_cast<off_t>(buffered - consumed), SEEK_CUR) < 0) {
        print_error({ErrorType::RUNTIME_ERROR,
                     kReadCommandName,
                     "could not restore the input file position",
                     {}});
        return ReadInputStatus::Error;
    }

    if (read_error != 0) {
        print_error({ErrorType::RUNTIME_ERROR,
                     kReadCommandName,
                     "read error: " + std::string(std::strerror(read_error)),
                     {}});
        return ReadInputStatus::Error;
    }

    if (timed_out && input.empty()) {
        return ReadInputStatus::TimeoutNoData;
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
        print_error(
            {ErrorType::FATAL_ERROR, kReadCommandName, "shell not initialized properly", {}});
        return false;
    }
    return true;
}

std::string join_remaining_fields(const std::vector<std::string>& fields, size_t start_index) {
    std::string joined;
    for (size_t i = start_index; i < fields.size(); ++i) {
        if (i > start_index) {
            joined += ' ';
        }
        joined += fields[i];
    }
    return joined;
}

bool assign_fields_to_variables(const std::vector<std::string>& args, size_t var_begin,
                                size_t var_count, const std::vector<std::string>& fields,
                                Shell* shell) {
    for (size_t i = 0; i < var_count; ++i) {
        const std::string& var_name = args[var_begin + i];
        if (!readonly_manager_can_assign(var_name, kReadCommandName)) {
            return false;
        }

        std::string value;
        if (i < fields.size()) {
            const bool is_last_var = i == var_count - 1;
            const bool has_extra_fields = fields.size() > var_count;
            if (is_last_var && has_extra_fields) {
                value = join_remaining_fields(fields, i);
            } else {
                value = fields[i];
            }
        }

        if (!cjsh_env::set_shell_or_local_variable_value(shell, var_name, value)) {
            print_error(
                {ErrorType::FATAL_ERROR, kReadCommandName, "shell not initialized properly", {}});
            return false;
        }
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
    const std::string ifs = cjsh_env::get_ifs_delimiters();
    if (ifs.empty() && var_count == 1 && !options.array_name) {
        return assign_single_variable(args[var_begin], input, shell);
    }
    auto delimiter = [&](size_t pos) {
        return pos < input.size() && (options.raw_mode || !quoted[pos]) &&
               ifs.find(input[pos]) != std::string::npos;
    };
    auto whitespace = [&](size_t pos) {
        return delimiter(pos) && (input[pos] == ' ' || input[pos] == '\t' || input[pos] == '\n');
    };
    std::vector<std::pair<size_t, size_t>> fields;
    size_t pos = 0;
    while (whitespace(pos)) {
        ++pos;
    }
    size_t start = pos;
    while (pos < input.size()) {
        if (!delimiter(pos)) {
            ++pos;
            continue;
        }
        fields.emplace_back(start, pos);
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
    if (start < input.size()) {
        fields.emplace_back(start, input.size());
    }
    if (options.array_name) {
        const std::string& name = *options.array_name;
        if (!readonly_manager_can_assign(name, kReadCommandName)) {
            return false;
        }
        std::vector<std::string> values;
        values.reserve(fields.size());
        for (const auto& [begin, end] : fields) {
            values.push_back("[" + std::to_string(values.size()) +
                             "]=" + input.substr(begin, end - begin));
        }
        return shell->get_interpreter()->get_variable_manager().assign_array_literal(name, values);
    }
    size_t end = input.size();
    while (end > 0 && whitespace(end - 1)) {
        --end;
    }
    std::vector<std::string> values(var_count);
    for (size_t i = 0; i < var_count && i < fields.size(); ++i) {
        const size_t field_end =
            i + 1 == var_count && i + 1 < fields.size() ? end : fields[i].second;
        values[i] = input.substr(fields[i].first, field_end - fields[i].first);
    }
    return assign_fields_to_variables(args, var_begin, var_count, values, shell);
}

}  // namespace

int read_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(args, read_help_lines(), BuiltinHelpScanMode::FirstArgument)) {
        return 0;
    }

    if (shell == nullptr) {
        print_error(
            {ErrorType::FATAL_ERROR, kReadCommandName, "shell not initialized properly", {}});
        return 1;
    }

    clear_input_stream_state();

    ReadOptions options;
    size_t start_index = 1;
    if (args.size() >= 2 && args[1] == "-r" &&
        (args.size() == 2 || args[2].empty() || args[2][0] != '-')) {
        options.raw_mode = true;
        start_index = 2;
    } else if (args.size() >= 2 && !args[1].empty() && args[1][0] == '-' &&
               !parse_read_options(args, start_index, options)) {
        return 1;
    }
    if (options.has_timeout && options.timeout_seconds == 0.0) {
        return input_is_ready(options.input_fd) ? 0 : 1;
    }

    const size_t var_count =
        options.array_name || start_index >= args.size() ? 0 : args.size() - start_index;
    for (size_t i = 0; i < var_count; ++i) {
        const std::string& name = args[start_index + i];
        const size_t bracket = name.find('[');
        const bool valid_indexed = bracket != std::string::npos && name.back() == ']' &&
                                   bracket > 0 && bracket + 2 < name.size() &&
                                   is_valid_identifier(name.substr(0, bracket));
        if (!is_valid_identifier(name) && !valid_indexed) {
            print_error(
                {ErrorType::INVALID_ARGUMENT, kReadCommandName, "invalid identifier: " + name, {}});
            return 1;
        }
    }

    if (!options.prompt.empty()) {
        std::cout << options.prompt << std::flush;
    }

    std::string input;
    const ReadInputStatus read_status = collect_input(options, input);
    if (SignalHandler::startup_interrupted() && !SignalHandler::executing_trap()) {
        return 128 + SIGINT;
    }
    if (read_status != ReadInputStatus::Success) {
        if (read_status == ReadInputStatus::EndOfFile ||
            read_status == ReadInputStatus::EndOfFileNoData) {
            (void)assign_read_fields(args, start_index, var_count, input, options, shell);
        }
        return 1;
    }

    return assign_read_fields(args, start_index, var_count, input, options, shell) ? 0 : 1;
}
