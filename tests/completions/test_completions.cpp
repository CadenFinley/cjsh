/*
  test_completions.cpp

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

#include <sys/stat.h>
#include <sys/types.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <ios>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include "builtins_completions_handler.h"
#include "cjsh_completions.h"
#include "cjsh_filesystem.h"
#include "cjshopt_registry.h"
#include "command_line_utils.h"
#include "completion_context.h"
#include "completion_history.h"
#include "completion_spec.h"
#include "completion_spell.h"
#include "completion_tracker.h"
#include "completion_utils.h"
#include "external_sub_completions.h"
#include "isocline/isocline.h"
#include "job_control.h"
#include "shell.h"
#include "shell_env.h"
#include "string_utils.h"
#include "suggestion_utils.h"
extern "C" {
#include "common.h"
#include "completions.h"
#include "env.h"
#include "stringbuf.h"
#include "tty.h"
}

static void log_failure(const char* test_name, const char* message) {
    (void)std::fprintf(stderr, "[FAIL] %s: %s\n", test_name, message);
}

#define EXPECT_TRUE(condition, test_name, message)    \
    do {                                              \
        const bool cjsh_test_condition = (condition); \
        if (!cjsh_test_condition) {                   \
            log_failure(test_name, message);          \
            return false;                             \
        }                                             \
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

struct CompletionAction {
    std::string text;
    long delete_before;
    long delete_after;
    const char* source;
};

static bool test_cd_suggestion_path_contexts() {
    const char* test_name = "cd_suggestion_path_contexts";
    namespace fs = std::filesystem;
    const fs::path root = fs::path(std::getenv("HOME")) / "cd-suggestions";
    fs::create_directories(root / "projects" / "alpha");
    fs::create_directory(root / "archive");
    std::ofstream(root / "report").put('x');

    const auto missing_leaf = suggestion_utils::generate_cd_suggestions("archiv", root.string());
    EXPECT_TRUE(std::find(missing_leaf.begin(), missing_leaf.end(), "Did you mean 'cd archive'?") !=
                    missing_leaf.end(),
                test_name, "missing leaf should suggest a similar directory");

    const auto missing_name = suggestion_utils::generate_cd_suggestions("absent", root.string());
    EXPECT_TRUE(std::find(missing_name.begin(), missing_name.end(),
                          "Try 'ls' to see available directories.") != missing_name.end(),
                test_name, "missing name should include the directory diagnostic");
    EXPECT_TRUE(std::find(missing_name.begin(), missing_name.end(),
                          "Use 'cd ..' to go to parent directory.") != missing_name.end(),
                test_name, "missing leaf should include the parent diagnostic");

    const std::string nested_typo = (root / "projects" / "alpa").string();
    const auto nested = suggestion_utils::generate_cd_suggestions(nested_typo, root.string());
    EXPECT_TRUE(std::find(nested.begin(), nested.end(),
                          "Did you mean 'cd " + (root / "projects" / "alpha").string() + "'?") !=
                    nested.end(),
                test_name, "absolute nested path should suggest its sibling directory");
    EXPECT_TRUE(
        std::find(nested.begin(), nested.end(),
                  "Check if '" + (root / "projects").string() + "' exists first.") == nested.end(),
        test_name, "nested path should omit the parent diagnostic when the parent exists");

    const std::string missing_parent = (root / "projectz" / "alpha").string();
    const auto orphan = suggestion_utils::generate_cd_suggestions(missing_parent, root.string());
    EXPECT_TRUE(
        std::find(orphan.begin(), orphan.end(),
                  "Check if '" + (root / "projectz").string() + "' exists first.") != orphan.end(),
        test_name, "nested path should name its parent diagnostic when the parent is missing");

    const auto relative_orphan =
        suggestion_utils::generate_cd_suggestions("projectz/alpha", root.string());
    EXPECT_TRUE(std::find(relative_orphan.begin(), relative_orphan.end(),
                          "Check if 'projectz' exists first.") != relative_orphan.end(),
                test_name, "relative path should name its missing parent");

    const auto relative_nested =
        suggestion_utils::generate_cd_suggestions("projects/alpa", root.string());
    EXPECT_TRUE(std::find(relative_nested.begin(), relative_nested.end(),
                          "Did you mean 'cd projects/alpha'?") != relative_nested.end(),
                test_name, "relative nested path should preserve a relative suggestion");
    EXPECT_TRUE(std::find(relative_nested.begin(), relative_nested.end(),
                          "Check if 'projects' exists first.") == relative_nested.end(),
                test_name, "relative path should omit the diagnostic for an existing parent");

    const auto file = suggestion_utils::generate_cd_suggestions("report", root.string());
    EXPECT_TRUE(std::find(file.begin(), file.end(), "Did you mean 'cd report'?") == file.end(),
                test_name, "cd should omit regular files");

    return true;
}

static std::vector<CompletionAction> g_completion_actions;
static const std::unordered_map<std::string, completion_spell::SpellCorrectionMatch>*
    g_spell_matches = nullptr;
static size_t g_spell_prefix_len = 0;

static void completion_action_completer(ic_completion_env_t* cenv, const char* prefix) {
    completion_tracker::completion_session_begin(cenv, prefix);
    for (const auto& action : g_completion_actions) {
        const char* source = action.source == nullptr ? "test" : action.source;
        (void)completion_tracker::safe_add_completion_prim_with_source(
            cenv, action.text.c_str(), nullptr, nullptr, source, action.delete_before,
            action.delete_after);
    }
    completion_tracker::completion_session_end();
}

static void spell_match_completer(ic_completion_env_t* cenv, const char* prefix) {
    if (g_spell_matches == nullptr) {
        return;
    }
    completion_tracker::completion_session_begin(cenv, prefix);
    completion_spell::add_spell_correction_matches(cenv, *g_spell_matches, g_spell_prefix_len);
    completion_tracker::completion_session_end();
}

static ssize_t run_completion_generation_at(const char* input, ssize_t cursor,
                                            ic_completer_fun_t* completer, ssize_t max_results) {
    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return -1;
    }
    completions_set_completer(env->completions, completer, nullptr);
    return completions_generate(env, env->completions, input, cursor, max_results);
}

static ssize_t run_completion_generation(const char* input, ic_completer_fun_t* completer,
                                         ssize_t max_results) {
    return run_completion_generation_at(input, static_cast<ssize_t>(std::strlen(input)), completer,
                                        max_results);
}

static ssize_t run_hint_generation(const char* input) {
    ic_env_t* env = ic_get_env();
    completions_set_completer(env->completions, &cjsh_default_completer, nullptr);
    return completions_generate_hint(env, env->completions, input,
                                     static_cast<ssize_t>(std::strlen(input)), 2);
}

class ScopedEnvironmentValue {
   public:
    ScopedEnvironmentValue(const char* name, const std::string& value) : name_(name) {
        if (const char* previous = getenv(name)) {
            previous_ = previous;
        }
        (void)setenv(name, value.c_str(), 1);
    }
    ~ScopedEnvironmentValue() {
        if (previous_) {
            (void)setenv(name_.c_str(), previous_->c_str(), 1);
        } else {
            (void)unsetenv(name_.c_str());
        }
        cjsh_filesystem::reset_path_hash();
    }

   private:
    std::string name_;
    std::optional<std::string> previous_;
};

static bool generated_completions_include_replacement(const char* replacement) {
    if (replacement == nullptr) {
        return false;
    }

    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return false;
    }

    ssize_t count = completions_count(env->completions);
    for (ssize_t i = 0; i < count; ++i) {
        const char* candidate = completions_get_replacement(env->completions, i);
        if (candidate != nullptr && std::strcmp(candidate, replacement) == 0) {
            return true;
        }
    }

    return false;
}

static std::string generated_completion_source_for_replacement(const char* replacement) {
    ic_env_t* env = ic_get_env();
    if (replacement == nullptr || env == nullptr || env->completions == nullptr) {
        return {};
    }

    for (ssize_t i = 0; i < completions_count(env->completions); ++i) {
        const char* candidate = completions_get_replacement(env->completions, i);
        const char* source = completions_get_source(env->completions, i);
        if (candidate != nullptr && source != nullptr && std::strcmp(candidate, replacement) == 0) {
            return source;
        }
    }
    return {};
}

static std::vector<std::string> generated_completion_replacements() {
    std::vector<std::string> replacements;
    ic_env_t* env = ic_get_env();
    if (env != nullptr && env->completions != nullptr) {
        for (ssize_t i = 0; i < completions_count(env->completions); ++i) {
            replacements.emplace_back(completions_get_replacement(env->completions, i));
        }
    }
    return replacements;
}

static bool write_completion_history(const std::string& content) {
    std::ofstream history_file(cjsh_filesystem::g_cjsh_history_path());
    history_file << content;
    history_file.close();
    return history_file.good();
}

static bool first_generated_completion_matches(const char* replacement, const char* source) {
    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return false;
    }

    const char* actual_replacement = completions_get_replacement(env->completions, 0);
    const char* actual_source = completions_get_source(env->completions, 0);
    return actual_replacement != nullptr && actual_source != nullptr &&
           std::strcmp(actual_replacement, replacement) == 0 &&
           std::strcmp(actual_source, source) == 0;
}

static bool generated_completions_include_source(const char* source) {
    if (source == nullptr) {
        return false;
    }

    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return false;
    }

    ssize_t count = completions_count(env->completions);
    for (ssize_t i = 0; i < count; ++i) {
        const char* candidate_source = completions_get_source(env->completions, i);
        if (candidate_source != nullptr && std::strcmp(candidate_source, source) == 0) {
            return true;
        }
    }

    return false;
}

static ssize_t generated_completion_index_with_source(const char* source) {
    if (source == nullptr) {
        return -1;
    }

    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return -1;
    }

    ssize_t count = completions_count(env->completions);
    for (ssize_t i = 0; i < count; ++i) {
        const char* candidate_source = completions_get_source(env->completions, i);
        if (candidate_source != nullptr && std::strcmp(candidate_source, source) == 0) {
            return i;
        }
    }

    return -1;
}

static void clear_generated_completions() {
    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return;
    }
    completions_clear(env->completions);
}

static bool apply_single_generated_completion(const char* input, ssize_t cursor,
                                              const CompletionAction& action, std::string& result,
                                              ssize_t& new_pos) {
    g_completion_actions = {action};
    ssize_t count = run_completion_generation_at(input, cursor, &completion_action_completer, 64);
    g_completion_actions.clear();
    if (count != 1) {
        return false;
    }

    ic_env_t* env = ic_get_env();
    if (env == nullptr || env->completions == nullptr) {
        return false;
    }

    stringbuf_t* buffer = sbuf_new(env->mem);
    if (buffer == nullptr) {
        return false;
    }

    sbuf_replace(buffer, input);
    new_pos = completions_apply(env->completions, 0, buffer, cursor);
    result = sbuf_string(buffer);
    sbuf_free(buffer);
    completions_clear(env->completions);
    return new_pos >= 0;
}

static bool test_quote_and_unquote_paths() {
    const char* test_name = "quote_and_unquote_paths";

    std::string plain = "simple";
    if (!expect_streq(completion_utils::quote_path_if_needed(plain), "simple", test_name,
                      "plain path should be unchanged")) {
        return false;
    }

    std::string spaced = "two words";
    if (!expect_streq(completion_utils::quote_path_if_needed(spaced), "two\\ words", test_name,
                      "spaces in paths should be escaped")) {
        return false;
    }

    std::string with_quotes = "a\"b\\c";
    if (!expect_streq(completion_utils::quote_path_if_needed(with_quotes), "a\\\"b\\\\c", test_name,
                      "quotes and backslashes should be escaped")) {
        return false;
    }

    if (!expect_streq(completion_utils::unquote_path("\"two words\""), "two words", test_name,
                      "double-quoted path should be unquoted")) {
        return false;
    }

    if (!expect_streq(completion_utils::unquote_path("'a b'"), "a b", test_name,
                      "single-quoted path should be unquoted")) {
        return false;
    }

    if (!expect_streq(completion_utils::unquote_path("a\\ b"), "a b", test_name,
                      "escaped whitespace should be unescaped")) {
        return false;
    }

    return true;
}

static bool test_quote_path_special_characters() {
    const char* test_name = "quote_path_special_characters";
    std::string path = "one&two";
    return expect_streq(completion_utils::quote_path_if_needed(path), "one\\&two", test_name,
                        "special characters in paths should be escaped");
}

static bool test_quote_path_empty_and_dollar() {
    const char* test_name = "quote_path_empty_and_dollar";
    if (!expect_streq(completion_utils::quote_path_if_needed(""), "", test_name,
                      "empty path should remain empty")) {
        return false;
    }

    std::string path = "cost$1";
    return expect_streq(completion_utils::quote_path_if_needed(path), "cost\\$1", test_name,
                        "shell metacharacters in paths should be escaped");
}

static bool test_unquote_path_with_escaped_quote() {
    const char* test_name = "unquote_path_with_escaped_quote";
    return expect_streq(completion_utils::unquote_path("\"a\\\"b\""), "a\"b", test_name,
                        "escaped quotes should be unescaped");
}

static bool test_unquote_path_with_mixed_quote_segments() {
    const char* test_name = "unquote_path_with_mixed_quote_segments";
    return expect_streq(completion_utils::unquote_path("'left'\"right\"\\ middle"),
                        "leftright middle", test_name,
                        "single quotes, double quotes, and escaped spaces should combine");
}

static bool test_completed_path_encoding() {
    const char* test_name = "completed_path_encoding";
    const std::pair<std::string, std::string> cases[] = {
        {"plain", "plain"},
        {"two words", R"(two\ words)"},
        {"cost$1", R"(cost\$1)"},
        {"gg`echo x`", R"(gg\`echo\ x\`)"},
        {"nn$(echo x)", R"(nn\$\(echo\ x\))"},
        {"name!", R"(name\!)"},
        {"#name", R"(\#name)"},
        {"a#b", "a#b"},
        {"~name", R"(\~name)"},
        {"a~b", "a~b"},
        {"a'b\"c\\d", R"(a\'b\"c\\d)"},
        {"&|;<>()[]{}*?", R"(\&\|\;\<\>\(\)\[\]\{\}\*\?)"},
        {"line\nbreak", R"($'line\nbreak')"},
        {"control\x1b"
         "name",
         R"($'control\ename')"},
        {"tab\tand'quote\\", R"($'tab\tand\x27quote\\')"},
        {"a'!ls\x1b", R"($'a\x27\x21ls\e')"},
        {"csi\xc2\x9b"
         "x",
         R"($'csi\xc2\x9bx')"},
        {"lone\x9b"
         "x",
         R"($'lone\x9bx')"},
        {"bad\xff", R"($'bad\xff')"},
        {"caf\xc3\xa9", "caf\xc3\xa9"},
        {"bell\x01"
         "c\x7f",
         R"($'bell\x01c\x7f')"},
    };
    for (const auto& [filename, spelling] : cases) {
        const auto encoded = completion_utils::quote_path_if_needed(filename);
        if (!expect_streq(encoded, spelling, test_name, "encode a literal path") ||
            !expect_streq(completion_utils::unquote_path(encoded), filename, test_name,
                          "recover the original path")) {
            return false;
        }
    }
    return expect_streq(completion_utils::unquote_path(R"("a\b\$c"'\'$'\101\x42\q')"),
                        R"(a\b$c\AB\q)", test_name, "decode each quoting style");
}

static bool test_complete_path_component() {
    const char* test_name = "complete_path_component";
    struct Case {
        const char* raw_word;
        const char* name;
        bool directory;
        const char* text;
        long delete_before;
    };
    const Case cases[] = {
        {"", "two words", false, R"(two\ words )", 0},
        {"aa", "aa my file", false, R"(aa\ my\ file )", 2},
        {R"(aa\ m)", "aa my file", false, R"(aa\ my\ file )", 5},
        {R"("aa m)", "aa my file", false, R"("aa my file" )", 5},
        {"'bb", "bb it's", false, R"('bb it'\''s' )", 3},
        {R"("sub dir/fi)", "file one", false, R"(file one" )", 2},
        {R"("sub dir/)", "file one", false, R"(file one" )", 0},
        {R"('sub dir/)", "inner dir", true, "inner dir/", 0},
        {R"(~/My\ D)", "My Docs", true, R"(My\ Docs/)", 5},
        {R"("dq)", "dq$x`y`\"z\\w!v", false, R"("dq\$x\`y\`\"z\\w"\!"v" )", 3},
        {"#j", "#jj", false, R"(\#jj )", 2},
        {R"(\~t)", "~tt", false, R"(\~tt )", 3},
        {"dir/#j", "#jj", false, "#jj ", 2},
        {"$HO", "$HOME", false, R"(\$HOME )", 3},
        {"oo", "oo\x1b[31mred", false, R"(oo$'\e[31mred' )", 2},
        {"'tab", "tab\there", false, R"('tab'$'\there' )", 4},
        {R"("q)", "q\nr", true, R"("q"$'\nr/)", 2},
        {"AA", "aa b", false, R"(aa\ b )", 2},
        {R"($'\1)",
         "\x01"
         "7.txt",
         false, R"($'\x017.txt' )", 4},
        {R"($'\x1)",
         "\x01"
         "f",
         false, R"($'\x01f' )", 5},
        {R"($'\cAf)",
         "\x01"
         "foo",
         false, R"($'\cAfoo' )", 6},
        {R"($'\c\)", "\x1c\\z", false, R"($'\x1c\\z' )", 5},
        {R"($'dir\x2ffo)", "foo", false, "dir/foo ", 11},
        {R"("fo)", "fo\x1bo", false, R"("fo"$'\eo' )", 3},
    };
    for (const auto& item : cases) {
        const auto completed =
            completion_utils::complete_path_component(item.raw_word, item.name, item.directory);
        if (!expect_streq(completed.text, item.text, test_name, item.raw_word)) {
            return false;
        }
        EXPECT_TRUE(completed.delete_before == item.delete_before, test_name,
                    "delete only the typed path component");
    }
    // Report the quote that was open at the cursor once the new text closes it.
    const struct {
        const char* raw_word;
        const char* name;
        bool directory;
        char closing_quote;
    } quotes[] = {
        {R"("fo)", "foo", false, '"'}, {R"("fo)", "fo\x1bo", true, '"'},
        {"'d", "d x", true, 0},        {R"("sub dir/)", "x", false, '"'},
        {"fo", "foo", false, 0},       {R"($'fo)", "foo", false, '\''},
    };
    EXPECT_TRUE(std::all_of(std::begin(quotes), std::end(quotes),
                            [](const auto& item) {
                                return completion_utils::complete_path_component(
                                           item.raw_word, item.name, item.directory)
                                           .closing_quote == item.closing_quote;
                            }),
                test_name, "report the closed quote at the cursor");
    return true;
}

static bool test_tokenize_command_line() {
    const char* test_name = "tokenize_command_line";
    std::string line = "cmd \"arg with space\" 'single quoted' plain\\ space";
    auto tokens = completion_utils::tokenize_command_line(line);

    EXPECT_TRUE(tokens.size() == 4, test_name, "expected four tokens");
    EXPECT_TRUE(tokens[0] == "cmd", test_name, "first token should be command");
    EXPECT_TRUE(tokens[1] == "arg with space", test_name,
                "double-quoted token should preserve spaces");
    EXPECT_TRUE(tokens[2] == "single quoted", test_name,
                "single-quoted token should preserve spaces");
    EXPECT_TRUE(tokens[3] == "plain space", test_name, "escaped space should join token");
    return true;
}

static bool test_tokenize_command_line_escaped_quotes() {
    const char* test_name = "tokenize_command_line_escaped_quotes";
    std::string line = "cmd \"a\\\"b\" tail";
    auto tokens = completion_utils::tokenize_command_line(line);

    EXPECT_TRUE(tokens.size() == 3, test_name, "expected three tokens");
    EXPECT_TRUE(tokens[0] == "cmd", test_name, "first token should be command");
    EXPECT_TRUE(tokens[1] == "a\"b", test_name, "escaped quote should be preserved in token");
    EXPECT_TRUE(tokens[2] == "tail", test_name, "last token should be preserved");
    return true;
}

static bool test_tokenize_command_line_unterminated_quote() {
    const char* test_name = "tokenize_command_line_unterminated_quote";
    std::string line = "cmd \"unterminated quote tail";
    auto tokens = completion_utils::tokenize_command_line(line);

    EXPECT_TRUE(tokens.size() == 2, test_name,
                "unterminated quoted text should remain a single token");
    EXPECT_TRUE(tokens[0] == "cmd", test_name, "first token should be command");
    EXPECT_TRUE(tokens[1] == "unterminated quote tail", test_name,
                "quoted payload should preserve spaces even when quote is unmatched");
    return true;
}

static bool test_completion_context_shell_state() {
    const char* test_name = "completion_context_shell_state";
    const std::string input =
        "printf 'left|right' | FOO=bar sudo -u root env -C /tmp BAR=\"x y\" command -- "
        "git -C repo checkout fe";
    auto context = completion_context::parse(input);

    const std::vector<std::string> expected = {"git", "-C", "repo", "checkout", "fe"};
    EXPECT_TRUE(context.effective_tokens == expected, test_name,
                "assignments and transparent wrappers should be removed from command state");
    EXPECT_TRUE(context.current_prefix == "fe", test_name,
                "the decoded token at the cursor should be retained");
    EXPECT_TRUE(context.current_raw_prefix == "fe", test_name,
                "the raw token at the cursor should be retained for replacement");
    EXPECT_FALSE(context.cursor_in_command_position, test_name,
                 "the cursor should be classified as an argument after the effective command");
    EXPECT_TRUE(context.segment_prefix.find("printf") == std::string::npos, test_name,
                "only the pipeline segment containing the cursor should remain active");
    return true;
}

static bool test_completion_context_cursor_and_quotes() {
    const char* test_name = "completion_context_cursor_and_quotes";
    const std::string input = "echo ignored | git checkout \"feature branch\" trailing";
    const std::size_t cursor = input.find(" trailing");
    auto context = completion_context::parse(input, cursor);

    const std::vector<std::string> expected = {"git", "checkout", "feature branch"};
    EXPECT_TRUE(context.effective_tokens == expected, test_name,
                "text after the cursor must not affect parsed command state");
    EXPECT_TRUE(context.current_prefix == "feature branch", test_name,
                "quoted current words should be decoded for semantic matching");
    EXPECT_TRUE(context.current_raw_prefix == "\"feature branch\"", test_name,
                "quoted current words should retain their raw replacement span");
    EXPECT_FALSE(context.at_word_boundary, test_name,
                 "a cursor touching a completed quoted word is still on that word");
    return true;
}

static bool test_completion_context_wrapper_value_state() {
    const char* test_name = "completion_context_wrapper_value_state";

    auto value_context = completion_context::parse("sudo -u ro");
    EXPECT_TRUE(value_context.effective_tokens.empty(), test_name,
                "a sudo option value must not be mistaken for a command");
    EXPECT_TRUE(value_context.cursor_in_wrapper_option_value, test_name,
                "wrapper option-value state should be exposed");
    EXPECT_FALSE(value_context.cursor_in_command_position, test_name,
                 "wrapper option values are argument positions");

    auto command_context = completion_context::parse("sudo -uroot ec");
    EXPECT_TRUE(command_context.effective_tokens == std::vector<std::string>({"ec"}), test_name,
                "attached wrapper option values should leave the next word as the command");
    EXPECT_TRUE(command_context.cursor_in_command_position, test_name,
                "the first effective word should be a command position");

    auto inline_env = completion_context::parse("env --chdir=/tmp -S split -a arg0 ec");
    EXPECT_TRUE(inline_env.effective_tokens == std::vector<std::string>({"ec"}), test_name,
                "inline and short env value options should unwrap to the command");

    auto bundled_sudo = completion_context::parse("sudo -nu root ec");
    EXPECT_TRUE(bundled_sudo.effective_tokens == std::vector<std::string>({"ec"}), test_name,
                "bundled sudo flags before a value option should unwrap to the command");

    auto suppressed_command = completion_context::parse("command -v ec");
    EXPECT_TRUE(suppressed_command.effective_tokens.empty() &&
                    !suppressed_command.cursor_in_command_position,
                test_name, "command -v must suppress wrapper unwrapping");

    auto waiting_sudo = completion_context::parse("sudo -u ");
    EXPECT_TRUE(
        waiting_sudo.cursor_in_wrapper_option_value && !waiting_sudo.cursor_in_command_position,
        test_name, "trailing space after a value option awaits its value");

    auto partial_wrapper = completion_context::parse("sudo");
    EXPECT_TRUE(partial_wrapper.effective_tokens == std::vector<std::string>({"sudo"}) &&
                    partial_wrapper.cursor_in_command_position,
                test_name, "incomplete wrapper name remains the command being completed");

    auto trailing_wrapper = completion_context::parse("sudo ");
    EXPECT_TRUE(
        trailing_wrapper.effective_tokens.empty() && trailing_wrapper.cursor_in_command_position,
        test_name, "trailing space after wrapper starts a command position");

    auto wrapper_assignment = completion_context::parse("sudo FOO=1 ");
    EXPECT_TRUE(wrapper_assignment.effective_tokens.empty() &&
                    wrapper_assignment.cursor_in_command_position,
                test_name, "assignments after a wrapper leave the next word in command position");

    std::string history_error;
    const long saved_history_max = completion_history::get_history_max_entries();
    EXPECT_FALSE(completion_history::set_history_max_entries(-2, &history_error), test_name,
                 "negative history limits below -1 must be rejected");
    EXPECT_TRUE(history_error == "History limit must be zero or greater.", test_name,
                "invalid history limit should report an explanatory message");
    EXPECT_TRUE(completion_history::set_history_max_entries(-1, &history_error), test_name,
                "limit -1 should restore the default history limit");
    EXPECT_TRUE(completion_history::get_history_max_entries() ==
                    completion_history::get_history_default_history_limit(),
                test_name, "limit -1 should set the default entry count");
    (void)completion_history::set_history_max_entries(saved_history_max, nullptr);
    return true;
}

static bool test_completion_context_assignment_lhs_at_cursor() {
    const char* test_name = "completion_context_assignment_lhs_at_cursor";

    auto assignment_context = completion_context::parse("i=$((i+1))", 1);
    EXPECT_TRUE(assignment_context.cursor_in_assignment_lhs, test_name,
                "a cursor touching the equals sign should remain in the assignment name");

    const std::string partial_name = "VARIABLE=value";
    auto partial_context = completion_context::parse(partial_name, 3);
    EXPECT_TRUE(partial_context.cursor_in_assignment_lhs, test_name,
                "a cursor in the middle of an assignment name should be detected");

    const std::string indexed = "values[0]=2";
    auto indexed_context = completion_context::parse(indexed, indexed.find('='));
    EXPECT_TRUE(indexed_context.cursor_in_assignment_lhs, test_name,
                "an indexed assignment name should be detected");

    const std::string append = "items+=more";
    auto append_context = completion_context::parse(append, append.find('='));
    EXPECT_TRUE(append_context.cursor_in_assignment_lhs, test_name,
                "an append assignment name should be detected");

    auto value_context = completion_context::parse("i=$VALUE", 3);
    EXPECT_FALSE(value_context.cursor_in_assignment_lhs, test_name,
                 "completion should remain enabled after the assignment operator");

    auto quoted_context = completion_context::parse("\"i=value\"", 2);
    EXPECT_FALSE(quoted_context.cursor_in_assignment_lhs, test_name,
                 "quoted text containing equals must not be classified as an assignment");

    auto invalid_context = completion_context::parse("not-a-name=value", 10);
    EXPECT_FALSE(invalid_context.cursor_in_assignment_lhs, test_name,
                 "an invalid assignment name must not suppress normal completion");
    return true;
}

static bool test_completion_context_before_existing_word() {
    const char* test_name = "completion_context_before_existing_word";
    const std::string multiline = "while true; do\n    echo hello\ndone";
    const std::size_t done_start = multiline.rfind("done");

    auto before_context = completion_context::parse(multiline, done_start);
    EXPECT_TRUE(before_context.cursor_before_existing_word, test_name,
                "a cursor immediately before an existing word should be detected");

    auto inside_context = completion_context::parse("done", 2);
    EXPECT_FALSE(inside_context.cursor_before_existing_word, test_name,
                 "a cursor with a typed word prefix should still allow completion");

    auto end_context = completion_context::parse("done", 4);
    EXPECT_FALSE(end_context.cursor_before_existing_word, test_name,
                 "a cursor at the end of a word should still allow completion");

    auto separator_context = completion_context::parse("echo;done", 4);
    EXPECT_FALSE(separator_context.cursor_before_existing_word, test_name,
                 "a cursor before a control operator is not before an existing word");
    return true;
}

static bool test_lexer_decides_completion_quotes() {
    const char* test_name = "lexer_decides_completion_quotes";
    // The " inside the substitution starts a new string. It does not close the outer one.
    auto context = completion_context::parse("cmd \"$(echo \")\" gi");
    EXPECT_TRUE(context.current_prefix == "gi", test_name,
                "the word after a closed substitution in quotes should be gi");

    // A command substitution is one word.
    auto tokens = command_line_utils::tokenize_shell_words("cmd $(printf '%s' a) tail");
    EXPECT_TRUE(tokens.size() == 3 && tokens[1] == "$(printf %s a)" && tokens[2] == "tail",
                test_name, "a command substitution should be one word");

    // A word inside an open backquote is a new completion word.
    auto backquote_context = completion_context::parse("printf x `echo zfoof");
    EXPECT_TRUE(backquote_context.current_prefix == "zfoof", test_name,
                "a word in an open backquote should be zfoof");

    // A quote in a comment opens nothing.
    EXPECT_TRUE(completion_utils::find_last_unquoted_space("x # it's here") == 8, test_name,
                "a quote in a comment should not hide the next space");
    return true;
}

static bool test_tokenize_shell_words_preserve_literals() {
    const char* test_name = "tokenize_shell_words_preserve_literals";
    std::string line = "cmd \"arg with space\" plain\\ space 'single quoted'";
    auto tokens = command_line_utils::tokenize_shell_words(line, true);

    EXPECT_TRUE(tokens.size() == 4, test_name, "expected four tokens");
    EXPECT_TRUE(tokens[0] == "cmd", test_name, "first token should be command");
    EXPECT_TRUE(tokens[1] == "\"arg with space\"", test_name,
                "double quotes should be preserved when requested");
    EXPECT_TRUE(tokens[2] == "plain\\ space", test_name,
                "escaped space should retain the escape sequence");
    EXPECT_TRUE(tokens[3] == "'single quoted'", test_name,
                "single quotes should be preserved when requested");
    return true;
}

static bool test_history_completer_exit_code_ordering() {
    const char* test_name = "history_completer_exit_code_ordering";

    namespace fs = std::filesystem;
    const auto unique_suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path temp_dir =
        fs::temp_directory_path() /
        ("cjsh_completion_history_test_" + std::to_string(static_cast<long long>(unique_suffix)));
    std::error_code ec;
    (void)fs::remove_all(temp_dir, ec);
    ec.clear();
    (void)fs::create_directories(temp_dir, ec);
    EXPECT_FALSE(ec, test_name, "temporary history directory should be created");

    std::ofstream history_file(cjsh_filesystem::g_cjsh_history_path());
    EXPECT_TRUE(history_file.is_open(), test_name, "temporary history file should open");
    history_file << "# code=127 time=1\n";
    history_file << "typo_current\n";
    history_file << "# exit_code=127 time=2\n";
    history_file << "typo_legacy\n";
    history_file << "# code=0 time=3\n";
    history_file << "type good\n";
    history_file << "# code=1 time=4\n";
    history_file << "type bad\n";
    history_file << "# code=0 time=5\n";
    history_file << "echo order_success\n";
    history_file << "# code=1 time=6\n";
    history_file << "echo order_failure\n";
    history_file << "# code=0 time=7\n";
    history_file << "echo order_directory\n";
    history_file.close();
    EXPECT_TRUE(history_file.good(), test_name, "temporary history file should be written");

    ssize_t count = run_completion_generation("ty", &cjsh_history_completer, 256);
    bool has_good = generated_completions_include_replacement("type good");
    bool has_bad = generated_completions_include_replacement("type bad");
    bool has_current_127 = generated_completions_include_replacement("typo_current");
    bool has_legacy_127 = generated_completions_include_replacement("typo_legacy");
    clear_generated_completions();

    std::ofstream completion_file(temp_dir / "order_file");
    EXPECT_TRUE(completion_file.is_open(), test_name, "temporary completion file should open");
    completion_file.close();
    (void)fs::create_directory(temp_dir / "order_directory", ec);
    EXPECT_FALSE(ec, test_name, "temporary completion directory should be created");

    const fs::path original_directory = fs::current_path(ec);
    EXPECT_FALSE(ec, test_name, "current directory should be readable");
    fs::current_path(temp_dir, ec);
    EXPECT_FALSE(ec, test_name, "temporary completion directory should be entered");

    (void)run_completion_generation("echo ord", &cjsh_default_completer, 256);
    const ssize_t successful_history_index = generated_completion_index_with_source("history: 0");
    const ssize_t file_index = generated_completion_index_with_source("file");
    const ssize_t failed_history_index = generated_completion_index_with_source("history: 1");
    const bool has_duplicate_history =
        generated_completions_include_replacement("echo order_directory");
    const bool has_directory_completion =
        generated_completions_include_replacement("order_directory/");
    clear_generated_completions();

    fs::current_path(original_directory, ec);
    EXPECT_FALSE(ec, test_name, "original completion directory should be restored");

    (void)fs::remove_all(temp_dir, ec);

    EXPECT_TRUE(count == 2, test_name, "only non-127 history entries should be offered");
    EXPECT_TRUE(has_good, test_name, "successful history entry should remain available");
    EXPECT_TRUE(has_bad, test_name, "failed history entry should remain available");
    EXPECT_FALSE(has_current_127, test_name, "code=127 history entry should be hidden");
    EXPECT_FALSE(has_legacy_127, test_name, "exit_code=127 history entry should be hidden");
    EXPECT_TRUE(successful_history_index >= 0, test_name,
                "successful history completion should be generated");
    EXPECT_TRUE(file_index >= 0, test_name, "file completion should be generated");
    EXPECT_TRUE(failed_history_index >= 0, test_name,
                "failed history completion should be generated");
    EXPECT_FALSE(has_duplicate_history, test_name,
                 "history completion duplicated by a directory should be omitted");
    EXPECT_TRUE(has_directory_completion, test_name,
                "the preferred directory completion should remain available");
    EXPECT_TRUE(successful_history_index < file_index, test_name,
                "successful history completion should precede file completions");
    EXPECT_TRUE(file_index < failed_history_index, test_name,
                "failed history completion should follow file completions");
    return true;
}

static bool test_history_directory_completions() {
    const char* test_name = "history_directory_completions";
    EXPECT_TRUE(write_completion_history(
                    "# cwd=%2Fproject%20space%2F%25work code=0\necho parent\n"
                    "# cwd=%2Fproject%20space%2F%25work%2Fsrc code=0\necho child\n"
                    "# cwd=%2Fproject%20space%2F%25work%2Fsrc%2Fdeep code=0\necho deep\n"
                    "# cwd=%2Fproject%20space%2F%25work%2Ftests code=0\necho tests\n"
                    "# cwd=%2Fproject%20space%2F%25work-other code=0\necho sibling\n"
                    "# cwd=%2F code=0\necho root\n"
                    "# code=0\necho legacy\n"),
                test_name, "history fixture should be written");
    (void)ic_set_history_directory("/project space/%work");
    const bool previous_scope = ic_enable_history_directory(true);
    const bool previous_subdirs = ic_enable_history_directory_subdirs(false);
    const bool previous_parents = ic_enable_history_directory_parents(false);
    (void)run_completion_generation("echo", &cjsh_history_completer, 256);
    const auto exact = generated_completion_replacements();
    clear_generated_completions();
    (void)ic_enable_history_directory_subdirs(true);
    (void)run_completion_generation("", &cjsh_default_completer, 256);
    const auto nested = generated_completion_replacements();
    clear_generated_completions();
    (void)ic_set_history_directory("/project space/%work/src");
    (void)ic_enable_history_directory_parents(true);
    (void)ic_enable_history_directory_subdirs(false);
    (void)run_completion_generation("echo", &cjsh_history_completer, 256);
    const auto parents = generated_completion_replacements();
    clear_generated_completions();
    (void)ic_enable_history_directory_subdirs(true);
    (void)run_completion_generation("", &cjsh_default_completer, 256);
    const auto combined = generated_completion_replacements();
    clear_generated_completions();
    (void)ic_enable_history_directory(false);
    const auto global_count = run_completion_generation("echo", &cjsh_history_completer, 256);
    clear_generated_completions();
    (void)ic_enable_history_directory(previous_scope);
    (void)ic_enable_history_directory_subdirs(previous_subdirs);
    (void)ic_enable_history_directory_parents(previous_parents);
    (void)ic_set_history_directory(nullptr);
    EXPECT_TRUE(exact == std::vector<std::string>{"echo parent"}, test_name,
                "prefix completions must decode directory metadata and scope before matching");
    const std::vector<std::string> expected_nested = {"echo tests", "echo deep", "echo child",
                                                      "echo parent"};
    EXPECT_TRUE(nested == expected_nested, test_name,
                "empty-prompt suggestions include descendants but exclude siblings and legacy");
    const std::vector<std::string> expected_parents = {"echo parent", "echo child", "echo root"};
    EXPECT_TRUE(parents == expected_parents, test_name,
                "parent completions include all ancestors and exclude descendants and siblings");
    const std::vector<std::string> expected_combined = {"echo root", "echo deep", "echo child",
                                                        "echo parent"};
    EXPECT_TRUE(
        combined == expected_combined, test_name,
        "both directions include ancestors and descendants while excluding sibling branches");
    EXPECT_TRUE(global_count == 7, test_name,
                "disabling scope restores every directory and legacy");
    return true;
}

static bool test_history_file_completion_priority() {
    const char* test_name = "history_file_completion_priority";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "history-file-priority";
    fs::create_directories(root / "dir_a");
    fs::create_directories(root / "dir_z");
    for (const char* name : {"file_a.txt", "file_z.txt", "file spaced", "run_a", "run_z"}) {
        std::ofstream(root / name) << "fixture\n";
    }
    fs::permissions(root / "run_a", fs::perms::owner_all);
    fs::permissions(root / "run_z", fs::perms::owner_all);
    const fs::path original_directory = fs::current_path();
    fs::current_path(root);
    const long previous_limit = get_completion_max_results();
    const bool previous_history = config::history_enabled;
    config::history_enabled = true;

    const bool ok = [&] {
        struct Fixture {
            const char* prefix;
            const char* command;
            const char* replacement;
            const char* source;
            const char* applied;
        };
        const Fixture fixtures[] = {
            {"echo file_", "echo file_z.txt", "file_z.txt ", "file", "echo file_z.txt "},
            {"echo ", "echo \"file spaced\"", "file\\ spaced ", "file", "echo file\\ spaced "},
            {"cd dir_", "cd dir_z/", "dir_z/", "directory", "cd dir_z/"},
            {"dir_", "dir_z", "dir_z/", "directory", "dir_z/"},
            {"./run_", "./run_z", "run_z ", "executable binary", "./run_z "},
            {"echo ./", "echo ./file_z.txt", "file_z.txt ", "file", "echo ./file_z.txt "},
            {"echo ~/history-file-priority/file_", "echo ~/history-file-priority/file_z.txt",
             "file_z.txt ", "file", "echo ~/history-file-priority/file_z.txt "},
        };
        for (const auto& fixture : fixtures) {
            EXPECT_TRUE(write_completion_history(std::string("# code=0\n") + fixture.command +
                                                 "\n# code=1\n" + fixture.command + "\n"),
                        test_name, "duplicate history fixture should be written");
            for (long limit : {1L, previous_limit}) {
                EXPECT_TRUE(set_completion_max_results(limit), test_name,
                            "completion limit should be configurable");
                for (ssize_t budget : {1, 2, 256}) {
                    const auto count =
                        run_completion_generation(fixture.prefix, &cjsh_default_completer, budget);
                    EXPECT_TRUE(count > 0 && count <= limit, test_name,
                                "promoted files must respect the configured result limit");
                    if (!first_generated_completion_matches(fixture.replacement, fixture.source)) {
                        (void)std::fprintf(stderr, "Prefix: %s (limit %ld, budget %zd)\n",
                                           fixture.prefix, limit, budget);
                        ic_env_t* env = ic_get_env();
                        (void)std::fprintf(stderr, "First: %s [%s]\n",
                                           completions_get_replacement(env->completions, 0),
                                           completions_get_source(env->completions, 0));
                        EXPECT_TRUE(false, test_name,
                                    "the history-backed regular completion should lead");
                    }
                    const auto replacements = generated_completion_replacements();
                    EXPECT_TRUE(std::count(replacements.begin(), replacements.end(),
                                           fixture.replacement) == 1,
                                test_name, "history and file iteration must emit one result");
                    ic_env_t* env = ic_get_env();
                    stringbuf_t* buffer = sbuf_new(env->mem);
                    sbuf_append(buffer, fixture.prefix);
                    const auto pos =
                        completions_apply(env->completions, 0, buffer, std::strlen(fixture.prefix));
                    const std::string applied = sbuf_string(buffer);
                    sbuf_free(buffer);
                    EXPECT_TRUE(pos >= 0 && applied == fixture.applied, test_name,
                                "promotion must preserve quoting, path prefixes, and suffixes");
                }
                EXPECT_TRUE(
                    run_hint_generation(fixture.prefix) > 0 &&
                        first_generated_completion_matches(fixture.replacement, fixture.source),
                    test_name, "inline hints should share the promoted result");
            }
        }
        return true;
    }();
    (void)set_completion_max_results(previous_limit);
    config::history_enabled = previous_history;
    fs::current_path(original_directory);
    clear_generated_completions();
    (void)write_completion_history("");
    return ok;
}

static bool test_history_file_completion_priority_filters() {
    const char* test_name = "history_file_completion_priority_filters";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "history-file-filters";
    fs::create_directories(root / "pick_a");
    fs::create_directories(root / "pick_z");
    const fs::path original_directory = fs::current_path();
    fs::current_path(root);
    const bool previous_history = config::history_enabled;
    const bool previous_scope = ic_enable_history_directory(false);
    config::history_enabled = true;

    const bool ok = [&] {
        for (const char* prefix : {"./pick_", "pick_"}) {
            EXPECT_TRUE(write_completion_history(""), test_name, "history should be cleared");
            (void)run_completion_generation(prefix, &cjsh_default_completer, 256);
            const auto baseline = generated_completion_replacements();
            for (const std::string& header : {"# code=127", "# code=0 cwd=%2Fother"}) {
                (void)ic_enable_history_directory(header.find("cwd=") != std::string::npos);
                (void)ic_set_history_directory(root.c_str());
                EXPECT_TRUE(write_completion_history(header + "\n" + prefix + "z\n"), test_name,
                            "filtered history should be written");
                (void)run_completion_generation(prefix, &cjsh_default_completer, 256);
                EXPECT_TRUE(generated_completion_replacements() == baseline, test_name,
                            "hidden and out-of-directory history must not promote a file");
            }
            (void)ic_enable_history_directory(false);
            EXPECT_TRUE(write_completion_history(std::string("# code=0\n") + prefix + "z\n"),
                        test_name, "eligible history should be written");
            config::history_enabled = false;
            (void)run_completion_generation(prefix, &cjsh_default_completer, 256);
            EXPECT_TRUE(generated_completion_replacements() == baseline, test_name,
                        "disabled history must not affect regular completion order");
            config::history_enabled = true;
        }
        return true;
    }();
    config::history_enabled = previous_history;
    (void)ic_enable_history_directory(previous_scope);
    (void)ic_set_history_directory(nullptr);
    fs::current_path(original_directory);
    clear_generated_completions();
    (void)write_completion_history("");
    return ok;
}

static bool test_history_file_path_classification() {
    const char* test_name = "history_file_path_classification";
    struct Fixture {
        const char* prefix;
        const char* command;
        bool expected;
    };
    const Fixture fixtures[] = {
        {"/tmp/cjsh", "/tmp/cjsh_file", false},
        {"./cjsh", "./cjsh_file", false},
        {"../cjsh", "../cjsh_file", false},
        {"~/cjsh", "~/cjsh_file", false},
        {"nested/cjsh", "nested/cjsh_file", false},
        {"cjsh_file", "cjsh_file.txt", false},
        {"cjsh_file", "cjsh_file.TXT", false},
        {"cjsh_", "cjsh_file.unknown", true},
        {".cjsh", ".cjsh_file", true},
        {"cjsh_", "cjsh_command", true},
    };

    for (const auto& fixture : fixtures) {
        EXPECT_TRUE(write_completion_history(std::string("# code=0\n") + fixture.command + "\n"),
                    test_name, "history fixture should be written");
        (void)run_completion_generation(fixture.prefix, &cjsh_history_completer, 256);
        EXPECT_TRUE(generated_completions_include_replacement(fixture.command) == fixture.expected,
                    test_name, "history completion should classify paths and command names");
        clear_generated_completions();
    }

    (void)write_completion_history("");
    return true;
}

static bool test_empty_prefix_filename_candidates() {
    const char* test_name = "empty_prefix_filename_candidates";
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() / ("cjsh-completion-empty-prefix-" + std::to_string(suffix));
    std::error_code ec;
    fs::create_directories(root / "fixture-directory", ec);
    if (ec) {
        fs::remove_all(root, ec);
        EXPECT_TRUE(false, test_name, "the directory fixture should be created");
    }
    std::ofstream(root / "fixture-file").put('x');

    const auto original_directory = fs::current_path(ec);
    EXPECT_TRUE(!ec, test_name, "the current directory should be readable");
    fs::current_path(root, ec);
    EXPECT_TRUE(!ec, test_name, "the completion fixture should be entered");

    const bool previous_history = config::history_enabled;
    const bool previous_learning = config::completion_learning_enabled;
    config::history_enabled = false;
    config::completion_learning_enabled = false;
    const ssize_t count = run_completion_generation("echo ", &cjsh_default_completer, 64);
    const bool found_file = generated_completions_include_replacement("fixture-file ");
    const bool found_directory = generated_completions_include_replacement("fixture-directory/");
    const auto file_source = generated_completion_source_for_replacement("fixture-file ");
    const auto directory_source = generated_completion_source_for_replacement("fixture-directory/");
    clear_generated_completions();
    config::history_enabled = previous_history;
    config::completion_learning_enabled = previous_learning;

    fs::current_path(original_directory, ec);
    EXPECT_TRUE(!ec, test_name, "the original current directory should be restored");
    fs::remove_all(root, ec);

    EXPECT_TRUE(count >= 2, test_name, "an empty argument path prefix should return both entries");
    EXPECT_TRUE(found_file && file_source == "file", test_name,
                "file completion should insert its name with file metadata");
    EXPECT_TRUE(found_directory && directory_source == "directory", test_name,
                "directory completion should insert its name with a slash");
    return true;
}

static bool test_directory_completion_refreshes_after_entry_creation() {
    const char* test_name = "directory_completion_refreshes_after_entry_creation";
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() / ("cjsh-completion-refresh-" + std::to_string(suffix));
    std::error_code ec;
    fs::create_directories(root, ec);
    EXPECT_TRUE(!ec, test_name, "the completion fixture should be created");
    std::ofstream(root / "fresh-one").put('x');
    const auto original_directory = fs::current_path(ec);
    EXPECT_TRUE(!ec, test_name, "the current directory should be readable");
    fs::current_path(root, ec);
    EXPECT_TRUE(!ec, test_name, "the completion fixture should be entered");

    const bool previous_history = config::history_enabled;
    const bool previous_learning = config::completion_learning_enabled;
    config::history_enabled = false;
    config::completion_learning_enabled = false;
    (void)run_completion_generation("echo fresh-o", &cjsh_default_completer, 64);
    clear_generated_completions();
    std::ofstream(root / "fresh-other") << "#!/bin/sh\n";
    (void)run_completion_generation("echo fresh-o", &cjsh_default_completer, 64);
    const bool found_new_entry = generated_completions_include_replacement("fresh-other ");
    (void)run_hint_generation("./fresh-o");
    const bool found_script = generated_completions_include_replacement("fresh-other ");
    std::ofstream(root / "fresh-other") << "xx/bin/sh\n";
    (void)run_completion_generation("./fresh-o", &cjsh_default_completer, 64);
    const bool kept_script = generated_completions_include_replacement("fresh-other ");
    clear_generated_completions();
    config::history_enabled = previous_history;
    config::completion_learning_enabled = previous_learning;

    fs::current_path(original_directory, ec);
    EXPECT_TRUE(!ec, test_name, "the original current directory should be restored");
    fs::remove_all(root, ec);
    EXPECT_TRUE(found_new_entry, test_name,
                "a repeated explicit completion should see a newly created matching entry");
    EXPECT_TRUE(found_script && !kept_script, test_name,
                "Tab must detect a change to the shebang of a file with the same size");
    return true;
}

static bool test_history_prefix_metadata_isolation() {
    const char* test_name = "history_prefix_metadata_isolation";
    EXPECT_TRUE(write_completion_history("# code=127\nunmatched command\n"
                                         "audit after_unmatched\n"
                                         "# code=127\naudit hidden\n"
                                         "audit after_hidden\n"
                                         "# code=127\n# code=0\n\naudit last_header\n"
                                         "# code=127\n#\naudit cleared_header\n"
                                         "# code=127\naudit\n"
                                         "audit after_exact_prefix\n"
                                         "# code=0\naudit escaped\\ncontinuation\n"),
                test_name, "history fixture should be written");
    const ssize_t count = run_completion_generation("audit", &cjsh_history_completer, 256);
    const bool ok = count == 6 &&
                    generated_completions_include_replacement("audit after_unmatched") &&
                    generated_completions_include_replacement("audit after_hidden") &&
                    generated_completions_include_replacement("audit last_header") &&
                    generated_completions_include_replacement("audit cleared_header") &&
                    generated_completions_include_replacement("audit after_exact_prefix") &&
                    generated_completions_include_replacement("audit escaped\ncontinuation") &&
                    !generated_completions_include_replacement("audit hidden");
    clear_generated_completions();
    EXPECT_TRUE(ok, test_name,
                "metadata must apply only to the next command, including skipped entries");
    EXPECT_TRUE(run_completion_generation("absent_prefix", &cjsh_history_completer, 256) == 0,
                test_name, "unsuccessful prefix lookup should return no history entries");
    clear_generated_completions();
    return true;
}

static bool test_history_completion_isocline_cache_paths() {
    const char* test_name = "history_completion_isocline_cache_paths";
    const bool previous_history = config::history_enabled;
    const bool previous_persistence = config::history_persistence_enabled;
    const bool previous_case = is_completion_case_sensitive();
    const bool previous_dir = ic_history_directory_is_enabled();
    config::history_enabled = true;
    config::history_persistence_enabled = true;

    const std::string cwd = std::filesystem::current_path().string();
    const std::string content = "# timestamp=100 frequency=1 code=0 cwd=" + cwd +
                                "\n"
                                "EchoCache OlderCmd\n"
                                "# timestamp=200 frequency=3 code=0 cwd=" +
                                cwd +
                                "\n"
                                "EchoCache NewerCmd\n"
                                "# timestamp=200 frequency=2 code=0 cwd=" +
                                cwd +
                                "\n"
                                "EchoCache NewerCmd   \n"
                                "# timestamp=300 frequency=5 code=127 cwd=" +
                                cwd +
                                "\n"
                                "EchoCache HiddenCmd\n"
                                "# timestamp=250 frequency=1 code=0 cwd=/other/dir\n"
                                "EchoCache OtherDirCmd\n"
                                "# timestamp=260 frequency=1 code=0 cwd=" +
                                cwd +
                                "\n"
                                "   \n";
    EXPECT_TRUE(write_completion_history(content), test_name, "history fixture should be written");

    completion_history::enforce_history_limit();
    EXPECT_TRUE(
        completion_history::is_editor_history_loaded_for(cjsh_filesystem::g_cjsh_history_path()),
        test_name, "editor history should be marked loaded for the active history path");

    // 1. Case-insensitive usage-ranked empty prompt (exercises rank_by_usage + stable_sort +
    // dedup).
    set_completion_case_sensitive(false);
    (void)ic_enable_history_directory(false);
    (void)run_completion_generation("", &cjsh_default_completer, 64);
    EXPECT_TRUE(generated_completions_include_replacement("EchoCache NewerCmd"), test_name,
                "usage-ranked cache scan should include newer matching history entry");
    EXPECT_FALSE(generated_completions_include_replacement("EchoCache HiddenCmd"), test_name,
                 "exit code 127 history entry should be hidden");

    // 2. Case-sensitive prefix match + directory-aware filter via isocline cache.
    set_completion_case_sensitive(true);
    (void)ic_enable_history_directory(true);
    (void)ic_set_history_directory(cwd.c_str());
    (void)run_completion_generation("EchoCache", &cjsh_default_completer, 64);
    EXPECT_TRUE(generated_completions_include_replacement("EchoCache NewerCmd"), test_name,
                "case-sensitive directory-aware cache scan should include local match");
    EXPECT_FALSE(generated_completions_include_replacement("EchoCache OtherDirCmd"), test_name,
                 "directory-aware cache scan should exclude other-directory entries");
    (void)run_completion_generation("echocache", &cjsh_default_completer, 64);
    EXPECT_FALSE(generated_completions_include_replacement("EchoCache NewerCmd"), test_name,
                 "case-sensitive cache scan should reject wrong-case prefix");

    // 3. Case-insensitive prefix match via isocline cache.
    set_completion_case_sensitive(false);
    (void)run_completion_generation("echocache", &cjsh_default_completer, 64);
    EXPECT_TRUE(generated_completions_include_replacement("EchoCache NewerCmd"), test_name,
                "case-insensitive cache scan should match mixed-case history entry");

    (void)ic_enable_history_directory(previous_dir);
    set_completion_case_sensitive(previous_case);
    config::history_enabled = false;
    completion_history::enforce_history_limit();
    config::history_enabled = previous_history;
    config::history_persistence_enabled = previous_persistence;
    clear_generated_completions();
    return true;
}

static bool test_history_regular_completion_priority() {
    const char* test_name = "history_regular_completion_priority";
    using namespace completion_specs;
    CompletionEntry mode{"--mode", "Choose mode", EntryKind::Option};
    mode.value.requirement = ValueRequirement::Required;
    mode.value.type = ValueType::Enum;
    mode.value.separator = ValueSeparator::Equals;
    mode.value.choices = {"first", "second"};
    CommandDoc doc;
    doc.entries = {{"pull", "Pull changes", EntryKind::Subcommand},
                   {"push", "Push changes", EntryKind::Subcommand},
                   {"--alpha", "First option", EntryKind::Option},
                   {"--zulu", "Last option", EntryKind::Option},
                   mode};
    EXPECT_TRUE(register_command_doc("history-priority-test", doc), test_name,
                "completion specification should register");
    const long previous_limit = get_completion_max_results();
    const bool previous_history = config::history_enabled;
    config::history_enabled = true;
    const bool ok = [&] {
        struct Fixture {
            const char* prefix;
            const char* command;
            const char* replacement;
            const char* source;
        };
        const Fixture fixtures[] = {
            {"history-priority-test p", "history-priority-test push", "push ", "Push changes"},
            {"history-priority-test --", "history-priority-test --zulu", "--zulu ", "Last option"},
            {"history-priority-test --mode=", "history-priority-test --mode=second",
             "--mode=second ", "Choose mode"},
            {"echo done; history-priority-test p", "history-priority-test push", "push ",
             "Push changes"},
        };
        for (const auto& fixture : fixtures) {
            for (const char* metadata : {"# code=0\n", "# code=1\n", ""}) {
                EXPECT_TRUE(
                    write_completion_history(std::string(metadata) + fixture.command + "\n"),
                    test_name, "history fixture should be written");
                for (long limit : {1L, previous_limit}) {
                    (void)set_completion_max_results(limit);
                    for (ssize_t budget : {1, 2, 256}) {
                        (void)run_completion_generation(fixture.prefix, &cjsh_default_completer,
                                                        budget);
                        if (!first_generated_completion_matches(fixture.replacement,
                                                                fixture.source)) {
                            (void)std::fprintf(stderr, "Prefix: %s (limit %ld, budget %zd)\n",
                                               fixture.prefix, limit, budget);
                            ic_env_t* env = ic_get_env();
                            (void)std::fprintf(stderr, "First: %s [%s]\n",
                                               completions_get_replacement(env->completions, 0),
                                               completions_get_source(env->completions, 0));
                            EXPECT_TRUE(false, test_name,
                                        "used choices should lead with regular metadata");
                        }
                        EXPECT_FALSE(generated_completions_include_source("history: 0") ||
                                         generated_completions_include_source("history: 1") ||
                                         generated_completions_include_source("history"),
                                     test_name,
                                     "a regular result should suppress duplicate history");
                    }
                    (void)run_hint_generation(fixture.prefix);
                    EXPECT_TRUE(
                        first_generated_completion_matches(fixture.replacement, fixture.source),
                        test_name, "inline hints should prefer the same regular choice");
                }
            }
        }
        EXPECT_TRUE(write_completion_history(""), test_name, "history should be cleared");
        (void)run_completion_generation("history-priority-test p", &cjsh_default_completer, 256);
        EXPECT_TRUE(first_generated_completion_matches("pull ", "Pull changes"), test_name,
                    "history preferences must not leak into the next completion session");
        return true;
    }();
    (void)unregister_command_doc("history-priority-test");
    (void)set_completion_max_results(previous_limit);
    config::history_enabled = previous_history;
    clear_generated_completions();
    (void)write_completion_history("");
    return ok;
}

static bool test_history_command_completion_priority() {
    const char* test_name = "history_command_completion_priority";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "history-command-priority";
    fs::create_directories(root);
    for (const char* name : {"historycmd_a", "historycmd_zlong"}) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, fs::perms::owner_all);
    }
    const ScopedEnvironmentValue path("PATH", root.string());
    const bool previous_learning = config::completion_learning_enabled;
    const bool previous_history = config::history_enabled;
    config::completion_learning_enabled = false;
    config::history_enabled = true;
    const bool ok = [&] {
        for (const char* metadata : {"# code=0\n", "# code=1\n", ""}) {
            EXPECT_TRUE(write_completion_history(std::string(metadata) + "historycmd_zlong\n"),
                        test_name, "history fixture should be written");
            for (ssize_t budget : {1, 2, 256}) {
                (void)run_completion_generation("historycmd_", &cjsh_default_completer, budget);
                EXPECT_TRUE(first_generated_completion_matches("historycmd_zlong ",
                                                               "system installed command"),
                            test_name, "a used command should precede a shorter unused command");
                EXPECT_FALSE(generated_completions_include_source("history: 0") ||
                                 generated_completions_include_source("history: 1") ||
                                 generated_completions_include_source("history"),
                             test_name, "the duplicate history result should be suppressed");
            }
            (void)run_hint_generation("historycmd_");
            EXPECT_TRUE(
                first_generated_completion_matches("historycmd_zlong ", "system installed command"),
                test_name, "hints should prefer the used command");
        }
        return true;
    }();
    config::completion_learning_enabled = previous_learning;
    config::history_enabled = previous_history;
    clear_generated_completions();
    (void)write_completion_history("");
    return ok;
}

static bool test_successful_history_prefers_executable_completion() {
    const char* test_name = "successful_history_prefers_executable_completion";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "history-executable-source";
    fs::create_directories(root);
    for (const char* name : {"lazya", "lazygit"}) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, fs::perms::owner_all);
    }
    const ScopedEnvironmentValue path("PATH", root.string());
    completion_specs::CommandDoc doc;
    doc.summary = "Lazygit executable description";
    EXPECT_TRUE(completion_specs::register_command_doc("lazygit", doc), test_name,
                "executable description should register");
    const bool previous_learning = config::completion_learning_enabled;
    const bool previous_history = config::history_enabled;
    const long previous_limit = get_completion_max_results();
    config::completion_learning_enabled = false;
    config::history_enabled = true;
    const bool ok = [&] {
        for (const char* history : {"# code=0\nlazygit\n", "# code=0\nlazygit  \n"}) {
            EXPECT_TRUE(write_completion_history(history), test_name,
                        "successful bare-command history should be written");
            for (const char* prefix : {"lazy", "echo done; lazy", "sudo lazy", "$(lazy"}) {
                for (long limit : {1L, previous_limit}) {
                    (void)set_completion_max_results(limit);
                    for (ssize_t budget : {1, 2, 256}) {
                        (void)run_completion_generation(prefix, &cjsh_default_completer, budget);
                        EXPECT_TRUE(
                            first_generated_completion_matches("lazygit ", doc.summary.c_str()),
                            test_name,
                            "the executable should retain history priority and its description");
                        EXPECT_FALSE(generated_completions_include_source("history: 0"), test_name,
                                     "successful history must not replace the executable entry");
                        const auto replacements = generated_completion_replacements();
                        EXPECT_TRUE(
                            std::count(replacements.begin(), replacements.end(), "lazygit ") == 1,
                            test_name, "the executable should appear once");
                        ic_env_t* env = ic_get_env();
                        stringbuf_t* buffer = sbuf_new(env->mem);
                        sbuf_append(buffer, prefix);
                        const auto pos =
                            completions_apply(env->completions, 0, buffer, std::strlen(prefix));
                        const std::string applied = sbuf_string(buffer);
                        sbuf_free(buffer);
                        const std::string expected =
                            std::string(prefix).substr(0, std::strlen(prefix) - 4) + "lazygit ";
                        EXPECT_TRUE(pos >= 0 && applied == expected, test_name,
                                    "executable insertion should preserve context and add a space");
                    }
                    (void)run_hint_generation(prefix);
                    EXPECT_TRUE(first_generated_completion_matches("lazygit ", doc.summary.c_str()),
                                test_name, "inline hints should also use the executable entry");
                }
            }
        }
        fs::permissions(root / "lazygit", fs::perms::owner_read | fs::perms::owner_write);
        EXPECT_TRUE(write_completion_history("# code=0\nlazygit\n"), test_name,
                    "history should remain available for an unavailable executable");
        (void)run_completion_generation("lazy", &cjsh_default_completer, 256);
        EXPECT_TRUE(first_generated_completion_matches("lazygit", "history: 0"), test_name,
                    "an unavailable executable should retain its history fallback");
        return true;
    }();
    (void)completion_specs::unregister_command_doc("lazygit");
    config::completion_learning_enabled = previous_learning;
    config::history_enabled = previous_history;
    (void)set_completion_max_results(previous_limit);
    clear_generated_completions();
    (void)write_completion_history("");
    return ok;
}

static bool test_history_command_with_arguments_priority() {
    const char* test_name = "history_command_with_arguments_priority";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "history-command-arguments";
    fs::create_directories(root);
    for (const char* name : {"go", "git", "github"}) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, fs::perms::owner_all);
    }
    const ScopedEnvironmentValue path("PATH", root.string());
    const bool previous_learning = config::completion_learning_enabled;
    const bool previous_history = config::history_enabled;
    const bool previous_scope = ic_enable_history_directory(false);
    const long previous_limit = get_completion_max_results();
    config::completion_learning_enabled = false;
    config::history_enabled = true;
    const bool ok = [&] {
        for (const char* command : {"git clean -xdf", "git\tclean -xdf", "g'it' clean -xdf",
                                    "git; echo done", "git clean path/to/file"}) {
            for (const char* metadata : {"# code=0\n", "# code=1\n", ""}) {
                EXPECT_TRUE(write_completion_history(std::string(metadata) + command + "\n"),
                            test_name, "history should contain only commands with arguments");
                const bool has_full_history = std::strchr(command, '/') == nullptr;
                const size_t command_index =
                    has_full_history && std::strcmp(metadata, "# code=0\n") == 0 ? 1 : 0;
                for (long limit : {2L, previous_limit}) {
                    (void)set_completion_max_results(limit);
                    for (ssize_t budget : {2, 256}) {
                        (void)run_completion_generation("g", &cjsh_default_completer, budget);
                        const auto replacements = generated_completion_replacements();
                        EXPECT_TRUE(replacements.size() > command_index &&
                                        replacements[command_index] == "git ",
                                    test_name,
                                    "using git with arguments should boost bare git above go");
                        if (has_full_history && budget == 256 && limit == previous_limit) {
                            EXPECT_TRUE(
                                std::count(replacements.begin(), replacements.end(), command) == 1,
                                test_name, "the complete history suggestion should remain");
                        }
                    }
                    (void)run_hint_generation("g");
                    const auto hints = generated_completion_replacements();
                    EXPECT_TRUE(hints.size() > command_index && hints[command_index] == "git ",
                                test_name, "inline hints should share the command-name preference");
                }
            }
        }
        (void)set_completion_max_results(previous_limit);
        EXPECT_TRUE(write_completion_history("# code=1\ngithub clean -xdf\n"), test_name,
                    "a different command with the same prefix should be written");
        (void)run_completion_generation("g", &cjsh_default_completer, 256);
        const auto related_names = generated_completion_replacements();
        EXPECT_TRUE(related_names.size() >= 3 && related_names[0] == "github " &&
                        related_names[1] == "go " && related_names[2] == "git ",
                    test_name, "using github must not also boost git by a partial name match");
        for (const char* header : {"# code=127", "# code=0 cwd=%2Fother"}) {
            (void)ic_enable_history_directory(std::strstr(header, "cwd=") != nullptr);
            (void)ic_set_history_directory(root.c_str());
            EXPECT_TRUE(write_completion_history(std::string(header) + "\ngit clean -xdf\n"),
                        test_name, "filtered history should be written");
            (void)run_completion_generation("g", &cjsh_default_completer, 256);
            const auto replacements = generated_completion_replacements();
            EXPECT_TRUE(!replacements.empty() && replacements.front() == "go ", test_name,
                        "filtered history must not boost its command name");
        }
        (void)ic_enable_history_directory(false);
        EXPECT_TRUE(write_completion_history("# code=0\ngit clean -xdf\n"), test_name,
                    "history fixture should be written");
        config::history_enabled = false;
        (void)run_completion_generation("g", &cjsh_default_completer, 256);
        const auto replacements = generated_completion_replacements();
        EXPECT_TRUE(!replacements.empty() && replacements.front() == "go ", test_name,
                    "disabled history must not boost a command name");
        return true;
    }();
    config::completion_learning_enabled = previous_learning;
    config::history_enabled = previous_history;
    (void)ic_enable_history_directory(previous_scope);
    (void)ic_set_history_directory(nullptr);
    (void)set_completion_max_results(previous_limit);
    clear_generated_completions();
    (void)write_completion_history("");
    return ok;
}

static bool test_empty_prompt_history_ranking() {
    const char* test_name = "empty_prompt_history_ranking";
    EXPECT_TRUE(
        write_completion_history("# timestamp=100 frequency=900 code=0\necho old\n"
                                 "# timestamp=400 frequency=1 code=1\ncat ./recent.txt\n"
                                 "# timestamp=300 frequency=2 code=0\necho lower_frequency\n"
                                 "# timestamp=300 frequency=20 code=0\necho frequent\n"
                                 "# timestamp=300 frequency=20 code=0\necho tied_later\n"
                                 "# timestamp=350 frequency=901 code=0\necho old\n"
                                 "# timestamp=500 frequency=1 code=127\nnotfound\n"),
        test_name, "history fixture should be written");

    const std::vector<std::string> expected = {"cat ./recent.txt", "echo old", "echo tied_later",
                                               "echo frequent", "echo lower_frequency"};
    for (const char* input : {"", " \t", "\n  "}) {
        const ssize_t count = run_completion_generation(input, &cjsh_default_completer, 256);
        EXPECT_TRUE(count == 5, test_name,
                    "blank prompts should offer only unique eligible history entries");
        EXPECT_TRUE(generated_completion_replacements() == expected, test_name,
                    "recency should outrank frequency, with later records breaking exact ties");
        EXPECT_TRUE(first_generated_completion_matches("cat ./recent.txt", "history: 1"), test_name,
                    "paths and nonzero exit codes should not override usage ranking");
        clear_generated_completions();
    }

    (void)run_completion_generation("echo o", &cjsh_default_completer, 256);
    EXPECT_TRUE(first_generated_completion_matches("echo old", "history: 0"), test_name,
                "typed prefixes should retain their usual history completions");
    clear_generated_completions();
    return true;
}

static bool test_history_file_refresh() {
    const char* test_name = "history_file_refresh";
    namespace fs = std::filesystem;
    const auto& history_path = cjsh_filesystem::g_cjsh_history_path();
    const auto expect_history = [&](const std::vector<std::string>& expected) {
        (void)run_completion_generation("", &cjsh_default_completer, 256);
        const bool ok = generated_completion_replacements() == expected;
        clear_generated_completions();
        return ok;
    };
    EXPECT_TRUE(write_completion_history("echo first\n"), test_name, "write original history");
    EXPECT_TRUE(expect_history({"echo first"}), test_name, "read initial history");
    EXPECT_TRUE(write_completion_history("echo other\n"), test_name, "rewrite at the same size");
    EXPECT_TRUE(expect_history({"echo other"}), test_name, "see same-size in-place rewrites");
    const fs::path replacement = history_path.string() + ".replacement";
    std::ofstream(replacement) << "echo third\n";
    fs::last_write_time(replacement, fs::last_write_time(history_path));
    fs::rename(replacement, history_path);
    EXPECT_TRUE(expect_history({"echo third"}), test_name,
                "see atomic replacements even with identical size and mtime");
    std::ofstream(history_path, std::ios::app) << "echo later\n";
    EXPECT_TRUE(expect_history({"echo later", "echo third"}), test_name, "see appends");
    fs::remove(history_path);
    EXPECT_TRUE(expect_history({}), test_name, "discard removed history");
    EXPECT_TRUE(write_completion_history("echo again\n"), test_name, "recreate history");
    EXPECT_TRUE(expect_history({"echo again"}), test_name, "see recreated history");
    std::string oversized;
    // cached_history_records() keeps at most 500,000 records.
    for (int i = 0; i < 500000; ++i) {
        oversized += "echo repeated\n";
    }
    oversized += "echo newest";
    EXPECT_TRUE(write_completion_history(oversized), test_name,
                "write history beyond the cache cap");
    EXPECT_TRUE(expect_history({"echo newest", "echo repeated"}), test_name,
                "large histories retain their final unterminated record and streaming ranking");
    EXPECT_TRUE(write_completion_history(""), test_name, "truncate history");
    EXPECT_TRUE(expect_history({}), test_name, "discard truncated history");
    return true;
}

static bool test_history_file_hidden_records() {
    const char* test_name = "history_file_hidden_records";
    const auto& history_path = cjsh_filesystem::g_cjsh_history_path();
    const std::string lock_path = history_path.string() + ".lock";
    const auto write_lock = [&](uint64_t first, uint64_t limit, uint64_t last) {
        struct stat status{};
        if (stat(history_path.c_str(), &status) != 0) {
            return false;
        }
#if defined(__APPLE__)
        const auto time = status.st_mtimespec;
#else
        const auto time = status.st_mtim;
#endif
        const std::array<uint64_t, 6> words = {
            first,
            limit,
            last,
            static_cast<uint64_t>(status.st_size),
            static_cast<uint64_t>(time.tv_sec) * 1000000000U + static_cast<uint64_t>(time.tv_nsec),
            0};
        std::ofstream lock(lock_path, std::ios::binary | std::ios::trunc);
        lock.write(reinterpret_cast<const char*>(words.data()), sizeof(words));
        return lock.good();
    };
    const auto expect_history = [&](const std::vector<std::string>& expected) {
        (void)run_completion_generation("", &cjsh_default_completer, 256);
        const bool ok = generated_completion_replacements() == expected;
        clear_generated_completions();
        return ok;
    };
    // The editor appends at its limit and records the limit in the lock file.
    EXPECT_TRUE(write_completion_history("echo old\necho mid\necho new\n"), test_name,
                "write history past the limit");
    EXPECT_TRUE(write_lock(1, 2, 1), test_name, "write lock with a limit of two");
    EXPECT_TRUE(expect_history({"echo new", "echo mid"}), test_name,
                "hide the records past the recorded limit");
    // A lock from an older writer has no valid limit, so all records stay visible.
    EXPECT_TRUE(write_completion_history("echo old\necho mid\necho last\n"), test_name,
                "write history from an older writer");
    EXPECT_TRUE(write_lock(2, 2, 1), test_name, "write lock without a valid limit");
    EXPECT_TRUE(expect_history({"echo last", "echo mid", "echo old"}), test_name,
                "show all records without a valid limit");
    // Another shell, such as bash, does not change the lock when it writes the file.
    EXPECT_TRUE(write_lock(3, 2, 3), test_name, "write lock with a valid limit");
    EXPECT_TRUE(write_completion_history("echo old\necho mid\necho another shell\n"), test_name,
                "write history from another shell");
    EXPECT_TRUE(expect_history({"echo another shell", "echo mid", "echo old"}), test_name,
                "show all records after another shell wrote the file");
    std::error_code ec;
    std::filesystem::remove(lock_path, ec);
    EXPECT_TRUE(write_completion_history(""), test_name, "truncate history");
    return true;
}

static bool test_empty_prompt_history_limits() {
    const char* test_name = "empty_prompt_history_limits";
    std::string history;
    for (int i = 0; i < 60; ++i) {
        history += "# timestamp=" + std::to_string(i + 1) + " frequency=1 code=0\necho entry_" +
                   std::to_string(i) + "\n";
    }
    for (int i = 0; i < 20; ++i) {
        history +=
            "# timestamp=" + std::to_string(i + 100) + " frequency=1 code=0\necho repeated\n";
    }
    history += "# timestamp=1000 frequency=1 code=0\necho newest\n";
    EXPECT_TRUE(write_completion_history(history), test_name, "history fixture should be written");

    std::vector<std::string> expected = {"echo newest", "echo repeated"};
    for (int i = 59; i >= 0; --i) {
        expected.push_back("echo entry_" + std::to_string(i));
    }
    const long previous_limit = get_completion_max_results();
    for (long limit : {1L, 2L, 25L, 55L, get_completion_default_max_results()}) {
        const size_t expected_count = std::min(expected.size(), static_cast<size_t>(limit));
        const std::vector<std::string> limited_expected(expected.begin(),
                                                        expected.begin() + expected_count);
        for (const char* input : {"", " \t"}) {
            EXPECT_TRUE(set_completion_max_results(limit), test_name,
                        "completion cap should be accepted");
            const ssize_t count = run_completion_generation(input, &cjsh_default_completer, 256);
            const auto replacements = generated_completion_replacements();
            (void)set_completion_max_results(previous_limit);
            clear_generated_completions();
            EXPECT_TRUE(count == static_cast<ssize_t>(expected_count), test_name,
                        "blank prompts should use the configured cap, including values above 15");
            EXPECT_TRUE(replacements == limited_expected, test_name,
                        "the configured cap must apply after ranking and deduplication of all "
                        "history entries, including those beyond the first 50 matches");
        }
    }
    return true;
}

static bool test_empty_prompt_legacy_history() {
    const char* test_name = "empty_prompt_legacy_history";
    EXPECT_TRUE(write_completion_history(
                    "echo legacy_old\n"
                    "# timestamp=broken frequency=-1\necho malformed\n"
                    "# timestamp=999999999999999999999999 frequency=999999999999999999999999\n"
                    "echo overflow\n"
                    "# timestamp=100 frequency=1 code=0\necho dated\n"
                    "echo legacy_new\n"
                    "# timestamp=200 frequency=1 code=127\nnotfound\n"
                    "echo after_hidden\n"
                    "# timestamp=300 frequency=1 code=0\n   \n"
                    "echo first\\necho second\n"),
                test_name, "legacy history fixture should be written");
    (void)run_completion_generation("", &cjsh_default_completer, 256);
    const std::vector<std::string> expected = {
        "echo dated",    "echo first\necho second", "echo after_hidden", "echo legacy_new",
        "echo overflow", "echo malformed",          "echo legacy_old"};
    EXPECT_TRUE(generated_completion_replacements() == expected, test_name,
                "undated records should follow dated records in reverse file order; invalid "
                "metadata must not leak to following records");
    clear_generated_completions();
    return true;
}

static bool test_history_metadata_field_boundaries() {
    const char* test_name = "history_metadata_field_boundaries";
    EXPECT_TRUE(write_completion_history(
                    "#\tcode=127\vexit_code=+0\ftimestamp=20\tfrequency=2\necho newest\n"
                    "#code=+127 timestamp=99\necho hidden\n"
                    "# code=-1 timestamp=10 frequency=3\necho negative_status\n"
                    "# code=127x timestamp=9x frequency=1x\necho invalid_fields\n"
                    "# code=0 code=127 exit_code=oops timestamp=99\necho hidden_duplicate\n"
                    "# =bad code= timestamp=+100 frequency=0\necho default_fields\n"
                    "# timestamp=10 frequency=5 ignored=a=b\necho frequent\n"
                    "#\necho bare_header\n"),
                test_name, "history fixture should be written");
    (void)run_completion_generation("", &cjsh_default_completer, 256);
    const std::vector<std::string> expected{"echo newest",          "echo frequent",
                                            "echo negative_status", "echo bare_header",
                                            "echo default_fields",  "echo invalid_fields"};
    const bool ok = generated_completion_replacements() == expected &&
                    first_generated_completion_matches("echo newest", "history: 0");
    clear_generated_completions();
    EXPECT_TRUE(ok, test_name,
                "metadata fields must retain signs, delimiters, duplicate precedence and defaults");
    return true;
}

static bool test_empty_prompt_without_history() {
    const char* test_name = "empty_prompt_without_history";
    EXPECT_TRUE(write_completion_history("# timestamp=100 frequency=1 code=0\necho saved\n"),
                test_name, "history fixture should be written");
    const bool history_enabled = config::history_enabled;
    config::history_enabled = false;
    const ssize_t disabled_count = run_completion_generation("", &cjsh_default_completer, 256);
    config::history_enabled = history_enabled;
    clear_generated_completions();
    EXPECT_TRUE(disabled_count == 0, test_name, "disabled history should leave empty Tab empty");

    EXPECT_TRUE(write_completion_history(""), test_name, "history fixture should be cleared");
    EXPECT_TRUE(run_completion_generation("", &cjsh_default_completer, 256) == 0, test_name,
                "empty history should not fall back to files or PATH commands");
    std::error_code ec;
    (void)std::filesystem::remove(cjsh_filesystem::g_cjsh_history_path(), ec);
    EXPECT_FALSE(ec, test_name, "history fixture should be removed");
    EXPECT_TRUE(run_completion_generation(" \t", &cjsh_default_completer, 256) == 0, test_name,
                "missing history should not fall back to files or PATH commands");
    clear_generated_completions();
    return true;
}

static bool test_default_completer_command_in_command_substitution() {
    const char* test_name = "default_completer_command_in_command_substitution";
    ssize_t count = run_completion_generation("$(ech", &cjsh_default_completer, 256);

    EXPECT_TRUE(count > 0, test_name,
                "default completer should return suggestions for command substitution prefix");
    bool has_command = generated_completions_include_replacement("echo ");
    clear_generated_completions();

    EXPECT_TRUE(has_command, test_name,
                "command substitution scope should include command completions");
    return true;
}

static bool test_default_completer_nested_command_substitution_scope() {
    const char* test_name = "default_completer_nested_command_substitution_scope";
    ssize_t count =
        run_completion_generation("echo $(printf '%s' $(ech", &cjsh_default_completer, 256);

    EXPECT_TRUE(count > 0, test_name,
                "default completer should return suggestions inside nested command substitution");
    bool has_command = generated_completions_include_replacement("echo ");
    clear_generated_completions();

    EXPECT_TRUE(has_command, test_name,
                "innermost command substitution should drive command completions");
    return true;
}

static bool test_default_completer_split_unknown_command_merge() {
    const char* test_name = "default_completer_split_unknown_command_merge";
    ssize_t count = run_completion_generation("pri ntf", &cjsh_default_completer, 256);
    bool has_command = generated_completions_include_replacement("printf ") ||
                       generated_completions_include_replacement("printf");
    clear_generated_completions();

    EXPECT_TRUE(count > 0, test_name,
                "default completer should return exact split-command suggestions");
    EXPECT_TRUE(has_command, test_name,
                "exact split command tokens should still merge into known completions");
    return true;
}

static bool test_default_completer_spell_follows_command_cursor() {
    const char* test_name = "default_completer_spell_follows_command_cursor";
    const bool original_spell_setting = is_completion_spell_correction_enabled();
    set_completion_spell_correction_enabled(true);

    ssize_t command_count = run_completion_generation_at("sl add", 2, &cjsh_default_completer, 256);
    bool has_command_correction = generated_completions_include_replacement("ls");
    bool correction_is_first = first_generated_completion_matches("ls", "spell");
    clear_generated_completions();

    (void)run_completion_generation("sl add", &cjsh_default_completer, 256);
    bool has_argument_correction = generated_completions_include_replacement("ls");
    clear_generated_completions();

    set_completion_spell_correction_enabled(original_spell_setting);

    EXPECT_TRUE(command_count > 0, test_name,
                "the command token should offer spell correction when the cursor touches it");
    EXPECT_TRUE(has_command_correction, test_name,
                "the misspelled command should include its spell correction");
    EXPECT_TRUE(correction_is_first, test_name,
                "an adjacent-transposition correction should precede prefix completions");
    EXPECT_FALSE(has_argument_correction, test_name,
                 "an argument cursor must not offer a correction for the command token");
    return true;
}

static bool test_default_completer_does_not_spell_correct_assignments() {
    const char* test_name = "default_completer_does_not_spell_correct_assignments";
    const bool original_spell_setting = is_completion_spell_correction_enabled();
    set_completion_spell_correction_enabled(true);

    (void)run_completion_generation("MAX=10000\nprimes=\"\"\ni=2", &cjsh_default_completer, 256);
    bool multiline_has_spell_correction = generated_completions_include_source("spell");
    clear_generated_completions();

    (void)run_completion_generation("values[0]=2", &cjsh_default_completer, 256);
    bool array_has_spell_correction = generated_completions_include_source("spell");
    clear_generated_completions();

    set_completion_spell_correction_enabled(original_spell_setting);

    EXPECT_FALSE(multiline_has_spell_correction, test_name,
                 "a multiline assignment must not be treated as a misspelled command");
    EXPECT_FALSE(array_has_spell_correction, test_name,
                 "an array assignment must not be treated as a misspelled command");
    return true;
}

static bool test_default_completer_suppresses_assignment_lhs_midline() {
    const char* test_name = "default_completer_suppresses_assignment_lhs_midline";
    const std::string input =
        "MAX=1000000\n"
        "primes=\"\"\n"
        "i=2\n"
        "while [ $i -le $MAX ]; do\n"
        "    is_prime=1\n"
        "    i=$((i+1))\n"
        "done";
    const std::size_t assignment = input.find("i=$((i+1))");
    EXPECT_TRUE(assignment != std::string::npos, test_name,
                "the regression fixture should contain the assignment");

    const ssize_t cursor = static_cast<ssize_t>(assignment + 1);
    ssize_t count =
        run_completion_generation_at(input.c_str(), cursor, &cjsh_default_completer, 256);
    bool has_control_structure = generated_completions_include_source("control structure");
    clear_generated_completions();

    EXPECT_TRUE(count == 0, test_name,
                "an assignment name before an existing equals sign should offer no completions");
    EXPECT_FALSE(has_control_structure, test_name,
                 "the assignment variable i must not offer the multiline if completion");

    (void)run_completion_generation("i=$", &cjsh_default_completer, 256);
    bool has_value_completion = generated_completions_include_source("variable");
    clear_generated_completions();
    EXPECT_TRUE(has_value_completion, test_name,
                "variable completion should remain available in the assignment value");
    return true;
}

static bool test_variable_completion_without_interpreter() {
    const char* test_name = "variable_completion_without_interpreter";
    auto previous_shell = std::move(shell);
    auto& variables = cjsh_env::env_vars();
    auto saved_variables = std::move(variables);
    variables = {{"Fixture_Name", "mixed"}, {"FIXTURE_NAME", "upper"}};
    const bool previous_case = is_completion_case_sensitive();
    set_completion_case_sensitive(false);
    (void)run_completion_generation("echo $HOME/${fix", &cjsh_default_completer, 256);
    const auto matches = generated_completion_replacements();
    clear_generated_completions();
    set_completion_case_sensitive(true);
    (void)run_completion_generation("echo $Fixt", &cjsh_default_completer, 256);
    const bool exact = first_generated_completion_matches("Fixture_Name", "variable") &&
                       !generated_completions_include_replacement("FIXTURE_NAME");
    clear_generated_completions();
    set_completion_case_sensitive(previous_case);
    variables = std::move(saved_variables);
    shell = std::move(previous_shell);

    EXPECT_TRUE(matches == std::vector<std::string>({"FIXTURE_NAME}", "Fixture_Name}"}), test_name,
                "braced completion should close both case variants in stable order");
    EXPECT_TRUE(exact, test_name, "case-sensitive completion should preserve the variable name");
    return true;
}

static bool test_default_completer_suppresses_before_existing_word() {
    const char* test_name = "default_completer_suppresses_before_existing_word";
    const std::string input =
        "MAX=1000000\n"
        "primes=\"\"\n"
        "i=2\n"
        "while [ $i -le $MAX ]; do\n"
        "    echo $i\n"
        "done";
    const std::size_t done_start = input.rfind("done");
    EXPECT_TRUE(done_start != std::string::npos, test_name,
                "the regression fixture should contain the closing done");

    ssize_t count = run_completion_generation_at(input.c_str(), static_cast<ssize_t>(done_start),
                                                 &cjsh_default_completer, 256);
    clear_generated_completions();
    EXPECT_TRUE(count == 0, test_name,
                "the cursor before done should not offer an insertion completion");

    (void)run_completion_generation("do", &cjsh_default_completer, 256);
    bool inside_word_completion = generated_completions_include_replacement("done ");
    clear_generated_completions();
    EXPECT_TRUE(inside_word_completion, test_name,
                "completion should remain available for an unfinished word");
    return true;
}

static bool test_default_completer_suppresses_inside_known_command() {
    const char* test_name = "default_completer_suppresses_inside_known_command";
    const std::string input =
        "MAX=1000000\n"
        "primes=\"\"\n"
        "i=2\n"
        "while [ $i -le $MAX ]; do\n"
        "    is_prime=1\n"
        "    for p in $primes; do\n"
        "        if [ $((p*p)) -gt $i ]; then\n"
        "            break\n"
        "        fi\n"
        "        if [ $((i % p)) -eq 0 ]; then\n"
        "            is_prime=0\n"
        "            break\n"
        "        fi\n"
        "    done\n"
        "    if [ $is_prime -eq 1 ]; then\n"
        "        echo $i\n"
        "        primes=\"$primes $i\"\n"
        "    fi\n"
        "    i=$((i+1))\n"
        "done";
    const std::size_t then_start = input.find("then", input.find("i % p"));
    EXPECT_TRUE(then_start != std::string::npos, test_name,
                "the regression fixture should contain then on line ten");
    EXPECT_TRUE(write_completion_history("# code=0 time=1\ntests/\n"), test_name,
                "a competing completion should be available for the t prefix");

    // Inline hints use a smaller result budget than the completion menu.
    for (ssize_t limit : {2, 256}) {
        for (std::size_t offset : {1, 2, 3}) {
            const ssize_t count = run_completion_generation_at(
                input.c_str(), static_cast<ssize_t>(then_start + offset), &cjsh_default_completer,
                limit);
            clear_generated_completions();
            EXPECT_TRUE(count == 0, test_name,
                        "a cursor inside the existing then must not offer completions");
        }
    }

    const std::vector<std::pair<std::string, ssize_t>> known_commands = {
        {"done", 2},
        {"echo argument", 2},
        {"echo;next", 2},
        {"echo>output", 2},
        {"$(echo)", 4},
        {"sudo echo argument", 7},
        {"\"echo\" argument", 3},
        {"e'cho' argument", 2},
        {"ec\\ho argument", 2},
    };
    for (const auto& entry : known_commands) {
        const ssize_t count = run_completion_generation_at(entry.first.c_str(), entry.second,
                                                           &cjsh_default_completer, 256);
        clear_generated_completions();
        EXPECT_TRUE(count == 0, test_name,
                    "a recognized command or keyword should not be completed from its prefix");
    }
    return true;
}

static bool test_known_shell_command_completion_without_path() {
    const char* test_name = "known_shell_command_completion_without_path";
    ScopedEnvironmentValue path("PATH", "/cjsh-completion-nonexistent-path");
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const bool ok = [&] {
        shell->set_aliases({{"auditalias", "echo"}});
        EXPECT_TRUE(shell->execute("auditfunction() { :; }") == 0, test_name,
                    "function fixture should be defined");
        EXPECT_TRUE(write_completion_history("echo_more\nauditalias_more\nauditfunction_more\n"),
                    test_name, "competing history completions should exist");
        for (const char* command :
             {"echo argument", "auditalias argument", "auditfunction argument"}) {
            const auto count =
                run_completion_generation_at(command, 2, &cjsh_default_completer, 256);
            clear_generated_completions();
            EXPECT_TRUE(count == 0, test_name,
                        "builtins, aliases and functions stay known without any PATH entries");
        }
        shell->set_aliases({});
        {
            const auto count = run_completion_generation_at("auditalias argument", 2,
                                                            &cjsh_default_completer, 256);
            clear_generated_completions();
            EXPECT_TRUE(count > 0, test_name, "removed aliases must become unknown immediately");
        }
        shell = std::make_unique<Shell>();
        for (const char* command : {"auditalias argument", "auditfunction argument"}) {
            const auto count =
                run_completion_generation_at(command, 2, &cjsh_default_completer, 256);
            clear_generated_completions();
            EXPECT_TRUE(count > 0, test_name,
                        "a new shell must not retain old alias or function classifications");
        }
        return true;
    }();
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    return ok;
}

static bool test_default_completer_keeps_unfinished_command_completions() {
    const char* test_name = "default_completer_keeps_unfinished_command_completions";
    const std::vector<std::pair<std::string, ssize_t>> unfinished_commands = {
        {"ech", 2},
        {"ech", 3},
        {"ech argument", 3},
        {"echoes_not_a_command", 2},
        {"\"echo argument\"", 3},
        {"echo\\ argument", 2},
        {"\"echo", 3},
    };
    for (const auto& entry : unfinished_commands) {
        (void)run_completion_generation_at(entry.first.c_str(), entry.second,
                                           &cjsh_default_completer, 256);
        const bool has_echo = generated_completions_include_replacement("echo ");
        clear_generated_completions();
        EXPECT_TRUE(has_echo, test_name,
                    "completion should remain available inside unknown words and at word ends");
    }
    return true;
}

static bool test_find_last_unquoted_space() {
    const char* test_name = "find_last_unquoted_space";
    std::string line = "echo \"a b\" c";
    size_t pos = completion_utils::find_last_unquoted_space(line);
    EXPECT_TRUE(pos == 10, test_name, "last unquoted space should be before final token");
    EXPECT_TRUE(completion_utils::find_last_unquoted_space("\"a b\"") == std::string::npos,
                test_name, "quoted spaces should be ignored");
    return true;
}

static bool test_find_last_unquoted_space_with_tabs() {
    const char* test_name = "find_last_unquoted_space_with_tabs";
    std::string line = "cmd\targ";
    size_t pos = completion_utils::find_last_unquoted_space(line);
    EXPECT_TRUE(pos == 3, test_name, "tab should count as a delimiter");
    return true;
}

static bool test_find_last_unquoted_space_with_escaped_space() {
    const char* test_name = "find_last_unquoted_space_with_escaped_space";
    std::string escaped_only = "escaped\\ space";
    EXPECT_TRUE(completion_utils::find_last_unquoted_space(escaped_only) == std::string::npos,
                test_name, "escaped whitespace should not be treated as a delimiter");

    std::string with_tail = "escaped\\ space tail";
    size_t expected = with_tail.find(" tail");
    EXPECT_TRUE(expected != std::string::npos, test_name, "expected reference delimiter");
    size_t pos = completion_utils::find_last_unquoted_space(with_tail);
    EXPECT_TRUE(pos == expected, test_name,
                "last unquoted delimiter should ignore escaped whitespace");
    return true;
}

static bool test_find_last_unquoted_space_with_unterminated_quote() {
    const char* test_name = "find_last_unquoted_space_with_unterminated_quote";
    std::string line = "cmd \"quoted words remain quoted";
    size_t pos = completion_utils::find_last_unquoted_space(line);
    EXPECT_TRUE(pos == 3, test_name,
                "spaces inside an unterminated quote should not count as delimiters");
    return true;
}

static bool test_case_sensitivity_helpers() {
    const char* test_name = "case_sensitivity_helpers";
    const bool original_setting = is_completion_case_sensitive();
    set_completion_case_sensitive(false);
    EXPECT_TRUE(completion_utils::matches_completion_prefix("Hello", "he"), test_name,
                "case-insensitive prefix should match");
    EXPECT_TRUE(completion_utils::equals_completion_token("FOO", "foo"), test_name,
                "case-insensitive token should match");

    set_completion_case_sensitive(true);
    EXPECT_FALSE(completion_utils::matches_completion_prefix("Hello", "he"), test_name,
                 "case-sensitive prefix should reject mismatch");
    EXPECT_FALSE(completion_utils::equals_completion_token("FOO", "foo"), test_name,
                 "case-sensitive token should reject mismatch");

    set_completion_case_sensitive(original_setting);
    return true;
}

static bool test_normalize_for_comparison() {
    const char* test_name = "normalize_for_comparison";
    const bool original_setting = is_completion_case_sensitive();
    set_completion_case_sensitive(false);
    if (!expect_streq(completion_utils::normalize_for_comparison("MiXeD"), "mixed", test_name,
                      "normalize should lower-case when case-insensitive")) {
        set_completion_case_sensitive(original_setting);
        return false;
    }

    set_completion_case_sensitive(true);
    if (!expect_streq(completion_utils::normalize_for_comparison("MiXeD"), "MiXeD", test_name,
                      "normalize should preserve case when case-sensitive")) {
        set_completion_case_sensitive(original_setting);
        return false;
    }

    set_completion_case_sensitive(original_setting);
    return true;
}

static bool test_starts_with_helpers() {
    const char* test_name = "starts_with_helpers";
    EXPECT_TRUE(string_utils::starts_with_case_insensitive("Hello", "he"), test_name,
                "case-insensitive helper should match");
    EXPECT_TRUE(string_utils::starts_with_case_insensitive("Hello", "HE"), test_name,
                "case-insensitive helper should match uppercase prefix");
    EXPECT_FALSE(string_utils::starts_with_case_insensitive("Hello", "hi"), test_name,
                 "case-insensitive helper should reject mismatched prefix");

    EXPECT_TRUE(completion_utils::starts_with_case_sensitive("Hello", "He"), test_name,
                "case-sensitive helper should match exact prefix");
    EXPECT_FALSE(completion_utils::starts_with_case_sensitive("Hello", "he"), test_name,
                 "case-sensitive helper should reject mismatched case");
    EXPECT_FALSE(completion_utils::starts_with_case_sensitive("Hello", "HelloWorld"), test_name,
                 "case-sensitive helper should reject longer prefix");
    return true;
}

static bool test_sanitize_job_summary() {
    const char* test_name = "sanitize_job_summary";
    std::string raw = "  ls\t -la \n \x01";
    return expect_streq(completion_utils::sanitize_job_command_summary(raw), "ls -la", test_name,
                        "summary should normalize whitespace and strip control chars");
}

static bool test_sanitize_job_summary_truncates() {
    const char* test_name = "sanitize_job_summary_truncates";
    std::string long_cmd(120, 'a');
    std::string summary = completion_utils::sanitize_job_command_summary(long_cmd);
    EXPECT_TRUE(summary.size() == 80, test_name, "summary should truncate to 80 characters");
    return true;
}

static bool test_sanitize_job_summary_whitespace_only() {
    const char* test_name = "sanitize_job_summary_whitespace_only";
    std::string raw = " \t \n \r\x01\x02";
    return expect_streq(completion_utils::sanitize_job_command_summary(raw), "", test_name,
                        "all whitespace/control input should sanitize to empty string");
}

static bool test_spell_transposition_and_distance() {
    const char* test_name = "spell_transposition_and_distance";
    EXPECT_TRUE(completion_spell::is_adjacent_transposition("abcd", "abdc"), test_name,
                "adjacent transposition should be detected");
    EXPECT_FALSE(completion_spell::is_adjacent_transposition("abcd", "adbc"), test_name,
                 "non-adjacent swap should not be treated as transposition");

    EXPECT_TRUE(completion_spell::compute_edit_distance_with_limit("kitten", "sitting", 3) == 3,
                test_name, "edit distance should match expected value");
    EXPECT_TRUE(completion_spell::compute_edit_distance_with_limit("kitten", "sitting", 2) == 3,
                test_name, "edit distance should exceed limit and return max+1");

    EXPECT_FALSE(completion_spell::should_consider_spell_correction("a"), test_name,
                 "single-character prefix should not trigger spell correction");
    EXPECT_TRUE(completion_spell::should_consider_spell_correction("ab"), test_name,
                "two-character prefix should trigger spell correction");
    return true;
}

static bool test_spell_distance_negative_limit() {
    const char* test_name = "spell_distance_negative_limit";
    int distance = completion_spell::compute_edit_distance_with_limit("abc", "xyz", -1);
    EXPECT_TRUE(distance == std::numeric_limits<int>::max(), test_name,
                "negative max distance should return sentinel max value");
    return true;
}

static bool test_spell_match_ordering() {
    const char* test_name = "spell_match_ordering";
    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> matches;
    matches["alpha"] = {"alpha", 2, false, 2};
    matches["alhpa"] = {"alhpa", 1, true, 1};
    matches["alpah"] = {"alpah", 1, false, 3};
    matches["alps"] = {"alps", 1, false, 2};

    auto ordered = completion_spell::order_spell_correction_matches(matches);
    EXPECT_TRUE(ordered.size() == 4, test_name, "expected four spell matches");
    EXPECT_TRUE(ordered[0].candidate == "alhpa", test_name,
                "transposition match should rank ahead of other distance-1 matches");
    EXPECT_TRUE(ordered[1].candidate == "alpah", test_name,
                "shared prefix length should break distance ties");
    EXPECT_TRUE(ordered[2].candidate == "alps", test_name,
                "remaining distance-1 match should follow by shared prefix length");
    EXPECT_TRUE(ordered[3].candidate == "alpha", test_name,
                "higher distance match should rank last");
    return true;
}

static bool test_spell_match_add_limit() {
    const char* test_name = "spell_match_add_limit";
    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> matches;
    for (int i = 0; i < 20; ++i) {
        std::string name = "spell" + std::to_string(i);
        matches[name] = {name, 1, false, 1};
    }

    g_spell_matches = &matches;
    g_spell_prefix_len = 4;
    ssize_t count = run_completion_generation("spel", &spell_match_completer, 64);
    const auto empty = run_completion_generation("spel", &spell_match_completer, 0);
    const auto budget = run_completion_generation("spel", &spell_match_completer, 2);
    const long previous_limit = get_completion_max_results();
    (void)set_completion_max_results(3);
    const auto configured = run_completion_generation("spel", &spell_match_completer, 64);
    (void)set_completion_max_results(previous_limit);
    g_spell_matches = nullptr;
    g_spell_prefix_len = 0;

    EXPECT_TRUE(count == 10, test_name, "spell match insertion should cap at 10 entries");
    EXPECT_TRUE(empty == 0 && budget == 2, test_name, "spell matches respect the editor budget");
    EXPECT_TRUE(configured == 3, test_name, "spell matches respect the configured limit");
    return true;
}

static bool test_collect_spell_candidates_filter_and_case_normalization() {
    const char* test_name = "collect_spell_candidates_filter_and_case_normalization";
    const bool original_setting = is_completion_case_sensitive();
    set_completion_case_sensitive(false);

    std::vector<std::string> candidates = {"Git", "gti", "gta"};
    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> matches;
    completion_spell::collect_spell_correction_candidates(
        candidates, [](const std::string& value) { return value; },
        [](const std::string& value) { return value != "gta"; }, "gti", matches);

    bool ok = true;
    if (matches.size() != 1) {
        log_failure(test_name, "filtering and exact-match skipping should leave one candidate");
        ok = false;
    }

    auto it = matches.find("Git");
    if (it == matches.end()) {
        log_failure(test_name, "case-insensitive normalized transposition should be collected");
        ok = false;
    } else {
        if (it->second.distance != 1) {
            log_failure(test_name, "transposition should use effective distance of 1");
            ok = false;
        }
        if (!it->second.is_transposition) {
            log_failure(test_name, "candidate should be marked as transposition");
            ok = false;
        }
        if (it->second.shared_prefix_len != 1) {
            log_failure(test_name, "shared prefix length should be computed on normalized text");
            ok = false;
        }
    }

    set_completion_case_sensitive(original_setting);
    return ok;
}

static bool test_collect_spell_candidates_distance_thresholds() {
    const char* test_name = "collect_spell_candidates_distance_thresholds";
    std::vector<std::string> candidates = {"abcxxx", "abxxxx", "abxyz"};

    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> long_prefix_matches;
    completion_spell::collect_spell_correction_candidates(
        candidates, [](const std::string& value) { return value; },
        [](const std::string&) { return true; }, "abcdef", long_prefix_matches);

    EXPECT_TRUE(long_prefix_matches.find("abcxxx") != long_prefix_matches.end(), test_name,
                "distance-3 candidate should be kept for longer prefixes");
    EXPECT_TRUE(long_prefix_matches.find("abxxxx") == long_prefix_matches.end(), test_name,
                "distance-4 candidate should be discarded for longer prefixes");

    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> short_prefix_matches;
    completion_spell::collect_spell_correction_candidates(
        candidates, [](const std::string& value) { return value; },
        [](const std::string&) { return true; }, "abcde", short_prefix_matches);

    EXPECT_TRUE(short_prefix_matches.find("abxyz") == short_prefix_matches.end(), test_name,
                "distance-3 candidate should be discarded for short prefixes");
    return true;
}

static bool test_collect_spell_candidates_without_filter() {
    const char* test_name = "collect_spell_candidates_without_filter";
    const std::vector<std::string> candidates = {"git"};
    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> matches;
    const struct {
        const char* query;
        int distance;
        bool transposed;
        size_t prefix;
    } cases[] = {{"gxz", 2, false, 1},
                 {"bit", 1, false, 0},
                 {"gix", 1, false, 2},
                 {"gti", 1, true, 1},
                 {"gitx", 1, true, 1}};
    for (const auto& item : cases) {
        completion_spell::collect_spell_correction_candidates(
            candidates, [](const std::string& value) { return value; }, {}, item.query, matches);
        const auto found = matches.find("git");
        EXPECT_TRUE(matches.size() == 1 && found != matches.end(), test_name,
                    "an empty filter should retain the candidate once");
        const auto& best = found->second;
        EXPECT_TRUE(best.distance == item.distance && best.is_transposition == item.transposed &&
                        best.shared_prefix_len == item.prefix,
                    test_name, item.query);
    }
    return true;
}

static bool test_collect_transpositions_only() {
    const char* test_name = "collect_transpositions_only";
    const bool original_setting = is_completion_case_sensitive();
    set_completion_case_sensitive(false);
    const std::vector<std::string> candidates{"Git", "gti", "got", "grit", "unrelated"};
    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> transpositions;
    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> all;
    std::vector<std::string> inspected;
    completion_spell::collect_spell_correction_candidates(
        candidates, [](const std::string& value) { return value; },
        [&](const std::string& candidate) {
            inspected.push_back(candidate);
            return true;
        },
        "gti", transpositions, true);
    completion_spell::collect_spell_correction_candidates(
        candidates, [](const std::string& value) { return value; }, {}, "gti", all);
    set_completion_case_sensitive(original_setting);
    EXPECT_TRUE(inspected == std::vector<std::string>{"Git"}, test_name,
                "only adjacent transpositions should reach the candidate filter");
    EXPECT_TRUE(transpositions.size() == 1 && transpositions.count("Git") == 1, test_name,
                "exact matches and ordinary edits are excluded from the first pass");
    const auto& match = transpositions.at("Git");
    EXPECT_TRUE(match.is_transposition && match.distance == 1 && match.shared_prefix_len == 1,
                test_name, "normalized transpositions retain their ranking");
    EXPECT_TRUE(std::all_of(all.begin(), all.end(),
                            [&transpositions](const auto& entry) {
                                return (transpositions.count(entry.first) != 0) ==
                                       entry.second.is_transposition;
                            }),
                test_name, "the first pass agrees with filtering the full candidate set");
    return true;
}

// Each PATH lookup that the spell filter makes for an executable adds a `hash` entry.
// The entry count therefore shows how many names the filter checked.
static bool test_spell_checks_only_shown_path_names() {
    const char* test_name = "spell_checks_only_shown_path_names";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "spell-shown-path-names";
    fs::create_directories(root);
    const auto add_file = [&root](const std::string& name, fs::perms perms) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, perms);
    };
    // "qspellq" and "qspellz" are one edit from "qspellx". Each "qspellNN" is two edits.
    // "qspellz" ranks in the shown range but is not executable.
    add_file("qspellq", fs::perms::owner_all);
    add_file("qspellz", fs::perms::owner_read | fs::perms::owner_write);
    std::vector<std::string> spaced;
    for (int i = 0; i < 30; ++i) {
        const std::string name = std::string("qspell") + (i < 10 ? "0" : "") + std::to_string(i);
        add_file(name, fs::perms::owner_all);
        spaced.push_back(name);
    }
    const ScopedEnvironmentValue path("PATH", root.string());
    cjsh_filesystem::reset_path_hash();
    const bool original_spell_setting = is_completion_spell_correction_enabled();
    set_completion_spell_correction_enabled(true);

    const auto spell_results = [] {
        std::vector<std::string> results;
        ic_env_t* env = ic_get_env();
        for (ssize_t i = 0; i < completions_count(env->completions); ++i) {
            if (std::strcmp(completions_get_source(env->completions, i), "spell") == 0) {
                results.emplace_back(completions_get_replacement(env->completions, i));
            }
        }
        return results;
    };

    const bool ok = [&] {
        (void)run_completion_generation("qspellx", &cjsh_default_completer, 256);
        const auto menu = spell_results();
        const size_t menu_lookups = cjsh_filesystem::get_path_hash_entries().size();
        std::vector<std::string> expected_menu{"qspellq"};
        expected_menu.insert(expected_menu.end(), spaced.begin(), spaced.begin() + 9);
        EXPECT_TRUE(menu == expected_menu, test_name,
                    "the menu should show the ten best executable matches in rank order");
        EXPECT_TRUE(menu_lookups <= 10, test_name,
                    "the menu should check only the PATH names it can show");

        cjsh_filesystem::reset_path_hash();
        (void)run_hint_generation("qspellx");
        EXPECT_TRUE(spell_results() == std::vector<std::string>({"qspellq", "qspell00"}), test_name,
                    "the hint should show the two best executable matches");
        EXPECT_TRUE(cjsh_filesystem::get_path_hash_entries().size() <= 2, test_name,
                    "the hint should check only the PATH names it can show");

        cjsh_filesystem::reset_path_hash();
        const auto suggestions = suggestion_utils::generate_command_suggestions("qspellx");
        EXPECT_TRUE(suggestions == std::vector<std::string>({"Did you mean 'qspellq'?"}), test_name,
                    "Enter should suggest only the executable one-edit match");
        EXPECT_TRUE(cjsh_filesystem::get_path_hash_entries().size() <= 1, test_name,
                    "Enter should check only the PATH names it can suggest");
        return true;
    }();
    set_completion_spell_correction_enabled(original_spell_setting);
    clear_generated_completions();
    fs::remove_all(root);
    return ok;
}

static bool test_spell_keeps_shell_name_with_nonexecutable_path_file() {
    const char* test_name = "spell_keeps_shell_name_with_nonexecutable_path_file";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "spell-shell-name-path-file";
    fs::create_directories(root);
    std::ofstream(root / "echo") << "#!/bin/sh\nexit 0\n";
    fs::permissions(root / "echo", fs::perms::owner_read | fs::perms::owner_write);
    const ScopedEnvironmentValue path("PATH", root.string());
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const bool original_spell_setting = is_completion_spell_correction_enabled();
    set_completion_spell_correction_enabled(true);
    (void)run_completion_generation("ecxo", &cjsh_default_completer, 256);
    const bool has_echo = generated_completion_source_for_replacement("echo") == "spell";
    set_completion_spell_correction_enabled(original_spell_setting);
    clear_generated_completions();
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    fs::remove_all(root);
    EXPECT_TRUE(has_echo, test_name,
                "a nonexecutable PATH file must not hide the builtin with the same name");
    return true;
}

static bool test_completion_tracker_deduplication() {
    const char* test_name = "completion_tracker_deduplication";
    g_completion_actions = {
        {"d", 1, 0, "test"},
        {"bd", 2, 0, "test"},
    };
    ssize_t count = run_completion_generation("abc", &completion_action_completer, 64);
    g_completion_actions.clear();

    EXPECT_TRUE(count == 1, test_name, "duplicate final result should only be added once");
    return true;
}

static bool test_completion_tracker_trims_trailing_spaces() {
    const char* test_name = "completion_tracker_trims_trailing_spaces";
    g_completion_actions = {
        {"arg ", 0, 0, "test"},
        {"arg", 0, 0, "test"},
    };
    ssize_t count = run_completion_generation("cmd ", &completion_action_completer, 64);
    g_completion_actions.clear();

    EXPECT_TRUE(count == 1, test_name, "canonicalized results should ignore trailing spaces");
    return true;
}

static bool test_completion_tracker_max_results() {
    const char* test_name = "completion_tracker_max_results";
    std::string error;
    EXPECT_FALSE(completion_tracker::set_completion_max_results(0, &error), test_name,
                 "setting max results below minimum should fail");
    EXPECT_TRUE(!error.empty(), test_name, "error message should be populated");

    long default_max = completion_tracker::get_completion_default_max_results();
    long min_allowed = completion_tracker::get_completion_min_allowed_results();
    EXPECT_TRUE(completion_tracker::set_completion_max_results(min_allowed, nullptr), test_name,
                "setting minimum max results should succeed");
    EXPECT_TRUE(completion_tracker::get_completion_max_results() == min_allowed, test_name,
                "configured max results should match requested value");

    g_completion_actions = {
        {"one", 0, 0, "test"},
        {"two", 0, 0, "test"},
        {"three", 0, 0, "test"},
    };
    ssize_t count = run_completion_generation("", &completion_action_completer, 64);
    g_completion_actions.clear();

    EXPECT_TRUE(count == min_allowed, test_name, "completion count should honor max results cap");

    (void)completion_tracker::set_completion_max_results(default_max, nullptr);
    return true;
}

static bool test_completion_tracker_delete_before_bounds() {
    const char* test_name = "completion_tracker_delete_before_bounds";
    completion_tracker::CompletionTracker tracker(nullptr, "abc");

    if (!expect_streq(tracker.calculate_final_result("z", 2), "az", test_name,
                      "delete_before within bounds should trim from prefix")) {
        return false;
    }
    if (!expect_streq(tracker.calculate_final_result("z", 5), "abcz", test_name,
                      "delete_before beyond prefix length should leave prefix unchanged")) {
        return false;
    }
    if (!expect_streq(tracker.calculate_final_result("z", -1), "abcz", test_name,
                      "negative delete_before should leave prefix unchanged")) {
        return false;
    }

    (void)tracker.added_completions.insert("abcz");
    EXPECT_TRUE(tracker.would_create_duplicate("z", 5), test_name,
                "out-of-range delete_before should still deduplicate canonical result");
    return true;
}

static bool test_completion_apply_consumes_quoted_suffix() {
    const char* test_name = "completion_apply_consumes_quoted_suffix";
    const char* input = "tectonic \"reversi_rl_agent_paper.tex\"";
    ssize_t cursor = static_cast<ssize_t>(std::strlen("tectonic \"re"));
    CompletionAction action = {"\"reversi_rl_agent_paper.tex\"", 3, 0, "test"};
    std::string result;
    ssize_t new_pos = -1;

    EXPECT_TRUE(apply_single_generated_completion(input, cursor, action, result, new_pos),
                test_name, "completion should apply successfully");
    if (!expect_streq(result, input, test_name,
                      "completion should not duplicate the filename suffix after the cursor")) {
        return false;
    }
    EXPECT_TRUE(new_pos == static_cast<ssize_t>(std::strlen(input)), test_name,
                "cursor should move past the completed filename");
    return true;
}

static bool test_completion_apply_moves_over_existing_suffix() {
    const char* test_name = "completion_apply_moves_over_existing_suffix";
    const char* input = "cmd foobar";
    ssize_t cursor = static_cast<ssize_t>(std::strlen("cmd foo"));
    CompletionAction action = {"foobar", 3, 0, "test"};
    std::string result;
    ssize_t new_pos = -1;

    EXPECT_TRUE(apply_single_generated_completion(input, cursor, action, result, new_pos),
                test_name, "completion should apply successfully");
    if (!expect_streq(result, input, test_name,
                      "accepting an existing completion should not change the buffer text")) {
        return false;
    }
    EXPECT_TRUE(new_pos == static_cast<ssize_t>(std::strlen(input)), test_name,
                "cursor should advance over the suffix that was already present");
    return true;
}

static bool test_completion_hint_suppresses_existing_multiline_suffix() {
    const char* test_name = "completion_hint_suppresses_existing_multiline_suffix";
    std::string first_line = "tectonic \"reversi_rl_agent_paper.tex\"";
    std::string second_line =
        "pdftotext \"reversi_rl_agent_paper.pdf\" \"reversi_rl_agent_paper_plain.txt\"";
    std::string input = first_line + "\n" + second_line;

    g_completion_actions = {
        {input, static_cast<long>(first_line.length()), 0, "history"},
    };
    ssize_t count = run_completion_generation_at(
        input.c_str(), static_cast<ssize_t>(first_line.length()), &completion_action_completer, 64);
    g_completion_actions.clear();

    EXPECT_TRUE(count == 1, test_name, "expected one generated completion");

    ic_env_t* env = ic_get_env();
    EXPECT_TRUE(env != nullptr && env->completions != nullptr, test_name,
                "completion environment should be available");
    const char* help = nullptr;
    const char* hint = completions_get_hint(env->completions, 0, &help);
    completions_clear(env->completions);

    EXPECT_TRUE(hint == nullptr, test_name,
                "inline hint should not duplicate multiline text that already follows cursor");
    return true;
}

static bool test_completion_apply_consumes_existing_multiline_suffix() {
    const char* test_name = "completion_apply_consumes_existing_multiline_suffix";
    std::string first_line = "tectonic \"reversi_rl_agent_paper.tex\"";
    std::string second_line =
        "pdftotext \"reversi_rl_agent_paper.pdf\" \"reversi_rl_agent_paper_plain.txt\"";
    std::string input = first_line + "\n" + second_line;
    CompletionAction action = {input, static_cast<long>(first_line.length()), 0, "history"};
    std::string result;
    ssize_t new_pos = -1;

    EXPECT_TRUE(
        apply_single_generated_completion(input.c_str(), static_cast<ssize_t>(first_line.length()),
                                          action, result, new_pos),
        test_name, "completion should apply successfully");
    if (!expect_streq(result, input, test_name,
                      "completion should not duplicate an existing following line")) {
        return false;
    }
    EXPECT_TRUE(new_pos == static_cast<ssize_t>(input.length()), test_name,
                "cursor should move past the existing multiline suffix");
    return true;
}

static bool has_entry(const builtin_completions::CommandDoc* doc, const std::string& text,
                      builtin_completions::EntryKind kind) {
    if (doc == nullptr) {
        return false;
    }
    return std::any_of(doc->entries.begin(), doc->entries.end(),
                       [&](const auto& entry) { return entry.text == text && entry.kind == kind; });
}

static const completion_specs::CompletionEntry* find_spec_entry(
    const std::vector<completion_specs::CompletionEntry>& entries, const std::string& text,
    completion_specs::EntryKind kind) {
    for (const auto& entry : entries) {
        if (entry.kind == kind && completion_specs::entry_matches_token(entry, text)) {
            return &entry;
        }
    }
    return nullptr;
}

static bool test_completion_spec_round_trip() {
    const char* test_name = "completion_spec_round_trip";
    using namespace completion_specs;

    CompletionEntry output{"--output", "Write a result, preserving 100% and\ttabs",
                           EntryKind::Option};
    output.aliases = {"-o"};
    output.value.requirement = ValueRequirement::Required;
    output.value.type = ValueType::File;
    output.value.separator = ValueSeparator::Either;
    output.value.name = "FILE";
    output.value.dynamic_provider = "project-files";
    output.conflicts = {"--stdout"};
    output.dependencies = {"--format"};
    output.repeatable = true;
    output.deprecated = true;

    CompletionEntry nested_option{"--mode", "Select mode", EntryKind::Option};
    nested_option.value.requirement = ValueRequirement::Optional;
    nested_option.value.type = ValueType::Enum;
    nested_option.value.separator = ValueSeparator::Equals;
    nested_option.value.name = "MODE";
    nested_option.value.choices = {"fast", "safe,checked"};

    CompletionEntry remote{"remote", "Manage remotes", EntryKind::Subcommand};
    remote.aliases = {"rem"};
    remote.children.push_back(nested_option);

    CompletionEntry positional{"TARGET", "Destination", EntryKind::Positional};
    positional.value.requirement = ValueRequirement::Required;
    positional.value.type = ValueType::Branch;
    positional.positional_index = 2;
    positional.variadic = true;

    CommandDoc doc;
    doc.summary = "A rich completion spec";
    doc.summary_present = true;
    doc.executable_path = "/usr/bin/example";
    doc.entries = {output, remote, positional};

    std::string serialized = serialize_command_doc("example", doc);
    EXPECT_TRUE(serialized.find("format: 3") != std::string::npos, test_name,
                "serialized spec should declare format version 3");
    auto parsed = parse_command_doc("example", serialized);
    EXPECT_TRUE(parsed.has_value(), test_name, "serialized spec should parse");
    EXPECT_TRUE(parsed->summary == doc.summary, test_name, "summary should round trip");
    EXPECT_TRUE(parsed->executable_path == doc.executable_path, test_name,
                "executable path should round trip");

    const auto* parsed_output = find_spec_entry(parsed->entries, "-o", EntryKind::Option);
    EXPECT_TRUE(parsed_output != nullptr, test_name, "option alias should round trip");
    EXPECT_TRUE(parsed_output->text == "--output", test_name, "canonical option should round trip");
    EXPECT_TRUE(parsed_output->value.requirement == ValueRequirement::Required, test_name,
                "required value should round trip");
    EXPECT_TRUE(parsed_output->value.type == ValueType::File, test_name,
                "file value type should round trip");
    EXPECT_TRUE(parsed_output->value.separator == ValueSeparator::Either, test_name,
                "value separator should round trip");
    EXPECT_TRUE(parsed_output->conflicts == output.conflicts, test_name,
                "conflicts should round trip");
    EXPECT_TRUE(parsed_output->dependencies == output.dependencies, test_name,
                "dependencies should round trip");
    EXPECT_TRUE(parsed_output->repeatable && parsed_output->deprecated, test_name,
                "repeatability and deprecation should round trip");

    const auto* parsed_remote = find_spec_entry(parsed->entries, "rem", EntryKind::Subcommand);
    EXPECT_TRUE(parsed_remote != nullptr && parsed_remote->children.size() == 1, test_name,
                "nested command tree should round trip");
    EXPECT_TRUE(parsed_remote->children[0].value.choices.size() == 2, test_name,
                "nested enum choices should round trip");
    EXPECT_TRUE(parsed_remote->children[0].value.choices[1] == "safe,checked", test_name,
                "commas in enum choices should round trip");

    const auto* parsed_positional =
        find_spec_entry(parsed->entries, "TARGET", EntryKind::Positional);
    EXPECT_TRUE(parsed_positional != nullptr && parsed_positional->positional_index == 2 &&
                    parsed_positional->variadic,
                test_name, "positional metadata should round trip");
    return true;
}

static bool test_completion_spec_rejects_old_formats() {
    const char* test_name = "completion_spec_rejects_old_formats";
    const std::string header = "generated by cjsh from man page for legacy\n";
    EXPECT_FALSE(completion_specs::parse_command_doc(
                     "legacy", header + "summary: old\nO\t--force\tForce work\n")
                     .has_value(),
                 test_name, "a version 1 cache must read as missing");
    EXPECT_FALSE(
        completion_specs::parse_command_doc(
            "legacy", header + "format: 2\nsummary: old\n"
                               "E\tO\t\t--force\t\t\tnone\tnone\t\t\t\t\t0\t0\t\t0\t0\tspace\n")
            .has_value(),
        test_name, "a version 2 cache must read as missing");
    return true;
}

static bool test_old_cache_is_regenerated() {
    const char* test_name = "old_cache_is_regenerated";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "old-cache";
    fs::create_directories(root);
    std::ofstream(root / "oldcache-fixture") << "#!/bin/sh\nexit 0\n";
    std::ofstream(root / "man-fixture")
        << "#!/bin/sh\nprintf 'NAME\\n    oldcache-fixture - fresh summary\\n'\n";
    fs::permissions(root / "oldcache-fixture", fs::perms::owner_all);
    fs::permissions(root / "man-fixture", fs::perms::owner_all);
    const ScopedEnvironmentValue path("PATH", root.string());
    const ScopedEnvironmentValue man_path("CJSH_MAN_PATH", (root / "man-fixture").string());
    const auto& cache_dir = cjsh_filesystem::g_cjsh_generated_completions_path();
    fs::create_directories(cache_dir);
    const fs::path cache = cache_dir / "oldcache-fixture.txt";
    std::ofstream(cache) << "generated by cjsh from man page for oldcache-fixture\n"
                            "format: 2\nsummary: stale summary\n";

    EXPECT_TRUE(get_command_summary("oldcache-fixture", false).empty(), test_name,
                "a passive lookup must not show an old cache");
    EXPECT_TRUE(get_command_summary("oldcache-fixture", true) == "fresh summary", test_name,
                "a fetch must regenerate an old cache");
    const auto contents = cjsh_filesystem::read_file_content(cache.string(), true);
    EXPECT_TRUE(contents.is_ok() && contents.value().find("format: 3") != std::string::npos &&
                    contents.value().find("stale summary") == std::string::npos,
                test_name, "the regenerated cache must replace the old file");
    return true;
}

static bool test_cached_completion_value_types() {
    const char* test_name = "cached_completion_value_types";
    using namespace completion_specs;
    struct ValueCase {
        ValueType type;
        const char* cache_name;
        const char* provider;
    };
    const ValueCase cases[] = {
        {ValueType::None, "none", ""},           {ValueType::Text, "text", ""},
        {ValueType::File, "file", "file"},       {ValueType::Directory, "directory", "directory"},
        {ValueType::Enum, "enum", ""},           {ValueType::Command, "command", "command"},
        {ValueType::Branch, "branch", "branch"}, {ValueType::Process, "process", "process"},
        {ValueType::Custom, "custom", ""},
    };
    for (const auto& [type, cache_name, provider] : cases) {
        CommandDoc doc;
        CompletionEntry entry{"--value", "Choose a value", EntryKind::Option};
        entry.value.type = type;
        entry.value.requirement = ValueRequirement::Required;
        doc.entries.push_back(entry);
        const auto cache = serialize_command_doc("sample", doc);
        EXPECT_TRUE(
            cache.find(std::string("\trequired\t") + cache_name + "\t") != std::string::npos,
            test_name, cache_name);
        const auto parsed = parse_command_doc("sample", cache);
        EXPECT_TRUE(parsed && parsed->entries.size() == 1, test_name, cache_name);
        const auto cached_type = parsed->entries.front().value.type;
        EXPECT_TRUE(cached_type == type && default_provider_for_value_type(cached_type) == provider,
                    test_name, cache_name);
    }
    return true;
}

static bool test_completion_spec_rejects_invalid_cache_fields() {
    const char* test_name = "completion_spec_rejects_invalid_cache_fields";
    using namespace completion_specs;
    const std::string header = "generated by cjsh from man page for example\n";
    for (const char* suffix :
         {"", "format: 4\n", "format: 0\n", "format: two\n", "format: 3\nsummary: partial%2\n",
          "format: 3\npath: /invalid%GG\n",
          "format: 3\nE\tO\t\t--bad%G2\t\t\tnone\tnone\t\t\t\t\t0\t0\t\t0\t0\tspace\n"}) {
        EXPECT_FALSE(parse_command_doc("example", header + suffix).has_value(), test_name, suffix);
    }
    EXPECT_FALSE(parse_command_doc("unrelated", header).has_value(), test_name,
                 "the cache must identify the requested command");
    const auto parsed = parse_command_doc(
        "example",
        header +
            "format: 3\n\nsummary: 100%25%09ready%0a\n"
            "E\tO\tremoved\t--orphan\t\t\tnone\tnone\t\t\t\t\t0\t0\t\t0\t0\tspace\n"
            "E\tO\t\t--keep\tKeep this option\t\tnone\tnone\t\t\t\t\t0\t0\t\t0\t0\tspace\n");
    EXPECT_TRUE(parsed && parsed->summary == "100%\tready\n" && parsed->entries.size() == 1 &&
                    parsed->entries.front().text == "--keep",
                test_name, "decode escaped fields and skip entries with a missing parent");
    return true;
}

static bool test_man_page_value_metadata() {
    const char* test_name = "man_page_value_metadata";
    const std::string man_text =
        "NAME\n"
        "    sample - exercise rich completion parsing\n\n"
        "OPTIONS\n"
        "    -o FILE, --output=FILE  Write output to FILE\n"
        "    --color[=WHEN]          Control color output\n"
        "    --mode={fast,safe}      Select execution mode\n";

    auto doc = parse_man_page_completion_spec("sample", man_text);
    const auto* output = find_spec_entry(doc.entries, "-o", completion_specs::EntryKind::Option);
    EXPECT_TRUE(output != nullptr && output->text == "--output", test_name,
                "short and long options should be represented as aliases");
    EXPECT_TRUE(output->value.requirement == completion_specs::ValueRequirement::Required,
                test_name, "FILE should be preserved as a required value");
    EXPECT_TRUE(output->value.type == completion_specs::ValueType::File, test_name,
                "FILE should infer the file value type");
    EXPECT_TRUE(output->value.name == "FILE", test_name, "FILE metavar should be retained");
    EXPECT_TRUE(output->value.separator == completion_specs::ValueSeparator::Either, test_name,
                "mixed short/long value syntax should accept spaces or equals");

    const auto* color =
        find_spec_entry(doc.entries, "--color", completion_specs::EntryKind::Option);
    EXPECT_TRUE(color != nullptr &&
                    color->value.requirement == completion_specs::ValueRequirement::Optional &&
                    color->value.separator == completion_specs::ValueSeparator::Equals,
                test_name, "optional equals value should be retained");

    const auto* mode = find_spec_entry(doc.entries, "--mode", completion_specs::EntryKind::Option);
    EXPECT_TRUE(mode != nullptr && mode->value.type == completion_specs::ValueType::Enum, test_name,
                "choice lists should infer enum values");
    EXPECT_TRUE(mode->value.choices == std::vector<std::string>({"fast", "safe"}), test_name,
                "enum choices should be retained");
    return true;
}

static bool test_man_page_wrapped_option_text() {
    const char* test_name = "man_page_wrapped_option_text";
    using namespace completion_specs;
    // The layout of git-commit(1): headings at column 5, descriptions at a tab.
    const auto doc =
        parse_man_page_completion_spec("sample",
                                       "OPTIONS\n"
                                       "     -a, --all\n"
                                       "\t Stage all files. The --amend option can follow, or\n"
                                       "\t --dry-run option on the command line.\n"
                                       "\n"
                                       "\t A second paragraph names\n"
                                       "\t --allow-empty-message is specified.\n"
                                       "\n"
                                       "     -C <commit>, --reuse-message=<commit>\n"
                                       "\t Reuse a message.\n"
                                       "\n"
                                       "     -DF\n"
                                       "\t Archive differences.\n"
                                       "\n"
                                       "     --allow-empty-message\n"
                                       "\t Allow an empty message.\n");

    const auto* all = find_spec_entry(doc.entries, "-a", EntryKind::Option);
    EXPECT_TRUE(all != nullptr && all->text == "--all" &&
                    all->description ==
                        "Stage all files. The --amend option can follow, or --dry-run option "
                        "on the command line.",
                test_name, "a wrapped line that starts with '-' continues the description");
    EXPECT_TRUE(find_spec_entry(doc.entries, "--dry-run", EntryKind::Option) == nullptr, test_name,
                "a wrapped line must not become an option");
    const auto* reuse = find_spec_entry(doc.entries, "-C", EntryKind::Option);
    EXPECT_TRUE(reuse != nullptr && reuse->text == "--reuse-message" &&
                    reuse->description == "Reuse a message.",
                test_name, "a value placeholder must not split the option names");
    EXPECT_TRUE(find_spec_entry(doc.entries, "-DF", EntryKind::Option) != nullptr, test_name,
                "an all-caps option is not a section heading");
    const auto* empty = find_spec_entry(doc.entries, "--allow-empty-message", EntryKind::Option);
    EXPECT_TRUE(empty != nullptr && empty->description == "Allow an empty message.", test_name,
                "a later paragraph must not take the option name first");
    return true;
}

static bool test_man_page_hyphen_wraps_and_compound_value_delimiters() {
    const char* test_name = "man_page_hyphen_wraps_and_compound_value_delimiters";
    using namespace completion_specs;
    const auto doc = parse_man_page_completion_spec(
        "sample",
        "OPTIONS\n"
        "     -s, --short\n"
        "         Give the output in the short-format. See git-\n"
        "         status(1) for details.\n"
        "\n"
        "     --full-index\n"
        "         Show the full pre-\n"
        "         and post-image blob names and read-\n"
        "         or write-only state.\n"
        "\n"
        "     -c <name>=<value>\n"
        "         Pass a configuration parameter to the command.\n"
        "\n"
        "     --config-env=<name>=<envvar>\n"
        "         Read a configuration value from an environment variable.\n"
        "\n"
        "     -B[<n>][/<m>], --break-rewrites[=[<n>][/<m>]]\n"
        "         Break complete rewrite changes into pairs.\n"
        "\n"
        "     -C <commit>, --reuse-message=<commit>\n"
        "         Reuse a message.\n");

    const auto* short_opt = find_spec_entry(doc.entries, "--short", EntryKind::Option);
    EXPECT_TRUE(short_opt != nullptr &&
                    short_opt->description ==
                        "Give the output in the short-format. See git-status(1) for details.",
                test_name, "hyphen-wrapped command names should rejoin without an inserted space");

    const auto* full_index = find_spec_entry(doc.entries, "--full-index", EntryKind::Option);
    EXPECT_TRUE(full_index != nullptr &&
                    full_index->description ==
                        "Show the full pre- and post-image blob names and read- or write-only "
                        "state.",
                test_name, "suspended hyphens before conjunctions should keep their space");

    const auto* cfg = find_spec_entry(doc.entries, "-c", EntryKind::Option);
    EXPECT_TRUE(cfg != nullptr && cfg->value.name == "<name>=<value>", test_name,
                "compound angle-bracket placeholders should not lose outer delimiters");

    const auto* cfg_env = find_spec_entry(doc.entries, "--config-env", EntryKind::Option);
    EXPECT_TRUE(cfg_env != nullptr && cfg_env->value.name == "<name>=<envvar>", test_name,
                "equals-separated compound placeholders should remain balanced");

    const auto* rewrites = find_spec_entry(doc.entries, "--break-rewrites", EntryKind::Option);
    EXPECT_TRUE(rewrites != nullptr && rewrites->value.name == "[<n>][/<m>]", test_name,
                "adjacent bracketed placeholders should remain balanced");

    const auto* reuse = find_spec_entry(doc.entries, "--reuse-message", EntryKind::Option);
    EXPECT_TRUE(reuse != nullptr && reuse->value.name == "commit", test_name,
                "single wrapped angle-bracket placeholder should still strip its outer brackets");
    return true;
}

static bool test_man_page_option_and_command_layouts() {
    const char* test_name = "man_page_option_and_command_layouts";
    using namespace completion_specs;
    const auto doc =
        parse_man_page_completion_spec("sample",
                                       "NAME\n\n"
                                       "    sample--inspect local\n"
                                       "        projects\n"
                                       "OPTIONS\n"
                                       "    -d, --directory <DIRECTORY>\tRead a project\n"
                                       "        from this directory.\n"
                                       "    --run COMMAND  Run a command\n"
                                       "    --branch BRANCH  Select a branch\n"
                                       "    --pid PID  Select a process\n"
                                       "    -q, --quiet, --silent.  Suppress messages\n"
                                       "    --quiet  Suppress messages\n"
                                       "    --flag\n"
                                       "COMMANDS\n"
                                       "    sample Open\tOpen a project\n"
                                       "    * close  Close the project\n"
                                       "    show::Show project details\n"
                                       "    fetch - Fetch a project\n"
                                       "    sample-list(1a) List projects\n"
                                       "    prune\n"
                                       "    search Find a project\n"
                                       "        (The search includes hidden projects.)\n");

    EXPECT_TRUE(doc.summary == "inspect local projects", test_name,
                "the NAME section should supply the summary");
    const auto* directory = find_spec_entry(doc.entries, "-d", EntryKind::Option);
    EXPECT_TRUE(directory != nullptr && directory->text == "--directory" &&
                    directory->value.name == "DIRECTORY" &&
                    directory->description == "Read a project from this directory.",
                test_name,
                "the directory option should retain its alias, metavar, and description");
    const std::pair<const char*, ValueType> typed_options[] = {
        {"--directory", ValueType::Directory},
        {"--run", ValueType::Command},
        {"--branch", ValueType::Branch},
        {"--pid", ValueType::Process},
    };
    for (const auto& [name, type] : typed_options) {
        const auto* entry = find_spec_entry(doc.entries, name, EntryKind::Option);
        EXPECT_TRUE(entry != nullptr && entry->value.type == type, test_name, name);
    }
    const auto* flag = find_spec_entry(doc.entries, "--flag", EntryKind::Option);
    EXPECT_TRUE(flag != nullptr && flag->description.empty(), test_name,
                "an option without a description should have an empty description");
    const auto* quiet = find_spec_entry(doc.entries, "--quiet", EntryKind::Option);
    EXPECT_TRUE(quiet && quiet->text == "--silent" && quiet->aliases.size() == 2 &&
                    quiet == find_spec_entry(doc.entries, "-q", EntryKind::Option),
                test_name, "all three option names should select the same entry");
    EXPECT_TRUE(doc.entries.size() == 13, test_name, "a repeated option should appear once");

    const std::pair<const char*, const char*> commands[] = {
        {"open", "Open a project"},
        {"close", "Close the project"},
        {"show", "Show project details"},
        {"fetch", "Fetch a project"},
        {"list", "List projects"},
        {"prune", ""},
        {"search", "Find a project (The search includes hidden projects.)"},
    };
    return std::all_of(std::begin(commands), std::end(commands), [&](const auto& command) {
        const auto& [name, description] = command;
        const auto* entry = find_spec_entry(doc.entries, name, EntryKind::Subcommand);
        EXPECT_TRUE(entry != nullptr && entry->description == description, test_name, name);
        return true;
    });
}

// Prose in a rendered man page must not become an entry or a description fragment.
static bool test_man_page_prose_is_not_an_entry() {
    const char* test_name = "man_page_prose_is_not_an_entry";
    using namespace completion_specs;
    const auto doc = parse_man_page_completion_spec(
        "sample",
        "NAME\n"
        "     sample - exercise prose detection\n\n"
        "COMMANDS\n"
        "   Main commands\n"
        "     sample-add(1)\n"
        "         Add files to the index.\n\n"
        "   Low-level commands\n"
        "     The low-level commands are stable, and they are also\n"
        "     sufficient to support other front ends. Developers can use\n"
        "     sample-read-tree(1).\n\n"
        "     sample-read-tree(1)\n"
        "         Read a tree into the index.\n\n"
        "     o   sample-revert(1) makes a new commit that reverts a change.\n\n"
        "     \u2022   sample-restore(1) changes files in the working tree.\n\n"
        "     push [-p | --patch] [-q |\n"
        "     --quiet] [<message>]\n"
        "         Save local changes.\n\n"
        "         A second paragraph that starts with\n"
        "         --quiet is not part of the summary.\n\n"
        "RESPONSES TO COMMANDS\n"
        "     Connect the programs through a pipe:\n\n"
        "         mkfifo output-pipe\n");
    std::vector<std::string> names;
    names.reserve(doc.entries.size());
    for (const auto& entry : doc.entries) {
        names.push_back(entry.text);
    }
    EXPECT_TRUE(names == std::vector<std::string>({"add", "read-tree", "push"}), test_name,
                "only the listed commands should become subcommands");
    const auto* read_tree = find_spec_entry(doc.entries, "read-tree", EntryKind::Subcommand);
    EXPECT_TRUE(read_tree && read_tree->description == "Read a tree into the index.", test_name,
                "a reference in prose should not supply the description");
    const auto* push = find_spec_entry(doc.entries, "push", EntryKind::Subcommand);
    EXPECT_TRUE(push && push->description == "Save local changes.", test_name,
                "a wrapped synopsis should not become the description");
    return true;
}

// The layout of git(1): a paragraph names commands, and the command list comes later.
static bool test_man_page_prose_mention_keeps_real_entry() {
    const char* test_name = "man_page_prose_mention_keeps_real_entry";
    using namespace completion_specs;
    const auto doc = parse_man_page_completion_spec(
        "sample",
        "LOW-LEVEL COMMANDS (PLUMBING)\n"
        "     Although sample includes its own porcelain layer, its low-level commands are\n"
        "     sufficient to support development of alternative porcelains. Developers\n"
        "     of such porcelains might start by reading about sample-update-index(1) and\n"
        "     sample-read-tree(1).\n\n"
        "     sample-read-tree(1)\n"
        "         Read a tree into the index.\n\n"
        "     sample-update-index(1)\n"
        "         Register file contents in the index.\n\n"
        "     sample-add(1).\n\n"
        "     sample-add(1)\n"
        "         Add files to the index.\n\n"
        "     sample-rm(1)\n"
        "         Remove files from the index.\n\n"
        "     sample-rm(1) --\n");
    std::vector<std::string> names;
    names.reserve(doc.entries.size());
    for (const auto& entry : doc.entries) {
        names.push_back(entry.text);
    }
    EXPECT_TRUE(names == std::vector<std::string>({"read-tree", "update-index", "add", "rm"}),
                test_name, "a reference in prose should not become a subcommand first");
    const auto* read_tree = find_spec_entry(doc.entries, "read-tree", EntryKind::Subcommand);
    EXPECT_TRUE(read_tree && read_tree->description == "Read a tree into the index.", test_name,
                "a reference that ends a paragraph should not supply the description");
    const auto* update_index = find_spec_entry(doc.entries, "update-index", EntryKind::Subcommand);
    EXPECT_TRUE(update_index && update_index->description == "Register file contents in the index.",
                test_name, "a reference inside a paragraph should not supply the description");
    const auto* add = find_spec_entry(doc.entries, "add", EntryKind::Subcommand);
    EXPECT_TRUE(add && add->description == "Add files to the index.", test_name,
                "a real description should replace one with no letters or digits");
    const auto* rm = find_spec_entry(doc.entries, "rm", EntryKind::Subcommand);
    EXPECT_TRUE(rm && rm->description == "Remove files from the index.", test_name,
                "a description with no letters or digits should not replace a real one");
    return true;
}

// Descriptions start at the entry's own description, in mandoc and groff layouts.
static bool test_man_page_option_descriptions() {
    const char* test_name = "man_page_option_descriptions";
    using namespace completion_specs;
    const auto doc = parse_man_page_completion_spec(
        "sample",
        "NAME\n"
        "     sample - exercise option descriptions\n\n"
        "DESCRIPTION\n"
        "     Name the files to use (without\n"
        "         --interactive or --patch switch), in which case the\n"
        "         index is ignored.\n\n"
        "     -   A list item that is not an option.\n\n"
        "     ---o---A\n\n"
        "     --exclude-dir pattern\n"
        "             Skip matching directories.  Note that --exclude-dir and\n"
        "             --include-dir patterns are used in order.  If a\n"
        "             name matches more than one, the last one wins.\n\n"
        "     --include-dir pattern\n"
        "             Search only matching directories.\n\n"
        "     --label\n"
        "             Label to use for standard input.\n\n"
        "     -A      Include entries that start with a dot,\n"
        "             except for . and ...\n\n"
        "OPTIONS\n"
        "     -v, --version\n"
        "         Print the version.\n\n"
        "     -C <path>\n"
        "         Run in <path>. More than one -C option is\n"
        "         relative to the one before it.\n\n"
        "     --allow-empty\n"
        "         Allow an empty commit. The message can be empty when\n"
        "         --allow-empty-message is specified.\n\n"
        "     --allow-empty-message\n"
        "         Allow an empty message.\n\n"
        "     --output-new=<char>, --output-old=<char>,\n"
        "     --output-context=<char>\n"
        "         Set the marker characters.\n");
    // groff, as on Linux, indents tags by 7 and descriptions by 14.
    const auto groff =
        parse_man_page_completion_spec("sample",
                                       "OPTIONS\n"
                                       "       -a, --all\n"
                                       "              do not ignore entries starting with .\n\n"
                                       "       -w COL set output width to COL\n"
                                       "              instead of the terminal width\n");
    EXPECT_TRUE(find_spec_entry(doc.entries, "--interactive", EntryKind::Option) == nullptr &&
                    find_spec_entry(doc.entries, "-", EntryKind::Option) == nullptr &&
                    find_spec_entry(doc.entries, "---o---A", EntryKind::Option) == nullptr,
                test_name, "prose, a bullet, or a diagram should not become an option");
    const struct {
        const std::vector<CompletionEntry>& entries;
        const char* name;
        const char* description;
    } descriptions[] = {
        {doc.entries, "--exclude-dir",
         "Skip matching directories. Note that --exclude-dir and --include-dir patterns are "
         "used in order. If a name matches more than one, the last one wins."},
        {doc.entries, "--include-dir", "Search only matching directories."},
        {doc.entries, "--label", "Label to use for standard input."},
        {doc.entries, "-A", "Include entries that start with a dot, except for . and ..."},
        {doc.entries, "-v", "Print the version."},
        {doc.entries, "-C",
         "Run in <path>. More than one -C option is relative to the one before it."},
        {doc.entries, "--allow-empty-message", "Allow an empty message."},
        {doc.entries, "--output-new", "Set the marker characters."},
        {doc.entries, "--output-context", "Set the marker characters."},
        {groff.entries, "--all", "do not ignore entries starting with ."},
        {groff.entries, "-w", "set output width to COL instead of the terminal width"},
    };
    for (const auto& expected : descriptions) {
        const auto* entry = find_spec_entry(expected.entries, expected.name, EntryKind::Option);
        EXPECT_TRUE(entry != nullptr && entry->description == expected.description, test_name,
                    expected.name);
    }
    const auto* version = find_spec_entry(doc.entries, "--version", EntryKind::Option);
    EXPECT_TRUE(version && version == find_spec_entry(doc.entries, "-v", EntryKind::Option),
                test_name, "\"-v, --version\" should be one entry");
    const auto* width = find_spec_entry(groff.entries, "-w", EntryKind::Option);
    EXPECT_TRUE(width && width->value.name == "COL", test_name,
                "an inline description after one space should not change the value");
    return true;
}

static bool test_man_page_command_references() {
    const char* test_name = "man_page_command_references";
    EXPECT_TRUE(parse_man_page_completion_spec("sample", "NAME\nOPTIONS\n    -a  All files")
                    .summary.empty(),
                test_name, "an empty NAME section should have an empty summary");
    const auto doc = parse_man_page_completion_spec("sample",
                                                    "NAME\n    sample inspect projects\n"
                                                    "COMMANDS\n"
                                                    "    sample-\n"
                                                    "    *\n"
                                                    "    read/File Read a file\n"
                                                    "    mixedCase Read a file\n"
                                                    "    32-bit  compatibility mode\n"
                                                    "    unfinished(1\n"
                                                    "    empty()\n"
                                                    "    prose(see notes)\n"
                                                    "    invalid(1!)\n"
                                                    "    sample-list(1)\n"
                                                    "    sample-show(1p) Show project details\n");
    EXPECT_TRUE(doc.summary == "inspect projects", test_name,
                "the summary should omit the command name");
    EXPECT_TRUE(doc.entries.size() == 2, test_name,
                "only valid manual references should produce subcommands");
    const auto* list =
        find_spec_entry(doc.entries, "list", completion_specs::EntryKind::Subcommand);
    const auto* show =
        find_spec_entry(doc.entries, "show", completion_specs::EntryKind::Subcommand);
    EXPECT_TRUE(list && list->description.empty(), test_name,
                "a bare manual reference should have an empty description");
    EXPECT_TRUE(show && show->description == "Show project details", test_name,
                "a reference with a section suffix should keep its description");
    return true;
}

static bool test_rich_completion_runtime() {
    const char* test_name = "rich_completion_runtime";
    using namespace completion_specs;

    CompletionEntry output{"--output", "Output format", EntryKind::Option};
    output.aliases = {"-o"};
    output.value.requirement = ValueRequirement::Required;
    output.value.type = ValueType::Enum;
    output.value.name = "FORMAT";
    output.value.choices = {"json", "text"};
    output.conflicts = {"--stdout"};

    CompletionEntry stdout_option{"--stdout", "Write to stdout", EntryKind::Option};
    CompletionEntry color{"--color", "Color output", EntryKind::Option};
    color.value.requirement = ValueRequirement::Optional;
    color.value.type = ValueType::Enum;
    color.value.separator = ValueSeparator::Equals;
    color.value.name = "WHEN";
    color.value.choices = {"always", "auto", "never"};
    CompletionEntry compress{"--compress", "Compress output", EntryKind::Option};
    compress.dependencies = {"--output"};
    CompletionEntry old{"--old", "Legacy option", EntryKind::Option};
    old.deprecated = true;

    CompletionEntry branch{"BRANCH", "Git branch", EntryKind::Positional};
    branch.value.requirement = ValueRequirement::Required;
    branch.value.type = ValueType::Branch;
    branch.value.dynamic_provider = "completion-test-branches";
    branch.variadic = true;
    CompletionEntry remote{"remote", "Manage remotes", EntryKind::Subcommand};
    remote.children = {branch};

    CommandDoc doc;
    doc.summary = "Runtime completion test";
    doc.entries = {output, stdout_option, color, compress, old, remote};

    EXPECT_TRUE(register_command_doc("richspec-test", doc), test_name,
                "runtime command spec should register");
    EXPECT_TRUE(
        register_dynamic_completion_provider(
            "completion-test-branches",
            [](const DynamicCompletionRequest& request) {
                if (request.command_path.size() != 2 || request.command_path[1] != "remote") {
                    return std::vector<DynamicCompletionCandidate>{};
                }
                return std::vector<DynamicCompletionCandidate>{{"main", "default branch"},
                                                               {"feature", "topic branch"}};
            }),
        test_name, "dynamic provider should register");

    (void)run_completion_generation("richspec-test --out", &cjsh_default_completer, 256);
    bool has_option = generated_completions_include_replacement("--output ");
    clear_generated_completions();
    EXPECT_TRUE(has_option, test_name, "canonical rich option should complete");

    (void)run_completion_generation("richspec-test --output j", &cjsh_default_completer, 256);
    bool has_enum = generated_completions_include_replacement("json ");
    clear_generated_completions();
    EXPECT_TRUE(has_enum, test_name, "required enum value should complete");

    (void)run_completion_generation("richspec-test --output=j", &cjsh_default_completer, 256);
    bool has_inline_enum = generated_completions_include_replacement("--output=json ");
    clear_generated_completions();
    EXPECT_TRUE(has_inline_enum, test_name, "inline enum value should complete");

    (void)run_completion_generation("richspec-test --col", &cjsh_default_completer, 256);
    bool has_optional_option = generated_completions_include_replacement("--color=");
    clear_generated_completions();
    EXPECT_TRUE(has_optional_option, test_name,
                "optional equals value should retain its separator");

    (void)run_completion_generation("richspec-test --color=a", &cjsh_default_completer, 256);
    bool has_optional_value = generated_completions_include_replacement("--color=always ");
    clear_generated_completions();
    EXPECT_TRUE(has_optional_value, test_name, "optional enum value should complete");

    (void)run_completion_generation("richspec-test --c", &cjsh_default_completer, 256);
    bool dependency_hidden = !generated_completions_include_replacement("--compress ");
    clear_generated_completions();
    EXPECT_TRUE(dependency_hidden, test_name, "unsatisfied dependency should hide an option");

    (void)run_completion_generation("richspec-test --output json --c", &cjsh_default_completer,
                                    256);
    bool dependency_visible = generated_completions_include_replacement("--compress ");
    clear_generated_completions();
    EXPECT_TRUE(dependency_visible, test_name, "satisfied dependency should expose an option");

    (void)run_completion_generation("richspec-test --stdout --o", &cjsh_default_completer, 256);
    bool conflict_hidden = !generated_completions_include_replacement("--output ");
    clear_generated_completions();
    EXPECT_TRUE(conflict_hidden, test_name, "conflicting option should be hidden");

    (void)run_completion_generation("richspec-test --output json --s", &cjsh_default_completer,
                                    256);
    bool reverse_conflict_hidden = !generated_completions_include_replacement("--stdout ");
    clear_generated_completions();
    EXPECT_TRUE(reverse_conflict_hidden, test_name,
                "a declared conflict should be enforced in both directions");

    (void)run_completion_generation("richspec-test --stdout --s", &cjsh_default_completer, 256);
    bool repeated_hidden = !generated_completions_include_replacement("--stdout ");
    clear_generated_completions();
    EXPECT_TRUE(repeated_hidden, test_name, "non-repeatable option should be hidden after use");

    for (const char* input :
         {"richspec-test --output json remote f", "richspec-test --output=json remote f",
          "richspec-test remote main f"}) {
        (void)run_completion_generation(input, &cjsh_default_completer, 256);
        const bool has_branch = generated_completions_include_replacement("feature ");
        clear_generated_completions();
        EXPECT_TRUE(has_branch, test_name, input);
    }

    (void)run_completion_generation("richspec-test --ol", &cjsh_default_completer, 256);
    bool deprecated_labeled = generated_completions_include_source("deprecated · Legacy option");
    clear_generated_completions();
    EXPECT_TRUE(deprecated_labeled, test_name, "deprecated candidates should be labeled");

    EXPECT_TRUE(unregister_dynamic_completion_provider("completion-test-branches"), test_name,
                "dynamic provider should unregister");
    EXPECT_TRUE(unregister_command_doc("richspec-test"), test_name,
                "runtime command spec should unregister");
    return true;
}

static bool test_slot_type_controls_file_completion() {
    const char* test_name = "slot_type_controls_file_completion";
    namespace fs = std::filesystem;
    using namespace completion_specs;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "slot-type";
    fs::create_directories(root / "origin");
    fs::create_directories(root / "slotdir");
    std::ofstream(root / "origin" / "mainfile") << "file\n";
    std::ofstream(root / "slotfile") << "file\n";
    const fs::path original_directory = fs::current_path();
    fs::current_path(root);
    const bool previous_history = config::history_enabled;
    config::history_enabled = false;

    auto positional = [](ValueType type) {
        CompletionEntry entry{"VALUE", "slot value", EntryKind::Positional};
        entry.value.requirement = ValueRequirement::Required;
        entry.value.type = type;
        return entry;
    };
    CommandDoc branch_doc;
    branch_doc.entries = {positional(ValueType::Branch)};
    branch_doc.entries[0].value.dynamic_provider = "slot-type-branches";
    CommandDoc directory_doc;
    directory_doc.entries = {positional(ValueType::Directory)};
    EXPECT_TRUE(register_command_doc("slotbranch-test", branch_doc), test_name,
                "branch spec should register");
    EXPECT_TRUE(register_command_doc("slotdir-test", directory_doc), test_name,
                "directory spec should register");
    EXPECT_TRUE(register_dynamic_completion_provider(
                    "slot-type-branches",
                    [](const DynamicCompletionRequest&) {
                        return std::vector<DynamicCompletionCandidate>{{"origin/main", "remote"}};
                    }),
                test_name, "branch provider should register");
    // A man-page cache: its Branch slot has no provider, so it gets no values.
    const auto& cache_dir = cjsh_filesystem::g_cjsh_generated_completions_path();
    fs::create_directories(cache_dir);
    CommandDoc man_doc;
    man_doc.summary = "man page fixture";
    man_doc.entries = {positional(ValueType::Branch)};
    std::ofstream(cache_dir / "slotman-test.txt") << serialize_command_doc("slotman-test", man_doc);

    auto completes = [&](const char* input, std::initializer_list<const char*> present,
                         std::initializer_list<const char*> absent) {
        (void)run_completion_generation(input, &cjsh_default_completer, 256);
        bool ok = true;
        for (const char* replacement : present) {
            ok &= generated_completions_include_replacement(replacement);
        }
        for (const char* replacement : absent) {
            ok &= !generated_completions_include_replacement(replacement);
        }
        if (!ok) {
            for (const auto& replacement : generated_completion_replacements()) {
                std::cerr << "  candidate: '" << replacement << "'\n";
            }
        }
        clear_generated_completions();
        return ok;
    };

    EXPECT_TRUE(completes("slotbranch-test origin/ma", {"origin/main "}, {"origin/mainfile "}),
                test_name, "a Branch slot must not add files, even after a slash");
    EXPECT_TRUE(completes("slotbranch-test slot", {}, {"slotfile ", "slotdir/"}), test_name,
                "an authored Branch slot must not fall back to files");
    EXPECT_TRUE(completes("slotdir-test slot", {"slotdir/"}, {"slotfile "}), test_name,
                "a Directory slot must add only directories");
    EXPECT_TRUE(completes("slotnone-test slot", {"slotdir/", "slotfile "}, {}), test_name,
                "a command without a spec must add files");
    EXPECT_TRUE(completes("slotman-test slot", {"slotdir/", "slotfile "}, {}), test_name,
                "an empty man-page Branch slot must fall back to files");

    (void)unregister_dynamic_completion_provider("slot-type-branches");
    (void)unregister_command_doc("slotbranch-test");
    (void)unregister_command_doc("slotdir-test");
    config::history_enabled = previous_history;
    fs::current_path(original_directory);
    return true;
}

static bool test_hints_defer_documentation_fetch() {
    const char* test_name = "hints_defer_documentation_fetch";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "hint-fetch";
    fs::create_directories(root);
    std::ofstream(root / "hintfetch-fixture") << "#!/bin/sh\nexit 0\n";
    std::ofstream(root / "unrelated-command-in-path") << "#!/bin/sh\nexit 0\n";
    std::ofstream(root / "man-fixture")
        << "#!/bin/sh\nprintf 'called\\n' >> \"$CJSH_TEST_MAN_LOG\"\n"
           "printf 'NAME\\n    hintfetch-fixture - fixture command\\n"
           "OPTIONS\\n    --sample    Sample option\\n'\n";
    fs::permissions(root / "hintfetch-fixture", fs::perms::owner_all);
    fs::permissions(root / "unrelated-command-in-path", fs::perms::owner_all);
    fs::permissions(root / "man-fixture", fs::perms::owner_all);
    std::ofstream(root / "hintfetch-nonexecutable") << "plain file\n";
    const ScopedEnvironmentValue path("PATH", root.string());
    const ScopedEnvironmentValue man_path("CJSH_MAN_PATH", (root / "man-fixture").string());
    const ScopedEnvironmentValue man_log("CJSH_TEST_MAN_LOG", (root / "calls").string());
    const bool previous_learning = config::completion_learning_enabled;
    config::completion_learning_enabled = true;

    (void)run_hint_generation("hintfetch-fixtu");
    const bool hinted_command = generated_completions_include_replacement("hintfetch-fixture ");
    const auto hashed_commands = cjsh_filesystem::get_path_hash_entries();
    const bool skipped_unrelated = std::none_of(
        hashed_commands.begin(), hashed_commands.end(),
        [](const auto& entry) { return entry.command == "unrelated-command-in-path"; });
    (void)run_hint_generation("hintfetch-nonexecutable");
    const bool rejected_nonexecutable =
        !generated_completions_include_replacement("hintfetch-nonexecutable ");
    (void)run_hint_generation("hintfetch-fixture --sam");
    const bool deferred = !fs::exists(root / "calls");
    (void)run_completion_generation("hintfetch-fixtu", &cjsh_default_completer, 256);
    const bool fetched = fs::exists(root / "calls");
    (void)run_hint_generation("hintfetch-fixture --sam");
    const bool hinted_option = generated_completions_include_replacement("--sample ");
    config::completion_learning_enabled = previous_learning;
    clear_generated_completions();

    EXPECT_TRUE(hinted_command, test_name, "cold hints should still find executable commands");
    EXPECT_TRUE(skipped_unrelated, test_name,
                "cold hints must not eagerly hash every PATH executable");
    EXPECT_TRUE(rejected_nonexecutable, test_name,
                "name-only scanning must check candidate permissions");
    EXPECT_TRUE(deferred, test_name, "typing command names and arguments must not launch man");
    EXPECT_TRUE(fetched, test_name, "Tab must still fetch documentation after a cache-only hint");
    EXPECT_TRUE(hinted_option, test_name, "hints should use documentation once it is cached");
    return true;
}

static bool test_refused_documentation_fetch_is_not_cached() {
    const char* test_name = "refused_documentation_fetch_is_not_cached";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "refused-fetch";
    fs::create_directories(root);
    std::ofstream(root / "refused-fixture") << "#!/bin/sh\nexit 0\n";
    std::ofstream(root / "man-fixture")
        << "#!/bin/sh\nprintf 'NAME\\n    refused-fixture - later summary\\n'\n";
    fs::permissions(root / "refused-fixture", fs::perms::owner_all);
    fs::permissions(root / "man-fixture", fs::perms::owner_all);
    const ScopedEnvironmentValue path("PATH", root.string());
    const ScopedEnvironmentValue man_path("CJSH_MAN_PATH", (root / "man-fixture").string());
    std::string refused;
    {
        const ScopedDocumentationFetchBudget no_fetches(0);
        refused = get_command_summary("refused-fixture", true);
    }
    const std::string fetched = get_command_summary("refused-fixture", true);
    EXPECT_TRUE(refused.empty(), test_name, "an empty budget must not start a reader");
    EXPECT_TRUE(fetched == "later summary", test_name,
                "a lookup that the budget refused must not cache an empty summary");
    return true;
}

static bool test_passive_documentation_refresh() {
    const char* test_name = "passive_documentation_refresh";
    namespace fs = std::filesystem;
    const auto& root = cjsh_filesystem::g_cjsh_generated_completions_path();
    fs::create_directories(root);
    for (const char* name : {"doccache-created", "doccache-repaired", "doccache-symlink"}) {
        const auto file = root / (std::string(name) + ".txt");
        if (std::strcmp(name, "doccache-repaired") == 0) {
            std::ofstream(file) << "invalid document";
        }
        fs::path writable_file = file;
        if (std::strcmp(name, "doccache-symlink") == 0) {
            writable_file = root.parent_path() / "doccache-symlink-target";
            fs::create_symlink(writable_file, file);
        }
        EXPECT_TRUE(get_command_summary(name, false).empty(), test_name,
                    "missing and malformed documents have no summary");
        EXPECT_TRUE(get_command_summary(name, false).empty(), test_name,
                    "repeated passive misses remain empty");
        completion_specs::CommandDoc doc;
        doc.summary = "Fresh fixture documentation";
        doc.summary_present = true;
        std::ofstream(writable_file) << completion_specs::serialize_command_doc(name, doc);
        EXPECT_TRUE(get_command_summary(name, false) == doc.summary, test_name,
                    "passive lookup sees new files and in-place repairs");
    }
    return true;
}

static bool test_tab_path_candidates_and_refresh() {
    const char* test_name = "tab_path_candidates_and_refresh";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "tab-path";
    fs::create_directories(root);
    auto executable = [&](const char* name) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, fs::perms::owner_all);
    };
    executable("tabfixture-tool");
    executable("unrelated-command-in-path");
    std::ofstream(root / "tabfixture-plain") << "plain file\n";
    fs::create_directory(root / "tabfixture-directory");
    fs::create_symlink(root / "tabfixture-tool", root / "tabfixture-link");
    fs::create_symlink(root / "missing", root / "tabfixture-broken");
    const ScopedEnvironmentValue path("PATH", root.string());
    const bool previous_learning = config::completion_learning_enabled;
    config::completion_learning_enabled = false;

    (void)run_completion_generation("tabfixture-", &cjsh_default_completer, 256);
    const bool found_tool = generated_completions_include_replacement("tabfixture-tool ");
    const bool found_link = generated_completions_include_replacement("tabfixture-link ");
    const bool rejected_invalid =
        !generated_completions_include_replacement("tabfixture-plain ") &&
        !generated_completions_include_replacement("tabfixture-directory ") &&
        !generated_completions_include_replacement("tabfixture-broken ");
    const auto hashed_commands = cjsh_filesystem::get_path_hash_entries();
    const bool skipped_unrelated = std::none_of(
        hashed_commands.begin(), hashed_commands.end(),
        [](const auto& entry) { return entry.command == "unrelated-command-in-path"; });

    fs::permissions(root / "tabfixture-tool", fs::perms::owner_read);
    fs::permissions(root / "tabfixture-plain", fs::perms::owner_all);
    (void)run_completion_generation("tabfixture-", &cjsh_default_completer, 256);
    const bool permissions_refreshed =
        generated_completions_include_replacement("tabfixture-plain ") &&
        !generated_completions_include_replacement("tabfixture-tool ") &&
        !generated_completions_include_replacement("tabfixture-link ");

    (void)run_hint_generation("tabfixture-new");
    executable("tabfixture-new");
    fs::permissions(root / "tabfixture-tool", fs::perms::owner_read);
    fs::permissions(root / "tabfixture-plain", fs::perms::owner_all);
    (void)run_completion_generation("tabfixture-", &cjsh_default_completer, 256);
    const bool refreshed = generated_completions_include_replacement("tabfixture-new ") &&
                           generated_completions_include_replacement("tabfixture-plain ") &&
                           !generated_completions_include_replacement("tabfixture-tool ") &&
                           !generated_completions_include_replacement("tabfixture-link ");
    config::completion_learning_enabled = previous_learning;
    clear_generated_completions();

    EXPECT_TRUE(found_tool && found_link, test_name,
                "Tab must find executables and follow executable symlinks");
    EXPECT_TRUE(rejected_invalid, test_name,
                "Tab must reject nonexecutables, directories, and broken symlinks in PATH");
    EXPECT_TRUE(skipped_unrelated, test_name,
                "Tab must not eagerly hash unrelated PATH executables");
    EXPECT_TRUE(permissions_refreshed, test_name,
                "Tab must recheck file permissions even when the PATH directory is unchanged");
    EXPECT_TRUE(refreshed, test_name,
                "Tab must discover new commands and recheck permissions after cached hints");
    return true;
}

static bool test_command_completion_ranking() {
    const char* test_name = "command_completion_ranking";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "command-ranking";
    fs::create_directories(root);
    for (const char* name : {"gen_bridge_metadata", "Gzz", "git", "gio", "gAA", "ga", "g"}) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, fs::perms::owner_all);
    }
    // Invalid PATH entries must not consume slots ahead of real executables.
    std::ofstream(root / "g0") << "not executable\n";
    fs::create_directory(root / "g1");
    fs::create_symlink(root / "missing", root / "g2");
    const ScopedEnvironmentValue path("PATH", root.string());
    auto previous_shell = std::move(shell);
    const bool previous_case = is_completion_case_sensitive();
    const bool previous_learning = config::completion_learning_enabled;
    config::completion_learning_enabled = false;
    const bool ok = [&] {
        ic_env_t* env = ic_get_env();
        EXPECT_TRUE(env != nullptr && env->completions != nullptr, test_name,
                    "completion environment should be available");
        completions_set_completer(env->completions, &cjsh_command_completer, nullptr);
        for (bool case_sensitive : {false, true}) {
            set_completion_case_sensitive(case_sensitive);
            for (const char* prefix : {"g", "gi", "git"}) {
                std::vector<std::string> expected;
                if (std::strcmp(prefix, "g") == 0) {
                    expected = {"g ", "ga ", "gAA ", "gio ", "git "};
                    if (!case_sensitive) {
                        expected.emplace_back("Gzz ");
                    }
                    expected.emplace_back("gen_bridge_metadata ");
                } else if (std::strcmp(prefix, "gi") == 0) {
                    expected = {"gio ", "git "};
                } else {
                    expected = {"git "};
                }
                for (bool hint : {false, true}) {
                    for (ssize_t limit : {1, 2, 256}) {
                        const auto generate =
                            hint ? completions_generate_hint : completions_generate;
                        (void)generate(env, env->completions, prefix,
                                       static_cast<ssize_t>(std::strlen(prefix)), limit);
                        auto limited = expected;
                        limited.resize(std::min(limited.size(), static_cast<std::size_t>(limit)));
                        EXPECT_TRUE(generated_completion_replacements() == limited, test_name,
                                    "rank shortest names first, then alphabetically, before "
                                    "applying limits");
                    }
                }
            }
        }
        return true;
    }();
    clear_generated_completions();
    set_completion_case_sensitive(previous_case);
    config::completion_learning_enabled = previous_learning;
    shell = std::move(previous_shell);
    return ok;
}

static bool test_command_completion_ranking_across_sources() {
    const char* test_name = "command_completion_ranking_across_sources";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "command-ranking-sources";
    fs::create_directories(root);
    for (const char* name : {"git", "gen_bridge_metadata", "getopts", "gdup"}) {
        std::ofstream(root / name) << "#!/bin/sh\nexit 0\n";
        fs::permissions(root / name, fs::perms::owner_all);
    }
    const ScopedEnvironmentValue path("PATH", root.string());
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    const bool previous_learning = config::completion_learning_enabled;
    config::interactive_mode = false;
    config::completion_learning_enabled = false;
    shell = std::make_unique<Shell>();
    const bool ok = [&] {
        EXPECT_TRUE(shell->execute("gdup() { :; }; gzz_function() { :; }") == 0, test_name,
                    "function fixtures should be defined");
        shell->set_aliases({{"ga_alias", "echo alias"}, {"gdup", "echo duplicate"}});
        shell->set_abbreviations({{"gb_abbr", "echo abbreviation"}});
        (void)run_completion_generation("g", &cjsh_command_completer, 256);
        const auto actual = generated_completion_replacements();
        EXPECT_TRUE(!actual.empty() && actual.front() == "git ", test_name,
                    "a short executable should precede longer builtins, functions, and aliases");
        const std::vector<std::string> ranked = {"git ",
                                                 "gdup ",
                                                 "gb_abbr ",
                                                 "getopts ",
                                                 "ga_alias ",
                                                 "gzz_function ",
                                                 "gen_bridge_metadata ",
                                                 "generate-completions "};
        EXPECT_TRUE(actual == ranked, test_name,
                    "command source groups should share one length and alphabetic ranking");
        EXPECT_TRUE(std::count(actual.begin(), actual.end(), "gdup ") == 1, test_name,
                    "identical commands from multiple sources should still deduplicate");
        ic_env_t* env = ic_get_env();
        EXPECT_TRUE(std::strcmp(completions_get_source(env->completions, 1), "function") == 0,
                    test_name, "duplicate names should retain the first source's metadata");
        EXPECT_TRUE(
            std::strcmp(completions_get_source(env->completions, 2), "echo abbreviation") == 0,
            test_name, "ranked abbreviations should retain their expansion metadata");
        EXPECT_TRUE(std::strcmp(completions_get_source(env->completions, 4), "echo alias") == 0,
                    test_name, "ranked aliases should retain their expansion metadata");
        return true;
    }();
    clear_generated_completions();
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    config::completion_learning_enabled = previous_learning;
    return ok;
}

static bool test_hints_defer_dynamic_providers() {
    const char* test_name = "hints_defer_dynamic_providers";
    using namespace completion_specs;
    CompletionEntry value{"--value", "Select value", EntryKind::Option};
    value.value.requirement = ValueRequirement::Required;
    value.value.choices = {"static-choice"};
    value.value.dynamic_provider = "hint-provider-fixture";
    CommandDoc doc;
    doc.entries = {value};
    int provider_calls = 0;
    (void)register_command_doc("hint-provider-command", doc);
    (void)register_dynamic_completion_provider(
        "hint-provider-fixture", [&](const DynamicCompletionRequest&) {
            ++provider_calls;
            return std::vector<DynamicCompletionCandidate>{{"dynamic-choice", "fixture"}};
        });
    (void)run_hint_generation("hint-provider-command --value s");
    const bool static_hint = generated_completions_include_replacement("static-choice ");
    (void)run_hint_generation("hint-provider-command --value d");
    const bool deferred = provider_calls == 0;
    (void)run_completion_generation("hint-provider-command --value d", &cjsh_default_completer,
                                    256);
    const bool dynamic_tab =
        provider_calls > 0 && generated_completions_include_replacement("dynamic-choice ");
    (void)unregister_dynamic_completion_provider("hint-provider-fixture");
    (void)unregister_command_doc("hint-provider-command");
    clear_generated_completions();
    EXPECT_TRUE(static_hint, test_name, "hints should retain static value choices");
    EXPECT_TRUE(deferred, test_name, "typing must not invoke dynamic completion providers");
    EXPECT_TRUE(dynamic_tab, test_name, "Tab must still invoke dynamic completion providers");
    return true;
}

static bool test_command_context_completion_runtime() {
    const char* test_name = "command_context_completion_runtime";
    using namespace completion_specs;

    CompletionEntry output{"--output", "Output format", EntryKind::Option};
    output.value.requirement = ValueRequirement::Required;
    output.value.type = ValueType::Enum;
    output.value.choices = {"json", "text"};

    CompletionEntry detach{"--detach", "Detach checkout", EntryKind::Option};
    CompletionEntry checkout{"checkout", "Switch branches", EntryKind::Subcommand};
    checkout.children = {detach};

    CommandDoc doc;
    doc.entries = {output, checkout};
    EXPECT_TRUE(register_command_doc("context-test", doc), test_name,
                "runtime context command should register");

    auto expect_completion = [&](const char* input, const char* replacement, const char* message) {
        (void)run_completion_generation(input, &cjsh_default_completer, 256);
        bool found = generated_completions_include_replacement(replacement);
        clear_generated_completions();
        if (!found) {
            log_failure(test_name, message);
        }
        return found;
    };

    EXPECT_TRUE(expect_completion("context-test --output json checkout --d", "--detach ",
                                  "options before a subcommand should preserve nested state"),
                test_name, "nested option completion should be generated");
    EXPECT_TRUE(expect_completion("printf x | context-test --out", "--output ",
                                  "pipeline state should begin after the last pipe"),
                test_name, "pipeline completion should be generated");
    EXPECT_TRUE(expect_completion("FOO=bar context-test --out", "--output ",
                                  "leading assignments should not become the command"),
                test_name, "assignment-prefixed completion should be generated");
    EXPECT_TRUE(expect_completion("sudo -u root context-test --out", "--output ",
                                  "sudo options and their values should be skipped"),
                test_name, "sudo-wrapped completion should be generated");
    EXPECT_TRUE(
        expect_completion("env -u OLD FOO=\"x y\" command -- context-test --out", "--output ",
                          "chained env and command wrappers should resolve the effective command"),
        test_name, "wrapper-chain completion should be generated");
    EXPECT_TRUE(expect_completion("\"context-test\" --output \"j", "json ",
                                  "quoted commands and values should use decoded matching"),
                test_name, "quoted value completion should be generated");

    (void)run_completion_generation("context-test -- --out", &cjsh_default_completer, 256);
    bool option_after_separator = generated_completions_include_replacement("--output ");
    clear_generated_completions();
    EXPECT_FALSE(option_after_separator, test_name,
                 "the option separator should disable later option completion");

    const std::string midline = "echo ignored | context-test --out trailing";
    const std::size_t cursor = midline.find(" trailing");
    (void)run_completion_generation_at(midline.c_str(), static_cast<ssize_t>(cursor),
                                       &cjsh_default_completer, 256);
    bool midline_option = generated_completions_include_replacement("--output ");
    clear_generated_completions();
    EXPECT_TRUE(midline_option, test_name,
                "only input before the cursor should drive completion state");

    EXPECT_TRUE(expect_completion("sudo ec", "echo ",
                                  "a wrapper command operand should get command completions"),
                test_name, "wrapper command completion should be generated");
    EXPECT_TRUE(expect_completion("printf x | ec", "echo ",
                                  "a pipeline command position should get command completions"),
                test_name, "pipeline command completion should be generated");

    EXPECT_TRUE(unregister_command_doc("context-test"), test_name,
                "runtime context command should unregister");
    return true;
}

static bool test_builtin_argument_completions() {
    const char* test_name = "builtin_argument_completions";
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const bool ok = [&] {
        EXPECT_TRUE(shell->execute("zz_defined() { :; }; ZZ_VISIBLE=local") == 0, test_name,
                    "the function fixture should exist");
        shell->register_hook(HookType::Precmd, "zz_registered");
        shell->set_aliases({{"zz_alias", "echo alias"}});
        shell->set_abbreviations({{"zz_abbr", "echo abbreviation"}});

        struct Case {
            const char* input;
            const char* replacement;
        };
        const Case cases[] = {
            {"builtin prin", "printf "},
            {"alias zz_", "zz_alias "},
            {"unalias zz_", "zz_alias "},
            {"abbr zz_", "zz_abbr "},
            {"unabbr zz_", "zz_abbr "},
            {"type -- zz_d", "zz_defined "},
            {"which zz_a", "zz_alias "},
            {"hook add pree", "preexec "},
            {"hook remove precmd zz_", "zz_registered "},
            {"hook add idle zz_", "zz_defined "},
            {"cjshopt style_def heredoc-", "heredoc-delimiter "},
            {"echo $ZZ_VIS", "ZZ_VISIBLE"},
            {"echo ${ZZ_VIS", "ZZ_VISIBLE}"},
            {"echo \"$ZZ_VIS", "ZZ_VISIBLE"},
            {"echo $?", "?"},
        };
        for (const auto& [input, replacement] : cases) {
            (void)run_completion_generation(input, &cjsh_default_completer, 256);
            const bool found = generated_completions_include_replacement(replacement);
            clear_generated_completions();
            EXPECT_TRUE(found, test_name, input);
        }
        for (const char* input :
             {"echo '$ZZ_VIS", "echo \\$ZZ_VIS", "echo ${ZZ_VIS}", "echo $ZZ_VIS-typo"}) {
            (void)run_completion_generation(input, &cjsh_default_completer, 256);
            const bool offered_variable = generated_completions_include_source("variable");
            clear_generated_completions();
            EXPECT_FALSE(offered_variable, test_name, input);
        }
        return true;
    }();
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    return ok;
}

// With a limit of N results, each source must give N of the results that it gives without a limit.
static bool test_completion_limits() {
    const char* test_name = "completion_limits";
    namespace fs = std::filesystem;
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    const long previous_limit = get_completion_max_results();
    const fs::path previous_directory = fs::current_path();
    auto& manager = JobManager::instance();
    std::vector<int> jobs;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const bool ok = [&] {
        const fs::path root = cjsh_filesystem::g_user_home_path() / "completion-limits";
        for (const char* name : {"zzdir1", "zzdir2", "zzdir3", "zzdir4"}) {
            (void)fs::create_directories(root / name);
            std::ofstream(root / (std::string(name) + ".txt")) << "x";
        }
        fs::current_path(root);
        std::string setup;
        for (const char* suffix : {"1", "2", "3", "4"}) {
            setup += std::string("zzname") + suffix + "() { :; }; ZZNAME" + suffix + "=x; ";
        }
        EXPECT_TRUE(shell->execute(setup) == 0, test_name, "the fixture should run");
        shell->set_aliases({{"zzalias1", "a"}, {"zzalias2", "b"}, {"zzalias3", "c"}});
        shell->set_abbreviations({{"zzabbr1", "a"}, {"zzabbr2", "b"}, {"zzabbr3", "c"}});
        for (const char* command : {"first", " ", "third"}) {
            jobs.push_back(manager.add_job(0, {}, command, true, false, false));
        }
        auto results = [&](const char* input, ssize_t editor_limit, long shell_limit) {
            (void)set_completion_max_results(shell_limit);
            (void)run_completion_generation(input, &cjsh_default_completer, editor_limit);
            auto replacements = generated_completion_replacements();
            clear_generated_completions();
            return replacements;
        };
        for (const char* input :
             {"zz",        "zzname",    "type zz", "alias zz",        "unalias zz", "abbr zz",
              "unabbr zz", "echo $ZZ",  "cd zz",   "cat zz",          "cat ./zz",   "./zz",
              "builtin p", "hook add ", "kill -",  "cjshopt ",        "set -",      "trap : S",
              "wait %",    "fg ",       "> zz",    "echo one\rcat zz"}) {
            const auto all = results(input, 100000, 100000);
            EXPECT_TRUE(all.size() > 2, test_name, input);
            for (const size_t limit : {1, 2, 3, 4, 6}) {
                for (const bool by_shell : {false, true}) {
                    const auto some = by_shell
                                          ? results(input, 100000, static_cast<long>(limit))
                                          : results(input, static_cast<ssize_t>(limit), 100000);
                    EXPECT_TRUE(some.size() == std::min(limit, all.size()), test_name, input);
                    for (const auto& replacement : some) {
                        EXPECT_TRUE(std::find(all.begin(), all.end(), replacement) != all.end(),
                                    test_name, input);
                    }
                }
            }
        }
        const fs::path closed = root / "zzclosed";
        (void)fs::create_directories(closed / "zzhidden");
        fs::permissions(closed, fs::perms::none);
        const auto alias_value = results("alias zzalias=", 100000, 100000);
        const auto abbreviation_value = results("unabbr zz=", 100000, 100000);
        const auto hidden = results("cat zzclosed/zz", 100000, 100000);
        fs::permissions(closed, fs::perms::owner_all);
        EXPECT_TRUE(alias_value.empty() && abbreviation_value.empty(), test_name,
                    "a value should not get names");
        EXPECT_TRUE(hidden.empty() || geteuid() == 0, test_name,
                    "a directory without permissions should give no names");
        return true;
    }();
    for (const int id : jobs) {
        manager.remove_job(id);
    }
    fs::current_path(previous_directory);
    (void)set_completion_max_results(previous_limit);
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    return ok;
}

static bool test_job_and_signal_completions() {
    const char* test_name = "job_and_signal_completions";
    using namespace builtin_completions;
    const auto* trap_doc = lookup_builtin_command_doc("trap");
    EXPECT_TRUE(has_entry(trap_doc, "SIGTERM", EntryKind::Option) &&
                    has_entry(trap_doc, "TERM", EntryKind::Option) &&
                    has_entry(trap_doc, "EXIT", EntryKind::Option),
                test_name, "trap should offer signal names and the exit trap");

    int release[2];
    EXPECT_TRUE(pipe(release) == 0, test_name, "the job fixture needs a pipe");
    const pid_t pid = fork();
    if (pid == 0) {
        (void)close(release[1]);
        char byte;
        (void)read(release[0], &byte, 1);
        _exit(0);
    }
    (void)close(release[0]);
    if (pid < 0) {
        (void)close(release[1]);
    }
    EXPECT_TRUE(pid > 0, test_name, "the job fixture needs a child process");

    auto& manager = JobManager::instance();
    const int id = manager.add_job(pid, {pid}, "completion fixture", true, false, false);
    manager.set_current_job(id);
    const int previous_id = manager.add_job(0, {}, "previous fixture", true, false, false);
    const bool ok = [&] {
        const auto* kill_doc = lookup_builtin_command_doc("kill");
        const auto pid_text = std::to_string(pid);
        const auto* entry = find_spec_entry(kill_doc->entries, pid_text, EntryKind::Option);
        EXPECT_TRUE(
            entry != nullptr && entry->description.find("completion fixture") != std::string::npos,
            test_name, "kill should describe a live job PID");
        EXPECT_TRUE(has_entry(kill_doc, "-SIGTERM", EntryKind::Option) &&
                        has_entry(kill_doc, "-0", EntryKind::Option),
                    test_name, "kill should offer signal names and the existence check");
        const auto job_token = "%" + std::to_string(id) + " ";
        (void)run_completion_generation("wait %", &cjsh_default_completer, 256);
        const bool found_job = generated_completions_include_replacement(job_token.c_str());
        clear_generated_completions();
        EXPECT_TRUE(found_job, test_name, "wait should offer the numbered job");
        (void)run_completion_generation("fg +", &cjsh_default_completer, 256);
        const bool found_current = generated_completions_include_replacement("+ ");
        const auto current_source = generated_completion_source_for_replacement("+ ");
        clear_generated_completions();
        EXPECT_TRUE(found_current, test_name, "fg should offer the current job");
        EXPECT_TRUE(current_source == "current job · previous fixture · job %" +
                                          std::to_string(previous_id) + " · pid unavailable",
                    test_name, "the current-job completion should describe its job");

        (void)run_completion_generation("fg -", &cjsh_default_completer, 256);
        const bool found_previous = generated_completions_include_replacement("- ");
        const auto previous_source = generated_completion_source_for_replacement("- ");
        clear_generated_completions();
        EXPECT_TRUE(found_previous, test_name, "fg should offer the previous job");
        EXPECT_TRUE(previous_source == "previous job · completion fixture · job %" +
                                           std::to_string(id) + " · pid " + std::to_string(pid),
                    test_name, "the previous-job completion should describe its job");
        return true;
    }();
    manager.remove_job(previous_id);
    manager.remove_job(id);
    (void)close(release[1]);
    int child_status = 0;
    EXPECT_TRUE(waitpid(pid, &child_status, 0) == pid && WIFEXITED(child_status), test_name,
                "the job fixture should exit");
    return ok;
}

static bool test_home_and_previous_directory_completions() {
    const char* test_name = "home_and_previous_directory_completions";
    namespace fs = std::filesystem;
    const auto& home = cjsh_filesystem::g_user_home_path();
    const auto root = home / "path-shortcuts";
    fs::create_directories(root / "fixture-dir");
    fs::create_directory(root / "files-only");
    std::ofstream(root / "fixture-file") << "file\n";
    std::ofstream(root / "files-only" / "document") << "file\n";
    const auto old_cwd = fs::current_path();
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const bool ok = [&] {
        EXPECT_TRUE(shell->execute_command({"cd", root.string()}) == 0 &&
                        shell->execute_command({"cd", home.string()}) == 0,
                    test_name, "change from the fixture directory to the fixture home");
        struct Case {
            const char* input;
            const char* expected;
            const char* excluded;
        };
        const Case cases[] = {
            {"cd ~", "~/", nullptr},
            {"cat ~/path-shortcuts/fixture-f", "fixture-file ", nullptr},
            {"cat -/fixture-f", "fixture-file ", nullptr},
            {"cd path-shortcuts/fixture-", "fixture-dir/", "fixture-file "},
            {"cd path-shortcuts/files-only/", "document ", nullptr},
        };
        for (const auto& [input, expected, excluded] : cases) {
            (void)run_completion_generation(input, &cjsh_default_completer, 256);
            const bool found = generated_completions_include_replacement(expected);
            const bool omitted = !excluded || !generated_completions_include_replacement(excluded);
            clear_generated_completions();
            EXPECT_TRUE(found && omitted, test_name, input);
        }
        return true;
    }();
    fs::current_path(old_cwd);
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    return ok;
}

static bool test_directory_only_completion_entry_types() {
    const char* test_name = "directory_only_completion_entry_types";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "directory-entry-types";
    fs::create_directories(root / "real-dir");
    fs::create_directories(root / ".hidden-dir");
    std::ofstream(root / "plain-file") << "file\n";
    fs::create_directory_symlink(root / "real-dir", root / "dir-link");
    fs::create_symlink(root / "plain-file", root / "file-link");
    fs::create_symlink(root / "missing", root / "broken-link");
    // Without a shell, "cd" is not a known command where PATH has no cd executable. Then
    // "cd d" also offers PATH commands that start with "cdd". Keep one such command on PATH.
    const fs::path bin = cjsh_filesystem::g_user_home_path() / "directory-entry-types-bin";
    fs::create_directories(bin);
    std::ofstream(bin / "cddtool") << "#!/bin/sh\n";
    fs::permissions(bin / "cddtool", fs::perms::owner_all);
    const ScopedEnvironmentValue path("PATH", bin.string());
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const fs::path old_cwd = fs::current_path();
    fs::current_path(root);
    const bool ok = [&] {
        struct Case {
            const char* input;
            std::vector<std::string> expected;
        };
        // Symlinks and unknown readdir types share the stat path, so the links cover it.
        const Case cases[] = {
            {"cd ", {"dir-link/", "real-dir/"}},
            {"cd .", {".hidden-dir/"}},
            {"cd d", {"dir-link/"}},
            {"cat ./",
             {".hidden-dir/", "broken-link ", "dir-link/", "file-link ", "plain-file ",
              "real-dir/"}},
        };
        for (const auto& [input, expected] : cases) {
            (void)run_completion_generation(input, &cjsh_default_completer, 256);
            auto replacements = generated_completion_replacements();
            clear_generated_completions();
            std::sort(replacements.begin(), replacements.end());
            const std::string message =
                std::string(input) + " gave: " + string_utils::join_strings(replacements, ", ");
            EXPECT_TRUE(replacements == expected, test_name, message.c_str());
        }
        (void)run_completion_generation("cat r", &cjsh_default_completer, 256);
        const std::string source = generated_completion_source_for_replacement("real-dir/");
        clear_generated_completions();
        EXPECT_TRUE(source == "directory", test_name, "a directory keeps its directory source");
        return true;
    }();
    fs::current_path(old_cwd);
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    std::error_code ec;
    (void)fs::remove_all(root, ec);
    (void)fs::remove_all(bin, ec);
    return ok;
}

// Directory-only completion must not stat every regular file. Compare a prefix that
// matches 10000 files with a prefix that matches none in the same directory. Both
// requests read the directory, so only the per-file work changes the ratio.
static bool test_directory_only_completion_skips_file_stats() {
    const char* test_name = "directory_only_completion_skips_file_stats";
    namespace fs = std::filesystem;
    const fs::path root = cjsh_filesystem::g_user_home_path() / "directory-only-cost";
    fs::create_directories(root / "f-dir");
    for (int i = 0; i < 10000; ++i) {
        std::ofstream(root / ("f_" + std::to_string(i)));
    }
    // A shell makes "cd" a known builtin, so no PATH command names join the results.
    auto previous_shell = std::move(shell);
    const bool previous_interactive = config::interactive_mode;
    config::interactive_mode = false;
    shell = std::make_unique<Shell>();
    const fs::path old_cwd = fs::current_path();
    fs::current_path(root);
    auto cpu_seconds = [] {
        timespec now{};
        (void)clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
        return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1e9;
    };
    // Change the directory before each request, so no request reuses a cached listing.
    auto measure = [&](const char* input, std::vector<std::string>& replacements) {
        std::ofstream(root / "churn");
        fs::remove(root / "churn");
        const double start = cpu_seconds();
        (void)run_completion_generation(input, &cjsh_default_completer, 256);
        const double elapsed = cpu_seconds() - start;
        replacements = generated_completion_replacements();
        clear_generated_completions();
        return elapsed;
    };
    const bool ok = [&] {
        double matching = 1e9;
        double unmatched = 1e9;
        for (int sample = 0; sample < 5; ++sample) {
            std::vector<std::string> replacements;
            matching = std::min(matching, measure("cd f", replacements));
            EXPECT_TRUE(replacements == std::vector<std::string>{"f-dir/"}, test_name,
                        "cd f offers only the directory");
            unmatched = std::min(unmatched, measure("cd g", replacements));
            EXPECT_TRUE(replacements.empty(), test_name, "cd g offers nothing");
        }
        const double ratio = matching / unmatched;
        if (ratio >= 2.0) {
            (void)std::fprintf(stderr, "cd f took %.2fx the CPU time of cd g\n", ratio);
        }
        EXPECT_TRUE(ratio < 2.0, test_name, "regular files must not cost a stat each");
        return true;
    }();
    fs::current_path(old_cwd);
    shell = std::move(previous_shell);
    config::interactive_mode = previous_interactive;
    std::error_code ec;
    (void)fs::remove_all(root, ec);
    return ok;
}

static bool test_builtin_docs() {
    const char* test_name = "builtin_docs";
    EXPECT_TRUE(cjshopt_subcommand_usage("missing-subcommand") == "Usage: missing-subcommand",
                test_name, "an unknown subcommand retains its name in usage text");

    const auto* cjsh_doc = builtin_completions::lookup_builtin_command_doc("cjsh");
    EXPECT_TRUE(cjsh_doc != nullptr, test_name, "cjsh doc should exist");
    EXPECT_TRUE(cjsh_doc->summary_present, test_name, "cjsh summary should be present");
    EXPECT_TRUE(has_entry(cjsh_doc, "--help", builtin_completions::EntryKind::Option), test_name,
                "cjsh doc should include --help option");
    EXPECT_TRUE(has_entry(cjsh_doc, "--no-history", builtin_completions::EntryKind::Option),
                test_name, "cjsh doc should include --no-history option");
    EXPECT_TRUE(has_entry(cjsh_doc, "--no-agent", builtin_completions::EntryKind::Option),
                test_name, "cjsh doc should include --no-agent option");

    const auto* hook_doc = builtin_completions::lookup_builtin_command_doc("hook");
    EXPECT_TRUE(hook_doc != nullptr, test_name, "hook doc should exist");
    EXPECT_TRUE(has_entry(hook_doc, "add", builtin_completions::EntryKind::Subcommand), test_name,
                "hook doc should include add subcommand");
    EXPECT_TRUE(has_entry(hook_doc, "remove", builtin_completions::EntryKind::Subcommand),
                test_name, "hook doc should include remove subcommand");
    EXPECT_TRUE(has_entry(hook_doc, "list", builtin_completions::EntryKind::Subcommand), test_name,
                "hook doc should include list subcommand");
    EXPECT_TRUE(has_entry(hook_doc, "clear", builtin_completions::EntryKind::Subcommand), test_name,
                "hook doc should include clear subcommand");

    const auto* abbreviate_doc = builtin_completions::lookup_builtin_command_doc("abbreviate");
    EXPECT_TRUE(abbreviate_doc != nullptr, test_name, "alias doc should be available");
    if (!expect_streq(abbreviate_doc->summary, "Manage interactive abbreviations", test_name,
                      "alias summary should match base command")) {
        return false;
    }

    const auto* generate_doc =
        builtin_completions::lookup_builtin_command_doc("generate-completions");
    EXPECT_TRUE(generate_doc != nullptr, test_name, "generate-completions doc should exist");
    EXPECT_TRUE(has_entry(generate_doc, "--no-force", builtin_completions::EntryKind::Option),
                test_name, "generate-completions should include --no-force");
    EXPECT_TRUE(has_entry(generate_doc, "--jobs", builtin_completions::EntryKind::Option),
                test_name, "generate-completions should include --jobs");
    const auto* jobs_entry =
        find_spec_entry(generate_doc->entries, "-j", completion_specs::EntryKind::Option);
    EXPECT_TRUE(jobs_entry != nullptr && jobs_entry->text == "--jobs", test_name,
                "generate-completions should model -j as an alias");
    EXPECT_TRUE(jobs_entry->value.requirement == completion_specs::ValueRequirement::Required &&
                    jobs_entry->value.name == "JOBS",
                test_name, "generate-completions should model the --jobs value");
    EXPECT_TRUE(has_entry(generate_doc, "--subcommands", builtin_completions::EntryKind::Option),
                test_name, "generate-completions should include --subcommands");

    const auto* source_doc = builtin_completions::lookup_builtin_command_doc(".");
    EXPECT_TRUE(source_doc != nullptr, test_name, "dot alias doc should exist");
    EXPECT_TRUE(source_doc->summary == "Execute commands from a file in the current shell",
                test_name, "dot alias should share source summary");

    const auto* approot_doc = builtin_completions::lookup_builtin_command_doc("approot");
    EXPECT_TRUE(approot_doc != nullptr, test_name, "approot doc should exist");
    EXPECT_TRUE(has_entry(approot_doc, "--print", builtin_completions::EntryKind::Option),
                test_name, "approot should include --print option");
    EXPECT_TRUE(has_entry(approot_doc, "--file", builtin_completions::EntryKind::Option), test_name,
                "approot should include --file option");
    EXPECT_TRUE(has_entry(approot_doc, "config", builtin_completions::EntryKind::Subcommand),
                test_name, "approot should include config target");
    EXPECT_TRUE(has_entry(approot_doc, "history", builtin_completions::EntryKind::Subcommand),
                test_name, "approot should include history target");
    EXPECT_TRUE(has_entry(approot_doc, "firstboot", builtin_completions::EntryKind::Subcommand),
                test_name, "approot should include firstboot target");
    EXPECT_TRUE(has_entry(approot_doc, "first_boot", builtin_completions::EntryKind::Subcommand),
                test_name, "approot should include first_boot target");
    EXPECT_TRUE(has_entry(approot_doc, "cjshrc", builtin_completions::EntryKind::Subcommand),
                test_name, "approot should include cjshrc target");
    EXPECT_TRUE(has_entry(approot_doc, "cjsh", builtin_completions::EntryKind::Subcommand),
                test_name, "approot should include cjsh target");

    const auto* firstboot_doc = builtin_completions::lookup_builtin_command_doc("firstboot");
    if (cjsh_filesystem::is_first_boot()) {
        EXPECT_TRUE(firstboot_doc != nullptr, test_name,
                    "firstboot doc should exist before its marker is created");
    } else {
        EXPECT_TRUE(firstboot_doc == nullptr, test_name,
                    "firstboot doc should be unavailable after its marker is created");
    }

    const auto* cjshopt_doc = builtin_completions::lookup_builtin_command_doc("cjshopt");
    EXPECT_TRUE(cjshopt_doc != nullptr, test_name, "cjshopt doc should exist");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "completion-case", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include completion-case subcommand");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "exit-confirmation", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include exit-confirmation subcommand");
    EXPECT_TRUE(has_entry(cjshopt_doc, "dialect", builtin_completions::EntryKind::Subcommand),
                test_name, "cjshopt should include dialect subcommand");
    EXPECT_TRUE(!has_entry(cjshopt_doc, "extglob", builtin_completions::EntryKind::Subcommand),
                test_name, "extglob should be configured through shopt");
    EXPECT_TRUE(builtin_completions::lookup_builtin_command_doc("shopt") != nullptr, test_name,
                "shopt doc should exist");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "mouse-clicking", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include mouse-clicking subcommand");
    EXPECT_TRUE(has_entry(cjshopt_doc, "mouse-clicking-status-line",
                          builtin_completions::EntryKind::Subcommand),
                test_name, "cjshopt should include mouse-clicking-status-line subcommand");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "status-line-callback", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include status-line-callback subcommand");
    EXPECT_TRUE(has_entry(cjshopt_doc, "agent-mode", builtin_completions::EntryKind::Subcommand),
                test_name, "cjshopt should include agent-mode subcommand");
    EXPECT_TRUE(!has_entry(cjshopt_doc, "completion-menu-expanded",
                           builtin_completions::EntryKind::Subcommand),
                test_name,
                "cjshopt should not include the removed completion-menu-expanded setting");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "completion-auto-menu", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include completion-auto-menu subcommand");
    EXPECT_TRUE(has_entry(cjshopt_doc, "completion-click-accept",
                          builtin_completions::EntryKind::Subcommand),
                test_name, "cjshopt should include completion-click-accept subcommand");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "menu-highlighting", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include menu-highlighting subcommand");
    EXPECT_TRUE(has_entry(cjshopt_doc, "completion-spell-enter",
                          builtin_completions::EntryKind::Subcommand),
                test_name, "cjshopt should include completion-spell-enter subcommand");
    EXPECT_TRUE(
        has_entry(cjshopt_doc, "multiline-max-lines", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should include multiline-max-lines subcommand");

    const auto* multiline_max_lines_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-multiline-max-lines");
    EXPECT_TRUE(multiline_max_lines_doc != nullptr, test_name,
                "cjshopt-multiline-max-lines doc should exist");
    EXPECT_TRUE(
        has_entry(multiline_max_lines_doc, "status", builtin_completions::EntryKind::Subcommand),
        test_name, "multiline-max-lines should include status subcommand");

    for (const std::string command : {"completion-menu-max-lines", "history-menu-max-lines",
                                      "command-palette-max-lines", "custom-menu-max-lines"}) {
        EXPECT_TRUE(has_entry(cjshopt_doc, command, builtin_completions::EntryKind::Subcommand),
                    test_name, "cjshopt should include each per-menu height subcommand");
        const auto* menu_doc =
            builtin_completions::lookup_builtin_command_doc("cjshopt-" + command);
        EXPECT_TRUE(menu_doc != nullptr, test_name, "per-menu height documentation should exist");
        EXPECT_TRUE(has_entry(menu_doc, "status", builtin_completions::EntryKind::Subcommand),
                    test_name, "per-menu height subcommands should complete status");
    }

    EXPECT_TRUE(
        !has_entry(cjshopt_doc, "menu-max-lines", builtin_completions::EntryKind::Subcommand),
        test_name, "cjshopt should not include the removed menu-max-lines subcommand");
    EXPECT_TRUE(
        builtin_completions::lookup_builtin_command_doc("cjshopt-menu-max-lines") == nullptr,
        test_name, "removed menu-max-lines documentation should not exist");

    const auto* exit_confirmation_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-exit-confirmation");
    EXPECT_TRUE(exit_confirmation_doc != nullptr, test_name,
                "cjshopt-exit-confirmation doc should exist");
    EXPECT_TRUE(
        has_entry(exit_confirmation_doc, "smart", builtin_completions::EntryKind::Subcommand),
        test_name, "exit-confirmation should include smart mode");
    EXPECT_TRUE(
        has_entry(exit_confirmation_doc, "always", builtin_completions::EntryKind::Subcommand),
        test_name, "exit-confirmation should include always mode");
    EXPECT_TRUE(
        has_entry(exit_confirmation_doc, "never", builtin_completions::EntryKind::Subcommand),
        test_name, "exit-confirmation should include never mode");
    EXPECT_TRUE(
        has_entry(exit_confirmation_doc, "status", builtin_completions::EntryKind::Subcommand),
        test_name, "exit-confirmation should include status subcommand");

    const auto* agent_mode_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-agent-mode");
    EXPECT_TRUE(agent_mode_doc != nullptr, test_name, "cjshopt-agent-mode doc should exist");
    EXPECT_TRUE(has_entry(agent_mode_doc, "set", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include set subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "key", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include key subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "clear", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include clear subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "list", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include list subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "status", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include status subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "on", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include on subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "off", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include off subcommand");
    EXPECT_TRUE(has_entry(agent_mode_doc, "reset", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode should include reset subcommand");

    const auto* agent_mode_set_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-agent-mode-set");
    EXPECT_TRUE(agent_mode_set_doc != nullptr, test_name,
                "cjshopt-agent-mode-set doc should exist");
    EXPECT_TRUE(has_entry(agent_mode_set_doc, "--command", builtin_completions::EntryKind::Option),
                test_name, "agent-mode set should include --command");
    EXPECT_TRUE(
        has_entry(agent_mode_set_doc, "--system-prompt", builtin_completions::EntryKind::Option),
        test_name, "agent-mode set should include --system-prompt");
    EXPECT_TRUE(
        has_entry(agent_mode_set_doc, "--trigger-prefix", builtin_completions::EntryKind::Option),
        test_name, "agent-mode set should include --trigger-prefix");

    const auto* agent_mode_key_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-agent-mode-key");
    EXPECT_TRUE(agent_mode_key_doc != nullptr, test_name,
                "cjshopt-agent-mode-key doc should exist");
    EXPECT_TRUE(
        has_entry(agent_mode_key_doc, "default", builtin_completions::EntryKind::Subcommand),
        test_name, "agent-mode key should include default");
    EXPECT_TRUE(has_entry(agent_mode_key_doc, "off", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode key should include off");
    EXPECT_TRUE(has_entry(agent_mode_key_doc, "status", builtin_completions::EntryKind::Subcommand),
                test_name, "agent-mode key should include status");

    const auto* agent_mode_clear_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-agent-mode-clear");
    EXPECT_TRUE(agent_mode_clear_doc != nullptr, test_name,
                "cjshopt-agent-mode-clear doc should exist");
    EXPECT_TRUE(
        has_entry(agent_mode_clear_doc, "--default", builtin_completions::EntryKind::Option),
        test_name, "agent-mode clear should include --default");
    EXPECT_TRUE(
        has_entry(agent_mode_clear_doc, "--trigger-prefix", builtin_completions::EntryKind::Option),
        test_name, "agent-mode clear should include --trigger-prefix");
    EXPECT_TRUE(has_entry(agent_mode_clear_doc, "--all", builtin_completions::EntryKind::Option),
                test_name, "agent-mode clear should include --all");

    EXPECT_TRUE(has_entry(cjshopt_doc, "multiline-bottom-lines",
                          builtin_completions::EntryKind::Subcommand),
                test_name, "cjshopt should include multiline-bottom-lines subcommand");

    const auto* multiline_bottom_lines_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-multiline-bottom-lines");
    EXPECT_TRUE(multiline_bottom_lines_doc != nullptr, test_name,
                "cjshopt-multiline-bottom-lines doc should exist");
    EXPECT_TRUE(
        has_entry(multiline_bottom_lines_doc, "status", builtin_completions::EntryKind::Subcommand),
        test_name, "multiline-bottom-lines should include status subcommand");

    const auto* completion_max_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-set-completion-max");
    EXPECT_TRUE(completion_max_doc != nullptr, test_name,
                "cjshopt-set-completion-max doc should exist");
    EXPECT_TRUE(has_entry(completion_max_doc, "--status", builtin_completions::EntryKind::Option),
                test_name, "set-completion-max should include --status option");

    const auto* mouse_mode_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-mouse-clicking");
    EXPECT_TRUE(mouse_mode_doc != nullptr, test_name, "cjshopt-mouse-clicking doc should exist");
    EXPECT_TRUE(has_entry(mouse_mode_doc, "all-off", builtin_completions::EntryKind::Subcommand),
                test_name, "mouse-clicking should include all-off mode");
    EXPECT_TRUE(has_entry(mouse_mode_doc, "off", builtin_completions::EntryKind::Subcommand),
                test_name, "mouse-clicking should include menu-only off mode");
    EXPECT_TRUE(has_entry(mouse_mode_doc, "disabled", builtin_completions::EntryKind::Subcommand),
                test_name, "mouse-clicking should retain the disabled alias");
    EXPECT_TRUE(has_entry(mouse_mode_doc, "simple", builtin_completions::EntryKind::Subcommand),
                test_name, "mouse-clicking should include simple mode");
    EXPECT_TRUE(has_entry(mouse_mode_doc, "smart", builtin_completions::EntryKind::Subcommand),
                test_name, "mouse-clicking should include smart mode");

    const auto* mouse_status_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-mouse-clicking-status-line");
    EXPECT_TRUE(mouse_status_doc != nullptr, test_name,
                "cjshopt-mouse-clicking-status-line doc should exist");
    EXPECT_TRUE(has_entry(mouse_status_doc, "status", builtin_completions::EntryKind::Subcommand),
                test_name, "mouse-clicking-status-line should include status subcommand");

    const auto* status_callback_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-status-line-callback");
    EXPECT_TRUE(status_callback_doc != nullptr, test_name,
                "cjshopt-status-line-callback doc should exist");
    EXPECT_TRUE(
        has_entry(status_callback_doc, "status", builtin_completions::EntryKind::Subcommand),
        test_name, "status-line-callback should include status subcommand");

    const auto* completion_menu_expanded_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-completion-menu-expanded");
    EXPECT_TRUE(completion_menu_expanded_doc == nullptr, test_name,
                "removed completion-menu-expanded setting should not have completion docs");

    for (const char* name : {"completion-auto-menu", "completion-click-accept"}) {
        EXPECT_TRUE(
            cjshopt_subcommand_usage(name) == "Usage: " + std::string(name) + " <on|off|status>",
            test_name, name);
    }
    for (const auto& command : cjshopt_subcommands()) {
        if (std::string_view(command.usage.front().arguments) != "<on|off|status>") {
            continue;
        }
        const auto* doc =
            builtin_completions::lookup_builtin_command_doc("cjshopt-" + std::string(command.name));
        EXPECT_TRUE(doc != nullptr && doc->entries.size() == 3, test_name, command.name);
        for (const char* option : {"on", "off", "status"}) {
            EXPECT_TRUE(has_entry(doc, option, builtin_completions::EntryKind::Subcommand),
                        test_name, command.name);
        }
    }

    const auto* menu_highlighting_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-menu-highlighting");
    EXPECT_TRUE(menu_highlighting_doc != nullptr, test_name,
                "cjshopt-menu-highlighting doc should exist");
    EXPECT_TRUE(
        has_entry(menu_highlighting_doc, "none", builtin_completions::EntryKind::Subcommand),
        test_name, "menu-highlighting should include none subcommand");
    EXPECT_TRUE(
        has_entry(menu_highlighting_doc, "single", builtin_completions::EntryKind::Subcommand),
        test_name, "menu-highlighting should include single subcommand");
    EXPECT_TRUE(has_entry(menu_highlighting_doc, "all", builtin_completions::EntryKind::Subcommand),
                test_name, "menu-highlighting should include all subcommand");
    EXPECT_TRUE(
        has_entry(menu_highlighting_doc, "reverse", builtin_completions::EntryKind::Subcommand),
        test_name, "menu-highlighting should include reverse subcommand");
    EXPECT_TRUE(
        has_entry(menu_highlighting_doc, "status", builtin_completions::EntryKind::Subcommand),
        test_name, "menu-highlighting should include status subcommand");

    const auto* completion_spell_enter_doc =
        builtin_completions::lookup_builtin_command_doc("cjshopt-completion-spell-enter");
    EXPECT_TRUE(completion_spell_enter_doc != nullptr, test_name,
                "cjshopt-completion-spell-enter doc should exist");
    EXPECT_TRUE(
        has_entry(completion_spell_enter_doc, "status", builtin_completions::EntryKind::Subcommand),
        test_name, "completion-spell-enter should include status subcommand");

    const auto* type_doc = builtin_completions::lookup_builtin_command_doc("type");
    EXPECT_TRUE(type_doc != nullptr, test_name, "type doc should exist");
    EXPECT_TRUE(has_entry(type_doc, "-a", builtin_completions::EntryKind::Option), test_name,
                "type should include -a option");

    const auto* jobname_doc = builtin_completions::lookup_builtin_command_doc("jobname");
    EXPECT_TRUE(jobname_doc != nullptr, test_name, "jobname doc should exist");
    EXPECT_TRUE(has_entry(jobname_doc, "--clear", builtin_completions::EntryKind::Option),
                test_name, "jobname should include --clear option");

    const auto* missing_doc =
        builtin_completions::lookup_builtin_command_doc("definitely-not-a-real-command");
    EXPECT_TRUE(missing_doc == nullptr, test_name,
                "lookup should return nullptr for unknown commands");

    return true;
}

using test_fn_t = bool (*)();

using test_case_t = struct test_case_s {
    const char* name;
    test_fn_t fn;
};

static const test_case_t kTests[] = {
    {"cd_suggestion_path_contexts", test_cd_suggestion_path_contexts},
    {"history_completer_exit_code_ordering", test_history_completer_exit_code_ordering},
    {"empty_prompt_history_ranking", test_empty_prompt_history_ranking},
    {"history_directory_completions", test_history_directory_completions},
    {"history_file_completion_priority", test_history_file_completion_priority},
    {"history_file_completion_priority_filters", test_history_file_completion_priority_filters},
    {"history_file_path_classification", test_history_file_path_classification},
    {"empty_prefix_filename_candidates", test_empty_prefix_filename_candidates},
    {"directory_completion_refreshes_after_entry_creation",
     test_directory_completion_refreshes_after_entry_creation},
    {"history_prefix_metadata_isolation", test_history_prefix_metadata_isolation},
    {"history_completion_isocline_cache_paths", test_history_completion_isocline_cache_paths},
    {"history_regular_completion_priority", test_history_regular_completion_priority},
    {"history_command_completion_priority", test_history_command_completion_priority},
    {"successful_history_prefers_executable_completion",
     test_successful_history_prefers_executable_completion},
    {"history_command_with_arguments_priority", test_history_command_with_arguments_priority},
    {"history_file_refresh", test_history_file_refresh},
    {"history_file_hidden_records", test_history_file_hidden_records},
    {"empty_prompt_history_limits", test_empty_prompt_history_limits},
    {"empty_prompt_legacy_history", test_empty_prompt_legacy_history},
    {"empty_prompt_without_history", test_empty_prompt_without_history},
    {"history_metadata_field_boundaries", test_history_metadata_field_boundaries},
    {"quote_and_unquote_paths", test_quote_and_unquote_paths},
    {"quote_path_special_characters", test_quote_path_special_characters},
    {"quote_path_empty_and_dollar", test_quote_path_empty_and_dollar},
    {"unquote_path_with_escaped_quote", test_unquote_path_with_escaped_quote},
    {"unquote_path_with_mixed_quote_segments", test_unquote_path_with_mixed_quote_segments},
    {"completed_path_encoding", test_completed_path_encoding},
    {"complete_path_component", test_complete_path_component},
    {"tokenize_command_line", test_tokenize_command_line},
    {"tokenize_command_line_escaped_quotes", test_tokenize_command_line_escaped_quotes},
    {"tokenize_command_line_unterminated_quote", test_tokenize_command_line_unterminated_quote},
    {"completion_context_shell_state", test_completion_context_shell_state},
    {"completion_context_cursor_and_quotes", test_completion_context_cursor_and_quotes},
    {"completion_context_wrapper_value_state", test_completion_context_wrapper_value_state},
    {"completion_context_assignment_lhs_at_cursor",
     test_completion_context_assignment_lhs_at_cursor},
    {"completion_context_before_existing_word", test_completion_context_before_existing_word},
    {"tokenize_shell_words_preserve_literals", test_tokenize_shell_words_preserve_literals},
    {"lexer_decides_completion_quotes", test_lexer_decides_completion_quotes},
    {"default_completer_command_in_command_substitution",
     test_default_completer_command_in_command_substitution},
    {"default_completer_nested_command_substitution_scope",
     test_default_completer_nested_command_substitution_scope},
    {"default_completer_split_unknown_command_merge",
     test_default_completer_split_unknown_command_merge},
    {"default_completer_spell_follows_command_cursor",
     test_default_completer_spell_follows_command_cursor},
    {"default_completer_does_not_spell_correct_assignments",
     test_default_completer_does_not_spell_correct_assignments},
    {"default_completer_suppresses_assignment_lhs_midline",
     test_default_completer_suppresses_assignment_lhs_midline},
    {"variable_completion_without_interpreter", test_variable_completion_without_interpreter},
    {"default_completer_suppresses_before_existing_word",
     test_default_completer_suppresses_before_existing_word},
    {"default_completer_suppresses_inside_known_command",
     test_default_completer_suppresses_inside_known_command},
    {"known_shell_command_completion_without_path",
     test_known_shell_command_completion_without_path},
    {"default_completer_keeps_unfinished_command_completions",
     test_default_completer_keeps_unfinished_command_completions},
    {"find_last_unquoted_space", test_find_last_unquoted_space},
    {"find_last_unquoted_space_with_tabs", test_find_last_unquoted_space_with_tabs},
    {"find_last_unquoted_space_with_escaped_space",
     test_find_last_unquoted_space_with_escaped_space},
    {"find_last_unquoted_space_with_unterminated_quote",
     test_find_last_unquoted_space_with_unterminated_quote},
    {"case_sensitivity_helpers", test_case_sensitivity_helpers},
    {"normalize_for_comparison", test_normalize_for_comparison},
    {"starts_with_helpers", test_starts_with_helpers},
    {"sanitize_job_summary", test_sanitize_job_summary},
    {"sanitize_job_summary_truncates", test_sanitize_job_summary_truncates},
    {"sanitize_job_summary_whitespace_only", test_sanitize_job_summary_whitespace_only},
    {"spell_transposition_and_distance", test_spell_transposition_and_distance},
    {"spell_distance_negative_limit", test_spell_distance_negative_limit},
    {"spell_match_ordering", test_spell_match_ordering},
    {"spell_match_add_limit", test_spell_match_add_limit},
    {"collect_spell_candidates_filter_and_case_normalization",
     test_collect_spell_candidates_filter_and_case_normalization},
    {"collect_spell_candidates_distance_thresholds",
     test_collect_spell_candidates_distance_thresholds},
    {"collect_spell_candidates_without_filter", test_collect_spell_candidates_without_filter},
    {"collect_transpositions_only", test_collect_transpositions_only},
    {"spell_checks_only_shown_path_names", test_spell_checks_only_shown_path_names},
    {"spell_keeps_shell_name_with_nonexecutable_path_file",
     test_spell_keeps_shell_name_with_nonexecutable_path_file},
    {"completion_tracker_deduplication", test_completion_tracker_deduplication},
    {"completion_tracker_trims_trailing_spaces", test_completion_tracker_trims_trailing_spaces},
    {"completion_tracker_max_results", test_completion_tracker_max_results},
    {"completion_tracker_delete_before_bounds", test_completion_tracker_delete_before_bounds},
    {"completion_apply_consumes_quoted_suffix", test_completion_apply_consumes_quoted_suffix},
    {"completion_apply_moves_over_existing_suffix",
     test_completion_apply_moves_over_existing_suffix},
    {"completion_hint_suppresses_existing_multiline_suffix",
     test_completion_hint_suppresses_existing_multiline_suffix},
    {"completion_apply_consumes_existing_multiline_suffix",
     test_completion_apply_consumes_existing_multiline_suffix},
    {"completion_spec_round_trip", test_completion_spec_round_trip},
    {"completion_spec_rejects_old_formats", test_completion_spec_rejects_old_formats},
    {"cached_completion_value_types", test_cached_completion_value_types},
    {"completion_spec_rejects_invalid_cache_fields",
     test_completion_spec_rejects_invalid_cache_fields},
    {"man_page_value_metadata", test_man_page_value_metadata},
    {"man_page_wrapped_option_text", test_man_page_wrapped_option_text},
    {"man_page_hyphen_wraps_and_compound_value_delimiters",
     test_man_page_hyphen_wraps_and_compound_value_delimiters},
    {"man_page_option_and_command_layouts", test_man_page_option_and_command_layouts},
    {"man_page_command_references", test_man_page_command_references},
    {"man_page_prose_is_not_an_entry", test_man_page_prose_is_not_an_entry},
    {"man_page_prose_mention_keeps_real_entry", test_man_page_prose_mention_keeps_real_entry},
    {"man_page_option_descriptions", test_man_page_option_descriptions},
    {"rich_completion_runtime", test_rich_completion_runtime},
    {"slot_type_controls_file_completion", test_slot_type_controls_file_completion},
    {"hints_defer_documentation_fetch", test_hints_defer_documentation_fetch},
    {"refused_documentation_fetch_is_not_cached", test_refused_documentation_fetch_is_not_cached},
    {"old_cache_is_regenerated", test_old_cache_is_regenerated},
    {"passive_documentation_refresh", test_passive_documentation_refresh},
    {"tab_path_candidates_and_refresh", test_tab_path_candidates_and_refresh},
    {"command_completion_ranking", test_command_completion_ranking},
    {"command_completion_ranking_across_sources", test_command_completion_ranking_across_sources},
    {"hints_defer_dynamic_providers", test_hints_defer_dynamic_providers},
    {"command_context_completion_runtime", test_command_context_completion_runtime},
    {"builtin_argument_completions", test_builtin_argument_completions},
    {"completion_limits", test_completion_limits},
    {"job_and_signal_completions", test_job_and_signal_completions},
    {"home_and_previous_directory_completions", test_home_and_previous_directory_completions},
    {"directory_only_completion_entry_types", test_directory_only_completion_entry_types},
    {"directory_only_completion_skips_file_stats", test_directory_only_completion_skips_file_stats},
    {"builtin_docs", test_builtin_docs},
};

int main() {
    // Persistence paths are cached on first use; isolate history and learned documentation.
    namespace fs = std::filesystem;
    const auto unique_suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path history_dir =
        fs::temp_directory_path() / ("cjsh_completion_history_" + std::to_string(unique_suffix));
    std::error_code ec;
    (void)fs::create_directories(history_dir, ec);
    if (ec || setenv("HOME", history_dir.c_str(), 1) != 0 ||
        setenv("CJSH_HISTORY_FILE", (history_dir / "history.txt").c_str(), 1) != 0) {
        (void)std::fprintf(stderr, "Failed to create isolated completion history\n");
        (void)fs::remove_all(history_dir, ec);
        return 1;
    }

    size_t failures = 0;
    const size_t test_count = sizeof(kTests) / sizeof(kTests[0]);

    for (auto kTest : kTests) {
        if (!kTest.fn()) {
            (void)std::fprintf(stderr, "Test '%s' failed\n", kTest.name);
            failures += 1;
        }
    }

    (void)fs::remove_all(history_dir, ec);

    if (failures > 0) {
        (void)std::fprintf(stderr, "%zu/%zu completion tests failed\n", failures, test_count);
        return 1;
    }

    (void)std::printf("All %zu completion tests passed\n", test_count);
    return 0;
}
