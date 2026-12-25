/*
  wait_status_utils.cpp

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

#include "wait_status_utils.h"

#include <string.h>  // IWYU pragma: keep
#include <sys/wait.h>
#include <csignal>
#include <string>

namespace wait_status_utils {

std::string signal_text(int signal_number) {
    // macOS declares strsignal in a private header that <string.h> includes.
    // NOLINTNEXTLINE(misc-include-cleaner)
    const char* text = strsignal(signal_number);
    return text != nullptr ? text : "Signal " + std::to_string(signal_number);
}

std::string signal_message(int status) {
    const bool signaled = WIFSIGNALED(status);
    if (!signaled) {
        return {};
    }
    const int signal_number = WTERMSIG(status);
    if (signal_number == SIGINT || signal_number == SIGPIPE) {
        return {};
    }
    std::string message = signal_text(signal_number);
    if (WCOREDUMP(status)) {
        message += " (core dumped)";
    }
    return message;
}

int to_exit_code(int status, int fallback) {
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return fallback;
}

}  // namespace wait_status_utils
