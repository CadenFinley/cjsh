/*
  test_variable_lookup.cpp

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

#include <fnmatch.h>
#include <climits>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "flags.h"
#include "interpreter.h"
#include "parameter_expansion_evaluator.h"
#include "parser.h"
#include "pattern_matcher.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_env.h"
#include "test_support.h"
#include "variable_expander.h"
#include "variable_manager.h"

std::unique_ptr<Shell> shell;

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) {
        (void)std::fprintf(stderr, "[FAIL] %s\n", message);
    }
    return condition;
}

bool test_environment_import() {
    bool ok = true;
    const std::string long_value(8192, 'v');
    const std::vector<std::pair<std::string, std::string>> values = {
        {"__import_empty", ""},
        {"__import_equals", "one=two=three"},
        {"__import_long", long_value},
    };
    for (const auto& [name, value] : values) {
        setenv(name.c_str(), value.c_str(), 1);
    }
    cjsh_env::set_shell_variable_value("__import_shell_only", "retained");
    cjsh_env::sync_env_vars_from_system(*shell);
    for (const auto& [name, value] : values) {
        setenv(name.c_str(), "changed", 1);
        std::string expanded = "$" + name;
        shell->get_parser()->expand_env_vars(expanded);
        ok = expect(cjsh_env::shell_variable_is_set(name) &&
                        cjsh_env::get_shell_variable_value(name) == value && expanded == value,
                    "import owns values and preserves empty values and embedded equals") &&
             ok;
    }
    cjsh_env::sync_env_vars_from_system(*shell);
    for (const auto& [name, value] : values) {
        ok = expect(cjsh_env::get_shell_variable_value(name) == "changed",
                    "a subsequent import updates existing variables") &&
             ok;
        unsetenv(name.c_str());
        cjsh_env::unset_shell_variable_value(name);
    }
    ok = expect(cjsh_env::get_shell_variable_value("__import_shell_only") == "retained",
                "import preserves shell variables absent from the process environment") &&
         ok;
    cjsh_env::unset_shell_variable_value("__import_shell_only");
    return ok;
}

bool test_parser_parameter_operator_routing() {
    auto& variables = shell->get_interpreter()->get_variable_manager();
    bool ok = variables.assign_variable("__route_value", "abcdef", false);
    ok = variables.assign_variable("__route_empty", "", false) && ok;
    auto expand = [&](std::string text, const std::string& expected, const char* label) {
        shell->get_parser()->expand_env_vars(text);
        ok = expect(text == expected, label) && ok;
    };
    expand("${__route_value:+yes}", "yes", "parser expands the alternate operator");
    expand("${__route_empty:=fallback}", "fallback", "parser expands and assigns with :=");
    ok = expect(variables.get_variable_value("__route_empty") == "fallback",
                "parser := updates the variable") &&
         ok;
    expand("${__route_value:?bad}", "abcdef", "parser expands the error operator");
    expand("${__route_value:1:2}", "bc", "parser routes native substring expansion");
    expand("${__route_value/bc/X}", "aXdef", "parser routes native replacement expansion");

    expand("$((1 / 0))", "$((1 / 0))", "failed arithmetic preserves its full source");
    expand("$((1 + ((2 * 3))))", "7", "nested parentheses retain their arithmetic grouping");
    expand("prefix$((2 + 3)", "prefix$((2 + 3)", "unfinished arithmetic preserves its source");
    return ok;
}

bool test_expansion_before_shell_startup() {
    const std::unordered_map<std::string, std::string> env = {{"__cjsh_fallback", "saved"},
                                                              {"7", "seven"}};
    VariableExpander expander(nullptr, env);
    setenv("__cjsh_startup_env", "process", 1);
    bool ok = true;
    auto check = [&](std::string word, const std::string& expected) {
        const auto input = word;
        expander.expand_env_vars(word);
        ok = expect(word == expected, ("startup expansion of " + input).c_str()) && ok;
    };
    check("${__cjsh_startup_env}", "process");
    check("$__cjsh_fallback$__cjsh_startup_env", "savedprocess");
    check(R"(\$__cjsh_fallback)", "$__cjsh_fallback");
    check("${__cjsh_startup_env:-unused}", "process");
    check("${__cjsh_startup_env-unused}", "process");
    check("${__cjsh_missing:-$__cjsh_fallback}", "saved");
    check("${__cjsh_missing-$__cjsh_fallback}", "saved");
    check("${__cjsh_missing:1}", "");
    check("$7/$8", "seven/");
    unsetenv("__cjsh_startup_env");
    return ok;
}

bool test_prompt_literals_in_expansions() {
    PromptLiterals literals("");
    std::string expr = "$((1 / ";
    literals.append(expr, "$denominator");
    expr += "))";
    shell->get_parser()->expand_env_vars(expr, &literals);
    bool ok = expect(expr == "$((1 / $denominator))",
                     "invalid arithmetic restores the original prompt literal");

    cjsh_env::set_shell_variable_value("__cjsh_prefix", "prefix");
    std::string prompt = "$__cjsh_prefix";
    literals.append(prompt, "$__cjsh_prefix");
    shell->get_parser()->expand_env_vars(prompt, &literals);
    cjsh_env::unset_shell_variable_value("__cjsh_prefix");
    return expect(prompt == "prefix$__cjsh_prefix",
                  "a literal ends the preceding parameter and preserves its own dollar sign") &&
           ok;
}

bool test_scalar_and_nameref_transitions() {
    VariableManager variables;
    bool ok = true;
    auto check = [&](const std::string& name, const std::string& value, bool present) {
        ok = expect(variables.get_variable_value(name) == value &&
                        variables.variable_is_set(name) == present,
                    ("scalar/nameref transition: " + name).c_str()) &&
             ok;
    };
    variables.set_environment_variable("__transition_value", "first");
    variables.set_environment_variable("__transition_empty", "");
    check(" \t__transition_value\n", "first", true);
    check("__transition_empty", "", true);
    check("__transition_missing", "", false);
    const std::string long_name = "__transition_" + std::string(512, 'x');
    variables.set_environment_variable(long_name, "long");
    check(long_name, "long", true);
    ok = expect(variables.assign_array_literal("__transition_array", {{"two", "2"}}, false, true),
                "array reads work without namerefs") &&
         ok;
    check("__transition_array[2]", "two", true);
    check("__transition_array", "", false);
    check("__transition_array[]", "", false);

    variables.push_scope();
    ok = expect(variables.set_nameref("__transition_ref", "__transition_value"),
                "create local nameref after scalar lookups") &&
         ok;
    check("__transition_ref", "first", true);
    variables.set_environment_variable("__transition_value", "changed");
    check("__transition_ref", "changed", true);
    variables.push_scope();
    check("__transition_ref", "changed", true);
    check("__transition_value", "changed", true);
    variables.pop_scope();
    check("__transition_ref", "changed", true);
    ok = expect(variables.set_nameref("__transition_ref", "__transition_array"),
                "retarget local nameref to an array") &&
         ok;
    check("__transition_ref[2]", "two", true);
    variables.set_local_variable("__transition_ref[2]", "updated");
    check("__transition_array[2]", "updated", true);
    ok = expect(variables.clear_nameref_attribute("__transition_ref"),
                "remove the local reference attribute") &&
         ok;
    check("__transition_ref", "__transition_array", true);
    variables.pop_scope();
    check("__transition_ref", "", false);
    ok = expect(variables.set_nameref("__transition_ref", "__transition_empty", true),
                "create global nameref after leaving local scope") &&
         ok;
    variables.push_scope();
    check("__transition_ref", "", true);
    variables.pop_scope();
    ok = expect(variables.unset_nameref("__transition_ref"), "remove last global nameref") && ok;
    check("__transition_ref", "", false);
    check("__transition_value", "changed", true);
    for (const auto& name :
         {std::string("__transition_value"), std::string("__transition_empty"), long_name}) {
        cjsh_env::unset_shell_variable_value(name);
    }
    return ok;
}

bool test_variable_presence_and_scope() {
    auto& variables = shell->get_interpreter()->get_variable_manager();
    bool ok = true;
    const char* name = "__temporary_export";
    auto exported_value = [name] {
        const char* value = std::getenv(name);
        return value ? std::string(value) : std::string();
    };
    variables.push_scope();
    variables.declare_local_unset(name);
    variables.mark_local_as_exported(name);
    auto temporary = variables.bind_temporary_scalar(name, "first");
    ok = expect(variables.get_variable_value(name) == "first" && exported_value() == "first",
                "a temporary assignment exports an unset local") &&
         ok;
    variables.restore_temporary_scalar(temporary);
    ok = expect(!variables.variable_is_set(name) && std::getenv(name) == nullptr,
                "restore the unset local and remove its environment entry") &&
         ok;
    variables.set_local_variable(name, "saved");
    temporary = variables.bind_temporary_scalar(name, "second");
    ok = expect(exported_value() == "second",
                "a temporary assignment replaces the exported value") &&
         ok;
    variables.restore_temporary_scalar(temporary);
    ok = expect(variables.get_variable_value(name) == "saved" && exported_value() == "saved",
                "restore the local and its exported value together") &&
         ok;
    variables.pop_scope();
    auto check = [&](const std::string& name, const std::string& value, bool present) {
        ok = expect(variables.get_variable_value(name) == value, (name + " value").c_str()) && ok;
        ok = expect(variables.variable_is_set(name) == present, (name + " presence").c_str()) && ok;
    };
    check("__lookup_missing", "", false);
    variables.set_environment_variable("__lookup_scalar", "");
    check("__lookup_scalar", "", true);
    check("__lookup_scalar[0]", "", true);
    check("__lookup_scalar[1]", "", false);
    variables.set_environment_variable("__lookup_scalar", "outer");
    check("__lookup_scalar[@]", "outer", true);
    setenv("__lookup_process", "", 1);
    check("__lookup_process", "", true);
    unsetenv("__lookup_process");

    ok = expect(variables.assign_array_literal("__lookup_array", {{"", "2"}, {"five", "5"}}, false,
                                               true),
                "create sparse array") &&
         ok;
    check("__lookup_array", "", false);
    check("__lookup_array[2]", "", true);
    check("__lookup_array[1+4]", "five", true);
    check("__lookup_array[4]", "", false);
    check("__lookup_array[@]", " five", true);
    ok = expect(variables.assign_array_literal("__lookup_empty", {}, false, true),
                "create empty array") &&
         ok;
    check("__lookup_empty[@]", "", false);
    ok = expect(variables.declare_array_attribute("__lookup_assoc", true, false, true) &&
                    variables.assign_array_literal(
                        "__lookup_assoc", {{"", "label"}, {"value", "other"}}, false, true),
                "create associative array") &&
         ok;
    check("__lookup_assoc[label]", "", true);
    check("__lookup_assoc[other]", "value", true);
    check("__lookup_assoc[missing]", "", false);
    check("__lookup_assoc[*]", " value", true);
    ok = expect(variables.get_array_keys("__lookup_array[@]") == "2 5" &&
                    variables.get_array_keys("__lookup_empty[*]").empty(),
                "sparse and empty arrays enumerate their assigned indices") &&
         ok;
    ok = expect(variables.get_array_keys("__lookup_assoc[*]") == "label other" &&
                    variables.get_array_keys("__lookup_scalar[@]") == "0",
                "associative arrays and scalars enumerate their keys") &&
         ok;
    variables.set_environment_variable("__lookup_key", "other");
    check("__lookup_assoc[$__lookup_key]", "value", true);
    ok = expect(variables.set_nameref("__lookup_ref", "__lookup_array", true), "create nameref") &&
         ok;
    check("__lookup_ref[5]", "five", true);

    variables.push_scope();
    variables.set_local_variable("__lookup_scalar", "local");
    check("__lookup_scalar", "local", true);
    variables.set_local_variable("__lookup_array", "");
    ok = expect(variables.assign_array_literal("__lookup_array", {{"local", "1"}}, false),
                "create local array") &&
         ok;
    check("__lookup_ref[1]", "local", true);
    ok = expect(variables.get_array_keys("__lookup_ref[@]") == "1",
                "a nameref enumerates the array in the current scope") &&
         ok;
    check("__lookup_ref[5]", "", false);
    ok = expect(variables.assign_global_variable("__lookup_array[5]", "-global", true),
                "append to a global element while a local array shadows it") &&
         ok;
    variables.set_local_variable("__lookup_assoc", "scalar");
    ok =
        expect(variables.set_nameref("__lookup_local_ref", "__lookup_assoc") &&
                   variables.declare_array_attribute("__lookup_local_ref", true, true, false) &&
                   variables.assign_array_literal("__lookup_local_ref", {{"local", "label"}}, true),
               "append through a local reference to convert its target to an associative array") &&
        ok;
    check("__lookup_assoc[0]", "scalar", true);
    check("__lookup_assoc[label]", "local", true);
    check("__lookup_assoc[other]", "", false);
    variables.pop_scope();
    check("__lookup_scalar", "outer", true);
    check("__lookup_ref[5]", "five-global", true);
    check("__lookup_assoc[other]", "value", true);

    flags::set_positional_parameters({"", "second"});
    check("1", "", true);
    check("2", "second", true);
    check("3", "", false);
    check("999999999999999999999999999999999", "", false);
    check("#", "2", true);
    check("@", " second", true);
    return ok;
}

bool test_parameter_expansion_work() {
    size_t presence_checks = 0;
    size_t pattern_calls = 0;
    std::string value(4096, 'a');
    bool present = true;
    ParameterExpansionEvaluator evaluator([&](const std::string&) { return value; },
                                          [&](const std::string&, const std::string& replacement) {
                                              value = replacement;
                                              present = true;
                                          },
                                          [&](const std::string&) {
                                              ++presence_checks;
                                              return present;
                                          },
                                          [&](const std::string& text, const std::string& pattern) {
                                              ++pattern_calls;
                                              return fnmatch(pattern.c_str(), text.c_str(), 0) == 0;
                                          });
    bool ok = true;
    for (const char* expression : {"v##*", "v%%*"}) {
        presence_checks = pattern_calls = 0;
        ok = expect(evaluator.expand(expression).empty(), "longest wildcard removes full value") &&
             ok;
        ok = expect(pattern_calls == 1, "longest wildcard stops after first match") && ok;
        ok = expect(presence_checks == 0, "pattern removal does not query presence") && ok;
    }
    for (const char* expression : {"v", "v#*", "v%*"}) {
        presence_checks = 0;
        ok = expect(evaluator.expand(expression) == value,
                    "plain/shortest expansion retains value") &&
             ok;
        ok = expect(presence_checks == 0, "value-only expansion does not query presence") && ok;
    }
    value = "abcabc";
    ok = expect(evaluator.expand("v##*b") == "c", "longest prefix chooses furthest match") && ok;
    ok = expect(evaluator.expand("v#*b") == "cabc", "shortest prefix chooses nearest match") && ok;
    ok = expect(evaluator.expand("v%%b*") == "a", "longest suffix chooses furthest match") && ok;
    ok = expect(evaluator.expand("v%b*") == "abca", "shortest suffix chooses nearest match") && ok;
    ok = expect(evaluator.expand("v##z*") == value, "unmatched longest prefix retains value") && ok;
    ok = expect(evaluator.expand("v%%*z") == value, "unmatched longest suffix retains value") && ok;
    value.clear();
    ok = expect(evaluator.expand("v-fallback").empty(), "empty binding is set") && ok;
    ok = expect(evaluator.expand("v:-fallback") == "fallback",
                "colon default treats empty as null") &&
         ok;
    present = false;
    ok = expect(evaluator.expand("v-fallback") == "fallback", "unset binding uses default") && ok;
    auto& variables = shell->get_interpreter()->get_variable_manager();
    variables.push_scope();
    variables.set_local_variable("__prefix_z", "value");
    variables.declare_local_unset("__prefix_missing");
    variables.declare_array_attribute("__prefix_a", false, true, false);
    variables.declare_array_attribute("__prefix_m", true, true, false);
    variables.set_nameref("__prefix_ref", "__prefix_z");
    ok = expect(evaluator.expand("!__prefix_@") == "__prefix_a __prefix_m __prefix_ref __prefix_z",
                "prefix expansion sorts local names and omits unset scalars") &&
         ok;
    variables.set_local_variable("IFS", ":");
    ok = expect(evaluator.expand("!__prefix_*") == "__prefix_a:__prefix_m:__prefix_ref:__prefix_z",
                "prefix expansion joins names with the first IFS character") &&
         ok;
    variables.pop_scope();
    return ok;
}

bool test_parameter_replacement() {
    std::string value;
    PatternMatcher matcher;
    ParameterExpansionEvaluator evaluator = test_support::make_expansion_evaluator(value, matcher);
    const struct {
        const char* value;
        const char* expression;
        const char* expected;
    } cases[] = {
        {"hello hello", "v/hello/hi", "hi hello"},
        {"hello hello", "v//hello/hi", "hi hi"},
        {"aaaaa", "v//aa/X", "XXa"},
        {"aaaa", "v//aa/aaa", "aaaaaa"},
        {"abc", "v//b/", "ac"},
        {"abc", "v//abc/", ""},
        {"abc", "v//longer/X", "abc"},
        {"abcabc", "v/#abc/X", "Xabc"},
        {"abcabc", "v/%abc/X", "abcX"},
        {"aaab", "v/a*/X", "X"},
        {"abbcab", "v/a*b/X", "X"},
        {"abbcab", "v//?/X", "XXXXXX"},
        {"abbcab", "v//[!a]/X", "aXXXaX"},
        {"hello world", "v/[hw]/X", "Xello world"},
        {"a*b*a", "v/\\*/X", "aXb*a"},
        {"a*b*a", "v/\\*/X", "aXb*a"},
        {"root/sub/leaf", "v/\\//-", "root-sub/leaf"},
        {"echo line", "v/echo/a\\/b", "a/b line"},
        {"", "v//a/X", ""},
    };
    bool ok = true;
    for (const auto& entry : cases) {
        value = entry.value;
        ok = expect(evaluator.expand(entry.expression) == entry.expected, entry.expression) && ok;
    }
    value.assign(4096, 'a');
    ok = expect(evaluator.expand("v//missing/X") == value,
                "unmatched literal replacement retains a long value") &&
         ok;

    const bool previous_extglob = config::extglob_enabled;
    config::extglob_enabled = true;
    value = "foo bar foo";
    ok = expect(evaluator.expand("v//@(foo|bar)/X") == "X X X",
                "extended patterns retain global replacement semantics") &&
         ok;
    config::extglob_enabled = previous_extglob;

    value = "abcabc";
    ok = expect(evaluator.expand("v/abc") == "abc",
                "replacement without a second slash deletes the match") &&
         ok;
    value = "a/bc/a/b";
    auto unquote_pattern = [](const std::string& text) {
        std::string result;
        for (const char ch : text) {
            if (ch != '\'') {
                result += ch;
            }
        }
        return result;
    };
    ParameterExpansionEvaluator quoted_evaluator(
        [&](const std::string&) { return value; },
        [&](const std::string&, const std::string& replacement) { value = replacement; },
        [](const std::string&) { return true; },
        [&](const std::string& text, const std::string& pattern) {
            return matcher.matches_pattern(text, pattern);
        },
        nullptr, nullptr, nullptr, nullptr, nullptr, unquote_pattern);
    ok = expect(quoted_evaluator.expand("v/a'/'b/X") == "Xc/a/b",
                "quoted slash stays inside the substitution pattern") &&
         ok;

    value = "abc";
    ok = expect(evaluator.expand("v^b") == "abc", "case pattern must match the first character") &&
         ok;
    ok = expect(evaluator.expand("v^^[ac]") == "AbC",
                "case conversion applies its character class to each character") &&
         ok;

    const char* current_locale = std::setlocale(LC_CTYPE, nullptr);
    const std::string saved_locale = current_locale == nullptr ? "C" : current_locale;
    bool utf8_locale = std::setlocale(LC_CTYPE, "C.UTF-8") != nullptr;
    if (!utf8_locale) {
        utf8_locale = std::setlocale(LC_CTYPE, "en_US.UTF-8") != nullptr;
    }
    if (utf8_locale) {
        value = "éclair";
        ok = expect(evaluator.expand("v^") == "Éclair",
                    "case conversion preserves UTF-8 characters") &&
             ok;
    }
    (void)std::setlocale(LC_CTYPE, saved_locale.c_str());

    value = "a b";
    ok = expect(evaluator.expand("v@Q") == "'a b'", "quote transform quotes a scalar") && ok;
    bool rejected = false;
    try {
        (void)evaluator.expand("v@Z");
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    ok = expect(rejected, "unsupported parameter transform reports an error") && ok;
    return ok;
}

