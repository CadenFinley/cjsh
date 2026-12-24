/*
  test_command_lookup.cpp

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

#include <unistd.h>  // IWYU pragma: keep

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "agent_mode.h"
#include "cjsh_filesystem.h"
#include "command_command.h"
#include "completion_spec.h"
#include "double_bracket_command.h"
#include "shell.h"
#include "shell_env.h"
#include "status_line.h"
#include "suggestion_utils.h"
#include "test_support.h"
#include "type_which_command.h"

std::unique_ptr<Shell> shell;

namespace {
namespace fs = std::filesystem;

bool expect(bool condition, const char* message) {
    if (!condition) {
        (void)std::fprintf(stderr, "[FAIL] %s\n", message);
    }
    return condition;
}

void executable(const fs::path& path) {
    std::ofstream(path) << "#!/bin/sh\nexit 0\n";
    fs::permissions(path, fs::perms::owner_all);
}

struct BuiltinResult {
    int status;
    std::string output;
};

BuiltinResult run_builtin(int (*command)(const std::vector<std::string>&, Shell*),
                          const std::vector<std::string>& args) {
    std::ostringstream output;
    auto* previous = std::cout.rdbuf(output.rdbuf());
    const int status = command(args, shell.get());
    std::cout.rdbuf(previous);
    return {status, output.str()};
}

bool suggests(const std::string& query, const std::string& command) {
    const auto suggestions = suggestion_utils::generate_command_suggestions(query);
    return std::find(suggestions.begin(), suggestions.end(), "Did you mean '" + command + "'?") !=
           suggestions.end();
}

bool test_invocation_name() {
    using cjsh_filesystem::resolve_cjsh_argv0;
    bool ok = expect(resolve_cjsh_argv0({"-sh"}, "/bin/cjsh") == "sh",
                     "a login shell preserves its invocation name");
    ok = expect(resolve_cjsh_argv0({"-/bin/sh"}, "/bin/cjsh") == "sh",
                "a login shell removes directories from its invocation name") &&
         ok;
    ok = expect(resolve_cjsh_argv0({"-"}, "/bin/sh") == "sh",
                "an empty login name uses the executable name") &&
         ok;
    ok = expect(resolve_cjsh_argv0({}, "/") == "cjsh",
                "an executable path without a filename uses the default name") &&
         ok;
    const fs::path running_image = cjsh_filesystem::resolve_cjsh_executable_path();
    return expect(resolve_cjsh_argv0() ==
                      (running_image.empty() ? "cjsh" : running_image.filename().string()),
                  "missing startup arguments use the running executable name") &&
           ok;
}

bool test_suggestions(const fs::path& root) {
    executable(root / "lookuptool");
    executable(root / "unrelated-executable-in-path");
    std::ofstream(root / "lookupplain") << "plain\n";
    std::ofstream(root / "echo") << "plain\n";
    fs::create_directory(root / "lookupdirectory");
    fs::create_symlink(root / "lookuptool", root / "lookuplink");
    fs::create_symlink(root / "absent", root / "lookupbroken");
    cjsh_filesystem::reset_path_hash();

    bool ok =
        expect(suggests("lookuptol", "lookuptool"), "suggestions find nearby executable names");
    ok =
        expect(suggests("lookuplnk", "lookuplink"), "suggestions follow executable symlinks") && ok;
    ok = expect(!suggests("lookupplai", "lookupplain") &&
                    !suggests("lookupdirectry", "lookupdirectory") &&
                    !suggests("lookupbrokn", "lookupbroken"),
                "suggestions reject nonexecutables, directories, and broken links") &&
         ok;
    ok = expect(suggests("ech", "echo"),
                "a nonexecutable PATH file must not hide a builtin suggestion") &&
         ok;
    const auto entries = cjsh_filesystem::get_path_hash_entries();
    ok = expect(std::none_of(entries.begin(), entries.end(),
                             [](const auto& entry) {
                                 return entry.command == "unrelated-executable-in-path";
                             }),
                "suggestions must not eagerly hash unrelated PATH executables") &&
         ok;

    shell->set_aliases({{"lookupplain", "echo alias"}});
    shell->set_abbreviations({{"lookupbroken", "echo abbreviation"}});
    ok = expect(shell->execute("lookupfunction() { :; }") == 0,
                "create a function for suggestion lookup") &&
         ok;
    ok = expect(suggests("lookupplai", "lookupplain") && suggests("lookupbrokn", "lookupbroken") &&
                    suggests("lookupfunctio", "lookupfunction"),
                "aliases, abbreviations, and functions remain valid suggestion sources") &&
         ok;
    shell->set_aliases({});
    shell->set_abbreviations({});
    return ok;
}

// Each key in the editor asks for the same word. Repeated words must reuse the result, and
// every change that can alter the result must still show at once.
bool test_suggestion_reuse(const fs::path& root) {
    const fs::path names = root / "suggestion-names";
    const fs::path other = root / "suggestion-other";
    fs::create_directory(names);
    fs::create_directory(other);
    // Spell matching reads only names, so plain files are enough to make the scan costly.
    for (int i = 0; i < 6000; ++i) {
        std::ofstream(names / ("memoname" + std::to_string(10000 + i)));
    }
    executable(names / "memotool");
    executable(other / "memoother");
    (void)cjsh_env::set_shell_variable_value("PATH", names.string());
    cjsh_filesystem::reset_path_hash();
    (void)suggestion_utils::generate_command_suggestions("warmup");

    std::array<double, 5> ratios{};
    for (size_t i = 0; i < ratios.size(); ++i) {
        const std::string word = "memonamq" + std::to_string(10000 + i);
        const auto cost = [&] {
            const std::clock_t start = std::clock();
            (void)suggestion_utils::generate_command_suggestions(word);
            return std::max<std::clock_t>(std::clock() - start, 1);
        };
        const std::clock_t first = cost();
        ratios[i] = static_cast<double>(first) / static_cast<double>(cost());
    }
    std::sort(ratios.begin(), ratios.end());
    bool ok = expect(ratios[ratios.size() / 2] > 5,
                     "a repeated word reuses its suggestions instead of a new PATH scan");

    ok = expect(suggests("memotol", "memotool"), "suggest a PATH name") && ok;
    executable(names / "memotoal");
    ok = expect(!suggests("memotoxl", "memotoal"),
                "a new PATH file stays hidden until the prompt refreshes, as before") &&
         ok;
    ok = expect(shell->execute("hash -r") == 0 && suggests("memotoxl", "memotoal"),
                "hash -r shows a new PATH file for a repeated word") &&
         ok;
    executable(names / "memotoel");
    cjsh_filesystem::reset_interactive_path_cache();
    ok = expect(suggests("memotoxl", "memotoel"),
                "a prompt refresh shows a new PATH file for a repeated word") &&
         ok;
    (void)cjsh_env::set_shell_variable_value("PATH", other.string());
    ok = expect(!suggests("memotol", "memotool") && suggests("memoothr", "memoother"),
                "a PATH change replaces the suggestions for a repeated word") &&
         ok;
    (void)cjsh_env::set_shell_variable_value("PATH", names.string());
    ok = expect(!suggests("memoalias", "memoalia") && !suggests("memoalias", "memofunc"),
                "no shell name matches before the definitions") &&
         ok;
    shell->set_aliases({{"memoalia", "echo alias"}});
    ok = expect(suggests("memoalias", "memoalia"), "an alias shows for a repeated word") && ok;
    shell->set_aliases({});
    ok = expect(!suggests("memoalias", "memoalia"), "a removed alias leaves the suggestions") && ok;
    ok = expect(shell->execute("memoaliaz() { :; }") == 0 && suggests("memoalias", "memoaliaz"),
                "a function shows for a repeated word") &&
         ok;
    ok = expect(shell->execute("unset -f memoaliaz") == 0 && !suggests("memoalias", "memoaliaz"),
                "a removed function leaves the suggestions") &&
         ok;
    (void)cjsh_env::set_shell_variable_value("PATH", root.string());
    cjsh_filesystem::reset_path_hash();
    return ok;
}

bool test_builtin_resolution(const fs::path& root) {
    executable(root / "echo");
    executable(root / "cjshopt");
    executable(root / "lookupfunction");
    shell->set_aliases({{"lookupalias", "echo alias"}});
    cjsh_filesystem::reset_path_hash();
    bool ok = true;
    for (const auto& args : std::vector<std::vector<std::string>>{{"type", "echo"},
                                                                  {"type", "if"},
                                                                  {"type", "lookupalias"},
                                                                  {"type", "lookupfunction"},
                                                                  {"type", "-t", "echo"}}) {
        ok = expect(run_builtin(type_command, args).status == 0,
                    "type resolves shell commands before searching PATH") &&
             ok;
    }
    ok = expect(run_builtin(command_command, {"command", "-v", "cjshopt"}).output == "cjshopt\n",
                "command -v preserves builtin output") &&
         ok;
    ok = expect(run_builtin(which_command, {"which", "echo"}).output ==
                    "echo is a cjsh builtin (custom implementation)\n",
                "which preserves custom builtin precedence") &&
         ok;
    ok = expect(cjsh_filesystem::get_path_hash_entries().empty(),
                "shell-only answers must not resolve and hash external counterparts") &&
         ok;

    const auto all_types = run_builtin(type_command, {"type", "-a", "echo"});
    ok = expect(all_types.status == 0 &&
                    all_types.output.find("shell builtin") != std::string::npos &&
                    all_types.output.find((root / "echo").string()) != std::string::npos,
                "type -a still includes external counterparts") &&
         ok;
    ok = expect(run_builtin(type_command, {"type", "-P", "echo"}).output ==
                    (root / "echo").string() + "\n",
                "type -P still forces filesystem lookup") &&
         ok;
    ok = expect(run_builtin(type_command, {"type", "-f", "lookupfunction"}).output ==
                    "lookupfunction is " + (root / "lookupfunction").string() + "\n",
                "type -f still bypasses functions") &&
         ok;
    ok = expect(run_builtin(which_command, {"which", "lookupfunction"}).output ==
                    (root / "lookupfunction").string() + "\n",
                "which retains external precedence for ordinary names") &&
         ok;
    const auto all_which = run_builtin(which_command, {"which", "-a", "echo"});
    ok = expect(all_which.status == 0 &&
                    all_which.output.find((root / "echo").string()) != std::string::npos,
                "which -a still searches PATH for custom builtins") &&
         ok;
    ok = expect(run_builtin(type_command, {"type"}).status == 1,
                "type without operands reports a missing name error") &&
         ok;
    const fs::path saved_cwd = fs::current_path();
    fs::current_path(root);
    const fs::path canonical_echo = fs::current_path() / "echo";
    const auto rel_which = run_builtin(which_command, {"which", "./echo"});
    const auto abs_which = run_builtin(which_command, {"which", (root / "echo").string()});
    const auto silent_which = run_builtin(which_command, {"which", "-s", "./echo"});
    const auto missing_which = run_builtin(which_command, {"which", "./missing_explicit_exec"});
    fs::current_path(saved_cwd);
    ok = expect(rel_which.status == 0 && rel_which.output == canonical_echo.string() + "\n" &&
                    abs_which.status == 0 && abs_which.output == (root / "echo").string() + "\n" &&
                    silent_which.status == 0 && silent_which.output.empty() &&
                    missing_which.status == 1,
                "which resolves explicit relative and absolute executable paths") &&
         ok;

    const bool saved_extglob = config::extglob_enabled;
    config::extglob_enabled = true;
    ok = expect(double_bracket_predicate({"hello", "==", "h*"}) == 0 &&
                    double_bracket_predicate({"hello", "!=", "h*"}) == 1 &&
                    double_bracket_predicate({"hello", "!=", "world"}) == 0 &&
                    double_bracket_predicate({"aaa", "==", "+(a)"}) == 0 &&
                    double_bracket_predicate({"a", "==", "@(a|b)"}) == 0 &&
                    double_bracket_predicate({"b", "==", "!(a)"}) == 0 &&
                    double_bracket_predicate({"!", ""}) == 0 &&
                    double_bracket_predicate({"!", "nonempty"}) == 1 &&
                    double_bracket_predicate({"!", "-z", "x"}) == 0 &&
                    double_bracket_predicate({"!", "a", "==", "b"}) == 0 &&
                    double_bracket_predicate({"3", "-lt", "5"}) == 0 &&
                    double_bracket_predicate({"5", "-lt", "3"}) == 1 &&
                    double_bracket_predicate({"=="}) == 2 &&
                    double_bracket_predicate({"a", "=="}) == 2,
                "double_bracket_predicate handles globs, extglob, negation, and numeric ops") &&
         ok;
    config::extglob_enabled = saved_extglob;

    shell->set_aliases({});
    return ok;
}

bool test_default_path_queries(const fs::path& root) {
    executable(root / "sh");
    bool ok = true;
    for (const auto& original : {std::optional<std::string>(root.string()),
                                 std::optional<std::string>(""), std::optional<std::string>()}) {
        if (original) {
            (void)cjsh_env::set_shell_variable_value("PATH", *original);
        } else {
            (void)cjsh_env::unset_shell_variable_value("PATH");
        }
        const auto result = run_builtin(command_command, {"command", "-pv", "sh"});
        ok = expect(result.status == 0 &&
                        (result.output == "/usr/bin/sh\n" || result.output == "/bin/sh\n"),
                    "command -pv searches the default PATH") &&
             ok;
        ok = expect(cjsh_env::shell_variable_is_set("PATH") == original.has_value() &&
                        (!original || cjsh_env::get_shell_variable_value("PATH") == *original),
                    "command -pv restores PATH, including empty and unset values") &&
             ok;
        const auto executed = run_builtin(command_command, {"command", "-p", ":"});
        ok = expect(executed.status == 0 &&
                        cjsh_env::shell_variable_is_set("PATH") == original.has_value() &&
                        (!original || cjsh_env::get_shell_variable_value("PATH") == *original),
                    "command -p execution also restores empty and unset PATH values") &&
             ok;
    }
    (void)cjsh_env::set_shell_variable_value("PATH", root.string());
    return ok;
}

bool test_status_lookup_scope(const fs::path& root) {
    config::status_line_enabled = true;
    config::status_reporting_enabled = true;
    cjsh_filesystem::reset_path_hash();
    // Populate the prompt's name snapshot before another process installs a command.
    (void)cjsh_filesystem::get_path_completion_candidates();
    executable(root / "lookupnew");
    status_line::clear_transient_status_message();
    const char* message = status_line::create_below_syntax_message("lookupnew ", nullptr);
    bool ok = expect(
        message && std::string(message).find("Unknown command: lookupnew") != std::string::npos,
        "status analysis shares the current prompt's PATH snapshot");
    const auto fresh = run_builtin(command_command, {"command", "-v", "lookupnew"});
    ok = expect(fresh.status == 0 && fresh.output == (root / "lookupnew").string() + "\n",
                "explicit queries see commands installed after the prompt snapshot") &&
         ok;
    cjsh_filesystem::reset_interactive_path_cache();
    status_line::clear_transient_status_message();
    message = status_line::create_below_syntax_message("lookupnew ", nullptr);
    ok = expect(!message || std::string(message).find("Unknown command") == std::string::npos,
                "status analysis recognizes new commands after a prompt refresh") &&
         ok;

    for (const char* name : {"statussuggesta", "statussuggestb", "statussuggestc"}) {
        executable(root / name);
    }
    cjsh_filesystem::reset_interactive_path_cache();
    status_line::clear_transient_status_message();
    message = status_line::create_below_syntax_message("statussuggest ", nullptr);
    const std::string formatted = message == nullptr ? std::string() : std::string(message);
    ok = expect(formatted.find("Did you mean:") != std::string::npos &&
                    formatted.find(", or ") != std::string::npos &&
                    formatted.find("statussuggesta") != std::string::npos &&
                    formatted.find("statussuggestb") != std::string::npos &&
                    formatted.find("statussuggestc") != std::string::npos,
                "three command suggestions use comma and final-or formatting") &&
         ok;

    // A user callback must run outside the advisory scope, even though built-in analysis uses it.
    {
        const cjsh_filesystem::ScopedInteractivePathLookup scope;
        (void)cjsh_filesystem::find_executable_in_path("lookupcallback");
    }
    executable(root / "lookupcallback");
    ok = expect(shell->execute("lookupstatus() { command -v lookupcallback >/dev/null && "
                               "CJSH_STATUS_OUTPUT=fresh; }") == 0,
                "create a status callback containing an explicit query") &&
         ok;
    status_line::set_user_status_callback_function("lookupstatus");
    message = status_line::create_below_syntax_message("echo callback", nullptr);
    ok = expect(message && std::string(message).find("fresh") != std::string::npos,
                "user status callbacks retain fresh explicit command queries") &&
         ok;
    status_line::clear_user_status_callback_function();
    return ok;
}

bool test_case_pattern_status() {
    auto status_for = [](const std::string& input) {
        status_line::clear_transient_status_message();
        const char* message =
            status_line::create_below_syntax_message_at_cursor(input.c_str(), input.size());
        return message == nullptr ? std::string() : std::string(message);
    };
    const std::string pattern = "*[!0123456789]*";
    bool ok = true;
    for (const std::string& input : {
             "case value in ''|" + pattern + ") : ;; esac",
             "case value in\n    ''|" + pattern + ") : ;;\nesac",
             "case value in ''|" + pattern + ")",
             "case value in\n    ''|" + pattern + ")",
         }) {
        ok = expect(status_for(input).find("Unknown command") == std::string::npos,
                    "case patterns do not appear as unknown commands in status") &&
             ok;
    }

    const std::string unknown = "cjsh_case_body_missing_command";
    ok = expect(status_for("case value in value) " + unknown + " ;; esac")
                        .find("Unknown command: " + unknown) != std::string::npos,
                "status still reports an unknown command in a case body") &&
         ok;
    const std::string nested_unknown = "cjsh_nested_case_body_missing_command";
    ok = expect(status_for("case value in value) { :; " + nested_unknown + "; } ;; esac")
                        .find("Unknown command: " + nested_unknown) != std::string::npos,
                "status still reports an unknown command in a nested case body") &&
         ok;
    const std::string empty_case_unknown = "cjsh_empty_case_missing_command";
    ok = expect(status_for("case x in esac; " + empty_case_unknown + ";")
                        .find("Unknown command: " + empty_case_unknown) != std::string::npos,
                "status reports a command after an empty same-line case") &&
         ok;
    ok = expect(status_for("cjsh_[red]missing ").find("Unknown command: cjsh_\\[red]missing") !=
                    std::string::npos,
                "status shows an unknown command name as literal text, not markup") &&
         ok;
    const std::string esac_pattern_unknown = "cjsh_esac_pattern_missing_command";
    ok = expect(status_for("case esac in (esac) " + esac_pattern_unknown + " ;; esac")
                        .find("Unknown command: " + esac_pattern_unknown) != std::string::npos,
                "status treats parenthesized esac as a pattern") &&
         ok;
    return ok;
}

// The status line and the highlighter share one input analysis. Neither reads
// here-document text as commands, and both still read the commands after it.
bool test_heredoc_status() {
    auto status_for = [](const std::string& input) {
        status_line::clear_transient_status_message();
        const char* message =
            status_line::create_below_syntax_message_at_cursor(input.c_str(), input.size());
        return message == nullptr ? std::string() : std::string(message);
    };
    // `:` is a builtin, so the status reaches the words after it.
    const std::string body_word = "cjsh_heredoc_body_word";
    bool ok = expect(
        status_for(": <<EOF\n" + body_word + " text\nEOF\n").find(body_word) == std::string::npos,
        "status does not read a here-document body as a command");
    ok = expect(status_for(": <<'EOF'\n" + body_word + "\n").find(body_word) == std::string::npos,
                "status does not read an unfinished here-document body as a command") &&
         ok;
    const std::string after = "cjsh_after_heredoc_missing_command";
    ok = expect(status_for(": <<EOF\n" + body_word + "\nEOF\n" + after + " ")
                        .find("Unknown command: " + after) != std::string::npos,
                "status still reports an unknown command after a here-document") &&
         ok;
    return ok;
}

bool test_buffer_function_status() {
    const std::string script = ": first\ncjsh_buffer_function() { :; }\ncjsh_buffer_function\n";
    const char* message =
        status_line::create_below_syntax_message_at_cursor(script.c_str(), script.size());
    const bool known =
        expect(message == nullptr ||
                   std::string_view(message).find("Unknown command") == std::string_view::npos,
               "status recognizes a function declared in the same buffer");
    const std::string missing = "cjsh_buffer_function() { cjsh_missing_in_function; }";
    message = status_line::create_below_syntax_message_at_cursor(missing.c_str(), missing.size());
    return expect(message != nullptr &&
                      std::string_view(message).find("Unknown command: cjsh_missing_in_function") !=
                          std::string_view::npos,
                  "status reports an unknown command in the function body") &&
           known;
}

bool test_cursor_command_path(const fs::path& root) {
    config::status_line_enabled = true;
    config::status_reporting_enabled = true;
    cjsh_filesystem::reset_path_hash();
    status_line::clear_transient_status_message();
    auto hint = [](const std::string& input, size_t cursor) {
        const std::string text = test_support::status_message_at_cursor(input, cursor);
        const size_t start = text.find("(/");
        return start == std::string::npos ? std::string() : text.substr(start);
    };
    const std::string expected = "(" + (root / "lookuptool").string() + ")";
    bool ok = true;
    for (size_t cursor : {0U, 1U, 9U, 10U}) {
        ok = expect(hint("lookuptool arg", cursor) == expected,
                    "show PATH resolution at either edge and inside the command token") &&
             ok;
    }
    ok = expect(hint("lookuptool arg", 11).empty() && hint("lookuptool arg", 14).empty() &&
                    hint("lookuptool arg", 0) == expected,
                "cursor-only movement removes and restores the path hint") &&
         ok;
    ok = expect(hint("lookuptool", 10) == expected,
                "show the path immediately after typing a complete command") &&
         ok;
    for (const std::string prefix : {"echo arg | ", "echo arg && ", "echo arg; ", "echo arg\n"}) {
        ok = expect(hint(prefix + "lookuptool", prefix.size() + 2) == expected,
                    "find the command under the cursor after command separators") &&
             ok;
    }
    const std::string glob = "echo @(word|lookuptool )";
    const size_t glob_cursor = glob.find("lookuptool") + 2;
    const bool saved_extglob = config::extglob_enabled;
    config::extglob_enabled = false;
    ok = expect(hint(glob, glob_cursor) == expected, "Show the command hint after a pipe") && ok;
    config::extglob_enabled = true;
    ok =
        expect(hint(glob, glob_cursor).empty(), "Refresh the quote map when extglob changes") && ok;
    config::extglob_enabled = saved_extglob;

    for (const std::string input :
         {"echo lookuptool", "echo > lookuptool", "# lookuptool", "lookupplain", "lookupdirectory",
          "lookupbroken", "$lookuptool", "echo", "lookupfunction", ""}) {
        ok = expect(hint(input, input.size()).empty(),
                    "do not hint arguments, redirection targets, comments, nonexecutables, or "
                    "shell commands") &&
             ok;
    }
    ok = expect(hint("lookuplink", 5) == "(" + (root / "lookuplink").string() + ")",
                "display the executable symlink path rather than its realpath") &&
         ok;

    shell->set_aliases({{"lookuptool", "echo alias"}});
    ok = expect(hint("lookuptool", 3).empty(), "aliases shadow external path hints") && ok;
    shell->set_aliases({});
    shell->set_interactive_mode(true);
    shell->set_abbreviations({{"lookuptool", "echo abbreviation"}});
    ok = expect(hint("lookuptool", 3).empty(), "interactive abbreviations shadow path hints") && ok;
    shell->set_abbreviations({});
    shell->set_interactive_mode(false);

    const fs::path first = root / "first";
    fs::create_directory(first);
    executable(first / "lookuptool");
    (void)cjsh_env::set_shell_variable_value("PATH", first.string() + ":" + root.string());
    ok = expect(hint("lookuptool", 3) == "(" + (first / "lookuptool").string() + ")",
                "path hints follow PATH order and refresh when PATH changes") &&
         ok;
    (void)cjsh_env::set_shell_variable_value("PATH", root.string());

    ok = expect(shell->execute(
                    "pathstatus() { CJSH_PATH_STATUS_COUNT=$((CJSH_PATH_STATUS_COUNT + 1)); "
                    "CJSH_STATUS_OUTPUT=banner; }") == 0,
                "create a callback to check cursor-only status refreshes") &&
         ok;
    (void)cjsh_env::set_shell_variable_value("CJSH_PATH_STATUS_COUNT", "0");
    status_line::set_user_status_callback_function("pathstatus");
    const char* combined = status_line::create_below_syntax_message_at_cursor("lookuptool arg", 0);
    ok = expect(combined && std::string(combined).find("banner\n" + expected) != std::string::npos,
                "command path hints compose with custom callback output") &&
         ok;
    (void)status_line::create_below_syntax_message_at_cursor("lookuptool arg", 14);
    (void)status_line::create_below_syntax_message_at_cursor("lookuptool arg", 3);
    ok = expect(cjsh_env::get_shell_variable_value("CJSH_PATH_STATUS_COUNT") == "1",
                "cursor-only changes do not rerun user callbacks") &&
         ok;
    status_line::clear_user_status_callback_function();

    executable(root / "lookupdocumented");
    completion_specs::CommandDoc doc;
    doc.summary = "List\n\tdirectory [contents] \\details";
    ok = expect(completion_specs::register_command_doc("lookupdocumented", doc),
                "register completion documentation for a status hint") &&
         ok;
    cjsh_filesystem::reset_path_hash();
    ok = expect(hint("lookupdocumented", 3) == "(" + (root / "lookupdocumented").string() +
                                                   ") - List directory \\[contents] \\\\details",
                "external hints reuse completion descriptions and sanitize and escape them") &&
         ok;
    (void)completion_specs::unregister_command_doc("lookupdocumented");

    config::status_reporting_enabled = false;
    status_line::clear_transient_status_message();
    ok = expect(hint("lookuptool", 3).empty(), "status-reporting off suppresses command paths") &&
         ok;
    config::status_reporting_enabled = true;
    config::status_line_enabled = false;
    ok = expect(hint("lookuptool", 3).empty(), "status-line off suppresses command paths") && ok;
    config::status_line_enabled = true;
    status_line::set_transient_status_message("Busy");
    const char* message = status_line::create_below_syntax_message_at_cursor("lookuptool", 3);
    ok = expect(message && std::string(message) == "Busy", "transient messages retain priority") &&
         ok;
    status_line::clear_transient_status_message();
    return ok;
}
bool test_cursor_shell_command_hints() {
    status_line::clear_transient_status_message();
    auto hint = [](const std::string& input, size_t cursor) {
        const std::string text = test_support::status_message_at_cursor(input, cursor);
        const size_t last_line = text.rfind('\n');
        return last_line == std::string::npos ? text : text.substr(last_line + 1);
    };
    const std::string cd_hint = "(cd) - Change the current directory";
    const std::string echo_hint = "(echo) - Write arguments to standard output";
    bool ok = expect(hint("cd /tmp", 0) == cd_hint && hint("cd /tmp", 1) == cd_hint &&
                         hint("cd /tmp", 2) == cd_hint,
                     "builtins show their name and description at either edge and inside the name");
    ok = expect(hint("cd /tmp", 3).empty() && hint("cd /tmp", 0) == cd_hint,
                "builtin hints follow cursor-only movement") &&
         ok;
    ok = expect(hint("echo", 2) == echo_hint &&
                    hint("lookupfunction", 3) == "(function) - lookupfunction",
                "builtins and defined functions take precedence over external counterparts") &&
         ok;
    ok = expect(hint("if true; then :; fi", 1) == "(keyword) - Evaluate a conditional block",
                "shell keywords show their source and description") &&
         ok;
    ok = expect(hint("lookuptool | echo arg", 14) == echo_hint &&
                    hint("echo arg; lookupfunction", 12) == "(function) - lookupfunction",
                "shell command hints work after command separators") &&
         ok;

    ok = expect(shell->execute("pwd() { :; }") == 0, "create a function shadowing a builtin") && ok;
    ok = expect(hint("pwd", 2) == "(function) - pwd", "functions take precedence over builtins") &&
         ok;
    shell->set_aliases({{"pwd", "lookuptool --flag"}, {"lookupalias", "echo\n\tvalue\r\x1b"}});
    ok = expect(hint("pwd", 2) == "(alias) - lookuptool --flag",
                "aliases show their definition and take precedence over functions") &&
         ok;
    ok = expect(hint("lookupalias", 3) == "(alias) - echo value",
                "alias expansion text is sanitized to a single safe status line") &&
         ok;

    shell->set_abbreviations({{"pwd", "lookupfunction --arg"}});
    shell->set_interactive_mode(true);
    ok = expect(hint("pwd", 2) == "(abbreviation) - lookupfunction --arg",
                "interactive abbreviations show their expansion before alias resolution") &&
         ok;
    shell->set_interactive_mode(false);
    ok = expect(hint("pwd", 2) == "(alias) - lookuptool --flag",
                "abbreviations do not apply outside interactive mode") &&
         ok;
    shell->set_abbreviations({});
    shell->set_aliases({});

    config::colors_enabled = true;
    config::syntax_highlighting_enabled = true;
    ok = expect(hint("echo", 2) == "[ic-diminish](echo)[/] - Write arguments to standard output" &&
                    hint("lookupfunction", 3) == "[ic-diminish](function)[/] - lookupfunction" &&
                    hint("if true; then :; fi", 1) ==
                        "[ic-diminish](keyword)[/] - Evaluate a conditional block",
                "source tags use the completion menu style without coloring descriptions") &&
         ok;
    const std::string external = hint("lookuptool", 3);
    ok = expect(external.rfind("[ic-diminish](/", 0) == 0 &&
                    external.substr(external.size() - 4) == ")[/]",
                "external paths use the completion source tag style with no dangling separator") &&
         ok;
    shell->set_aliases({{"lookupalias", "echo [red]value[/] \\suffix"}});
    ok = expect(hint("lookupalias", 3) ==
                    "[ic-diminish](alias)[/] - echo \\[red]value\\[/] \\\\suffix",
                "alias definitions cannot inject BBCode styles into the status line") &&
         ok;
    shell->set_aliases({});
    shell->set_abbreviations({{"lookupabbr", "echo [value]"}});
    shell->set_interactive_mode(true);
    ok = expect(hint("lookupabbr", 3) == "[ic-diminish](abbreviation)[/] - echo \\[value]",
                "abbreviation hints use source tag styling and escape expansion text") &&
         ok;
    shell->set_abbreviations({});
    shell->set_interactive_mode(false);
    config::syntax_highlighting_enabled = false;
    ok = expect(hint("echo", 2) == echo_hint,
                "disabled syntax highlighting leaves command hints unstyled") &&
         ok;
    config::syntax_highlighting_enabled = true;
    config::colors_enabled = false;
    ok = expect(hint("echo", 2) == echo_hint, "disabled colors leave command hints unstyled") && ok;

    config::status_reporting_enabled = false;
    status_line::clear_transient_status_message();
    ok = expect(hint("echo", 2).empty(), "status-reporting off suppresses shell command hints") &&
         ok;
    config::status_reporting_enabled = true;
    config::status_line_enabled = false;
    ok = expect(hint("echo", 2).empty(), "status-line off suppresses shell command hints") && ok;
    config::status_line_enabled = true;
    status_line::clear_transient_status_message();
    return ok;
}
bool test_agent_request_status() {
    auto status_for = [](const std::string& input) {
        status_line::clear_transient_status_message();
        const char* message =
            status_line::create_below_syntax_message_at_cursor(input.c_str(), input.size());
        return message == nullptr ? std::string() : std::string(message);
    };
    const std::string request = "@@ find the 5 largest files";
    bool ok = expect(agent_mode::command({"agent-mode", "set", "--trigger-prefix", "@@ ",
                                          "--command", "true"}) == 0,
                     "configure an agent trigger prefix");
    ok = expect(status_for(request).find("Unknown command") == std::string::npos,
                "an agent request is not reported as an unknown command") &&
         ok;
    ok = expect(status_for("cjsh_agent_missing ").find("Unknown command: cjsh_agent_missing") !=
                    std::string::npos,
                "a command without the trigger prefix is still reported") &&
         ok;
    ok = expect(agent_mode::command({"agent-mode", "off"}) == 0, "disable agent mode") && ok;
    ok = expect(status_for(request).find("Unknown command: @@") != std::string::npos,
                "disabled agent mode reports the prefix as an unknown command") &&
         ok;
    ok = expect(agent_mode::command({"agent-mode", "reset"}) == 0, "reset agent mode") && ok;
    return ok;
}
}  // namespace

int main() {
    char temporary[] = "/tmp/cjsh-command-lookup-XXXXXX";
    if (mkdtemp(temporary) == nullptr) {
        std::perror("mkdtemp");
        return 1;
    }
    const fs::path root(temporary);
    cjsh_env::reset_shell_state();
    cjsh_env::set_startup_active(false);
    config::interactive_mode = false;
    config::force_interactive = false;
    config::no_config = true;
    config::history_enabled = false;
    config::completion_learning_enabled = false;
    config::colors_enabled = false;
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
    (void)cjsh_env::set_shell_variable_value("PATH", root.string());

    const bool invocation = test_invocation_name();
    const bool suggestions = test_suggestions(root);
    const bool suggestion_reuse = test_suggestion_reuse(root);
    const bool builtins = test_builtin_resolution(root);
    const bool default_path = test_default_path_queries(root);
    const bool status = test_status_lookup_scope(root);
    const bool case_status = test_case_pattern_status();
    const bool function_status = test_buffer_function_status();
    const bool heredoc_status = test_heredoc_status();
    const bool cursor_path = test_cursor_command_path(root);
    const bool shell_hints = test_cursor_shell_command_hints();
    const bool agent_status = test_agent_request_status();
    shell.reset();
    fs::remove_all(root);
    if (!(suggestions && suggestion_reuse && builtins && default_path && status && case_status &&
          function_status && cursor_path && shell_hints && invocation && heredoc_status &&
          agent_status)) {
        return 1;
    }
    (void)std::printf("All 12 command lookup tests passed\n");
    return 0;
}
