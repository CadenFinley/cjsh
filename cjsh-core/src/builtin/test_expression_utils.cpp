/*
  test_expression_utils.cpp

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

#include "test_expression_utils.h"

#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace test_expression_utils {

bool is_unary_operator(const std::string& op) {
    return op == "-z" || op == "-n" || op == "-e" || op == "-a" || op == "-f" || op == "-d" ||
           op == "-r" || op == "-w" || op == "-x" || op == "-s" || op == "-L" || op == "-h" ||
           op == "-p" || op == "-b" || op == "-c" || op == "-S" || op == "-u" || op == "-g" ||
           op == "-k" || op == "-O" || op == "-G" || op == "-N" || op == "-t";
}

bool evaluate_unary_operator(const std::string& op, const std::string& arg) {
    struct stat st;
    if (op == "-z") {
        return arg.empty();
    }
    if (op == "-n") {
        return !arg.empty();
    }
    if (op == "-e" || op == "-a") {
        return access(arg.c_str(), F_OK) == 0;
    }
    if (op == "-f") {
        return stat(arg.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }
    if (op == "-d") {
        return stat(arg.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    }
    if (op == "-r") {
        return access(arg.c_str(), R_OK) == 0;
    }
    if (op == "-w") {
        return access(arg.c_str(), W_OK) == 0;
    }
    if (op == "-x") {
        return access(arg.c_str(), X_OK) == 0;
    }
    if (op == "-s") {
        return stat(arg.c_str(), &st) == 0 && st.st_size > 0;
    }
    if (op == "-L" || op == "-h") {
        return lstat(arg.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
    }
    if (op == "-p") {
        return stat(arg.c_str(), &st) == 0 && S_ISFIFO(st.st_mode);
    }
    if (op == "-b") {
        return stat(arg.c_str(), &st) == 0 && S_ISBLK(st.st_mode);
    }
    if (op == "-c") {
        return stat(arg.c_str(), &st) == 0 && S_ISCHR(st.st_mode);
    }
    if (op == "-S") {
        return stat(arg.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    }
    if (op == "-u") {
        return stat(arg.c_str(), &st) == 0 && (st.st_mode & S_ISUID) != 0;
    }
    if (op == "-g") {
        return stat(arg.c_str(), &st) == 0 && (st.st_mode & S_ISGID) != 0;
    }
    if (op == "-k") {
        return stat(arg.c_str(), &st) == 0 && (st.st_mode & S_ISVTX) != 0;
    }
    if (op == "-O") {
        return stat(arg.c_str(), &st) == 0 && st.st_uid == geteuid();
    }
    if (op == "-G") {
        return stat(arg.c_str(), &st) == 0 && st.st_gid == getegid();
    }
    if (op == "-N") {
        if (stat(arg.c_str(), &st) != 0) {
            return false;
        }
#ifdef __APPLE__
        return st.st_mtime > st.st_atime ||
               (st.st_mtime == st.st_atime && st.st_mtimespec.tv_nsec > st.st_atimespec.tv_nsec);
#else
        return st.st_mtime > st.st_atime ||
               (st.st_mtime == st.st_atime && st.st_mtim.tv_nsec > st.st_atim.tv_nsec);
#endif
    }
    if (op == "-t") {
        try {
            return isatty(std::stoi(arg));
        } catch (...) {
            return false;
        }
    }
    return false;
}

std::optional<bool> evaluate_file_comparison(const std::string& left, const std::string& op,
                                             const std::string& right) {
    if (op != "-ef" && op != "-nt" && op != "-ot") {
        return std::nullopt;
    }
    struct stat left_stat{}, right_stat{};
    if (stat(left.c_str(), &left_stat) != 0) {
        return op == "-ot" && stat(right.c_str(), &right_stat) == 0;
    }
    if (stat(right.c_str(), &right_stat) != 0) {
        return op == "-nt";
    }
    if (op == "-ef") {
        return left_stat.st_dev == right_stat.st_dev && left_stat.st_ino == right_stat.st_ino;
    }
#ifdef __APPLE__
    const auto left_time = std::make_pair(left_stat.st_mtime, left_stat.st_mtimespec.tv_nsec);
    const auto right_time = std::make_pair(right_stat.st_mtime, right_stat.st_mtimespec.tv_nsec);
#else
    const auto left_time = std::make_pair(left_stat.st_mtime, left_stat.st_mtim.tv_nsec);
    const auto right_time = std::make_pair(right_stat.st_mtime, right_stat.st_mtim.tv_nsec);
#endif
    return op == "-nt" ? left_time > right_time : left_time < right_time;
}

namespace {
bool is_numeric_comparison_operator(const std::string& op) {
    return op == "-eq" || op == "-ne" || op == "-lt" || op == "-le" || op == "-gt" || op == "-ge";
}

bool parse_decimal_prefix(const std::string& text, long long& value) {
    const char* begin = text.c_str();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec == std::errc{} && result.ptr == end) {
        return true;
    }

    // Preserve the original rules for whitespace, signs, and numeric prefixes.
    char* tail = nullptr;
    errno = 0;
    value = std::strtoll(begin, &tail, 10);
    return tail != begin && errno != ERANGE;
}
}  // namespace

std::optional<bool> evaluate_numeric_comparison(const std::string& left, const std::string& op,
                                                const std::string& right) {
    if (!is_numeric_comparison_operator(op)) {
        return std::nullopt;
    }

    long long left_val = 0;
    long long right_val = 0;
    if (!parse_decimal_prefix(left, left_val) || !parse_decimal_prefix(right, right_val)) {
        return false;
    }

    if (op == "-eq") {
        return left_val == right_val;
    }
    if (op == "-ne") {
        return left_val != right_val;
    }
    if (op == "-lt") {
        return left_val < right_val;
    }
    if (op == "-le") {
        return left_val <= right_val;
    }
    if (op == "-gt") {
        return left_val > right_val;
    }
    return left_val >= right_val;
}

}  // namespace test_expression_utils