bool test_pattern_matching() {
    PatternMatcher matcher;
    bool ok = true;
    // Compare ordinary glob combinations against an independent matcher. Include
    // empty inputs, repeated stars, failed suffixes and character classes.
    std::vector<std::string> patterns{""};
    std::vector<std::string> texts{""};
    for (int length = 0; length < 3; ++length) {
        const auto previous_patterns = patterns;
        const auto previous_texts = texts;
        for (const auto& prefix : previous_patterns) {
            for (const char* token : {"a", "b", "?", "*", "[ab]", "[!a]"}) {
                patterns.push_back(prefix + token);
            }
        }
        for (const auto& prefix : previous_texts) {
            for (char character : {'a', 'b', '.'}) {
                texts.push_back(prefix + character);
            }
        }
    }
    for (const auto& pattern : patterns) {
        for (const auto& text : texts) {
            if (matcher.matches_pattern(text, pattern) !=
                (fnmatch(pattern.c_str(), text.c_str(), 0) == 0)) {
                const std::string message =
                    std::string("pattern ").append(pattern).append(" against ").append(text);
                return expect(false, message.c_str());
            }
        }
    }
    const struct {
        const char* text;
        const char* pattern;
        bool expected;
    } cases[] = {
        {"*?", "\\*\\?", true}, {"abc", "\\*", false},      {"a*b", "a\\*b", true},
        {"abc", "a**?c", true}, {"ababxc", "*ab?c", true},  {"ababxc", "*ab?d", false},
        {"ab/cd", "a*d", true}, {"a\nb", "a?b", true},      {"é", "??", true},
        {"é", "?", false},      {"7", "[[:digit:]]", true}, {"z", "[![:digit:]]", true},
        {"[", "[", true},       {"]", "[]]", true},         {"|", "\\|", true},
    };
    for (const auto& entry : cases) {
        ok = expect(matcher.matches_pattern(entry.text, entry.pattern) == entry.expected,
                    entry.pattern) &&
             ok;
    }
    const std::string long_value(4096, 'a');
    ok = expect(matcher.matches_pattern(long_value, "*a*"), "long wildcard full match") && ok;
    ok = expect(!matcher.matches_pattern(long_value, "*a*z"), "long wildcard suffix miss") && ok;

    const bool previous_extglob = config::extglob_enabled;
    for (bool enabled : {true, false, true}) {
        config::extglob_enabled = enabled;
        ok = expect(matcher.matches_pattern("foo", "@(foo|bar)") == enabled,
                    "matching reflects changes to extglob") &&
             ok;
    }
    config::extglob_enabled = true;
    ok = expect(matcher.matches_pattern("abab", "+(a|b)"), "extended repetition") && ok;
    ok = expect(matcher.matches_pattern("abc", "!(foo|bar)"), "extended negation") && ok;
    ok = expect(!matcher.matches_pattern("foo", "!(foo|bar)"), "extended negation miss") && ok;
    for (bool alternatives : {true, false, true}) {
        ok = expect(matcher.matches_pattern("foo", "foo|bar", alternatives) == alternatives,
                    "top-level alternatives remain per-call") &&
             ok;
    }
    config::extglob_enabled = previous_extglob;
    return ok;
}

