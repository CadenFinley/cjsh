/*
  cd_command.cpp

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

#include "cd_command.h"

#include <unistd.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "builtin_help.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "suggestion_utils.h"

namespace {

// The shell expands an unquoted tilde before cd runs. A ~ that reaches cd was quoted or came
// from an expansion, so it names a directory, as in each reference shell. The same applies
// to -/ outside the native dialect, where it starts a path below the previous directory.
bool operand_names_directory(const std::string& operand) {
    if (operand == "~" || operand.rfind("~/", 0) == 0) {
        return true;
    }
    return operand.rfind("-/", 0) == 0 && (config::is_posix_mode() || config::is_bash_mode());
}

std::filesystem::path find_cdpath_target(const std::string& directory,
                                         const std::string& current_directory, bool from_home) {
    const auto first_component = std::string_view(directory).substr(0, directory.find('/'));
    if (directory.empty() || directory.front() == '/' || first_component == "." ||
        first_component == ".." ||
        (!from_home && first_component == "-" && !operand_names_directory(directory))) {
        return {};
    }

    const std::string cdpath = cjsh_env::get_shell_variable_value("CDPATH");
    if (cdpath.empty()) {
        return {};
    }

    for (size_t start = 0;;) {
        const size_t end = cdpath.find(':', start);
        const std::string entry = cdpath.substr(start, end - start);
        auto candidate = std::filesystem::path(current_directory) / entry / directory;
        std::error_code error;
        if (std::filesystem::is_directory(candidate, error)) {
            return entry.empty() ? std::filesystem::path{} : candidate;
        }
        if (end == std::string::npos) {
            return {};
        }
        start = end + 1;
    }
}

}  // namespace

int cd_command(const std::vector<std::string>& args, std::string& current_directory,
               std::string& previous_directory, Shell* shell) {
    if (builtin_handle_help(args, {"Usage: cd [-L|-P] [-e] [DIR]", "Change the current directory.",
                                   "Use '-' to switch to the previous directory.",
                                   "-L keeps logical paths (default).",
                                   "-P resolves symbolic links to physical paths.",
                                   "With -P, -e returns 1 if the new physical path is unknown."})) {
        return 0;
    }

    bool logical_mode = shell == nullptr || !shell->get_shell_option(ShellOption::Physical);
    bool check_physical_path = false;
    size_t operand_index = 1;

    while (operand_index < args.size()) {
        const std::string& token = args[operand_index];

        if (token == "--") {
            ++operand_index;
            break;
        }

        if (token == "-") {
            break;
        }

        if (token == "-L" || token == "--logical") {
            logical_mode = true;
            ++operand_index;
            continue;
        }

        if (token == "-P" || token == "--physical") {
            logical_mode = false;
            ++operand_index;
            continue;
        }

        if (token.size() > 1 && token[0] == '-' && token[1] != '-') {
            bool valid = true;
            for (size_t i = 1; i < token.size(); ++i) {
                if (token[i] == 'L') {
                    logical_mode = true;
                } else if (token[i] == 'P') {
                    logical_mode = false;
                } else if (token[i] == 'e') {
                    check_physical_path = true;
                } else {
                    valid = false;
                    break;
                }
            }

            if (valid) {
                ++operand_index;
                continue;
            }
        }

        if (!token.empty() && token[0] == '-') {
            print_error({ErrorType::UNKNOWN_ERROR,
                         ErrorSeverity::INFO,
                         "cd",
                         "invalid option: " + token,
                         {}});
            return 2;
        }

        break;
    }

    if (args.size() > operand_index + 1) {
        ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                           "cd",
                           "too many arguments",
                           {"Usage: cd [-L|-P] [-e] [directory]"}};
        print_error(error);
        return 2;
    }

    const bool require_physical_path = check_physical_path && !logical_mode;
    const int error_status = require_physical_path ? 2 : 1;
    const std::string operand = args.size() > operand_index ? args[operand_index] : "";
    if (args.size() > operand_index && operand.empty()) {
        print_error({ErrorType::INVALID_ARGUMENT, "cd", "empty directory operand", {}});
        return error_status;
    }
    const bool from_home = args.size() == operand_index && cjsh_env::shell_variable_is_set("HOME");
    const auto directory = from_home ? cjsh_env::get_shell_variable_value("HOME") : operand;
    const auto cdpath_target =
        find_cdpath_target(directory, logical_mode ? current_directory : ".", from_home);
    std::string target = cdpath_target.empty() ? directory : cdpath_target.string();
    if (from_home && cdpath_target.empty()) {
        // HOME can contain a relative path named "-" or "~".
        target = (std::filesystem::path(".") / directory).string();
    } else if (cdpath_target.empty() && operand_names_directory(operand)) {
        target = "./" + operand;
    }
    if (operand == "-") {
        target = cjsh_env::get_shell_variable_value("OLDPWD");
        if (target.empty()) {
            print_error({ErrorType::RUNTIME_ERROR, "cd", "OLDPWD is empty or unset", {}});
            return error_status;
        }
        if (!std::filesystem::path(target).is_absolute()) {
            target = "./" + target;
        }
    }

    bool from_variable = false;
    if (operand != "-" && shell->get_shell_option(ShellOption::CdableVars) &&
        is_valid_identifier(operand)) {
        std::error_code error;
        const auto path = std::filesystem::path(current_directory) / target;
        const std::string value = cjsh_env::get_shell_variable_value(operand);
        if (!std::filesystem::exists(path, error) && cjsh_env::shell_variable_is_set(operand)) {
            if (value.empty()) {
                std::cout << '\n';
                return 0;
            }
            target = value;
            from_variable = true;
        }
    }

    std::error_code physical_path_error;
    if (change_directory(target, current_directory, previous_directory, shell, logical_mode,
                         &physical_path_error) != 0) {
        return error_status;
    }
    if (require_physical_path && physical_path_error) {
        print_error(
            {ErrorType::RUNTIME_ERROR,
             "cd",
             "cannot determine the physical working directory: " + physical_path_error.message(),
             {}});
        return 1;
    }
    if (from_variable) {
        std::cout << target << '\n';
    } else if (!physical_path_error && (operand == "-" || !cdpath_target.empty())) {
        std::cout << current_directory << '\n';
    }
    return 0;
}

namespace {

std::string normalize_logical_directory(const std::filesystem::path& path) {
    std::string normalized = path.lexically_normal().string();
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }
    // POSIX keeps exactly two leading slashes, because a system can give them a meaning.
    const std::string& raw = path.native();
    if (raw.rfind("//", 0) == 0 && raw.rfind("///", 0) != 0 && normalized.rfind("//", 0) != 0 &&
        normalized.rfind('/', 0) == 0) {
        normalized.insert(normalized.begin(), '/');
    }
    return normalized;
}

bool logical_components_exist(const std::filesystem::path& path) {
    std::filesystem::path prefix = path.root_path();
    for (const auto& component : path.relative_path()) {
        if (component == ".") {
            continue;
        }
        if (component == "..") {
            std::error_code error;
            if (!std::filesystem::is_directory(prefix, error) || error) {
                return false;
            }
            if (prefix.has_relative_path()) {
                prefix = prefix.parent_path();
            }
            continue;
        }
        prefix /= component;
    }
    return true;
}

}  // namespace

int change_directory(const std::string& dir, std::string& current_directory,
                     std::string& previous_directory, Shell* shell, bool logical_mode,
                     std::error_code* physical_path_error) {
    std::string target_dir = dir;
    std::string requested_dir = dir;

    if (target_dir.empty() || target_dir == "~") {
        if (!cjsh_env::shell_variable_is_set("HOME")) {
            ErrorInfo error = {
                ErrorType::RUNTIME_ERROR, "cd", "HOME environment variable is not set", {}};
            print_error(error);
            return 1;
        }
        target_dir = "~";
        requested_dir = "~";
    }

    if ((target_dir == "-") && previous_directory.empty()) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "cd", "No previous directory", {}};
        print_error(error);
        return 1;
    }

    if (target_dir.rfind("-/", 0) == 0 && previous_directory.empty()) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "cd", "No previous directory", {}};
        print_error(error);
        return 1;
    }

    std::filesystem::path dir_path;

    try {
        dir_path = cjsh_filesystem::expand_shell_path_token(
            target_dir, logical_mode ? current_directory : "", previous_directory);
        if (dir_path.empty()) {
            ErrorInfo error = {
                ErrorType::FILE_NOT_FOUND, "cd", requested_dir + ": no such file or directory", {}};
            print_error(error);
            return 1;
        }

        if (logical_mode && !logical_components_exist(dir_path)) {
            std::vector<std::string> suggestions;
            if (shell && shell->get_interactive_mode() && config::smart_cd_enabled() &&
                config::error_suggestions_enabled && !config::minimal_mode &&
                !config::secure_mode) {
                suggestions =
                    suggestion_utils::generate_cd_suggestions(requested_dir, current_directory);
            }
            print_error({ErrorType::FILE_NOT_FOUND, "cd",
                         requested_dir + ": no such file or directory", suggestions});
            return 1;
        }

        if (logical_mode) {
            dir_path = normalize_logical_directory(dir_path);
        }

        // like bash, report the system error for a path that cd cannot inspect.
        std::error_code status_error;
        const std::filesystem::file_status status = std::filesystem::status(dir_path, status_error);
        if (status_error && status_error != std::errc::no_such_file_or_directory) {
            print_error({ErrorType::UNKNOWN_ERROR,
                         "cd",
                         requested_dir + ": " + status_error.message(),
                         {}});
            return 1;
        }

        if (!std::filesystem::exists(status)) {
            std::vector<std::string> suggestions;
            if (shell && shell->get_interactive_mode() && config::smart_cd_enabled() &&
                config::error_suggestions_enabled && !config::minimal_mode &&
                !config::secure_mode) {
                suggestions =
                    suggestion_utils::generate_cd_suggestions(requested_dir, current_directory);
            }
            print_error({ErrorType::FILE_NOT_FOUND, "cd",
                         requested_dir + ": no such file or directory", suggestions});
            return 1;
        }

        if (!std::filesystem::is_directory(status)) {
            ErrorInfo error = {
                ErrorType::INVALID_ARGUMENT, "cd", requested_dir + ": not a directory", {}};
            print_error(error);
            return 1;
        }

        std::string old_directory = current_directory;

        if (chdir(dir_path.c_str()) != 0) {
            print_error_errno({ErrorType::UNKNOWN_ERROR, "cd", requested_dir, {}});
            return 1;
        }

        std::string next_directory;
        if (logical_mode) {
            next_directory = normalize_logical_directory(dir_path);
        } else {
            std::error_code error;
            next_directory = std::filesystem::current_path(error).string();
            if (physical_path_error != nullptr) {
                *physical_path_error = error;
            }
            if (error) {
                next_directory =
                    normalize_logical_directory(std::filesystem::path(old_directory) / dir_path);
            }
        }

        current_directory = next_directory;

        // like bash, a readonly PWD or OLDPWD fails the command after the change.
        const bool pwd_set = cjsh_env::set_shell_variable_value("PWD", current_directory);
        const bool oldpwd_set = cjsh_env::set_shell_variable_value("OLDPWD", old_directory);

        previous_directory = old_directory;

        if (shell != nullptr && old_directory != current_directory && !config::is_posix_mode()) {
            shell->execute_hooks(HookType::Chpwd);
        }

        return (pwd_set && oldpwd_set) ? 0 : 1;
    } catch (const std::filesystem::filesystem_error& e) {
        ErrorInfo error = {ErrorType::RUNTIME_ERROR, "cd", std::string(e.what()), {}};
        print_error(error);
        return 1;
    } catch (const std::exception& e) {
        ErrorInfo error = {
            ErrorType::RUNTIME_ERROR, "cd", "unexpected error: " + std::string(e.what()), {}};
        print_error(error);
        return 1;
    }
}
