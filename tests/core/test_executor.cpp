/*
  test_executor.cpp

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

#include <sys/resource.h>
#include <sysexits.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cjsh_filesystem.h"
#include "exec.h"
#include "parser.h"
#include "pipeline_status_utils.h"
#include "script_dispatch.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

int main() {
    test_support::initialize_shell(shell);
    test_support::Counts counts;
    auto check = [&](bool condition, const char* message) {
        if (!counts.check(condition)) {
            (void)std::fprintf(stderr, "[FAIL] %s\n", message);
        }
    };
    Exec& executor = *shell->executor;
    (void)cjsh_env::set_shell_variable_value("PIPESTATUS", "stale");
    pipeline_status_utils::apply_execution_status_env(17, nullptr);
    check(pipeline_status_utils::last_status() == 17 &&
              !cjsh_env::shell_variable_is_set("PIPESTATUS"),
          "publishing a status without an executor clears stale PIPESTATUS");
    pipeline_status_utils::apply_execution_status_env(0, &executor);
    check(!cjsh_env::shell_variable_is_set("PIPESTATUS"), "a new executor has no pipeline status");
    executor.set_last_single_pipeline_status(1);
    pipeline_status_utils::apply_execution_status_env(1, &executor);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS") == "1",
          "single-status transition updates cached PIPESTATUS slot");
    executor.set_last_single_pipeline_status(1);
    pipeline_status_utils::apply_execution_status_env(1, &executor);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS") == "1",
          "unchanged single-status skips redundant updates");
    (void)cjsh_env::set_shell_variable_value("PIPESTATUS", "overwritten");
    pipeline_status_utils::apply_execution_status_env(1, &executor);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS") == "1",
          "external overwrite invalidates PIPESTATUS cache");
    (void)cjsh_env::unset_shell_variable_value("PIPESTATUS");
    executor.set_last_single_pipeline_status(0);
    pipeline_status_utils::apply_execution_status_env(0, &executor);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS") == "0",
          "unset invalidates PIPESTATUS cache and recreates the variable");
    executor.set_last_pipeline_statuses({7, 0});
    pipeline_status_utils::apply_execution_status_env(0, &executor);
    config::set_shell_dialect(config::ShellDialect::Bash);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS[1]") == "0",
          "Bash exposes each pipeline status by index");
    shell->register_hook(HookType::Precmd, "false");
    shell->execute_hooks(HookType::Precmd);
    shell->clear_hooks(HookType::Precmd);
    check(pipeline_status_utils::last_status() == 0 &&
              cjsh_env::get_shell_variable_value("PIPESTATUS[0]") == "7" &&
              cjsh_env::get_shell_variable_value("PIPESTATUS[1]") == "0",
          "hooks preserve the pipeline status array");
    config::set_shell_dialect(config::ShellDialect::Cjsh);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS") == "7 0" &&
              !cjsh_env::shell_variable_is_set("PIPESTATUS[1]"),
          "native mode restores scalar PIPESTATUS after a hook");
    check(executor.execute_pipeline({}) == EX_USAGE, "an empty pipeline reports a usage error");
    check(executor.get_last_pipeline_statuses() == std::vector<int>{EX_USAGE},
          "the empty pipeline records its error status");
    check(executor.execute_prepared_command_sync({}) == EX_DATAERR &&
              executor.get_last_pipeline_statuses() == std::vector<int>{EX_DATAERR},
          "an empty prepared command records a data error");
    check(executor.execute_prepared_command_sync(
              cjsh_env::prepare_command({"CJSH_EXECUTOR_ASSIGNMENT=prepared"})) == 0 &&
              cjsh_env::get_shell_variable_value("CJSH_EXECUTOR_ASSIGNMENT") == "prepared",
          "an assignment-only prepared command updates the shell");
    Command assignment;
    assignment.args = {"CJSH_EXECUTOR_ASSIGNMENT=pipeline"};
    assignment.assignment_word_count = 1;
    check(executor.execute_pipeline({assignment}) == 0 &&
              cjsh_env::get_shell_variable_value("CJSH_EXECUTOR_ASSIGNMENT") == "pipeline",
          "an assignment-only pipeline updates the shell");
    assignment.args = {"CJSH_EXECUTOR_ASSIGNMENT=persistent", ":"};
    check(executor.execute_pipeline({assignment}) == 0 &&
              cjsh_env::get_shell_variable_value("CJSH_EXECUTOR_ASSIGNMENT") == "persistent",
          "assignments before the colon builtin persist in the shell");
    const auto empty_capture = exec_utils::execute_with_stdout_capture({});
    check(!empty_capture.success && empty_capture.exit_code == -1 && empty_capture.output.empty(),
          "capture without a callback reports that it could not start a child");

    int calls = 0;
    Command stage;
    stage.tree_action = [&] {
        ++calls;
        return 23;
    };
    stage.negate_pipeline = true;
    check(executor.execute_pipeline({stage}) == 0 && calls == 1,
          "negation inverts the action status");
    check(executor.get_last_pipeline_statuses() == std::vector<int>{23},
          "negation preserves the original stage status");

    shell->set_shell_option(ShellOption::Noexec, true);
    Command background = stage;
    background.background = true;
    check(executor.execute_pipeline({background}) == 1 && calls == 1,
          "noexec skips a negated background action");
    check(executor.get_last_pipeline_statuses() == std::vector<int>{23},
          "noexec preserves foreground statuses for a background pipeline");
    check(executor.execute_pipeline({stage, stage}) == 1 && calls == 1,
          "noexec skips both foreground stages before applying negation");
    check(executor.get_last_pipeline_statuses() == std::vector<int>({0, 0}),
          "noexec records a zero status for each foreground stage");
    pipeline_status_utils::apply_execution_status_env(1, &executor);
    check(cjsh_env::get_shell_variable_value("PIPESTATUS") == "0 0",
          "publishing a negated pipeline retains both stage statuses");
    shell->set_shell_option(ShellOption::Noexec, false);
    stage.negate_pipeline = false;
    Command empty;
    empty.empty_command_status = 5;
    check(executor.execute_pipeline({stage, empty}) == 5,
          "a final command without words gives the status of its expansion");
    check(executor.get_last_pipeline_statuses() == std::vector<int>({23, 5}),
          "a final command without words preserves the preceding stage status");

    cjsh_env::request_exit();
    for (const auto dialect : {config::ShellDialect::Cjsh, config::ShellDialect::Posix}) {
        config::set_shell_dialect(dialect);
        const int fallback = dialect == config::ShellDialect::Posix ? 2 : 1;
        cjsh_env::clear_exit_code();
        check(exec_utils::exception_exit_status() == fallback,
              "an unset requested exit status uses the dialect default");
        for (const int invalid : {0, -1, 256}) {
            cjsh_env::set_exit_code(invalid);
            check(exec_utils::exception_exit_status() == fallback,
                  "an invalid requested exit status uses the dialect default");
        }
        cjsh_env::set_exit_code(255);
        check(exec_utils::exception_exit_status() == 255, "the child keeps a valid exit status");
    }
    cjsh_env::clear_exit_request();

    const char* sanitizer_env = std::getenv("CJSH_TEST_SANITIZERS");
    if (sanitizer_env != nullptr && std::string_view(sanitizer_env) == "1") {
        counts.skipped += 6;
        (void)std::printf(
            "[SKIP] Linux sanitizers need file descriptors during exhaustion checks\n");
    } else {
        struct rlimit saved_limit{};
        int probe[2];
        if (getrlimit(RLIMIT_NOFILE, &saved_limit) != 0 || pipe(probe) != 0) {
            std::perror("file descriptor limit");
            return 1;
        }
        const auto two_free = static_cast<rlim_t>(std::max(probe[0], probe[1]) + 1);
        close(probe[0]);
        close(probe[1]);
        for (const auto limit : {rlim_t{0}, two_free}) {
            const struct rlimit reduced{limit, saved_limit.rlim_max};
            if (setrlimit(RLIMIT_NOFILE, &reduced) != 0) {
                std::perror("setrlimit");
                return 1;
            }
            const auto result = exec_utils::execute_command_vector_for_output_with_progress(
                {"/bin/echo", "captured"}, {});
            check(!result.success && result.exit_code == -1 && result.output.empty(),
                  "capture reports failure when it cannot open both pipes");
            if (limit == 0) {
                const auto spawned =
                    exec_utils::capture_spawned_output({"/bin/echo", "captured"}, {});
                check(!spawned.success && spawned.exit_code == -1 && spawned.output.empty(),
                      "spawn reports failure when it cannot open the capture pipe");
            }
            check(executor.execute_pipeline({stage, stage, stage}) == EX_OSERR &&
                      executor.get_last_pipeline_statuses() == std::vector<int>{EX_OSERR},
                  "a pipeline records the pipe allocation error");
            if (limit == two_free) {
                const bool released = pipe(probe) == 0;
                check(released, "capture releases the first pipe when the second pipe fails");
                if (released) {
                    close(probe[0]);
                    close(probe[1]);
                }
            }
        }
        if (setrlimit(RLIMIT_NOFILE, &saved_limit) != 0) {
            std::perror("restore file descriptor limit");
            return 1;
        }
    }
    const auto result =
        exec_utils::execute_command_vector_for_output_with_progress({"/bin/echo", "captured"}, {});
    check(result.success && result.output == "captured\n", "capture succeeds after recovery");

    {
        config::set_shell_dialect(config::ShellDialect::Cjsh);
        const auto spawned_ok = exec_utils::spawn_external_with_stdout_capture(
            {"/bin/echo", "spawned_ok"}, "/bin/echo");
        check(spawned_ok.has_value() && spawned_ok->success && spawned_ok->exit_code == 0 &&
                  spawned_ok->output == "spawned_ok\n",
              "direct posix_spawn capture collects stdout and zero status");

        const auto spawned_fail =
            exec_utils::spawn_external_with_stdout_capture({"/bin/sh", "-c", "exit 1"}, "/bin/sh");
        check(spawned_fail.has_value() && !spawned_fail->success && spawned_fail->exit_code == 1 &&
                  spawned_fail->output.empty(),
              "direct posix_spawn capture preserves nonzero exit status");

        Command redir_cmd;
        redir_cmd.add_redirection(CommandRedirectionType::Output, "/dev/null", STDOUT_FILENO);
        const auto spawned_silenced = exec_utils::spawn_external_with_stdout_capture(
            {"/bin/echo", "hidden"}, "/bin/echo", redir_cmd.redirection_order);
        check(spawned_silenced.has_value() && spawned_silenced->success &&
                  spawned_silenced->output.empty(),
              "direct posix_spawn capture applies explicit stdout redirection over capture pipe");

        shell->set_shell_option(ShellOption::Noclobber, true);
        const auto spawned_noclobber = exec_utils::spawn_external_with_stdout_capture(
            {"/bin/echo", "blocked"}, "/bin/echo", redir_cmd.redirection_order);
        shell->set_shell_option(ShellOption::Noclobber, false);
        check(!spawned_noclobber.has_value(),
              "direct posix_spawn capture defers clobbering redirections under noclobber");

        Command herestring_cmd;
        herestring_cmd.add_redirection(CommandRedirectionType::HereString, "hi", STDIN_FILENO);
        const auto spawned_herestring = exec_utils::spawn_external_with_stdout_capture(
            {"/bin/cat"}, "/bin/cat", herestring_cmd.redirection_order);
        check(!spawned_herestring.has_value(),
              "direct posix_spawn capture defers here-strings to the fork path");

        cjsh_filesystem::reset_path_hash();
        const std::string readonly_true = cjsh_filesystem::resolve_executable_readonly("true");
        check(!readonly_true.empty() && cjsh_filesystem::get_path_hash_entries().empty(),
              "readonly executable lookup does not populate the command hash table");
        const std::string hashed_true = cjsh_filesystem::resolve_executable_for_execution("true");
        const auto before_entries = cjsh_filesystem::get_path_hash_entries();
        const std::string readonly_again = cjsh_filesystem::resolve_executable_readonly("true");
        const auto after_entries = cjsh_filesystem::get_path_hash_entries();
        check(!hashed_true.empty() && readonly_again == hashed_true && before_entries.size() == 1 &&
                  after_entries.size() == 1 && before_entries[0].hits == after_entries[0].hits,
              "readonly executable lookup reuses cached path without incrementing hit counts");

        Command echo_stage;
        echo_stage.args = {"echo", "inline_pipe"};
        Command cat_stage;
        cat_stage.args = {"/bin/cat"};
        cat_stage.add_redirection(CommandRedirectionType::Output, "/dev/null", STDOUT_FILENO);
        check(executor.execute_pipeline({echo_stage, cat_stage}) == 0 &&
                  executor.get_last_pipeline_statuses() == std::vector<int>({0, 0}),
              "non-monitor pipeline with inline echo and redirected stage reports zero statuses");

        Command false_stage;
        false_stage.args = {"/bin/sh", "-c", "exit 1"};
        false_stage.add_redirection(CommandRedirectionType::Output, "/dev/null", STDOUT_FILENO);
        shell->set_shell_option(ShellOption::Pipefail, true);
        const int pipefail_status = executor.execute_pipeline({echo_stage, false_stage});
        shell->set_shell_option(ShellOption::Pipefail, false);
        check(pipefail_status == 1 &&
                  executor.get_last_pipeline_statuses() == std::vector<int>({0, 1}),
              "non-monitor pipeline preserves stage statuses and pipefail exit code");
    }

    {
        namespace fs = std::filesystem;
        config::set_shell_dialect(config::ShellDialect::Cjsh);
        const bool saved_ext = config::script_extension_interpreter_enabled;
        config::script_extension_interpreter_enabled = true;
        const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path scratch =
            fs::temp_directory_path() / ("cjsh_script_dispatch_" + std::to_string(suffix));
        const fs::path saved_cwd = fs::current_path();
        fs::create_directories(scratch);
        fs::current_path(scratch);
        const fs::path dash_script = scratch / "-dash.sh";
        std::ofstream(dash_script) << "echo ok\n";
        fs::permissions(dash_script, fs::perms::owner_all);

        check(!script_dispatch::build_extension_interpreter_args(
                   {"definitely_missing_script_command"}, nullptr)
                   .has_value(),
              "extension dispatch returns empty when command cannot be resolved");
        const auto dispatch_args =
            script_dispatch::build_extension_interpreter_args({"-dash.sh", "arg1"}, "-dash.sh");
        check(dispatch_args.has_value() &&
                  *dispatch_args == std::vector<std::string>({"sh", "./-dash.sh", "arg1"}),
              "extension dispatch prefixes leading-dash scripts and forwards arguments");

        config::script_extension_interpreter_enabled = saved_ext;
        fs::current_path(saved_cwd);
        std::error_code ec;
        fs::remove_all(scratch, ec);
    }

    shell.reset();
    counts.report();
    return counts.failed == 0 ? 0 : 1;
}
