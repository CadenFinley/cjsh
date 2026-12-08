/*
  script_dispatch.cpp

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

#include "script_dispatch.h"

#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

namespace script_dispatch {

namespace {

std::optional<std::string> interpreter_for_script_extension(const std::filesystem::path& path) {
    std::string extension = string_utils::to_lower_copy(path.extension().string());
    if (extension == ".sh") {
        return std::string("sh");
    }
    if (extension == ".bash") {
        return std::string("bash");
    }
    if (extension == ".zsh") {
        return std::string("zsh");
    }
    if (extension == ".ksh") {
        return std::string("ksh");
    }
    return std::nullopt;
}

bool file_has_shebang(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file) {
        return false;
    }
    char prefix[2] = {0, 0};
    (void)file.read(prefix, 2);
    return file.gcount() == 2 && prefix[0] == '#' && prefix[1] == '!';
}

std::string resolve_script_path(const std::string& command, const char* cached_path) {
    if (command.find('/') != std::string::npos) {
        return command;
    }
    if (cached_path != nullptr && cached_path[0] != '\0') {
        return std::string(cached_path);
    }
    return cjsh_filesystem::resolve_executable_for_execution(command);
}

}  // namespace

void exec_command_file(const std::vector<std::string>& args, const char* cached_path) {
    const bool use_cached_path = cached_path != nullptr && cached_path[0] != '\0';
    auto c_args = cjsh_env::build_exec_argv(args);
    (void)execvp(use_cached_path ? cached_path : args.front().c_str(), c_args.data());
    if (errno != ENOEXEC) {
        return;
    }

    auto script_path = resolve_script_path(args.front(), cached_path);
    if (script_path.empty()) {
        errno = ENOEXEC;
        return;
    }
    // sh, bash, zsh, and ksh read a leading '-' or '+' as an option.
    if (script_path.front() == '-' || script_path.front() == '+') {
        script_path.insert(0, "./");
    }
    std::vector<std::string> shell_args{"sh", std::move(script_path)};
    (void)shell_args.insert(shell_args.end(), args.begin() + 1, args.end());
    auto c_shell_args = cjsh_env::build_exec_argv(shell_args);
    (void)execv("/bin/sh", c_shell_args.data());
    errno = ENOEXEC;
}

std::optional<std::vector<std::string>> build_extension_interpreter_args(
    const std::vector<std::string>& args, const char* cached_path) {
    if (args.empty() || !config::script_extension_interpreter_enabled || config::is_posix_mode()) {
        return std::nullopt;
    }

    auto script_path = resolve_script_path(args.front(), cached_path);
    if (script_path.empty()) {
        return std::nullopt;
    }

    const std::filesystem::path script_fs(script_path);
    auto interpreter = interpreter_for_script_extension(script_fs);
    std::error_code ec;
    if (!interpreter || !std::filesystem::is_regular_file(script_fs, ec) ||
        access(script_path.c_str(), X_OK) != 0 || file_has_shebang(script_fs)) {
        return std::nullopt;
    }

    // sh, bash, zsh, and ksh read a leading '-' or '+' as an option.
    if (script_path.front() == '-' || script_path.front() == '+') {
        script_path.insert(0, "./");
    }
    std::vector<std::string> interpreter_args;
    interpreter_args.reserve(args.size() + 1);
    interpreter_args.push_back(*interpreter);
    interpreter_args.push_back(std::move(script_path));
    if (args.size() > 1) {
        (void)interpreter_args.insert(interpreter_args.end(), args.begin() + 1, args.end());
    }
    return interpreter_args;
}

}  // namespace script_dispatch