bool test_extended_pattern_frontiers() {
    const bool previous_extglob = config::extglob_enabled;
    config::extglob_enabled = true;
    PatternMatcher matcher;
    bool ok = true;
    const struct {
        const char* text;
        const char* pattern;
        bool expected;
    } cases[] = {
        {"", "*(a|)", true},
        {"", "+(a|)", true},
        {"", "+(a)", false},
        {"aaab", "+(a|aa)b", true},
        {"aaac", "+(a|aa)b", false},
        {"aaab", "*(a|aa|)b", true},
        {"b", "*(a|aa|)b", true},
        {"abab", "+(@(a|ab)|b)", true},
        {"abac", "+(@(a|ab)|b)", false},
        {"abcd", "@(*a*b*|*a*c*)d", true},
        {"abcd", "@(*a*b*|*a*c*)e", false},
        {"ab", "?(a|ab)b", true},
        {"b", "?(a|ab)b", true},
        {"aaab", "!(a|aa)b", true},
        {"aab", "!(a|aa)b", false},
        {"b", "!(|a)b", false},
        {"aab", "!(|a)b", true},
        {"7b", "@([[:digit:]]|[ab])b", true},
        {"a*b", "@(a\\*|b)b", true},
    };
    for (const auto& entry : cases) {
        ok = expect(matcher.matches_pattern(entry.text, entry.pattern, false) == entry.expected,
                    entry.pattern) &&
             ok;
    }
    const std::string repeated(4096, 'a');
    ok = expect(matcher.matches_pattern(repeated + "b", "+(a|aa|)b", false),
                "overlapping repetitions retain all reachable endpoints") &&
         ok;
    ok = expect(!matcher.matches_pattern(repeated + "c", "+(a|aa|)b", false),
                "overlapping repetitions reject a failed suffix") &&
         ok;
    ok = expect(!matcher.matches_pattern(repeated + "c", "@(*a*a*a*a)b", false),
                "equivalent star splits must not be explored repeatedly") &&
         ok;
    ok = expect(matcher.matches_pattern(repeated, "@(" + repeated + ")", false),
                "long sequences inside groups do not recurse per literal") &&
         ok;
    config::extglob_enabled = previous_extglob;
    return ok;
}

