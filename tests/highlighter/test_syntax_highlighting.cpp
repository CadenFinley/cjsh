/*
  test_syntax_highlighting.cpp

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

#include <sys/types.h>
#include <unistd.h>  // IWYU pragma: keep
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

extern "C" {
#include "attr.h"
#include "bbcode.h"
#include "common.h"
#include "env.h"
#include "highlight.h"
#include "isocline.h"
}

#include "agent_mode.h"
#include "cjsh_filesystem.h"
#include "cjsh_syntax_highlighter.h"
#include "command_analysis.h"
#include "input_analysis.h"
#include "shell.h"
#include "shell_env.h"
#include "token_classifier.h"
#include "token_constants.h"

std::unique_ptr<Shell> shell;

extern "C" void syntax_highlight_bridge(ic_highlight_env_t* henv, const char* input, void* arg) {
    SyntaxHighlighter::highlight(henv, input, arg);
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

static ic_env_t* ensure_env(const char* test_name) {
    ic_env_t* env = ic_get_env();
    if (env == nullptr) {
        log_failure(test_name, "ic_get_env() returned nullptr");
    }
    return env;
}

static void ensure_style_definitions() {
    static bool initialized = false;
    if (initialized) {
        return;
    }

    for (const auto& pair : token_constants::default_styles()) {
        std::string style_name = pair.first;
        if (style_name.rfind("ic-", 0) != 0) {
            style_name.insert(0, "cjsh-");
        }
        ic_style_def(style_name.c_str(), pair.second.c_str());
    }

    initialized = true;
}

static attrbuf_t* highlight_input(const std::string& input, const char* test_name,
                                  ssize_t begin = 0, ssize_t end = -1) {
    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        return nullptr;
    }

    ensure_style_definitions();
    attrbuf_t* attrs = attrbuf_new(env->mem);
    if (attrs == nullptr) {
        log_failure(test_name, "attrbuf_new() returned nullptr");
        return nullptr;
    }

    highlight(env->mem, env->bbcode, input.c_str(), attrs, syntax_highlight_bridge, nullptr, begin,
              end);
    return attrs;
}

class HighlightedInput {
   public:
    HighlightedInput(const std::string& input, const char* test_name, ssize_t begin = 0,
                     ssize_t end = -1)
        : attrs_(highlight_input(input, test_name, begin, end)), env_(nullptr) {
        if (attrs_ != nullptr) {
            env_ = ensure_env(test_name);
        }
    }

    ~HighlightedInput() {
        if (attrs_ != nullptr) {
            attrbuf_free(attrs_);
        }
    }

    HighlightedInput(const HighlightedInput&) = delete;
    HighlightedInput& operator=(const HighlightedInput&) = delete;

    explicit operator bool() const {
        return attrs_ != nullptr && env_ != nullptr;
    }
    attrbuf_t* attrs() const {
        return attrs_;
    }
    bbcode_t* bbcode() const {
        return env_->bbcode;
    }

   private:
    attrbuf_t* attrs_;
    ic_env_t* env_;
};

template <typename Inputs, typename Check>
static bool expect_each_highlighted_input(const char* test_name, const Inputs& inputs, Check check,
                                          bool continue_after_failure = true) {
    bool ok = true;
    for (const auto& input : inputs) {
        HighlightedInput highlighted(input, test_name);
        if (!highlighted) {
            return false;
        }
        ok &= check(input, highlighted);
        if (!ok && !continue_after_failure) {
            return false;
        }
    }
    return ok;
}

static bool expect_style_condition(attrbuf_t* attrs, bbcode_t* bbcode, size_t start, size_t length,
                                   const char* style, bool should_match, const char* test_name,
                                   const char* message) {
    if (length == 0) {
        log_failure(test_name, "expected non-empty highlight range");
        return false;
    }
    attr_t expected = bbcode_style(bbcode, style);
    if (attr_is_none(expected)) {
        log_failure(test_name, should_match ? "expected style not registered"
                                            : "forbidden style not registered");
        return false;
    }
    for (size_t i = start; i < start + length; ++i) {
        if (attr_is_eq(attrbuf_attr_at(attrs, static_cast<ssize_t>(i)), expected) != should_match) {
            log_failure(test_name, message);
            return false;
        }
    }
    return true;
}

static bool expect_style_range(attrbuf_t* attrs, bbcode_t* bbcode, size_t start, size_t length,
                               const char* style, const char* test_name, const char* message) {
    return expect_style_condition(attrs, bbcode, start, length, style, true, test_name, message);
}

static bool expect_not_style_range(attrbuf_t* attrs, bbcode_t* bbcode, size_t start, size_t length,
                                   const char* style, const char* test_name, const char* message) {
    return expect_style_condition(attrs, bbcode, start, length, style, false, test_name, message);
}

static bool expect_input_tail_style(const char* test_name, const std::string& input,
                                    const char* anchor, const char* style,
                                    const char* locate_message, const char* expect_message) {
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t start = input.find(anchor);
    if (start == std::string::npos) {
        log_failure(test_name, locate_message);
        return false;
    }
    return expect_style_range(highlighted.attrs(), highlighted.bbcode(), start,
                              input.size() - start, style, test_name, expect_message);
}

static bool expect_input_style(const char* test_name, const std::string& input, const char* token,
                               const char* style, const char* locate_message,
                               const char* expect_message) {
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t start = input.find(token);
    if (start == std::string::npos) {
        log_failure(test_name, locate_message);
        return false;
    }
    return expect_style_range(highlighted.attrs(), highlighted.bbcode(), start,
                              std::string(token).size(), style, test_name, expect_message);
}

static bool expect_assignment_style(const char* test_name, const std::string& input,
                                    size_t value_length, const char* value_style,
                                    const char* value_message) {
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    return expect_style_range(highlighted.attrs(), highlighted.bbcode(), 0, 3, "cjsh-variable",
                              test_name, "FOO should be highlighted as variable") &&
           expect_style_range(highlighted.attrs(), highlighted.bbcode(), 3, 1, "cjsh-operator",
                              test_name, "= should be highlighted as operator") &&
           expect_style_range(highlighted.attrs(), highlighted.bbcode(), 4, value_length,
                              value_style, test_name, value_message);
}

static bool expect_split_unknown_command(const char* test_name, const std::string& input,
                                         const char* first, const char* second,
                                         const char* locate_message, const char* second_message) {
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t first_pos = input.find(first);
    const size_t second_pos = input.find(second);
    if (first_pos == std::string::npos || second_pos == std::string::npos) {
        log_failure(test_name, locate_message);
        return false;
    }
    return expect_style_range(highlighted.attrs(), highlighted.bbcode(), first_pos,
                              std::string(first).size(), "cjsh-unknown-command", test_name,
                              "first split command fragment should be highlighted as unknown") &&
           expect_style_range(highlighted.attrs(), highlighted.bbcode(), second_pos,
                              std::string(second).size(), "cjsh-unknown-command", test_name,
                              second_message);
}

static bool expect_delimited_input_style(const char* test_name, const std::string& input,
                                         char delimiter, const char* style,
                                         const char* locate_message, const char* expect_message) {
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t start = input.find(delimiter);
    const size_t end = input.rfind(delimiter);
    if (start == std::string::npos || end == std::string::npos || end <= start) {
        log_failure(test_name, locate_message);
        return false;
    }
    return expect_style_range(highlighted.attrs(), highlighted.bbcode(), start, end - start + 1,
                              style, test_name, expect_message);
}

static bool expect_wrapped_input_style(const char* test_name, const std::string& input,
                                       const char* opening, const char* closing, const char* style,
                                       const char* locate_message, const char* expect_message) {
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t start = input.find(opening);
    const size_t end = input.rfind(closing);
    const size_t length = std::string(closing).size();
    if (start == std::string::npos || end == std::string::npos || end < start) {
        log_failure(test_name, locate_message);
        return false;
    }
    return expect_style_range(highlighted.attrs(), highlighted.bbcode(), start,
                              end - start + length, style, test_name, expect_message);
}

static bool expect_command_substitution_style(const char* test_name, const std::string& input,
                                              const char* locate_message,
                                              const char* expect_message) {
    return expect_wrapped_input_style(test_name, input, "$(", ")", "cjsh-command-substitution",
                                      locate_message, expect_message);
}

static bool test_variable_assignment_highlighting() {
    const char* test_name = "variable_assignment_highlighting";
    const std::string input = "FOO=42";
    return expect_assignment_style(test_name, input, 2, "cjsh-number",
                                   "42 should be highlighted as number");
}

static bool test_token_classifier_numbers_and_fd_redirections() {
    const char* test_name = "token_classifier_numbers_and_fd_redirections";
    const std::pair<const char*, bool> numbers[] = {
        {"", false},   {"0", true},    {"-12", true},  {"+3.5", true},   {".5", true},
        {"1.", true},  {"1e-3", true}, {"1e", false},  {"0xAF", true},   {"0xZZ", false},
        {"0x", false}, {"+", false},   {"--2", false}, {"2.3.4", false},
    };
    const std::pair<const char*, bool> redirections[] = {
        {"2>&1", true}, {"10>>", true},   {"3<&-", true},   {">&2", true},
        {"2>&", true},  {"2>&1x", false}, {"x2>&1", false}, {"12", false},
        {"2>x", false}, {"2>&a", false},  {"2>|", true},    {"<>", true},
    };
    bool ok = true;
    for (const auto& [token, expected] : numbers) {
        if (token_classifier::is_numeric_literal(token) != expected) {
            log_failure(test_name,
                        (std::string("numeric classification mismatch: ") + token).c_str());
            ok = false;
        }
    }
    for (const auto& [token, expected] : redirections) {
        if (token_classifier::is_redirection_operator(token) != expected) {
            log_failure(test_name,
                        (std::string("redirection classification mismatch: ") + token).c_str());
            ok = false;
        }
    }
    if (token_classifier::is_variable_reference("") || token_classifier::is_option("-") ||
        token_classifier::is_option("--")) {
        log_failure(test_name, "empty variable and bare dashes must not classify as tokens");
        ok = false;
    }

    // Exercise compound redirection edge cases and malformed fd tokens with '&' present.
    const std::string compound_edges = "echo 12>&- 3<&4 2>file 2>&x & 2>& 99";
    HighlightedInput edge_hl(compound_edges, test_name);
    if (!edge_hl) {
        return false;
    }
    ok &= expect_style_range(edge_hl.attrs(), edge_hl.bbcode(), compound_edges.find("12>&-"), 5,
                             "cjsh-operator", test_name, "12>&- should highlight as operator");
    ok &= expect_style_range(edge_hl.attrs(), edge_hl.bbcode(), compound_edges.find("3<&4"), 4,
                             "cjsh-operator", test_name, "3<&4 should highlight as operator");
    HighlightedInput trailing_dup("echo 2>&", test_name);
    if (!trailing_dup) {
        return false;
    }
    HighlightedInput trailing_digits("echo & 123", test_name);
    if (!trailing_digits) {
        return false;
    }
    return ok;
}

static bool test_comment_highlighting() {
    const char* test_name = "comment_highlighting";
    const std::string input = "echo hi # comment";
    return expect_input_tail_style(test_name, input, "#", "cjsh-comment",
                                   "failed to locate comment marker",
                                   "comment range should be highlighted");
}

static bool test_command_substitution_and_variable() {
    const char* test_name = "command_substitution_and_variable";
    const std::string input = "echo $(date) $USER";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t cmd_start = input.find("$(");
    size_t cmd_end = input.find(')', cmd_start);
    if (cmd_start == std::string::npos || cmd_end == std::string::npos || cmd_end < cmd_start) {
        log_failure(test_name, "failed to locate command substitution range");
        attrbuf_free(attrs);
        return false;
    }
    size_t cmd_length = (cmd_end == std::string::npos) ? 0 : (cmd_end - cmd_start + 1);

    size_t var_start = input.find("$USER");
    if (var_start == std::string::npos) {
        log_failure(test_name, "failed to locate $USER token");
        attrbuf_free(attrs);
        return false;
    }
    size_t var_length = std::string("$USER").size();

    bool ok =
        expect_style_range(attrs, env->bbcode, cmd_start, cmd_length, "cjsh-command-substitution",
                           test_name, "$(...) should be highlighted as command substitution") &&
        expect_style_range(attrs, env->bbcode, var_start, var_length, "cjsh-variable", test_name,
                           "$USER should be highlighted as variable");

    attrbuf_free(attrs);
    return ok;
}

static bool test_function_definition_highlighting() {
    const char* test_name = "function_definition_highlighting";
    const std::string input = "myfunc() { echo hi; }";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t brace_pos = input.find('{');
    if (brace_pos == std::string::npos) {
        log_failure(test_name, "failed to locate opening brace");
        attrbuf_free(attrs);
        return false;
    }
    bool ok = expect_style_range(attrs, env->bbcode, 0, 6, "cjsh-function-definition", test_name,
                                 "function name should be highlighted") &&
              expect_style_range(attrs, env->bbcode, 6, 2, "cjsh-function-definition", test_name,
                                 "function parentheses should be highlighted") &&
              expect_style_range(attrs, env->bbcode, brace_pos, 1, "cjsh-operator", test_name,
                                 "opening brace should be highlighted as operator");

    attrbuf_free(attrs);
    return ok;
}

static bool test_assignment_value_highlighting() {
    const char* test_name = "assignment_value_highlighting";
    const std::string input = "FOO=bar";
    return expect_assignment_style(test_name, input, 3, "cjsh-assignment-value",
                                   "bar should be highlighted as assignment value");
}

static bool test_arithmetic_substitution_highlighting() {
    const char* test_name = "arithmetic_substitution_highlighting";
    const std::string input = "echo $((1 + 2))";
    return expect_wrapped_input_style(test_name, input, "$((", "))", "cjsh-arithmetic",
                                      "failed to locate arithmetic substitution range",
                                      "arithmetic substitution should be highlighted");
}

static bool test_backtick_command_substitution_highlighting() {
    const char* test_name = "backtick_command_substitution_highlighting";
    const std::string input = "echo `date +%s`";
    return expect_delimited_input_style(test_name, input, '`', "cjsh-command-substitution",
                                        "failed to locate backtick substitution range",
                                        "backtick command substitution should be highlighted");
}

static bool test_history_expansion_highlighting() {
    const char* test_name = "history_expansion_highlighting";
    const std::string input = "echo !! && echo !$";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t bang_bang = input.find("!!");
    size_t bang_dollar = input.find("!$");
    if (bang_bang == std::string::npos || bang_dollar == std::string::npos) {
        log_failure(test_name, "failed to locate history expansion tokens");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, bang_bang, 2, "cjsh-history-expansion",
                                 test_name, "!! should be highlighted as history expansion") &&
              expect_style_range(attrs, env->bbcode, bang_dollar, 2, "cjsh-history-expansion",
                                 test_name, "!$ should be highlighted as history expansion");

    attrbuf_free(attrs);
    return ok;
}

static bool test_operator_separator_highlighting() {
    const char* test_name = "operator_separator_highlighting";
    const std::string input = "echo ok && echo more || echo last";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t and_pos = input.find("&&");
    size_t or_pos = input.find("||");
    if (and_pos == std::string::npos || or_pos == std::string::npos) {
        log_failure(test_name, "failed to locate command separators");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, and_pos, 2, "cjsh-operator", test_name,
                                 "&& should be highlighted as operator") &&
              expect_style_range(attrs, env->bbcode, or_pos, 2, "cjsh-operator", test_name,
                                 "|| should be highlighted as operator");

    attrbuf_free(attrs);
    return ok;
}

static bool test_append_redirection_operator_highlighting() {
    const char* test_name = "append_redirection_operator_highlighting";
    const std::string input = "echo hi >> out.txt";
    return expect_input_style(test_name, input, ">>", "cjsh-operator",
                              "failed to locate append redirection operator",
                              ">> should be highlighted as operator");
}

static bool test_here_string_operator_highlighting() {
    const char* test_name = "here_string_operator_highlighting";
    const std::string input = "cat <<< EOF";
    return expect_input_style(test_name, input, "<<<", "cjsh-operator",
                              "failed to locate here-string operator",
                              "<<< should be highlighted as operator");
}

static bool test_background_operator_highlighting() {
    const char* test_name = "background_operator_highlighting";
    const std::string input = "sleep 1 & echo done";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t amp_pos = input.find('&');
    if (amp_pos == std::string::npos) {
        log_failure(test_name, "failed to locate background operator");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, amp_pos, 1, "cjsh-operator", test_name,
                                 "& should be highlighted as operator");

    attrbuf_free(attrs);
    return ok;
}

static bool test_option_glob_redirection_highlighting() {
    const char* test_name = "option_glob_redirection_highlighting";
    const std::string input = "ls -la *.cpp > out.txt";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t option_pos = input.find("-la");
    size_t glob_pos = input.find("*.cpp");
    size_t redir_pos = input.find("> ");
    if (option_pos == std::string::npos || glob_pos == std::string::npos ||
        redir_pos == std::string::npos) {
        log_failure(test_name, "failed to locate option/glob/redirection tokens");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, option_pos, 3, "cjsh-option", test_name,
                                 "-la should be highlighted as option") &&
              expect_style_range(attrs, env->bbcode, glob_pos, 5, "cjsh-glob-pattern", test_name,
                                 "*.cpp should be highlighted as glob pattern") &&
              expect_style_range(attrs, env->bbcode, redir_pos, 1, "cjsh-operator", test_name,
                                 "> should be highlighted as operator");

    attrbuf_free(attrs);
    return ok;
}

static bool test_keyword_argument_highlighting() {
    const char* test_name = "keyword_argument_highlighting";
    const std::string input = "echo if then fi";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t if_pos = input.find("if");
    size_t then_pos = input.find("then");
    size_t fi_pos = input.rfind("fi");
    if (if_pos == std::string::npos || then_pos == std::string::npos ||
        fi_pos == std::string::npos) {
        log_failure(test_name, "failed to locate keyword tokens");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, if_pos, 2, "cjsh-keyword", test_name,
                                 "if should be highlighted as keyword") &&
              expect_style_range(attrs, env->bbcode, then_pos, 4, "cjsh-keyword", test_name,
                                 "then should be highlighted as keyword") &&
              expect_style_range(attrs, env->bbcode, fi_pos, 2, "cjsh-keyword", test_name,
                                 "fi should be highlighted as keyword");

    attrbuf_free(attrs);
    return ok;
}

static bool test_split_unknown_command_fragment_highlighting() {
    const char* test_name = "split_unknown_command_fragment_highlighting";
    const std::string input = "e cho";
    return expect_split_unknown_command(
        test_name, input, "e", "cho", "failed to locate split command fragments",
        "second split command fragment should be highlighted as unknown");
}

static bool test_split_unknown_command_fragment_highlighting_with_gap() {
    const char* test_name = "split_unknown_command_fragment_highlighting_with_gap";
    const std::string input = "pri tf";
    return expect_split_unknown_command(
        test_name, input, "pri", "tf", "failed to locate split command fragments with gap",
        "second split command fragment should be highlighted as unknown");
}

static bool test_split_unknown_command_fragment_highlighting_with_known_second_token() {
    const char* test_name = "split_unknown_command_fragment_highlighting_with_known_second_token";
    if (shell == nullptr) {
        log_failure(test_name, "shell instance is not initialized");
        return false;
    }

    auto original_aliases = shell->get_aliases();
    auto updated_aliases = original_aliases;
    updated_aliases["code"] = "echo known-code-fragment";
    updated_aliases["opencode"] = "echo merged-command";
    shell->set_aliases(updated_aliases);

    const std::string input = "ope code";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        shell->set_aliases(original_aliases);
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        shell->set_aliases(original_aliases);
        return false;
    }

    size_t first_pos = input.find("ope");
    size_t second_pos = input.find("code");
    if (first_pos == std::string::npos || second_pos == std::string::npos) {
        log_failure(test_name, "failed to locate split command fragments");
        attrbuf_free(attrs);
        shell->set_aliases(original_aliases);
        return false;
    }

    bool ok =
        expect_style_range(attrs, env->bbcode, first_pos, 3, "cjsh-unknown-command", test_name,
                           "first split command fragment should be highlighted as unknown") &&
        expect_style_range(
            attrs, env->bbcode, second_pos, 4, "cjsh-unknown-command", test_name,
            "known second fragment should still be highlighted as unknown in a split typo");

    attrbuf_free(attrs);
    shell->set_aliases(original_aliases);
    return ok;
}

static bool test_split_command_path_changes_between_highlights() {
    const char* test_name = "split_command_path_changes_between_highlights";
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() / ("cjsh_highlight_path_" + std::to_string(suffix));
    const fs::path populated = root / "populated";
    const fs::path empty = root / "empty";
    fs::create_directories(populated);
    fs::create_directories(empty);
    const fs::path executable = populated / "auditXfragment";
    std::ofstream(executable) << "#!/bin/sh\n";
    fs::permissions(executable, fs::perms::owner_read | fs::perms::owner_exec);

    const std::string original_path = cjsh_env::get_shell_variable_value("PATH");
    // Cross both the adaptive prefix-index threshold and the bounded result
    // cache. The final matches must still work after many unsuccessful lookups.
    std::string input;
    for (size_t i = 0; i < 192; ++i) {
        input += "missing" + std::to_string(i) + " word; ";
    }
    input += "audit fragment; audit fragment; blocked blockedword; wide wideword";
    std::ofstream(populated / "blockedXblockedword") << "not executable\n";
    const fs::path wide = populated / "wideXXwideword";
    std::ofstream(wide) << "#!/bin/sh\n";
    fs::permissions(wide, fs::perms::owner_read | fs::perms::owner_exec);
    ic_env_t* env = ensure_env(test_name);
    bool ok = env != nullptr;
    for (const auto& path : {populated, empty, populated}) {
        (void)cjsh_env::set_shell_variable_value("PATH", path.string());
        attrbuf_t* attrs = highlight_input(input, test_name);
        if (attrs == nullptr || env == nullptr) {
            ok = false;
        } else {
            for (size_t pos = input.find("fragment"); pos != std::string::npos;
                 pos = input.find("fragment", pos + 1)) {
                if (path == populated) {
                    ok = expect_style_range(attrs, env->bbcode, pos, 8, "cjsh-unknown-command",
                                            test_name,
                                            "both split fragments should see PATH candidates") &&
                         ok;
                } else {
                    ok = expect_not_style_range(attrs, env->bbcode, pos, 8, "cjsh-unknown-command",
                                                test_name,
                                                "a new highlight must see the changed PATH") &&
                         ok;
                }
            }
            for (const std::string word : {"blockedword", "wideword"}) {
                ok = expect_not_style_range(
                         attrs, env->bbcode, input.find(word), word.size(), "cjsh-unknown-command",
                         test_name, "prefix search must reject nonexecutables and two-byte gaps") &&
                     ok;
            }
        }
        if (attrs != nullptr) {
            attrbuf_free(attrs);
        }
    }
    (void)cjsh_env::set_shell_variable_value("PATH", original_path);
    cjsh_filesystem::reset_path_hash();
    std::error_code ec;
    fs::remove_all(root, ec);
    return ok;
}

static bool test_quoted_command_paths() {
    const char* test_name = "quoted_command_paths";
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() / ("cjsh_quoted_command_" + std::to_string(suffix));
    fs::create_directories(root);
    const fs::path original_cwd = fs::current_path();
    fs::current_path(root);
    fs::create_directory(root / "~");
    const std::vector<fs::path> executables = {
        root / "Start VM.command", root / "~" / "Start VM.command", root / "Back\\ slash.command"};
    for (const auto& executable : executables) {
        std::ofstream(executable) << "#!/bin/sh\n";
        fs::permissions(executable, fs::perms::owner_read | fs::perms::owner_exec);
    }

    ic_env_t* env = ensure_env(test_name);
    bool ok = env != nullptr;
    const auto unfinished =
        command_analysis::classify_command_token(R"(./"Start VM.command)", 0, shell.get(), {});
    if (unfinished.known) {
        log_failure(test_name, "An open quote must preserve the original path text.");
        ok = false;
    }
    const std::vector<std::string> commands = {
        R"(./"Start VM.command")",
        R"(./'Start VM.command')",
        R"(./Start\ VM.command)",
        R"("./Start VM.command")",
        root.string() + R"(/Start\ VM.command)",
        R"("~/Start VM.command")",
        R"(./"Back\ slash.command")",
    };
    for (bool exists : {true, false}) {
        if (!exists) {
            for (const auto& executable : executables) {
                fs::remove(executable);
            }
        }
        for (const auto& command : commands) {
            attrbuf_t* attrs = highlight_input(command + " ; exit;", test_name);
            if (attrs == nullptr || env == nullptr) {
                ok = false;
            } else {
                // String colors overlay quoted portions, but the unknown-command
                // underline must depend on whether the decoded path exists.
                for (size_t i = 0; i < command.size(); ++i) {
                    const attr_t actual = attrbuf_attr_at(attrs, static_cast<ssize_t>(i));
                    if ((actual.x.underline == IC_ON) == exists) {
                        log_failure(test_name,
                                    "quoted and escaped paths have incorrect underlines");
                        ok = false;
                        break;
                    }
                }
            }
            if (attrs != nullptr) {
                attrbuf_free(attrs);
            }
        }
    }
    fs::current_path(original_cwd);
    std::error_code ec;
    fs::remove_all(root, ec);
    return ok;
}

static bool test_redraw_lookup_cache_refresh() {
    const char* test_name = "redraw_lookup_cache_refresh";
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() / ("cjsh_redraw_cache_" + std::to_string(suffix));
    fs::create_directories(root);
    const fs::path target = root / "target";
    const std::string token = target.string();
    // cd needs an existing path, so a missing argument keeps the error style.
    const std::string input = token + "; cd " + token + " " + token + "; " + token;
    ic_env_t* env = ensure_env(test_name);
    bool ok = env != nullptr;
    // Reuse tokens within a redraw, but observe creation, type changes and deletion
    // on the next callback without a PATH change or explicit invalidation.
    for (int phase = 0; phase < 4; ++phase) {
        if (phase == 1) {
            std::ofstream(target) << "content\n";
        } else if (phase == 2) {
            fs::remove(target);
            fs::create_directory(target);
        } else if (phase == 3) {
            fs::remove(target);
        }
        attrbuf_t* attrs = highlight_input(input, test_name);
        if (attrs == nullptr || env == nullptr) {
            ok = false;
        } else {
            const char* command_style =
                phase == 0 || phase == 3 ? "cjsh-unknown-command" : "cjsh-system";
            const char* argument_style = phase == 1   ? "cjsh-file-argument"
                                         : phase == 2 ? "cjsh-path-exists"
                                                      : "cjsh-path-not-exists";
            size_t occurrence = 0;
            for (size_t pos = input.find(token); pos != std::string::npos;
                 pos = input.find(token, pos + token.size()), ++occurrence) {
                ok = expect_style_range(
                         attrs, env->bbcode, pos, token.size(),
                         occurrence == 0 || occurrence == 3 ? command_style : argument_style,
                         test_name, "redraw must refresh repeated path lookups") &&
                     ok;
            }
        }
        if (attrs != nullptr) {
            attrbuf_free(attrs);
        }
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    return ok;
}

static bool test_missing_path_style_only_where_required() {
    const char* test_name = "missing_path_style_only_where_required";
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() / ("cjsh_missing_path_" + std::to_string(suffix));
    fs::create_directories(root / "docs");
    std::ofstream(root / "docs" / "guide.md") << "guide\n";
    const fs::path original_cwd = fs::current_path();
    fs::current_path(root);

    struct Case {
        std::string input;
        std::string token;
        const char* style;
        bool styled;
    };
    // Words with a slash are often not paths, and output files do not exist yet.
    const std::vector<Case> cases = {
        {"git checkout -b feature/new-ui", "feature/new-ui", "cjsh-path-not-exists", false},
        {"git log origin/main", "origin/main", "cjsh-path-not-exists", false},
        {"curl https://example.com/x", "https://example.com/x", "cjsh-path-not-exists", false},
        {"sed 's/a/b/' file", "'s/a/b/'", "cjsh-path-not-exists", false},
        {"cc -o build/out main.c", "build/out", "cjsh-path-not-exists", false},
        {"tar -czf out/src.tar.gz src", "out/src.tar.gz", "cjsh-path-not-exists", false},
        {"./configure --prefix=/opt/x", "--prefix=/opt/x", "cjsh-path-not-exists", false},
        {"cat docs/g", "docs/g", "cjsh-path-not-exists", false},
        {"cat docs/guide.md", "docs/guide.md", "cjsh-file-argument", true},
        {"cat docs", "docs", "cjsh-path-exists", true},
        {"cd missing/dir", "missing/dir", "cjsh-path-not-exists", true},
        {"pushd missing/dir", "missing/dir", "cjsh-path-not-exists", true},
        {"source missing.sh", "missing.sh", "cjsh-path-not-exists", true},
        {". missing.sh", "missing.sh", "cjsh-path-not-exists", true},
        {"cat < missing.txt", "missing.txt", "cjsh-path-not-exists", true},
        {"cat <missing.txt; ls", "missing.txt", "cjsh-path-not-exists", true},
        {"cat < docs/guide.md", "docs/guide.md", "cjsh-file-argument", true},
        {"cat < \"$f/x\"", "$f/x", "cjsh-path-not-exists", false},
        {"cat <<< x/y", "x/y", "cjsh-path-not-exists", false},
        {"cat > missing.txt", "missing.txt", "cjsh-path-not-exists", false},
        {"./missing-script arg", "./missing-script", "cjsh-unknown-command", true},
    };
    bool ok = true;
    for (const auto& test_case : cases) {
        HighlightedInput highlighted(test_case.input, test_name);
        if (!highlighted) {
            ok = false;
            break;
        }
        const size_t pos = test_case.input.find(test_case.token);
        ok &= test_case.styled
                  ? expect_style_range(highlighted.attrs(), highlighted.bbcode(), pos,
                                       test_case.token.size(), test_case.style, test_name,
                                       test_case.input.c_str())
                  : expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), pos,
                                           test_case.token.size(), test_case.style, test_name,
                                           test_case.input.c_str());
    }
    fs::current_path(original_cwd);
    std::error_code ec;
    fs::remove_all(root, ec);
    return ok;
}

static bool test_unknown_command_argument_not_marked_as_unknown_command() {
    const char* test_name = "unknown_command_argument_not_marked_as_unknown_command";
    const std::string unknown_command = "definitelynotrealcmd";
    const std::string argument = "__cjsh_argument_token__";
    const std::string input = unknown_command + " " + argument;
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t command_pos = input.find(unknown_command);
    size_t argument_pos = input.find(argument);
    if (command_pos == std::string::npos || argument_pos == std::string::npos) {
        log_failure(test_name, "failed to locate command and argument tokens");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, command_pos, unknown_command.size(),
                                 "cjsh-unknown-command", test_name,
                                 "unknown command should be highlighted as unknown") &&
              expect_not_style_range(
                  attrs, env->bbcode, argument_pos, argument.size(), "cjsh-unknown-command",
                  test_name, "ordinary argument should not be highlighted as unknown command");

    attrbuf_free(attrs);
    return ok;
}

static bool test_redirection_target_not_marked_as_unknown_command() {
    const char* test_name = "redirection_target_not_marked_as_unknown_command";
    const std::string input = "echo hello > pipe";
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }

    const size_t command_pos = input.find("echo");
    const size_t redirection_pos = input.find('>');
    const size_t target_pos = input.find("pipe");
    if (command_pos == std::string::npos || redirection_pos == std::string::npos ||
        target_pos == std::string::npos) {
        log_failure(test_name, "failed to locate command, redirection, and target tokens");
        return false;
    }

    bool ok = expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), command_pos, 4,
                                     "cjsh-unknown-command", test_name,
                                     "known command should not be highlighted as unknown") &&
              expect_style_range(highlighted.attrs(), highlighted.bbcode(), redirection_pos, 1,
                                 "cjsh-operator", test_name,
                                 "redirection operator should be highlighted") &&
              expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), target_pos, 4,
                                     "cjsh-unknown-command", test_name,
                                     "redirection target should not be highlighted as unknown");

    return ok;
}

static bool test_braced_variable_highlighting() {
    const char* test_name = "braced_variable_highlighting";
    const std::string input = "echo ${HOME}";
    return expect_input_style(test_name, input, "${HOME}", "cjsh-variable",
                              "failed to locate braced variable",
                              "${HOME} should be highlighted as variable");
}

static bool test_braced_variable_default_highlighting() {
    const char* test_name = "braced_variable_default_highlighting";
    const std::string input = "echo ${VAR:-default}";
    return expect_input_style(test_name, input, "${VAR:-default}", "cjsh-variable",
                              "failed to locate braced default variable",
                              "${VAR:-default} should be highlighted as variable");
}

static bool test_nested_command_substitution_highlighting() {
    const char* test_name = "nested_command_substitution_highlighting";
    const std::string input = "echo $(echo $(date))";
    return expect_command_substitution_style(test_name, input,
                                             "failed to locate nested command substitution range",
                                             "nested command substitution should be highlighted");
}

static bool test_history_expansion_modifier_highlighting() {
    const char* test_name = "history_expansion_modifier_highlighting";
    for (const char* event : {"!!:p", "!#", "!?word?", "!42:2-3:h", "!-12:$",
                              "!cmd.name:gs/old/new/", "!_cmd:s:old:new:"}) {
        const auto input = std::string("echo ") + event + " suffix";
        HighlightedInput highlighted(input, test_name);
        if (!highlighted ||
            !expect_style_range(highlighted.attrs(), highlighted.bbcode(), 5,
                                std::string(event).size(), "cjsh-history-expansion", test_name,
                                event) ||
            !expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), input.find("suffix"),
                                    6, "cjsh-history-expansion", test_name, event)) {
            return false;
        }
    }
    return expect_input_style(test_name, "echo '!?word?'", "!?word?", "cjsh-string",
                              "missing quoted event", "single quotes preserve the string style") &&
           expect_input_style(test_name, "echo ok # !?word?", "!?word?", "cjsh-comment",
                              "missing comment event", "comments preserve the comment style");
}

static bool test_history_expansion_caret_highlighting() {
    const char* test_name = "history_expansion_caret_highlighting";
    const std::string input = "^old^new^";
    bool ok = false;
    {
        HighlightedInput highlighted(input, test_name);
        if (!highlighted) {
            return false;
        }
        ok = expect_style_range(
            highlighted.attrs(), highlighted.bbcode(), 0, input.size(), "cjsh-history-expansion",
            test_name, "caret history expansion should be highlighted as history expansion");
    }
    auto original_aliases = shell->get_aliases();
    auto updated_aliases = original_aliases;
    updated_aliases[input] = "echo alias";
    shell->set_aliases(updated_aliases);
    attrbuf_t* attrs = highlight_input("  " + input, test_name);
    shell->set_aliases(original_aliases);
    if (attrs == nullptr) {
        return false;
    }
    ok = expect_style_range(attrs, ic_get_env()->bbcode, 2, input.size(), "cjsh-builtin", test_name,
                            "indented caret alias should retain command styling") &&
         ok;
    attrbuf_free(attrs);
    return ok;
}

static bool test_compound_redirection_operator_highlighting() {
    const char* test_name = "compound_redirection_operator_highlighting";
    const std::string input = "echo hi 2>&1";
    return expect_input_style(test_name, input, "2>&1", "cjsh-operator",
                              "failed to locate compound redirection operator",
                              "2>&1 should be highlighted as operator");
}

static bool test_comparison_operator_highlighting() {
    const char* test_name = "comparison_operator_highlighting";
    const std::string input = "test 1 -eq 1";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t op_pos = input.find("-eq");
    if (op_pos == std::string::npos) {
        log_failure(test_name, "failed to locate comparison operator");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, op_pos, 3, "cjsh-operator", test_name,
                                 "-eq should be highlighted as operator");

    attrbuf_free(attrs);
    return ok;
}

static bool test_escaped_quote_string_highlighting() {
    const char* test_name = "escaped_quote_string_highlighting";
    const std::string input = "echo \"a\\\"b\"";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t quote_pos = input.find('"');
    if (quote_pos == std::string::npos) {
        log_failure(test_name, "failed to locate quoted string");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, quote_pos, 6, "cjsh-string", test_name,
                                 "quoted string with escape should be highlighted");

    attrbuf_free(attrs);
    return ok;
}

static bool test_double_quoted_string_highlighting() {
    const char* test_name = "double_quoted_string_highlighting";
    const std::string input = "echo \"hello world\"";
    return expect_delimited_input_style(test_name, input, '"', "cjsh-string",
                                        "failed to locate double-quoted string",
                                        "double-quoted string should be highlighted");
}

static bool test_single_quoted_string_highlighting() {
    const char* test_name = "single_quoted_string_highlighting";
    const std::string input = "echo 'literal $HOME'";
    return expect_delimited_input_style(test_name, input, '\'', "cjsh-string",
                                        "failed to locate single-quoted string",
                                        "single-quoted string should be highlighted");
}

static bool test_nested_quote_string_highlighting() {
    const char* test_name = "nested_quote_string_highlighting";
    const std::string input = "echo \"she said 'hi'\"";
    return expect_delimited_input_style(test_name, input, '"', "cjsh-string",
                                        "failed to locate nested-quote string",
                                        "nested-quote string should be highlighted");
}

static bool test_bracket_glob_highlighting() {
    const char* test_name = "bracket_glob_highlighting";
    const std::string input = "echo file[0-9].txt";
    return expect_input_style(test_name, input, "file[0-9].txt", "cjsh-glob-pattern",
                              "failed to locate bracket glob token",
                              "bracket glob should be highlighted as glob pattern");
}

static bool test_brace_glob_highlighting() {
    const char* test_name = "brace_glob_highlighting";
    const std::string input = "echo {foo,bar}.txt";
    return expect_input_style(test_name, input, "{foo,bar}.txt", "cjsh-glob-pattern",
                              "failed to locate brace glob token",
                              "brace glob should be highlighted as glob pattern");
}

static bool test_case_pattern_highlighting() {
    const char* test_name = "case_pattern_highlighting";
    const std::string pattern = "*[!0123456789]*";
    const std::vector<std::string> inputs = {
        "case \"$limit\" in ''|" + pattern + ") : ;; esac",
        "case \"$limit\" in\n    ''|" + pattern + ") : ;;\nesac",
        "case \"$limit\" in\n    ''|" + pattern + ")",
    };
    bool ok = true;
    for (const std::string& input : inputs) {
        HighlightedInput highlighted(input, test_name);
        if (!highlighted) {
            return false;
        }
        const size_t pattern_start = input.find(pattern);
        ok = expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), pattern_start,
                                    pattern.size(), "cjsh-unknown-command", test_name,
                                    "case patterns must not use unknown-command styling") &&
             ok;
    }

    const std::string unknown = "cjsh_nested_case_missing_command";
    const std::string nested = "case x in x) case y in y) " + unknown + " ;; esac ;; esac";
    HighlightedInput highlighted(nested, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t unknown_start = nested.find(unknown);
    ok = expect_style_range(highlighted.attrs(), highlighted.bbcode(), unknown_start,
                            unknown.size(), "cjsh-unknown-command", test_name,
                            "nested case bodies must retain unknown-command styling") &&
         ok;

    const std::string empty_case = "case x in esac; cjsh_empty_case_highlight_command";
    HighlightedInput empty_case_highlighted(empty_case, test_name);
    if (!empty_case_highlighted) {
        return false;
    }
    const std::string empty_unknown = "cjsh_empty_case_highlight_command";
    const size_t empty_unknown_start = empty_case.find(empty_unknown);
    ok = expect_style_range(empty_case_highlighted.attrs(), empty_case_highlighted.bbcode(),
                            empty_unknown_start, empty_unknown.size(), "cjsh-unknown-command",
                            test_name, "commands after an empty case retain unknown styling") &&
         ok;

    const std::string esac_pattern = "case esac in (esac) cjsh_esac_pattern_command ;; esac";
    HighlightedInput esac_pattern_highlighted(esac_pattern, test_name);
    if (!esac_pattern_highlighted) {
        return false;
    }
    const size_t pattern_esac_start = esac_pattern.find("(esac)") + 1;
    ok = expect_not_style_range(esac_pattern_highlighted.attrs(), esac_pattern_highlighted.bbcode(),
                                pattern_esac_start, 4, "cjsh-unknown-command", test_name,
                                "parenthesized esac is a case pattern") &&
         ok;
    const std::string esac_unknown = "cjsh_esac_pattern_command";
    const size_t esac_unknown_start = esac_pattern.find(esac_unknown);
    return expect_style_range(esac_pattern_highlighted.attrs(), esac_pattern_highlighted.bbcode(),
                              esac_unknown_start, esac_unknown.size(), "cjsh-unknown-command",
                              test_name,
                              "commands after parenthesized esac retain unknown styling") &&
           ok;
}

static bool test_case_pattern_brace_highlighting() {
    const char* test_name = "case_pattern_brace_highlighting";
    const std::string input = "case x in\n    ''|*[!0-9]*) : ;;\n    (x) : ;;\nesac\n)";
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const attr_t error = bbcode_style(highlighted.bbcode(), "ic-error");
    highlight_match_braces(input.c_str(), highlighted.attrs(), static_cast<ssize_t>(input.size()),
                           "()[]{}", bbcode_style(highlighted.bbcode(), "ic-bracematch"), error);

    for (const size_t offset :
         {input.find(')'), input.find('('), input.find(") :", input.find('('))}) {
        const attr_t style = attrbuf_attr_at(highlighted.attrs(), static_cast<ssize_t>(offset));
        EXPECT_TRUE(style.x.color != error.x.color, test_name,
                    "Keep brace errors off case pattern delimiters");
    }
    const attr_t unmatched =
        attrbuf_attr_at(highlighted.attrs(), static_cast<ssize_t>(input.size() - 1));
    EXPECT_TRUE(unmatched.x.color == error.x.color, test_name,
                "Keep the error on an unmatched parenthesis");
    return true;
}

static bool test_single_quoted_brace_highlighting() {
    const char* test_name = "single_quoted_brace_highlighting";
    const std::string input = "awk '[}' $'[}'";
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    highlight_match_braces(input.c_str(), highlighted.attrs(), static_cast<ssize_t>(input.size()),
                           "()[]{}", bbcode_style(highlighted.bbcode(), "ic-bracematch"),
                           bbcode_style(highlighted.bbcode(), "ic-error"));

    const size_t offsets[] = {input.find('}'), input.rfind('}')};
    return std::all_of(std::begin(offsets), std::end(offsets), [&](size_t offset) {
        return expect_style_range(highlighted.attrs(), highlighted.bbcode(), offset, 1,
                                  "cjsh-string", test_name, "Keep the string style on the brace");
    });
}

static bool test_clipped_command_highlighting() {
    const char* test_name = "clipped_command_highlighting";
    std::string input;
    for (size_t i = 0; i < 600; ++i) {
        input += ":\n";
    }
    input += "cjsh_missing_command; local_fn() { :; }; local_fn --example";
    const auto call = static_cast<ssize_t>(input.rfind("local_fn"));
    const auto option = static_cast<ssize_t>(input.rfind("--example"));
    HighlightedInput highlighted(input, test_name, call + 2, call + 5);
    HighlightedInput next_view(input, test_name, option, option + 9);
    return highlighted && attr_is_none(attrbuf_attr_at(highlighted.attrs(), 0)) &&
           expect_style_range(highlighted.attrs(), highlighted.bbcode(), call + 2, 3,
                              "cjsh-builtin", test_name,
                              "A visible call uses the preceding definition") &&
           attr_is_none(attrbuf_attr_at(highlighted.attrs(), option)) && next_view &&
           expect_style_range(next_view.attrs(), next_view.bbcode(), option, 9, "cjsh-option",
                              test_name, "The current viewport controls the visible range");
}

static bool test_function_definition_in_script_highlighting() {
    const char* test_name = "function_definition_in_script_highlighting";
    const std::string function = "same_digits";
    const std::string unknown = "cjsh_function_body_missing_command";
    const std::string input =
        "limit=1\n" + function + "() { :; " + unknown + "; }\n" + function + " --check ";
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    const size_t definition = input.find(function);
    const size_t call = input.find(function, definition + function.size());
    const size_t option = input.find("--check", call + function.size());
    const size_t unknown_start = input.find(unknown);
    bool ok =
        expect_style_range(highlighted.attrs(), highlighted.bbcode(), definition, function.size(),
                           "cjsh-function-definition", test_name,
                           "function definitions inside a script use function styling") &&
        expect_style_range(highlighted.attrs(), highlighted.bbcode(), call, function.size(),
                           "cjsh-builtin", test_name,
                           "a function declared in the input is known at later calls") &&
        expect_style_range(highlighted.attrs(), highlighted.bbcode(), option, 7, "cjsh-option",
                           test_name, "function arguments retain option styling") &&
        expect_style_range(highlighted.attrs(), highlighted.bbcode(), unknown_start, unknown.size(),
                           "cjsh-unknown-command", test_name,
                           "unknown commands inside a function body remain unknown");

    const std::string first_input = function + "() { " + unknown + "; }\n" + function + " ";
    HighlightedInput first_highlighted(first_input, test_name);
    if (!first_highlighted) {
        return false;
    }
    const size_t first_unknown = first_input.find(unknown);
    const size_t first_call = first_input.find(function, function.size());
    bool first_ok =
        expect_style_range(first_highlighted.attrs(), first_highlighted.bbcode(), 0,
                           function.size(), "cjsh-function-definition", test_name,
                           "a function-first script retains definition styling") &&
        expect_style_range(first_highlighted.attrs(), first_highlighted.bbcode(), first_call,
                           function.size(), "cjsh-builtin", test_name,
                           "a function-first script highlights later function calls") &&
        expect_style_range(first_highlighted.attrs(), first_highlighted.bbcode(), first_unknown,
                           unknown.size(), "cjsh-unknown-command", test_name,
                           "a function-first script still highlights unknown body commands") &&
        ok;
    const std::string keyword_function = "function f { :; }\nf";
    HighlightedInput keyword_highlighted(keyword_function, test_name);
    if (!keyword_highlighted) {
        return false;
    }
    const size_t keyword_name = keyword_function.find(' ') + 1;
    const size_t keyword_call = keyword_function.size() - 1;
    return expect_style_range(keyword_highlighted.attrs(), keyword_highlighted.bbcode(),
                              keyword_name, 1, "cjsh-function-definition", test_name,
                              "the function keyword does not shift the function name range") &&
           expect_style_range(keyword_highlighted.attrs(), keyword_highlighted.bbcode(),
                              keyword_call, 1, "cjsh-builtin", test_name,
                              "keyword-form function calls are known") &&
           first_ok;
}

static bool test_heredoc_operator_highlighting() {
    const char* test_name = "heredoc_operator_highlighting";
    const std::string input = "cat << EOF";
    return expect_input_style(test_name, input, "<<", "cjsh-operator",
                              "failed to locate heredoc operator",
                              "<< should be highlighted as operator");
}

static bool test_heredoc_delimiter_highlighting() {
    const char* test_name = "heredoc_delimiter_highlighting";
    struct Case {
        std::string input;
        std::string opening;
        std::string closing;
    };
    const Case cases[] = {
        {"cat << EOF\nhello\nEOF", "EOF", "EOF"},
        {"cat <<EOF", "EOF", ""},
        {"cat <<'EOF'\nhello\nEOF\necho done", "'EOF'", "EOF"},
        {"cat <<\"END TEXT\"\nhello\nEND TEXT", "\"END TEXT\"", "END TEXT"},
        {"cat <<E\"O\"F\nhello\nEOF", "E\"O\"F", "EOF"},
        {"cat <<\\EOF\nhello\nEOF", "\\EOF", "EOF"},
        {"cat <<-EOF\n\thello\n\tEOF", "EOF", "EOF"},
        {"cat <<EOF; echo ready\nhello\nEOF", "EOF", "EOF"},
        {"cat <<$END\nhello\n$END", "$END", "$END"},
        {"cat <<'#END'\nhello\n#END", "'#END'", "#END"},
        {"cat <<EOF\n' \" # <<NOT_A_DOC\nEOF", "EOF", "EOF"},
        {"cat <<EOF\nEOF extra\n EOF\nEOF", "EOF", "EOF"},
        {"cat <<EOF\nunfinished body", "EOF", ""},
        {"f() { cat <<EOF\nhello\nEOF\n}", "EOF", "EOF"},
        {"cat <<EOF \\\n; echo ready\nhello\nEOF", "EOF", "EOF"},
    };
    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        return false;
    }
    bool ok = true;
    for (const auto& test : cases) {
        attrbuf_t* attrs = highlight_input(test.input, test_name);
        if (attrs == nullptr) {
            return false;
        }
        ok &= expect_style_range(attrs, env->bbcode, test.input.find(test.opening),
                                 test.opening.size(), "cjsh-heredoc-delimiter", test_name,
                                 "opening marker should use the heredoc delimiter style");
        if (!test.closing.empty()) {
            const bool closing_ok =
                expect_style_range(attrs, env->bbcode, test.input.rfind(test.closing),
                                   test.closing.size(), "cjsh-heredoc-delimiter", test_name,
                                   "closing marker should use the heredoc delimiter style");
            if (!closing_ok) {
                log_failure(test_name, test.input.c_str());
            }
            ok &= closing_ok;
        }
        attrbuf_free(attrs);
    }
    return ok;
}

static bool test_heredoc_delimiter_false_positives() {
    const char* test_name = "heredoc_delimiter_false_positives";
    const std::string inputs[] = {
        "echo '<<EOF'\nEOF",
        "echo \"<<EOF\"\nEOF",
        "echo ok # <<EOF\nEOF",
        "cat <<<EOF\nEOF",
        "echo $((1 << EOF))\nEOF",
        "((1 << EOF))\nEOF",
        "echo \\<\\<EOF\nEOF",
        "cat <<\nEOF",
        "cat << # EOF\nEOF",
        "cat <<'unfinished",
        "echo \"multiline\n<<EOF\"\nEOF",
    };
    return expect_each_highlighted_input(
        test_name, inputs, [&](const std::string& input, const HighlightedInput& highlighted) {
            return expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), 0,
                                          input.size(), "cjsh-heredoc-delimiter", test_name,
                                          "non-heredoc text must not receive delimiter styling");
        });
}
static bool test_heredoc_body_highlighting() {
    const char* test_name = "heredoc_body_highlighting";
    const std::string inputs[] = {
        "cat <<EOF\nEOF extra\n EOF\n\tEOF\n' # <<FAKE\nEOF\necho done",
        "cat <<-EOF\n EOF\n\tEOF extra\n' # <<FAKE\n\tEOF\necho done",
        "cat <<'EOF'\n$HOME $(date) !!\nEOF\necho done",
    };
    return expect_each_highlighted_input(
        test_name, inputs, [&](const std::string& input, const HighlightedInput& highlighted) {
            const size_t body_start = input.find('\n') + 1;
            const size_t closing = input.rfind("EOF");
            const size_t body_end = input.rfind('\n', closing) + 1;
            bool ok =
                expect_style_range(highlighted.attrs(), highlighted.bbcode(), body_start,
                                   body_end - body_start, "cjsh-string", test_name,
                                   "body text and nonmatching markers must not be shell commands");
            ok &= expect_style_range(highlighted.attrs(), highlighted.bbcode(), input.rfind("echo"),
                                     4, "cjsh-builtin", test_name,
                                     "normal highlighting should resume after the heredoc");
            return ok;
        });
}
static bool test_multiple_heredoc_delimiters() {
    const char* test_name = "multiple_heredoc_delimiters";
    const std::string input =
        "cat <<FIRST <<-SECOND\nSECOND\nFIRST\n\tSECOND\ncat <<THIRD\nFIRST\nTHIRD";
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }
    bool ok = true;
    for (const std::string marker : {"FIRST", "SECOND", "THIRD"}) {
        const size_t opening = input.find(marker);
        const size_t closing =
            marker == "FIRST" ? input.find("FIRST", opening + 1) : input.rfind(marker);
        ok &= expect_style_range(highlighted.attrs(), highlighted.bbcode(), opening, marker.size(),
                                 "cjsh-heredoc-delimiter", test_name,
                                 "each opening marker should be highlighted");
        ok &= expect_style_range(highlighted.attrs(), highlighted.bbcode(), closing, marker.size(),
                                 "cjsh-heredoc-delimiter", test_name,
                                 "closing markers should follow declaration order");
    }
    ok &= expect_not_style_range(highlighted.attrs(), highlighted.bbcode(),
                                 input.find("\nSECOND") + 1, 6, "cjsh-heredoc-delimiter", test_name,
                                 "a later delimiter inside an earlier body is ordinary text");
    ok &= expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), input.rfind("FIRST"), 5,
                                 "cjsh-heredoc-delimiter", test_name,
                                 "a previous delimiter inside a later body is ordinary text");
    return ok;
}

static bool test_nested_arithmetic_substitution_highlighting() {
    const char* test_name = "nested_arithmetic_substitution_highlighting";
    const std::string input = "echo $((1 + $(echo 2)))";
    return expect_wrapped_input_style(test_name, input, "$((", "))", "cjsh-arithmetic",
                                      "failed to locate nested arithmetic substitution",
                                      "nested arithmetic substitution should be highlighted");
}

static bool test_command_substitution_with_quotes_highlighting() {
    const char* test_name = "command_substitution_with_quotes_highlighting";
    const std::string input = "echo $(printf \"(x)\")";
    return expect_command_substitution_style(
        test_name, input, "failed to locate command substitution with quotes",
        "command substitution with quotes should be highlighted");
}

static bool test_braced_variable_index_highlighting() {
    const char* test_name = "braced_variable_index_highlighting";
    const std::string input = "echo ${arr[0]}";
    return expect_input_style(test_name, input, "${arr[0]}", "cjsh-variable",
                              "failed to locate braced variable index",
                              "${arr[0]} should be highlighted as variable");
}

static bool test_assignment_value_quoted_string_highlighting() {
    const char* test_name = "assignment_value_quoted_string_highlighting";
    const std::string input = "FOO=\"bar\"";
    return expect_assignment_style(test_name, input, 5, "cjsh-string",
                                   "quoted assignment value should be highlighted as string");
}

static bool test_parameter_expansion_operator_highlighting() {
    const char* test_name = "parameter_expansion_operator_highlighting";
    const std::string input = "echo ${VAR:=42}";
    return expect_input_style(test_name, input, "${VAR:=42}", "cjsh-variable",
                              "failed to locate parameter expansion",
                              "${VAR:=42} should be highlighted as variable");
}

static bool test_compound_redirection_close_highlighting() {
    const char* test_name = "compound_redirection_close_highlighting";
    const std::string input = "echo hi 2>&-";
    return expect_input_style(test_name, input, "2>&-", "cjsh-operator",
                              "failed to locate compound redirection close",
                              "2>&- should be highlighted as operator");
}

static bool test_arithmetic_parens_highlighting() {
    const char* test_name = "arithmetic_parens_highlighting";
    const std::vector<std::string> inputs = {
        "echo ((1+2))",
        "((second_min < first))",
        "if (( (product - first - second) % 9 || (first % 10 == 0 && second % 10 == 0) )); "
        "then :; fi",
    };
    return std::all_of(inputs.begin(), inputs.end(), [&](const std::string& input) {
        return expect_wrapped_input_style(test_name, input, "((", "))", "cjsh-arithmetic",
                                          "Find the arithmetic region",
                                          "Use only arithmetic styling for the region");
    });
}

static bool test_subshell_group_highlighting() {
    const char* test_name = "subshell_group_highlighting";
    const std::string input = "( echo $SHLVL )";
    attrbuf_t* attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }

    ic_env_t* env = ensure_env(test_name);
    if (env == nullptr) {
        attrbuf_free(attrs);
        return false;
    }

    size_t open_paren = input.find('(');
    size_t echo_pos = input.find("echo");
    size_t close_paren = input.rfind(')');
    if (open_paren == std::string::npos || echo_pos == std::string::npos ||
        close_paren == std::string::npos) {
        log_failure(test_name, "failed to locate subshell tokens");
        attrbuf_free(attrs);
        return false;
    }

    bool ok = expect_style_range(attrs, env->bbcode, open_paren, 1, "cjsh-operator", test_name,
                                 "opening parenthesis should be highlighted as operator") &&
              expect_style_range(attrs, env->bbcode, echo_pos, 4, "cjsh-builtin", test_name,
                                 "nested command should be highlighted as builtin") &&
              expect_style_range(attrs, env->bbcode, close_paren, 1, "cjsh-operator", test_name,
                                 "closing parenthesis should be highlighted as operator");

    attrbuf_free(attrs);
    return ok;
}

static bool test_subshell_tokens_known_to_validator() {
    const char* test_name = "subshell_tokens_known_to_validator";

    if (shell == nullptr) {
        log_failure(test_name, "shell instance is not initialized");
        return false;
    }

    const std::unordered_set<std::string> available_commands = shell->get_available_commands();
    bool open_paren_known =
        command_analysis::is_known_command_token("(", 0, shell.get(), available_commands);
    bool close_paren_known =
        command_analysis::is_known_command_token(")", 0, shell.get(), available_commands);

    EXPECT_TRUE(open_paren_known, test_name, "'(' should be treated as a known shell token");
    EXPECT_TRUE(close_paren_known, test_name, "')' should be treated as a known shell token");

    return true;
}

static bool test_c_style_for_header_command_boundary() {
    const char* test_name = "c_style_for_header_command_boundary";
    const std::string inputs[] = {"for ((i=0; i<3; i++)); do echo hi; done",
                                  "for ((;;)); do echo hi; done"};

    return std::all_of(std::begin(inputs), std::end(inputs), [&](const auto& input) {
        const std::string sanitized = command_analysis::sanitize_input_for_analysis(input);
        size_t first_semicolon = input.find(';');
        size_t expected_end = input.find("; do");
        if (first_semicolon == std::string::npos || expected_end == std::string::npos) {
            log_failure(test_name, "failed to locate expected semicolon positions");
            return false;
        }

        size_t cmd_end = command_analysis::find_command_end(sanitized, 0);
        EXPECT_TRUE(cmd_end != first_semicolon, test_name,
                    "command boundary should ignore semicolons inside ((...))");
        EXPECT_TRUE(cmd_end == expected_end, test_name,
                    "command boundary should stop at '; do' in C-style for header");

        auto separator = command_analysis::scan_command_separator(sanitized, cmd_end);
        EXPECT_TRUE(separator.length == 1 && separator.is_operator, test_name,
                    "'; do' separator should be recognized as an operator");
        return true;
    });
}

static bool expect_path_argument_styles(const char* test_name,
                                        const std::vector<std::string>& inputs,
                                        const char* expected_style, const char* expected_message,
                                        const char* forbidden_style = nullptr,
                                        const char* forbidden_message = nullptr) {
    return expect_each_highlighted_input(
        test_name, inputs,
        [&](const std::string& input, const HighlightedInput& highlighted) {
            const size_t argument_pos = input.find(' ') + 1;
            const size_t argument_length = input.size() - argument_pos;
            return expect_style_range(highlighted.attrs(), highlighted.bbcode(), argument_pos,
                                      argument_length, expected_style, test_name,
                                      expected_message) &&
                   (forbidden_style == nullptr ||
                    expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), argument_pos,
                                           argument_length, forbidden_style, test_name,
                                           forbidden_message));
        },
        false);
}

static bool test_existing_file_argument_highlighting() {
    const char* test_name = "existing_file_argument_highlighting";
    const std::string filename = ".cjsh_file_argument_highlight_test";
    const std::filesystem::path file_path = std::filesystem::current_path() / filename;

    std::ofstream output(file_path, std::ios::out | std::ios::trunc);
    if (!output.is_open()) {
        log_failure(test_name, "failed to create temporary test file");
        return false;
    }
    output << "test";
    output.close();

    const std::vector<std::string> inputs = {"cat " + filename, "cat ./" + filename};
    const bool ok = expect_path_argument_styles(
        test_name, inputs, "cjsh-file-argument",
        "existing file argument should be highlighted as file argument");

    std::error_code remove_error;
    (void)std::filesystem::remove(file_path, remove_error);

    return ok;
}

static bool test_existing_directory_argument_highlighting() {
    const char* test_name = "existing_directory_argument_highlighting";
    const std::string dirname = ".cjsh_directory_argument_highlight_test";
    const std::filesystem::path directory_path = std::filesystem::current_path() / dirname;

    std::error_code filesystem_error;
    if (!std::filesystem::create_directory(directory_path, filesystem_error) || filesystem_error) {
        log_failure(test_name, "failed to create temporary test directory");
        return false;
    }

    const std::vector<std::string> inputs = {"cat " + dirname, "cat ./" + dirname, "cd " + dirname,
                                             "cd ~", "cd -"};
    const bool ok = expect_path_argument_styles(
        test_name, inputs, "cjsh-path-exists",
        "existing directory should be highlighted as a valid path", "cjsh-file-argument",
        "existing directory should not be highlighted as a file");

    (void)std::filesystem::remove(directory_path, filesystem_error);
    return ok;
}

static bool test_agent_trigger_prefix_highlighting() {
    const char* test_name = "agent_trigger_prefix_highlighting";
    cjsh_env::set_startup_active(true);
    const bool configured = agent_mode::command({"agent-mode", "reset"}) == 0 &&
                            agent_mode::command({"agent-mode", "set", "--command", "true",
                                                 "--trigger-prefix", "ai:"}) == 0 &&
                            agent_mode::command({"agent-mode", "set", "--command", "true",
                                                 "--trigger-prefix", "ai: "}) == 0;
    cjsh_env::set_startup_active(false);
    EXPECT_TRUE(configured, test_name, "agent trigger prefixes should configure successfully");

    const std::string input = "ai: list files # this is natural language";
    HighlightedInput highlighted(input, test_name);
    if (!highlighted) {
        return false;
    }

    const size_t prefix_length = std::string("ai: ").size();
    bool ok = expect_style_range(
                  highlighted.attrs(), highlighted.bbcode(), 0, prefix_length, "cjsh-agent-prefix",
                  test_name, "the longest matching trigger should use the agent-prefix style") &&
              expect_style_range(highlighted.attrs(), highlighted.bbcode(), prefix_length,
                                 input.size() - prefix_length, "cjsh-agent-request", test_name,
                                 "the complete natural-language request should use one style") &&
              expect_not_style_range(highlighted.attrs(), highlighted.bbcode(), input.find('#'),
                                     input.size() - input.find('#'), "cjsh-comment", test_name,
                                     "shell syntax rules should not run inside an agent request");

    const std::string prefix_only = "ai: ";
    attrbuf_t* attrs = highlight_input(prefix_only, test_name);
    if (attrs == nullptr) {
        return false;
    }
    ok = ok && expect_style_range(attrs, ic_get_env()->bbcode, 0, prefix_only.size(),
                                  "cjsh-agent-prefix", test_name,
                                  "a prefix-only request should retain the agent-prefix style");
    attrbuf_free(attrs);

    const std::string nonmatching = "echo ai: request";
    attrs = highlight_input(nonmatching, test_name);
    if (attrs == nullptr) {
        return false;
    }
    ok = ok && expect_not_style_range(attrs, ic_get_env()->bbcode, 0, nonmatching.size(),
                                      "cjsh-agent-request", test_name,
                                      "agent prefixes should only match at the start of input");
    attrbuf_free(attrs);

    cjsh_env::set_startup_active(true);
    const bool disabled = agent_mode::command({"agent-mode", "off"}) == 0;
    cjsh_env::set_startup_active(false);
    EXPECT_TRUE(disabled, test_name, "agent mode should disable successfully");
    attrs = highlight_input(input, test_name);
    if (attrs == nullptr) {
        return false;
    }
    ok = ok && expect_not_style_range(attrs, ic_get_env()->bbcode, 0, prefix_length,
                                      "cjsh-agent-prefix", test_name,
                                      "disabled agent mode should use normal shell highlighting");
    attrbuf_free(attrs);

    cjsh_env::set_startup_active(true);
    (void)agent_mode::command({"agent-mode", "reset"});
    cjsh_env::set_startup_active(false);
    return ok;
}

static bool test_many_file_arguments_between_redraws() {
    const char* test_name = "many_file_arguments_between_redraws";
    namespace fs = std::filesystem;
    const auto original_cwd = fs::current_path();
    std::string directory_template = (fs::temp_directory_path() / "cjsh-highlight-XXXXXX").string();
    const char* created = mkdtemp(directory_template.data());
    EXPECT_TRUE(created != nullptr, test_name, "create isolated highlighting fixtures");
    const fs::path root(created);
    fs::create_directory(root / "directory");
    std::ofstream(root / "file") << "fixture";
    fs::create_symlink("file", root / "link");
    fs::create_symlink("directory", root / "dirlink");
    fs::create_symlink("missing", root / "broken");
    fs::current_path(root);

    std::string prefix = "cat";
    for (size_t i = 0; i < 600; ++i) {
        prefix += " absent_" + std::to_string(i);
    }
    auto check = [&](const std::string& name, const char* style, bool exists = true) {
        const auto input = prefix + " " + name;
        attrbuf_t* attrs = highlight_input(input, test_name);
        if (attrs == nullptr) {
            return false;
        }
        const size_t pos = prefix.size() + 1;
        const bool result =
            exists ? expect_style_range(attrs, ic_get_env()->bbcode, pos, name.size(), style,
                                        test_name, "current path type")
                   : expect_not_style_range(attrs, ic_get_env()->bbcode, pos, name.size(), style,
                                            test_name, "missing paths must not appear to exist");
        attrbuf_free(attrs);
        return result;
    };
    bool ok = check("file", "cjsh-file-argument") && check("link", "cjsh-file-argument") &&
              check("directory", "cjsh-path-exists") && check("dirlink", "cjsh-path-exists") &&
              check("broken", "cjsh-path-exists", false) &&
              check("new_file", "cjsh-file-argument", false);
    std::ofstream(root / "new_file") << "new";
    ok = check("new_file", "cjsh-file-argument") && ok;
    fs::remove(root / "file");
    ok = check("file", "cjsh-file-argument", false) && check("link", "cjsh-file-argument", false) &&
         ok;

    // An incomplete directory listing must fall back to individual lookups.
    for (size_t i = 0; i < 4100; ++i) {
        std::ofstream(root / ("large_" + std::to_string(i))) << "fixture";
    }
    ok = check("large_4099", "cjsh-file-argument") && ok;
    fs::current_path(root / "directory");
    ok = check("new_file", "cjsh-file-argument", false) && ok;
    fs::current_path(original_cwd);
    fs::remove_all(root);
    return ok;
}

static bool test_command_membership_changes_between_redraws() {
    const char* test_name = "command_membership_changes_between_redraws";
    const std::string name = "__cjsh_redraw_command";
    auto check = [&](const std::string& input, size_t start, const char* style) {
        attrbuf_t* attrs = highlight_input(input, test_name);
        if (attrs == nullptr) {
            return false;
        }
        const bool result =
            expect_style_range(attrs, ic_get_env()->bbcode, start, name.size(), style, test_name,
                               "command style must reflect current bindings");
        attrbuf_free(attrs);
        return result;
    };
    bool ok = check(name, 0, "cjsh-unknown-command");
    // Direct map edits are supported by the shell; no cache invalidation hook is required.
    shell->get_aliases()[name] = "echo alias";
    ok = check(name, 0, "cjsh-builtin") && ok;
    ok = check("sudo " + name, 5, "cjsh-builtin") && ok;
    shell->get_aliases().erase(name);
    ok = check(name, 0, "cjsh-unknown-command") && ok;
    ok = (shell->execute(name + "() { :; }") == 0) && ok;
    ok = check(name, 0, "cjsh-builtin") && ok;
    ok = check("sudo " + name, 5, "cjsh-builtin") && ok;
    shell->get_aliases()[name] = "echo alias over function";
    shell->get_aliases().erase(name);
    ok = check(name, 0, "cjsh-builtin") && ok;
    return ok;
}

using test_fn_t = bool (*)();

using test_case_t = struct test_case_s {
    const char* name;
    test_fn_t fn;
};

static bool test_lexer_quotes_and_substitutions() {
    const char* test_name = "lexer_quotes_and_substitutions";
    // In $'...', \' does not end the string, so the !! after it is plain syntax.
    const std::string dollar_single = "echo $'it\\'s' !!";
    if (!expect_input_style(test_name, dollar_single, "$'it\\'s'", "cjsh-string",
                            "failed to locate the $' string",
                            "$'...' with an escaped quote should be one string") ||
        !expect_input_style(test_name, dollar_single, "!!", "cjsh-history-expansion",
                            "failed to locate !!", "!! after $'...' should be highlighted")) {
        return false;
    }
    // A quote inside a braced parameter does not end the parameter.
    if (!expect_input_style(test_name, "echo ${x:-'}'} y", "${x:-'}'}", "cjsh-variable",
                            "failed to locate the parameter",
                            "a quoted } should stay inside the parameter")) {
        return false;
    }
    // A ; inside a backquote does not end the command.
    if (!expect_input_style(test_name, "echo `date; lsxyz` x", "`date; lsxyz`",
                            "cjsh-command-substitution", "failed to locate the backquote",
                            "a ; inside a backquote should not split the command")) {
        return false;
    }
    // A case pattern ) and a ;; do not end the command substitution.
    return expect_command_substitution_style(
        test_name, "echo $(case x in a) echo hi;; esac) x",
        "failed to locate the command substitution",
        "a case pattern should not end the command substitution highlight");
}

// Each argument reads only the regions inside it. 4 times as many arguments must
// take less than 8 times as long. A walk over all regions takes about 14 times as long.
// The shortest of three highlights of input, in seconds, or a negative value when
// the highlight fails. One highlight of 10,000 arguments takes more than 10 ms.
static double fastest_highlight(const std::string& input, const char* test_name) {
    double best = 0;
    for (int run = 0; run < 3; ++run) {
        // Evict the cached analysis, so each run scans the input again.
        (void)input_analysis::analyze("", input_analysis::Slot::Other);
        // Measure CPU work so other processes do not distort the scaling ratio.
        const std::clock_t start = std::clock();
        attrbuf_t* attrs = highlight_input(input, test_name);
        const std::clock_t stop = std::clock();
        if (attrs == nullptr) {
            return -1;
        }
        attrbuf_free(attrs);
        if (start == std::clock_t(-1) || stop == std::clock_t(-1)) {
            return -1;
        }
        const double seconds = static_cast<double>(stop - start) / CLOCKS_PER_SEC;
        best = run == 0 ? seconds : std::min(best, seconds);
    }
    return best;
}

static bool test_many_variable_arguments() {
    const char* test_name = "many_variable_arguments";
    const auto arguments = [](int count) {
        std::string input = "echo";
        for (int i = 0; i < count; ++i) {
            input += " $x";
        }
        return input;
    };
    const double few = fastest_highlight(arguments(10000), test_name);
    const double many = fastest_highlight(arguments(40000), test_name);
    if (few < 0 || many < 0) {
        return false;
    }
    if (many >= 8 * few) {
        (void)std::fprintf(stderr, "[FAIL] %s: 10,000 arguments took %f s, 40,000 took %f s\n",
                           test_name, few, many);
        return false;
    }
    return true;
}

// The highlighter and the status line share one analysis cache. Neither keeps a
// second copy of a large editor input, and menu rows stay cached.
static bool test_input_analysis_keeps_one_large_copy() {
    const char* test_name = "input_analysis_keeps_one_large_copy";
    using input_analysis::analyze;
    using input_analysis::Slot;
    const std::string first = "echo " + std::string(8192, 'a');
    const std::string second = first + "b";
    const std::string third = second + "c";
    const std::string row = "ls -la";

    // The status line analyzes an input. With a hint delay, the highlighter sees the
    // next input first and the status line then reads the same analysis.
    std::weak_ptr<const input_analysis::InputAnalysis> previous = analyze(first, Slot::Editor);
    auto highlighted = analyze(second, Slot::Other);
    auto status = analyze(second, Slot::Editor);
    EXPECT_TRUE(status == highlighted, test_name, "the status line reuses the highlighter scan");
    highlighted.reset();
    status.reset();
    EXPECT_TRUE(previous.expired(), test_name, "the previous editor input is freed");

    // A large Other entry is freed when the Editor entry changes.
    std::weak_ptr<const input_analysis::InputAnalysis> large_other = analyze(third, Slot::Other);
    (void)analyze(first, Slot::Editor);
    EXPECT_TRUE(large_other.expired(), test_name, "a new editor input frees a large Other entry");

    // A menu row stays cached across an editor update.
    const auto row_analysis = analyze(row, Slot::Other);
    (void)analyze(second, Slot::Editor);
    EXPECT_TRUE(analyze(row, Slot::Other) == row_analysis, test_name,
                "a menu row stays cached when the editor input changes");
    input_analysis::forget_editor_input();
    return true;
}

static const test_case_t kTests[] = {
    {"many_file_arguments_between_redraws", test_many_file_arguments_between_redraws},
    {"lexer_quotes_and_substitutions", test_lexer_quotes_and_substitutions},
    {"many_variable_arguments", test_many_variable_arguments},
    {"input_analysis_keeps_one_large_copy", test_input_analysis_keeps_one_large_copy},
    {"command_membership_changes_between_redraws", test_command_membership_changes_between_redraws},
    {"variable_assignment_highlighting", test_variable_assignment_highlighting},
    {"token_classifier_numbers_and_fd_redirections",
     test_token_classifier_numbers_and_fd_redirections},
    {"comment_highlighting", test_comment_highlighting},
    {"command_substitution_and_variable", test_command_substitution_and_variable},
    {"function_definition_highlighting", test_function_definition_highlighting},
    {"assignment_value_highlighting", test_assignment_value_highlighting},
    {"arithmetic_substitution_highlighting", test_arithmetic_substitution_highlighting},
    {"backtick_command_substitution_highlighting", test_backtick_command_substitution_highlighting},
    {"history_expansion_highlighting", test_history_expansion_highlighting},
    {"operator_separator_highlighting", test_operator_separator_highlighting},
    {"append_redirection_operator_highlighting", test_append_redirection_operator_highlighting},
    {"here_string_operator_highlighting", test_here_string_operator_highlighting},
    {"background_operator_highlighting", test_background_operator_highlighting},
    {"option_glob_redirection_highlighting", test_option_glob_redirection_highlighting},
    {"keyword_argument_highlighting", test_keyword_argument_highlighting},
    {"split_unknown_command_fragment_highlighting",
     test_split_unknown_command_fragment_highlighting},
    {"split_unknown_command_fragment_highlighting_with_gap",
     test_split_unknown_command_fragment_highlighting_with_gap},
    {"split_command_path_changes_between_highlights",
     test_split_command_path_changes_between_highlights},
    {"quoted_command_paths", test_quoted_command_paths},
    {"redraw_lookup_cache_refresh", test_redraw_lookup_cache_refresh},
    {"missing_path_style_only_where_required", test_missing_path_style_only_where_required},
    {"split_unknown_command_fragment_highlighting_with_known_second_token",
     test_split_unknown_command_fragment_highlighting_with_known_second_token},
    {"unknown_command_argument_not_marked_as_unknown_command",
     test_unknown_command_argument_not_marked_as_unknown_command},
    {"redirection_target_not_marked_as_unknown_command",
     test_redirection_target_not_marked_as_unknown_command},
    {"braced_variable_highlighting", test_braced_variable_highlighting},
    {"braced_variable_default_highlighting", test_braced_variable_default_highlighting},
    {"nested_command_substitution_highlighting", test_nested_command_substitution_highlighting},
    {"history_expansion_modifier_highlighting", test_history_expansion_modifier_highlighting},
    {"history_expansion_caret_highlighting", test_history_expansion_caret_highlighting},
    {"compound_redirection_operator_highlighting", test_compound_redirection_operator_highlighting},
    {"comparison_operator_highlighting", test_comparison_operator_highlighting},
    {"escaped_quote_string_highlighting", test_escaped_quote_string_highlighting},
    {"double_quoted_string_highlighting", test_double_quoted_string_highlighting},
    {"single_quoted_string_highlighting", test_single_quoted_string_highlighting},
    {"nested_quote_string_highlighting", test_nested_quote_string_highlighting},
    {"bracket_glob_highlighting", test_bracket_glob_highlighting},
    {"brace_glob_highlighting", test_brace_glob_highlighting},
    {"case_pattern_highlighting", test_case_pattern_highlighting},
    {"case_pattern_brace_highlighting", test_case_pattern_brace_highlighting},
    {"single_quoted_brace_highlighting", test_single_quoted_brace_highlighting},
    {"clipped_command_highlighting", test_clipped_command_highlighting},
    {"function_definition_in_script_highlighting", test_function_definition_in_script_highlighting},
    {"heredoc_operator_highlighting", test_heredoc_operator_highlighting},
    {"heredoc_delimiter_highlighting", test_heredoc_delimiter_highlighting},
    {"heredoc_delimiter_false_positives", test_heredoc_delimiter_false_positives},
    {"multiple_heredoc_delimiters", test_multiple_heredoc_delimiters},
    {"heredoc_body_highlighting", test_heredoc_body_highlighting},
    {"nested_arithmetic_substitution_highlighting",
     test_nested_arithmetic_substitution_highlighting},
    {"command_substitution_with_quotes_highlighting",
     test_command_substitution_with_quotes_highlighting},
    {"braced_variable_index_highlighting", test_braced_variable_index_highlighting},
    {"assignment_value_quoted_string_highlighting",
     test_assignment_value_quoted_string_highlighting},
    {"parameter_expansion_operator_highlighting", test_parameter_expansion_operator_highlighting},
    {"compound_redirection_close_highlighting", test_compound_redirection_close_highlighting},
    {"arithmetic_parens_highlighting", test_arithmetic_parens_highlighting},
    {"subshell_group_highlighting", test_subshell_group_highlighting},
    {"subshell_tokens_known_to_validator", test_subshell_tokens_known_to_validator},
    {"c_style_for_header_command_boundary", test_c_style_for_header_command_boundary},
    {"existing_file_argument_highlighting", test_existing_file_argument_highlighting},
    {"existing_directory_argument_highlighting", test_existing_directory_argument_highlighting},
    {"agent_trigger_prefix_highlighting", test_agent_trigger_prefix_highlighting},
};

int main() {
    cjsh_env::reset_shell_state();
    cjsh_env::set_startup_active(false);
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
    config::history_expansion_enabled = true;

    size_t failures = 0;
    const size_t test_count = sizeof(kTests) / sizeof(kTests[0]);

    for (auto kTest : kTests) {
        if (!kTest.fn()) {
            (void)std::fprintf(stderr, "Test '%s' failed\n", kTest.name);
            failures += 1;
        }
    }

    // Match the executable's explicit teardown before process-wide registries
    // are destroyed by static finalization.
    shell.reset();

    if (failures > 0) {
        (void)std::fprintf(stderr, "%zu/%zu syntax highlighting tests failed\n", failures,
                           test_count);
        return 1;
    }

    (void)std::printf("All %zu syntax highlighting tests passed\n", test_count);
    return 0;
}
