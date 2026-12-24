/*
  test_history_expansion.cpp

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

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "history_expansion.h"
#include "history_file_utils.h"
#include "shell.h"

std::unique_ptr<Shell> shell;

static void log_failure(const char* test_name, const char* message) {
    (void)std::fprintf(stderr, "[FAIL] %s: %s\n", test_name, message);
}

#define EXPECT_TRUE(condition, test_name, message) \
    do {                                           \
        if (!(condition)) {                        \
            log_failure(test_name, message);       \
            return false;                          \
        }                                          \
    } while (0)

#define EXPECT_FALSE(condition, test_name, message) EXPECT_TRUE(!(condition), test_name, message)

static bool expect_streq(const std::string& actual, const std::string& expected,
                         const char* test_name, const char* message) {
    if (actual == expected) {
        return true;
    }

    (void)std::fprintf(stderr, "[FAIL] %s: %s\n", test_name, message);
    (void)std::fprintf(stderr, "  actual:   %s\n", actual.c_str());
    (void)std::fprintf(stderr, "  expected: %s\n", expected.c_str());
    return false;
}

static bool test_substring_search_skips_staged_entry() {
    const char* test_name = "substring_search_skips_staged_entry";
    const std::vector<std::string> history = {"echo alpha", "git status", "!?status?"};

    const auto result = HistoryExpansion::expand("!?status?", history, true);

    EXPECT_FALSE(result.has_error, test_name, "substring search should not fail");
    EXPECT_TRUE(result.was_expanded, test_name, "substring search should expand");
    return expect_streq(result.expanded_command, "git status", test_name,
                        "substring search should use the previous matching command");
}

static bool test_quick_substitution_skips_staged_entry() {
    const char* test_name = "quick_substitution_skips_staged_entry";
    const std::vector<std::string> history = {"echo alpha beta", "^beta^gamma"};

    const auto result = HistoryExpansion::expand("^beta^gamma", history, true);

    EXPECT_FALSE(result.has_error, test_name, "quick substitution should not fail");
    EXPECT_TRUE(result.was_expanded, test_name, "quick substitution should expand");
    return expect_streq(result.expanded_command, "echo alpha gamma", test_name,
                        "quick substitution should target the previous command");
}

static bool test_quick_substitution_rejects_empty_search() {
    const char* test_name = "quick_substitution_rejects_empty_search";
    const std::vector<std::string> commands = {
        "^^", "^^^", "^^^^^^^^^^^", std::string(39, '^'), "^^replacement^",
    };
    for (const auto& command : commands) {
        for (bool staged : {false, true}) {
            std::vector<std::string> history = {"clear"};
            if (staged) {
                history.push_back(command);
            }
            const auto result = HistoryExpansion::expand(command, history, staged);
            EXPECT_TRUE(result.has_error, test_name, "empty search must not replay history");
            EXPECT_FALSE(result.was_expanded, test_name, "invalid input must not expand");
            EXPECT_TRUE(result.error_message.find("empty search") != std::string::npos, test_name,
                        "error should explain the empty search");
            if (!expect_streq(result.expanded_command, command, test_name,
                              "invalid input must remain unchanged")) {
                return false;
            }
        }
    }
    return true;
}

static bool test_quick_substitution_valid_forms() {
    const char* test_name = "quick_substitution_valid_forms";
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"^alpha^gamma", "echo gamma alpha beta"},
        {"^alpha^gamma^", "echo gamma alpha beta"},
        {"^alpha^", "echo  alpha beta"},
        {"^alpha^^", "echo  alpha beta"},
        {"^alpha^alpha^", "echo alpha alpha beta"},
    };
    return std::all_of(cases.begin(), cases.end(), [test_name](const auto& entry) {
        const auto& [command, expected] = entry;
        const auto result = HistoryExpansion::expand(command, {"echo alpha alpha beta"});
        EXPECT_FALSE(result.has_error, test_name, "valid substitution should succeed");
        EXPECT_TRUE(result.was_expanded, test_name, "valid substitution should expand");
        return expect_streq(result.expanded_command, expected, test_name,
                            "only the first match should be replaced");
    });
}

static bool test_quick_substitution_preserves_suffix() {
    const char* test_name = "quick_substitution_preserves_suffix";
    const std::vector<std::string> suffixes = {" extra", " && echo done", "^^"};
    return std::all_of(suffixes.begin(), suffixes.end(), [test_name](const std::string& suffix) {
        const auto result = HistoryExpansion::expand("^alpha^beta^" + suffix, {"echo alpha"});
        EXPECT_FALSE(result.has_error, test_name, "substitution with suffix should succeed");
        EXPECT_TRUE(result.was_expanded, test_name, "substitution with suffix should expand");
        return expect_streq(result.expanded_command, "echo beta" + suffix, test_name,
                            "text after the closing caret must not be discarded");
    });
}

static bool test_quick_substitution_errors() {
    const char* test_name = "quick_substitution_errors";
    const auto missing_history = HistoryExpansion::expand("^alpha^beta^", {});
    EXPECT_TRUE(missing_history.has_error, test_name, "missing history should fail");
    EXPECT_FALSE(missing_history.was_expanded, test_name, "missing history must not expand");
    const auto missing_match = HistoryExpansion::expand("^missing^beta^", {"echo alpha"});
    EXPECT_TRUE(missing_match.has_error, test_name, "missing match should fail");
    EXPECT_FALSE(missing_match.was_expanded, test_name, "missing match must not expand");
    return true;
}

static bool test_previous_command_word_designators_expand() {
    const char* test_name = "previous_command_word_designators_expand";
    const std::vector<std::string> history = {"cp source.txt dest.txt", "!$"};

    const auto last_arg = HistoryExpansion::expand("!$", history, true);
    EXPECT_FALSE(last_arg.has_error, test_name, "!$ should not fail");
    EXPECT_TRUE(last_arg.was_expanded, test_name, "!$ should expand");
    if (!expect_streq(last_arg.expanded_command, "dest.txt", test_name,
                      "!$ should expand to the previous command's last argument")) {
        return false;
    }

    const auto first_arg = HistoryExpansion::expand("!^", history, true);
    EXPECT_FALSE(first_arg.has_error, test_name, "!^ should not fail");
    EXPECT_TRUE(first_arg.was_expanded, test_name, "!^ should expand");
    if (!expect_streq(first_arg.expanded_command, "source.txt", test_name,
                      "!^ should expand to the previous command's first argument")) {
        return false;
    }

    const auto all_args = HistoryExpansion::expand("!*", history, true);
    EXPECT_FALSE(all_args.has_error, test_name, "!* should not fail");
    EXPECT_TRUE(all_args.was_expanded, test_name, "!* should expand");
    return expect_streq(all_args.expanded_command, "source.txt dest.txt", test_name,
                        "!* should expand to all previous command arguments");
}

static bool test_double_bang_replays_last_expanded_command() {
    const char* test_name = "double_bang_replays_last_expanded_command";
    const std::vector<std::string> history = {"echo alpha", "echo alpha", "!!"};

    const auto result = HistoryExpansion::expand("!!", history, true);

    EXPECT_FALSE(result.has_error, test_name, "double bang should not fail");
    EXPECT_TRUE(result.was_expanded, test_name, "double bang should expand");
    return expect_streq(result.expanded_command, "echo alpha", test_name,
                        "double bang should replay the previous expanded command");
}

static bool test_committed_history_event_selection() {
    const char* test_name = "committed_history_event_selection";
    const std::vector<std::string> history = {"echo older alpha", "echo newest beta"};
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"!!", "echo newest beta"},
        {"echo !!", "echo echo newest beta"},
        {"!-1", "echo newest beta"},
        {"!-2", "echo older alpha"},
        {"!0", "echo older alpha"},
        {"!1", "echo newest beta"},
        {"!echo", "echo newest beta"},
        {"!?newest?", "echo newest beta"},
        {"!?older?", "echo older alpha"},
        {"^newest^changed^", "echo changed beta"},
        {"echo !$ !^ !*", "echo beta newest newest beta"},
        {"echo !!:$ !!:^ !!:*", "echo beta newest newest beta"},
        {"echo !:0 !:1-2 !:2-", "echo echo newest beta beta"},
        {"echo !-1:$ !echo:^ !?newest?:*", "echo beta newest newest beta"},
        {"!00", "echo older alpha"},
        {"!1:", "echo newest beta"},
        {"!0:0", "echo"},
        {"!0:1-", "older alpha"},
        {"!0:1-2", "older alpha"},
        {"!?alpha", "echo older alpha"},
        {"!!; !!", "echo newest beta; echo newest beta"},
    };
    for (const auto& [command, expected] : cases) {
        const auto result = HistoryExpansion::expand(command, history);
        EXPECT_FALSE(result.has_error, test_name, command.c_str());
        EXPECT_TRUE(result.was_expanded && result.should_echo, test_name, command.c_str());
        if (!expect_streq(result.expanded_command, expected, test_name, command.c_str())) {
            return false;
        }
    }
    const auto single = HistoryExpansion::expand("!!", {"echo only"});
    EXPECT_FALSE(single.has_error, test_name, "a single committed entry must be usable");
    return expect_streq(single.expanded_command, "echo only", test_name,
                        "the only entry must not be discarded");
}

static bool test_committed_history_errors_preserve_input() {
    const char* test_name = "committed_history_errors_preserve_input";
    for (const std::string command :
         {"!!", "!-1", "!0", "!echo", "!?echo?", "!$", "!^", "!*", "!:1", "^old^new^"}) {
        const auto result = HistoryExpansion::expand(command, {});
        EXPECT_TRUE(result.has_error, test_name, command.c_str());
        EXPECT_FALSE(result.was_expanded, test_name, command.c_str());
        EXPECT_TRUE(result.error_message.find("event not found") != std::string::npos, test_name,
                    command.c_str());
        if (!expect_streq(result.expanded_command, command, test_name, command.c_str())) {
            return false;
        }
    }
    const std::vector<std::string> commands = {"!-2",  "!1",     "!missing",     "!?missing?",
                                               "!!:9", "!0:1-9", "^missing^new^"};
    return std::all_of(commands.begin(), commands.end(), [test_name](const std::string& command) {
        const auto result = HistoryExpansion::expand(command, {"echo only"});
        EXPECT_TRUE(result.has_error, test_name, command.c_str());
        EXPECT_FALSE(result.was_expanded, test_name, command.c_str());
        return expect_streq(result.expanded_command, command, test_name, command.c_str());
    });
}

static bool test_word_designators_reject_missing_words() {
    const char* test_name = "word_designators_reject_missing_words";
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"!^", "!^: bad word specifier"},    {"!*", "!*: bad word specifier"},
        {"!!:^", "!:^: bad word specifier"}, {"!!:*", "!:*: bad word specifier"},
        {"!!:1", "bad word specifier"},      {"!!:1-", "bad word specifier"},
    };
    return std::all_of(cases.begin(), cases.end(), [test_name](const auto& item) {
        const auto& [command, expected_error] = item;
        const auto result = HistoryExpansion::expand(command, {"echo"});
        EXPECT_TRUE(result.has_error, test_name, command.c_str());
        EXPECT_FALSE(result.was_expanded, test_name, command.c_str());
        return expect_streq(result.error_message, expected_error, test_name, command.c_str()) &&
               expect_streq(result.expanded_command, command, test_name, command.c_str());
    });
}

static bool test_literal_history_syntax_is_not_reexpanded() {
    const char* test_name = "literal_history_syntax_is_not_reexpanded";
    for (const std::string command : {"echo '!!'", "echo \\!\\!", "echo hello!", "! true"}) {
        const auto result = HistoryExpansion::expand(command, {"echo previous"});
        EXPECT_FALSE(result.has_error || result.was_expanded || result.should_echo, test_name,
                     command.c_str());
        if (!expect_streq(result.expanded_command, command, test_name, command.c_str())) {
            return false;
        }
    }
    const auto result = HistoryExpansion::expand("!!", {"echo '!!'"});
    EXPECT_FALSE(result.has_error, test_name, "replayed text must not expand recursively");
    return expect_streq(result.expanded_command, "echo '!!'", test_name,
                        "literal bangs in the recalled command must survive");
}

static bool test_bracket_negation_is_not_history_expansion() {
    const char* test_name = "bracket_negation_is_not_history_expansion";
    const std::vector<std::string> history = {"echo previous"};
    for (const std::string command :
         {"echo [!0-9]", "echo [!name]", "echo [![:digit:]]", "echo [!]x]", "echo [!\\]]"}) {
        const auto result = HistoryExpansion::expand(command, history);
        EXPECT_FALSE(result.has_error || result.was_expanded || result.should_echo, test_name,
                     command.c_str());
        if (!expect_streq(result.expanded_command, command, test_name, command.c_str())) {
            return false;
        }
    }
    const auto mixed = HistoryExpansion::expand("echo [!0-9]; !!", history);
    EXPECT_FALSE(mixed.has_error, test_name, "Expand the separate event without an error");
    EXPECT_TRUE(mixed.was_expanded, test_name, "Expand the separate event");
    if (!expect_streq(mixed.expanded_command, "echo [!0-9]; echo previous", test_name,
                      "Preserve the pattern and expand the separate event")) {
        return false;
    }
    const auto unclosed = HistoryExpansion::expand("echo [!missing", history);
    EXPECT_TRUE(unclosed.has_error, test_name, "An unclosed bracket does not protect the bang");
    return true;
}

static bool test_history_file_decodes_entries() {
    const char* test_name = "history_file_decodes_entries";
    const std::string content =
        "# timestamp=1 frequency=1 code=0 ms=1 cwd=%2Ftmp\n"
        "echo older\n\n"
        "# timestamp=2 frequency=1 code=127 ms=2 cwd=%2Ftmp\n"
        "  echo first\\n\\n\\techo second\n"
        "echo 'literal\\\\n' 'C:\\\\tmp'\\t\\x23tag café\n"
        "echo final";
    const auto entries = history_file_utils::parse_history_entries(content);
    const std::vector<std::string> expected = {
        "echo older",
        "  echo first\n\n\techo second",
        "echo 'literal\\n' 'C:\\tmp'\t#tag café",
        "echo final",
    };
    EXPECT_TRUE(entries == expected, test_name,
                "metadata and blank lines must be skipped and commands decoded exactly once");
    const auto replay = HistoryExpansion::expand("!-3", entries);
    EXPECT_FALSE(replay.has_error, test_name, "multiline history should expand");
    return expect_streq(replay.expanded_command, expected[1], test_name,
                        "a multiline command must remain one event with real newlines");
}

static bool test_history_file_rejects_malformed_entries() {
    const char* test_name = "history_file_rejects_malformed_entries";
    const auto entries = history_file_utils::parse_history_entries(
        "echo valid\ninvalid\\q\ninvalid\\xZZ\ntruncated\\\n\\r\necho last\n");
    EXPECT_TRUE(entries == std::vector<std::string>({"echo valid", "echo last"}), test_name,
                "invalid escapes and empty decoded records must not become history events");
    EXPECT_TRUE(history_file_utils::parse_history_entries("\n# metadata only\n").empty(), test_name,
                "a file without commands must produce empty history");
    return true;
}

static bool test_lexer_decides_quotes_and_words() {
    const char* test_name = "lexer_decides_quotes_and_words";
    const std::vector<std::string> history = {"echo $(printf '%s' a b) c", "x"};

    // bash 5.3 keeps a ! after any backslash literal, also after an escaped one.
    const auto after_escaped_backslash = HistoryExpansion::expand("echo \\\\!!", history, false);
    EXPECT_FALSE(after_escaped_backslash.was_expanded, test_name,
                 "a ! after a backslash stays literal, as in bash 5.3");
    const auto escaped = HistoryExpansion::expand("echo \\!! '!!'", history, false);
    EXPECT_FALSE(escaped.was_expanded, test_name, "escaped and single-quoted ! stay literal");
    const auto double_quoted = HistoryExpansion::expand("echo \"!!\" \"hello!\"", history, false);
    EXPECT_TRUE(double_quoted.was_expanded, test_name,
                "!! expands in double quotes while trailing ! before quote stays literal");
    EXPECT_FALSE(double_quoted.has_error, test_name,
                 "double-quoted history expansion should succeed");
    if (!expect_streq(double_quoted.expanded_command, "echo \"x\" \"hello!\"", test_name,
                      "double-quoted history expansion matches bash")) {
        return false;
    }
    const auto comment = HistoryExpansion::expand("echo x # !!", history, false);
    EXPECT_FALSE(comment.was_expanded, test_name, "a comment is not expanded, as in bash");

    // A backquote body is shell syntax. A quote inside it still hides !!.
    const auto backquote = HistoryExpansion::expand("echo `echo !!` `echo '!!'`", history, false);
    if (!expect_streq(backquote.expanded_command, "echo `echo x` `echo '!!'`", test_name,
                      "!! expands in a backquote, but not in quotes inside it")) {
        return false;
    }

    // A backslash in the backquote body does not hide the quotes in it.
    const auto escaped_body =
        HistoryExpansion::expand("echo `printf %s 'hi!zzq' \\$HOME`", history, false);
    EXPECT_FALSE(escaped_body.has_error || escaped_body.was_expanded, test_name,
                 "! in quotes inside a backquote with a backslash stays literal");

    // bash 5.3 reads the source text of a backquote body, so in double quotes the
    // ' of it's and the ' of Bob's are one single-quoted string.
    const auto double_quoted_body =
        HistoryExpansion::expand("echo \"`echo \\\"it's\\\" !! \\\"Bob's\\\"`\"", history, false);
    EXPECT_FALSE(double_quoted_body.was_expanded, test_name,
                 "the source text of a quoted backquote body decides its quotes");

    const auto unmatched_quote =
        HistoryExpansion::expand("echo `echo it's !!` z !!", history, false);
    if (!expect_streq(unmatched_quote.expanded_command, "echo `echo it's x` z x", test_name,
                      "a backquote closes its body after an unmatched apostrophe")) {
        return false;
    }

    const auto comment_quote = HistoryExpansion::expand("echo `ls # it's` !!", history, false);
    if (!expect_streq(comment_quote.expanded_command, "echo `ls # it's` x", test_name,
                      "an apostrophe in a backquote comment does not hide later history")) {
        return false;
    }

    const auto after_backquote =
        HistoryExpansion::expand("echo `echo it's` $(echo !!)", history, false);
    if (!expect_streq(after_backquote.expanded_command, "echo `echo it's` $(echo x)", test_name,
                      "history expands after a backquote with an unmatched apostrophe")) {
        return false;
    }

    // A command substitution is one word, as in bash.
    const std::vector<std::string> substitution = {"echo $(printf '%s' a b) c"};
    const auto second = HistoryExpansion::expand("!:2", substitution, false);
    if (!expect_streq(second.expanded_command, "c", test_name,
                      "!:2 counts a command substitution as one word")) {
        return false;
    }
    const auto first = HistoryExpansion::expand("!^", substitution, false);
    return expect_streq(first.expanded_command, "$(printf '%s' a b)", test_name,
                        "!^ keeps the command substitution");
}

static bool test_word_designator_edges_and_ranges() {
    const char* test_name = "word_designator_edges_and_ranges";
    const std::vector<std::string> blank_history = {"   "};
    for (const char* expr : {"!$", "!:$", "!:^", "!:*"}) {
        const auto res = HistoryExpansion::expand(expr, blank_history, false);
        EXPECT_TRUE(res.has_error, test_name,
                    "word designators on a blank command must report an error");
        EXPECT_FALSE(res.was_expanded, test_name,
                     "failed word designators must not mark the command expanded");
    }

    const std::vector<std::string> history = {"echo alpha beta gamma", "git commit -m msg"};
    const auto open_range = HistoryExpansion::expand("echo !!:1-", history, false);
    EXPECT_FALSE(open_range.has_error, test_name, "open-ended range should succeed");
    if (!expect_streq(open_range.expanded_command, "echo commit -m msg", test_name,
                      "!!:1- should expand from word 1 through the final word")) {
        return false;
    }

    const auto numbered_word = HistoryExpansion::expand("echo !0:2", history, false);
    EXPECT_FALSE(numbered_word.has_error, test_name, "event number with word index should succeed");
    if (!expect_streq(numbered_word.expanded_command, "echo beta", test_name,
                      "!0:2 should select the second argument of event 0")) {
        return false;
    }

    const auto search_word = HistoryExpansion::expand("echo !?alpha?:$", history, false);
    EXPECT_FALSE(search_word.has_error, test_name, "substring search with :$ should succeed");
    if (!expect_streq(search_word.expanded_command, "echo gamma", test_name,
                      "!?alpha?:$ should select the final word of the matching event")) {
        return false;
    }

    const auto bare_colon = HistoryExpansion::expand("!!:", history, false);
    EXPECT_FALSE(bare_colon.has_error, test_name,
                 "trailing colon without designator should expand");
    if (!expect_streq(bare_colon.expanded_command, "git commit -m msg", test_name,
                      "!!: should keep the referenced command when no word designator follows")) {
        return false;
    }

    const auto quote_words_mod = HistoryExpansion::expand("!:x", history, false);
    EXPECT_FALSE(quote_words_mod.has_error, test_name, ":x modifier should succeed");
    if (!expect_streq(quote_words_mod.expanded_command, "'git' 'commit' '-m' 'msg'", test_name,
                      "!:x should quote each word of the referenced command")) {
        return false;
    }

    const auto print_only = HistoryExpansion::expand("!!:p", history, false);
    EXPECT_TRUE(print_only.was_expanded && print_only.print_only, test_name,
                "!!:p should mark print_only");
    EXPECT_FALSE(print_only.has_error, test_name, "!!:p should succeed without error");
    if (!expect_streq(print_only.expanded_command, "git commit -m msg", test_name,
                      "!!:p should expand to the referenced command")) {
        return false;
    }

    const std::vector<std::string> path_history = {"echo /usr/local/bin/file.tar.gz"};
    if (!expect_streq(HistoryExpansion::expand("!$:h", path_history, false).expanded_command,
                      "/usr/local/bin", test_name, ":h returns head directory") ||
        !expect_streq(HistoryExpansion::expand("!$:t", path_history, false).expanded_command,
                      "file.tar.gz", test_name, ":t returns tail basename") ||
        !expect_streq(HistoryExpansion::expand("!$:r", path_history, false).expanded_command,
                      "/usr/local/bin/file.tar", test_name, ":r strips trailing extension") ||
        !expect_streq(HistoryExpansion::expand("!$:e", path_history, false).expanded_command, "gz",
                      test_name, ":e returns trailing extension") ||
        !expect_streq(
            HistoryExpansion::expand("!!:s/bin/sbin/", path_history, false).expanded_command,
            "echo /usr/local/sbin/file.tar.gz", test_name, ":s substitutes first match") ||
        !expect_streq(HistoryExpansion::expand("!!:gs/l/L/", path_history, false).expanded_command,
                      "echo /usr/LocaL/bin/fiLe.tar.gz", test_name,
                      ":gs substitutes all matches")) {
        return false;
    }

    for (const char* bad : {"!!:z", "!!:g", "!!:s", "!!:s/foo", "!!:s//x/", "!!:s/missing/x/"}) {
        const auto result = HistoryExpansion::expand(bad, history, false);
        EXPECT_TRUE(result.has_error, test_name, bad);
        EXPECT_FALSE(result.was_expanded, test_name, bad);
    }
    if (!expect_streq(
            HistoryExpansion::expand("!!:s/bin/sbin next", path_history, false).expanded_command,
            "echo /usr/local/sbin/file.tar.gz next", test_name,
            "whitespace ends a substitution without a final delimiter")) {
        return false;
    }
    EXPECT_TRUE(HistoryExpansion::expand("!$:e", history, false).expanded_command.empty(),
                test_name, "a name without a suffix has an empty extension");

    for (const char* bad : {"!:99", "!:0-99", "!:3-1"}) {
        const auto res = HistoryExpansion::expand(bad, history, false);
        EXPECT_TRUE(res.has_error, test_name, "invalid word designators must fail cleanly");
    }

    const auto bare_dash = HistoryExpansion::expand("echo !-x", history, false);
    EXPECT_FALSE(bare_dash.was_expanded || bare_dash.has_error, test_name,
                 "non-numeric !- token should stay literal");
    return true;
}

int main() {
    using TestFunction = bool (*)();
    const TestFunction tests[] = {
        test_substring_search_skips_staged_entry,
        test_quick_substitution_skips_staged_entry,
        test_quick_substitution_rejects_empty_search,
        test_quick_substitution_valid_forms,
        test_quick_substitution_preserves_suffix,
        test_quick_substitution_errors,
        test_previous_command_word_designators_expand,
        test_double_bang_replays_last_expanded_command,
        test_committed_history_event_selection,
        test_committed_history_errors_preserve_input,
        test_word_designators_reject_missing_words,
        test_literal_history_syntax_is_not_reexpanded,
        test_bracket_negation_is_not_history_expansion,
        test_history_file_decodes_entries,
        test_history_file_rejects_malformed_entries,
        test_lexer_decides_quotes_and_words,
        test_word_designator_edges_and_ranges,
    };

    const std::size_t test_count = sizeof(tests) / sizeof(tests[0]);
    std::size_t failures = 0;
    bool all_passed = true;
    for (const auto test : tests) {
        if (!test()) {
            all_passed = false;
            ++failures;
        }
    }

    if (!all_passed) {
        (void)std::fprintf(stderr, "%zu/%zu history expansion tests failed\n", failures,
                           test_count);
        return 1;
    }

    (void)std::printf("All %zu history expansion tests passed\n", test_count);
    return 0;
}