bool test_literal_pattern_removal() {
    std::string value;
    PatternMatcher matcher;
    ParameterExpansionEvaluator evaluator = test_support::make_expansion_evaluator(value, matcher);
    const struct {
        const char* value;
        const char* pattern;
        const char* prefix;
        const char* suffix;
    } cases[] = {
        {"abcabc", "abc", "abc", "abc"},
        {"abc", "abc", "", ""},
        {"abc", "abcd", "abc", "abc"},
        {"abc", "missing", "abc", "abc"},
        {"abc", "bc", "abc", "a"},
        {"abc", "ab", "c", "abc"},
        {"", "abc", "", ""},
        {"abc", "", "abc", "abc"},
        {"a.b/a.b", "a.b", "/a.b", "a.b/"},
        {"échoé", "é", "choé", "écho"},
        {"*abc*", "\\*", "abc*", "*abc"},
        {"*abc*", "\\*", "abc*", "*abc"},
        {"?abc?", "\\?", "abc?", "?abc"},
        {"abc", "[ac]", "bc", "ab"},
    };
    bool ok = true;
    for (const auto& entry : cases) {
        value = entry.value;
        for (const char* op : {"#", "##", "%", "%%"}) {
            const std::string expression = std::string("v") + op + entry.pattern;
            ok =
                expect(evaluator.expand(expression) == (op[0] == '#' ? entry.prefix : entry.suffix),
                       expression.c_str()) &&
                ok;
        }
    }
    value.assign(16384, 'a');
    ok = expect(evaluator.expand("v##missing") == value, "long literal prefix miss") && ok;
    ok = expect(evaluator.expand("v%%missing") == value, "long literal suffix miss") && ok;
    ok = expect(evaluator.expand("v/#a/X") == "X" + value.substr(1),
                "anchored prefix replacement") &&
         ok;
    ok = expect(evaluator.expand("v/%a/X") == value.substr(1) + "X",
                "anchored suffix replacement") &&
         ok;
    const bool previous_extglob = config::extglob_enabled;
    config::extglob_enabled = true;
    value = "foobarfoo";
    ok = expect(evaluator.expand("v##@(foo|bar)") == "barfoo", "extended prefix removal") && ok;
    ok = expect(evaluator.expand("v%%@(foo|bar)") == "foobar", "extended suffix removal") && ok;
    config::extglob_enabled = previous_extglob;
    return ok;
}

