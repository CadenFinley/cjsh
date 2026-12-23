/*
  test_builtin_options.cpp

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

#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "alias_abbr_commands.h"
#include "builtin_option_parser.h"
#include "command_command.h"
#include "directory_stack_commands.h"
#include "eval_command.h"
#include "readonly_command.h"
#include "runtime_commands.h"
#include "shell.h"
#include "shell_dialect.h"
#include "source_command.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

static std::pair<int, std::string> run_null_shell_guard(int (*command)()) {
    int output[2];
    if (pipe(output) != 0) {
        return {-1, {}};
    }
    const pid_t child = fork();
    if (child < 0) {
        close(output[0]);
        close(output[1]);
        return {-1, {}};
    }
    if (child == 0) {
        close(output[0]);
        if (dup2(output[1], STDERR_FILENO) < 0) {
            _exit(126);
        }
        close(output[1]);
        _exit(100 + command());
    }
    close(output[1]);
    std::string text;
    char buffer[256];
    ssize_t count;
    do {
        count = read(output[0], buffer, sizeof(buffer));
        if (count > 0) {
            text.append(buffer, count);
        }
    } while (count > 0 || (count < 0 && errno == EINTR));
    close(output[0]);
    int status = -1;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return {count == 0 && waited == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1, text};
}

static void test_null_shell_builtin_guards(test_support::Counts& counts) {
    auto check = [&](const std::string& name, int (*command)()) {
        const auto [status, diagnostic] = run_null_shell_guard(command);
        counts.check(status == 1 &&
                     diagnostic ==
                         "cjsh: " + name + ": fatal error: shell not initialized properly\n");
    };
    check("command", [] { return command_command({"command", "echo"}, nullptr); });
    check("eval", [] { return eval_command({"eval", "echo"}, nullptr); });
    check("source", [] { return source_command({"source", "file"}); });
    check("alias", [] { return alias_command({"alias"}, nullptr); });
    check("unalias", [] { return unalias_command({"unalias", "x"}, nullptr); });
    check("abbr", [] { return abbr_command({"abbr"}, nullptr); });
    check("unabbr", [] { return unabbr_command({"unabbr", "x"}, nullptr); });
    check("readonly", [] { return readonly_command({"readonly", "x=1"}); });
    check("readonly", [] { return readonly_command({"readonly", "unset_x"}); });

    auto check_runtime = [&](const std::string& name, const std::string& message,
                             int (*command)()) {
        const auto [status, diagnostic] = run_null_shell_guard(command);
        counts.check(status == 101 &&
                     diagnostic == "cjsh: " + name + ": runtime error: " + message + "\n");
    };
    check_runtime("readonly", "shell interpreter not available",
                  [] { return readonly_command({"readonly", "-f", "fn"}); });
    check_runtime("dirs", "directory stack unavailable",
                  [] { return dirs_command({"dirs"}, "/", nullptr); });
    check_runtime("pushd", "directory stack unavailable", [] {
        std::string cwd = "/";
        std::string prev;
        return pushd_command({"pushd", "/"}, cwd, prev, nullptr);
    });
    check_runtime("popd", "directory stack unavailable", [] {
        std::string cwd = "/";
        std::string prev;
        return popd_command({"popd"}, cwd, prev, nullptr);
    });
}

static void test_runtime_command_dispatch(test_support::Counts& counts) {
    const auto previous_dialect = config::shell_dialect();
    const bool empty_args_fail = runtime_commands::execute_runtime_command({}, nullptr) == 1;
    const bool non_runtime_name_fails =
        runtime_commands::execute_runtime_command({"echo"}, nullptr) == 1;

    config::set_shell_dialect(config::ShellDialect::Cjsh);
    const bool native_recognition = !runtime_commands::is_runtime_command_name("[[") &&
                                    !runtime_commands::is_runtime_command_name("echo");
    config::set_shell_dialect(config::ShellDialect::Posix);
    const bool posix_recognition = runtime_commands::is_runtime_command_name("[[") &&
                                   !runtime_commands::is_runtime_command_name("echo");
    config::set_shell_dialect(previous_dialect);

    if (!counts.check(empty_args_fail)) {
        (void)std::fprintf(stderr, "[FAIL] empty runtime command arguments should return 1\n");
    }
    if (!counts.check(non_runtime_name_fails)) {
        (void)std::fprintf(stderr, "[FAIL] a non-runtime command should return 1\n");
    }
    if (!counts.check(native_recognition)) {
        (void)std::fprintf(stderr,
                           "[FAIL] native mode should not recognize [[ as a runtime command\n");
    }
    if (!counts.check(posix_recognition)) {
        (void)std::fprintf(stderr, "[FAIL] POSIX mode should recognize [[ as a runtime command\n");
    }
}

struct OptionCase {
    const char* name;
    std::vector<std::string> args;
    bool success;
    size_t start_index;
    std::vector<BuiltinParsedShortOption> options;
    bool passthrough_long = false;
};

bool run_test(test_support::Counts& counts) {
    test_null_shell_builtin_guards(counts);
    test_runtime_command_dispatch(counts);
    const std::vector<OptionCase> cases = {
        {"cluster", {"cmd", "-ab", "tail"}, true, 2, {{'a', {}}, {'b', {}}}},
        {"inline value", {"cmd", "-avalue", "tail"}, true, 2, {{'a', {}}, {'v', "alue"}}},
        {"separate value", {"cmd", "-v", "value", "tail"}, true, 3, {{'v', "value"}}},
        {"delimiter", {"cmd", "-a", "--", "-b"}, true, 3, {{'a', {}}}},
        {"first operand", {"cmd", "operand", "-a"}, true, 1, {}},
        {"single dash", {"cmd", "-", "-a"}, true, 1, {}},
        {"invalid option", {"cmd", "-x"}, false, 1, {}},
        {"missing value", {"cmd", "-v"}, false, 1, {}},
        {"long option", {"cmd", "--help"}, false, 1, {}},
        {"passthrough long", {"cmd", "-a", "--help", "tail"}, true, 2, {{'a', {}}}, true},
    };
    auto valid = [](char option) { return option == 'a' || option == 'b' || option == 'v'; };
    auto needs_value = [](char option) { return option == 'v'; };

    for (const auto& test : cases) {
        size_t start_index = 0;
        std::vector<BuiltinParsedShortOption> options;
        const bool success =
            builtin_parse_short_options_ex(test.args, start_index, "test", valid, needs_value,
                                           options, true, test.passthrough_long);
        bool matches = success == test.success && start_index == test.start_index &&
                       options.size() == test.options.size();
        for (size_t i = 0; matches && i < options.size(); ++i) {
            matches = options[i].option == test.options[i].option &&
                      options[i].value == test.options[i].value;
        }
        if (!counts.check(matches)) {
            (void)std::fprintf(stderr, "[FAIL] builtin option case: %s\n", test.name);
        }
    }

    size_t first_operand = 0;
    std::string handled;
    const bool accepted = builtin_parse_short_options({"cmd", "-aba", "--", "-b"}, first_operand,
                                                      "test", [&](char option) {
                                                          handled.push_back(option);
                                                          return valid(option);
                                                      });
    if (!counts.check(accepted && handled == "aba" && first_operand == 3)) {
        (void)std::fprintf(stderr, "[FAIL] handle each short option once in argument order\n");
    }

    const std::vector<std::string> timed_args = {"cmd", "-ab", "tail"};
    size_t observed_options = 0;
    test_support::report_function_time("builtin_parse_short_options_ex", "clustered_options", [&] {
        size_t index = 0;
        std::vector<BuiltinParsedShortOption> parsed;
        const bool ok =
            builtin_parse_short_options_ex(timed_args, index, "test", valid, needs_value, parsed);
        observed_options = ok && index == 2 ? parsed.size() : 0;
    });
    counts.check(observed_options == 2);
    counts.report();
    return counts.failed == 0;
}

int main() {
    test_support::Counts counts;
    return run_test(counts) ? 0 : 1;
}
