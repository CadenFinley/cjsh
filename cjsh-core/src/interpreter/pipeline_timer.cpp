/*
  pipeline_timer.cpp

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

#include "pipeline_timer.h"

#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>

#include "error_out.h"
#include "shell_env.h"

namespace {

constexpr std::int64_t kSecond = 1000000;

// Write a time in microseconds with PRECISION digits, as 0.012 or 0m0.012s.
std::string format_time(std::int64_t time, size_t precision, bool minutes) {
    std::string text;
    if (minutes) {
        text = std::to_string(time / (60 * kSecond)) + 'm';
        time %= 60 * kSecond;
    }
    text += std::to_string(time / kSecond);
    if (precision > 0) {
        const std::string digits = std::to_string(kSecond + time % kSecond);
        text += std::localeconv()->decimal_point;
        text += digits.substr(1, precision);
    }
    if (minutes) {
        text += 's';
    }
    return text;
}

}  // namespace

PipelineTimer::PipelineTimer(bool posix_format)
    : posix_format_(posix_format),
      owner_(getpid()),
      cpu_start_(cpu_time()),
      start_(std::chrono::steady_clock::now()) {
}

PipelineTimer::~PipelineTimer() {
    // A child that unwinds the stack of its parent does not own the timer.
    if (getpid() != owner_) {
        return;
    }
    try {
        print();
    } catch (const std::exception&) {
        // The command keeps its result without the report.
    }
}

PipelineTimer::CpuTime PipelineTimer::cpu_time() {
    CpuTime total{0, 0};
    for (const int who : {RUSAGE_SELF, RUSAGE_CHILDREN}) {
        struct rusage usage{};
        if (getrusage(who, &usage) == 0) {
            total.user += usage.ru_utime.tv_sec * kSecond + usage.ru_utime.tv_usec;
            total.system += usage.ru_stime.tv_sec * kSecond + usage.ru_stime.tv_usec;
        }
    }
    return total;
}

void PipelineTimer::print() const {
    const std::int64_t real = std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now() - start_)
                                  .count();
    const CpuTime now = cpu_time();
    const std::int64_t user = now.user - cpu_start_.user;
    const std::int64_t system = now.system - cpu_start_.system;

    std::string format = "\nreal\t%3lR\nuser\t%3lU\nsys\t%3lS";
    if (posix_format_) {
        format = "real %2R\nuser %2U\nsys %2S";
    } else if (cjsh_env::shell_variable_is_set("TIMEFORMAT")) {
        format = cjsh_env::get_shell_variable_value("TIMEFORMAT");
        if (format.empty()) {
            return;
        }
    }

    std::string text;
    for (size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%' || i + 1 == format.size()) {
            text += format[i];
            continue;
        }
        ++i;
        if (format[i] == '%') {
            text += '%';
            continue;
        }
        if (format[i] == 'P') {
            const std::int64_t percent =
                real > 0 ? std::min<std::int64_t>((user + system) * 10000 / real, 10000) : 0;
            text += format_time(percent * (kSecond / 100), 2, false);
            continue;
        }
        size_t precision = 3;
        if (format[i] >= '0' && format[i] <= '9') {
            precision = std::min<size_t>(static_cast<size_t>(format[i++] - '0'), 6);
        }
        const bool minutes = i < format.size() && format[i] == 'l';
        i += minutes ? 1 : 0;
        const std::string_view type =
            std::string_view(format).substr(std::min(i, format.size()), 1);
        if (type == "R" || type == "E") {
            text += format_time(real, precision, minutes);
        } else if (type == "U") {
            text += format_time(user, precision, minutes);
        } else if (type == "S") {
            text += format_time(system, precision, minutes);
        } else {
            print_error({ErrorType::UNKNOWN_ERROR,
                         "",
                         "TIMEFORMAT: `" + std::string(type) + "': invalid format character",
                         {}});
            return;
        }
    }
    std::cout.flush();
    std::cerr << text + '\n' << std::flush;
}