bool test_pattern_endpoints_and_expansion() {
    PatternMatcher matcher;
    bool ok = true;
    const bool previous_extglob = config::extglob_enabled;
    config::extglob_enabled = true;
    std::vector<std::string> patterns{"",         "'a*'",   "\\*",      "[[:digit:]]", "[!a]",
                                      "[]a]",     "[",      "a|b",      "**a**",       "*a*b*",
                                      "@(a|b)",   "?(a|b)", "@(a|ab)b", "@(a|?(b))*a", "?()",
                                      "@(a*|?b)", "+(a|b)"};
    const std::vector<std::string> atoms{"a", "b", "?", "*", "[ab]"};
    for (const auto& first : atoms) {
        patterns.push_back(first);
        for (const auto& second : atoms) {
            patterns.push_back(first + second);
            for (const auto& third : atoms) {
                patterns.push_back(std::string(first).append(second).append(third));
            }
        }
    }
    std::vector<std::string> values{"", "a*b", "a1b", "a|b", "aaaaab", "ababab"};
    for (char first : {'a', 'b', '.'}) {
        values.emplace_back(1, first);
        for (char second : {'a', 'b', '.'}) {
            values.push_back(std::string{first, second});
            for (char third : {'a', 'b', '.'}) {
                values.push_back(std::string{first, second, third});
            }
        }
    }
    std::string value;
    auto reader = [&](const std::string&) { return value; };
    auto writer = [](const std::string&, const std::string&) {};
    auto checker = [](const std::string&) { return true; };
    auto match = [&](const std::string& text, const std::string& pattern) {
        return matcher.matches_pattern(text, pattern);
    };
    ParameterExpansionEvaluator reference(reader, writer, checker, match);
    ParameterExpansionEvaluator optimized(
        reader, writer, checker, match, nullptr, nullptr, nullptr, nullptr,
        [&](const std::string& text, const std::string& pattern, bool longest) {
            return matcher.match_end_positions(text, pattern, longest);
        });
    for (const auto& pattern : patterns) {
        for (const auto& text : values) {
            value = text;
            for (bool longest : {false, true}) {
                const auto ends = matcher.match_end_positions(text, pattern, longest);
                if (pattern == "+(a|b)") {
                    ok = expect(!ends, "repeating groups request the general matcher") && ok;
                    continue;
                }
                if (!expect(ends && ends->size() == text.size() + 1, "endpoint table size")) {
                    config::extglob_enabled = previous_extglob;
                    return false;
                }
                for (size_t begin = 0; begin <= text.size(); ++begin) {
                    const size_t expected =
                        test_support::reference_endpoint(matcher, text, pattern, begin, longest);
                    const std::string message = std::string("endpoint semantics: ")
                                                    .append(pattern)
                                                    .append(" on ")
                                                    .append(text);
                    ok = expect((*ends)[begin] == expected, message.c_str()) && ok;
                }
            }
            for (const char* op : {"#", "##", "%", "%%", "/", "//", "/#", "/%"}) {
                const std::string expression =
                    std::string("v").append(op).append(pattern).append(op[0] == '/' ? "/XY" : "");
                const std::string message = std::string("expansion semantics: ")
                                                .append(expression)
                                                .append(" on ")
                                                .append(text);
                ok = expect(optimized.expand(expression) == reference.expand(expression),
                            message.c_str()) &&
                     ok;
            }
        }
    }
    // Cache options must be honored by both APIs when the same text is reused.
    config::extglob_enabled = false;
    ok = expect(matcher.match_end_positions("@(a|b)", "@(a|b)", true).has_value(),
                "disabled extglob is eligible for ordinary matching") &&
         ok;
    config::extglob_enabled = previous_extglob;
    value = std::string(8192, 'a') + 'b';
    ok = expect(optimized.expand("v//z*/X") == value, "long wildcard replacement miss") && ok;
    ok = expect(optimized.expand("v//[a]/X") == std::string(8192, 'X') + 'b',
                "many global character-class replacements") &&
         ok;
    ok = expect(optimized.expand("v%%*z") == value, "long wildcard suffix miss") && ok;
    return ok;
}

bool test_fast_variable_and_env_paths() {
    auto& variables = shell->get_interpreter()->get_variable_manager();
    (void)variables.unset_nameref("__lookup_ref");
    bool ok = true;

    // Exercise find_plain_scalar_ptr across global, local, array, nameref, and LINENO paths.
    variables.set_environment_variable("__fast_scalar", "42");
    {
        const auto found = variables.find_plain_scalar_ptr("__fast_scalar");
        ok = expect(found.resolved && found.value != nullptr && *found.value == "42",
                    "find_plain_scalar_ptr resolves global scalar") &&
             ok;
    }
    {
        ok = expect(variables.set_nameref("__fast_tmp_ref", "__fast_scalar", true) &&
                        !variables.find_plain_scalar_ptr("__fast_scalar").resolved &&
                        variables.unset_nameref("__fast_tmp_ref"),
                    "find_plain_scalar_ptr defers when a nameref is active") &&
             ok;
    }
    {
        const auto missing = variables.find_plain_scalar_ptr("__fast_never_set_xyz");
        ok = expect(missing.resolved && missing.value == nullptr,
                    "find_plain_scalar_ptr resolves absent global scalar as unset") &&
             ok;
    }
    ok = expect(!variables.find_plain_scalar_ptr("LINENO").resolved,
                "find_plain_scalar_ptr defers LINENO") &&
         ok;

    // External raw setenv/unsetenv must invalidate process_env_may_have's fast snapshot.
    setenv("__fast_raw_env", "ext", 1);
    ok = expect(cjsh_env::process_env_may_have("__fast_raw_env"),
                "process_env_may_have detects raw setenv") &&
         ok;
    ok = expect(!variables.find_plain_scalar_ptr("__fast_raw_env").resolved,
                "find_plain_scalar_ptr defers raw process-only env vars") &&
         ok;
    unsetenv("__fast_raw_env");

    // Global arrays and associative arrays via find_plain_scalar_ptr and assign_numeric_variable.
    ok = expect(variables.assign_array_literal("__fast_garr", {{"one", "1"}}, false, true),
                "create global array without element 0") &&
         ok;
    ok = expect(!variables.find_plain_scalar_ptr("__fast_garr").resolved,
                "global array without index 0 falls back") &&
         ok;
    ok = expect(variables.assign_numeric_variable("__fast_garr", 77) &&
                    variables.get_variable_value("__fast_garr[0]") == "77",
                "assign_numeric_variable updates global array element 0") &&
         ok;
    {
        const auto found = variables.find_plain_scalar_ptr("__fast_garr");
        ok = expect(found.resolved && found.value != nullptr && *found.value == "77",
                    "find_plain_scalar_ptr reads global array element 0") &&
             ok;
    }
    ok = expect(variables.declare_array_attribute("__fast_gassoc", true, false, true) &&
                    variables.assign_array_literal("__fast_gassoc", {{"v", "k"}}, false, true),
                "create global associative array without key 0") &&
         ok;
    ok = expect(!variables.find_plain_scalar_ptr("__fast_gassoc").resolved,
                "global associative array without key 0 falls back") &&
         ok;
    ok = expect(variables.assign_numeric_variable("__fast_gassoc", -9) &&
                    variables.get_variable_value("__fast_gassoc[0]") == "-9",
                "assign_numeric_variable updates global associative element 0") &&
         ok;
    {
        const auto found = variables.find_plain_scalar_ptr("__fast_gassoc");
        ok = expect(found.resolved && found.value != nullptr && *found.value == "-9",
                    "find_plain_scalar_ptr reads global associative element 0") &&
             ok;
    }

    // Exercise assign_numeric_variable on new scalar, existing scalar, extremes, and subscripts.
    ok = expect(variables.assign_numeric_variable("__fast_counter", 0) &&
                    variables.assign_numeric_variable("__fast_counter", LLONG_MIN) &&
                    variables.get_variable_value("__fast_counter") == std::to_string(LLONG_MIN) &&
                    variables.assign_numeric_variable("__fast_counter", LLONG_MAX) &&
                    variables.get_variable_value("__fast_counter") == std::to_string(LLONG_MAX) &&
                    variables.assign_numeric_variable("__fast_garr[2]", 55) &&
                    variables.get_variable_value("__fast_garr[2]") == "55",
                "assign_numeric_variable handles global updates, extremes, and subscripts") &&
         ok;

    // Exercise readonly rejection on numeric writes.
    readonly_manager_set("__fast_ro");
    ok = expect(!variables.assign_numeric_variable("__fast_ro", 12),
                "assign_numeric_variable rejects readonly variables") &&
         ok;
    readonly_manager_clear("__fast_ro");

    // Exercise local scalar, unset local, exported local, local indexed and associative arrays.
    variables.push_scope();
    variables.set_local_variable("__fast_unset_local", "tmp");
    (void)variables.unset_local_variable("__fast_unset_local");
    {
        const auto found = variables.find_plain_scalar_ptr("__fast_unset_local");
        ok = expect(found.resolved && found.value == nullptr,
                    "find_plain_scalar_ptr resolves unset local") &&
             ok;
    }
    ok = expect(variables.assign_numeric_variable("__fast_unset_local", 15) &&
                    variables.get_variable_value("__fast_unset_local") == "15",
                "assign_numeric_variable materializes unset local") &&
         ok;
    variables.set_local_variable("__fast_local_exp", "1");
    variables.mark_local_as_exported("__fast_local_exp");
    const bool exported_assigned = variables.assign_numeric_variable("__fast_local_exp", 25);
    const char* exported_env = getenv("__fast_local_exp");
    ok = expect(exported_assigned && exported_env != nullptr && std::string(exported_env) == "25",
                "assign_numeric_variable mirrors exported locals to process env") &&
         ok;
    variables.set_local_variable("__fast_larr", "");
    ok = expect(variables.assign_array_literal("__fast_larr", {{"x", "1"}}, false) &&
                    variables.assign_numeric_variable("__fast_larr", 88),
                "assign_numeric_variable updates local indexed array element 0") &&
         ok;
    {
        const auto found = variables.find_plain_scalar_ptr("__fast_larr");
        ok = expect(found.resolved && found.value != nullptr && *found.value == "88",
                    "find_plain_scalar_ptr reads local indexed array element 0") &&
             ok;
    }
    variables.set_local_variable("__fast_lassoc", "");
    ok = expect(variables.declare_array_attribute("__fast_lassoc", true, true, false) &&
                    variables.assign_array_literal("__fast_lassoc", {{"b", "a"}}, false) &&
                    variables.assign_numeric_variable("__fast_lassoc", -4),
                "assign_numeric_variable updates local associative array element 0") &&
         ok;
    {
        const auto found = variables.find_plain_scalar_ptr("__fast_lassoc");
        ok = expect(found.resolved && found.value != nullptr && *found.value == "-4",
                    "find_plain_scalar_ptr reads local associative array element 0") &&
             ok;
    }

    // Exercise associative key quoting and indexed subscript expression fast paths.
    ok = expect(variables.assign_variable("__fast_gassoc['quoted key']", "qv", false) &&
                    variables.get_variable_value("__fast_gassoc['quoted key']") == "qv" &&
                    variables.assign_variable("__fast_gassoc['a'\\''b']", "sq", false) &&
                    variables.get_variable_value("__fast_gassoc['a'\\''b']") == "sq" &&
                    variables.assign_variable("__fast_garr[__fast_unset_local]", "idx15", false) &&
                    variables.get_variable_value("__fast_garr[15]") == "idx15",
                "quoted associative keys and plain identifier subscripts resolve cleanly") &&
         ok;

    // Exercise TemporaryEnvAssignmentScope deduplication, non-mirroring, and underscore cache.
    cjsh_env::set_underscore_variable("initial_arg");
    ok = expect(cjsh_env::get_shell_variable_value("_") == "initial_arg",
                "set_underscore_variable updates $_") &&
         ok;
    {
        cjsh_env::TemporaryEnvAssignmentScope scope(
            shell.get(), {{"__fast_tmp", "first"}, {"__fast_tmp", "second"}, {"_", "scoped"}},
            false, false);
        ok = expect(cjsh_env::get_shell_variable_value("__fast_tmp") == "second" &&
                        getenv("__fast_tmp") == nullptr &&
                        cjsh_env::get_shell_variable_value("_") == "scoped",
                    "non-mirrored TemporaryEnvAssignmentScope deduplicates and avoids setenv") &&
             ok;
    }
    ok = expect(!cjsh_env::shell_variable_is_set("__fast_tmp") &&
                    cjsh_env::get_shell_variable_value("_") == "initial_arg",
                "TemporaryEnvAssignmentScope restores unset and special variables") &&
         ok;
    cjsh_env::set_underscore_variable("after_scope");
    ok = expect(cjsh_env::get_shell_variable_value("_") == "after_scope",
                "set_underscore_variable refreshes cache after scope invalidation") &&
         ok;

    // Measure VariableManager hot paths (verify correctness before timing).
    const std::string local_key = "__fast_unset_local";
    const std::string global_key = "__fast_scalar";
    volatile size_t lookup_len = 0;
    test_support::report_function_time(
        "VariableManager::find_plain_scalar_ptr", "global_and_local_lookup", [&] {
            const auto l = variables.find_plain_scalar_ptr(local_key);
            const auto g = variables.find_plain_scalar_ptr(global_key);
            lookup_len = (l.value ? l.value->size() : 0) + (g.value ? g.value->size() : 0);
        });
    (void)lookup_len;
    variables.pop_scope();

    const std::string counter_key = "__fast_counter";
    long long counter_val = 0;
    ok = expect(variables.assign_numeric_variable(counter_key, 1) &&
                    variables.get_variable_value(counter_key) == "1",
                "counter numeric update precheck") &&
         ok;
    volatile bool write_ok = false;
    test_support::report_function_time(
        "VariableManager::assign_numeric_variable", "global_counter_update",
        [&] { write_ok = variables.assign_numeric_variable(counter_key, ++counter_val); });
    (void)write_ok;

    const std::string assoc_target = "__fast_gassoc[k42]";
    const std::string assoc_val = "value42";
    ok = expect(variables.assign_variable(assoc_target, assoc_val, false) &&
                    variables.get_variable_value(assoc_target) == assoc_val,
                "associative update precheck") &&
         ok;
    test_support::report_function_time(
        "VariableManager::assign_variable", "associative_array_update",
        [&] { write_ok = variables.assign_variable(assoc_target, assoc_val, false); });

    for (const char* name : {"__fast_scalar", "__fast_counter", "__fast_garr", "__fast_gassoc"}) {
        cjsh_env::unset_shell_variable_value(name);
    }
    return ok;
}

}  // namespace

int main() {
    cjsh_env::reset_shell_state();
    config::interactive_mode = false;
    config::force_interactive = false;
    const bool startup_ok = test_expansion_before_shell_startup();
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
    const bool transitions_ok = test_scalar_and_nameref_transitions();
    const bool lookup_ok = test_variable_presence_and_scope();
    const bool expansion_ok = test_parameter_expansion_work();
    const bool replacement_ok = test_parameter_replacement();
    const bool removal_ok = test_literal_pattern_removal();
    const bool import_ok = test_environment_import();
    const bool routing_ok = test_parser_parameter_operator_routing();
    const bool literals_ok = test_prompt_literals_in_expansions();
    const bool pattern_ok = test_pattern_matching();
    const bool endpoints_ok = test_pattern_endpoints_and_expansion();
    const bool frontiers_ok = test_extended_pattern_frontiers();
    const bool fast_paths_ok = test_fast_variable_and_env_paths();
    shell.reset();
    if (!lookup_ok || !expansion_ok || !replacement_ok || !removal_ok || !import_ok ||
        !pattern_ok || !transitions_ok || !endpoints_ok || !frontiers_ok || !routing_ok ||
        !literals_ok || !startup_ok || !fast_paths_ok) {
        return 1;
    }
    std::puts("All 13 variable lookup and expansion tests passed");
    return 0;
}
