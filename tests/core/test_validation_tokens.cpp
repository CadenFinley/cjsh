/*
  test_validation_tokens.cpp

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
#include <array>
#include <cstdio>
#include <locale>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "command_analysis.h"
#include "error_out.h"
#include "grammar_rules.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "syntax_parser.h"
#include "test_support.h"
#include "validation_common.h"
#include "word_scanner.h"

std::unique_ptr<Shell> shell;

namespace {

bool syntax_accepts(const std::string& source) {
    try {
        (void)syntax::parse_program(source, syntax::current_grammar_rules());
        return true;
    } catch (const syntax::SyntaxError&) {
        return false;
    }
}

using shell_validation::internal::source_lines;
using test_support::fastest_run;

bool expect(bool condition, const char* message) {
    if (!condition) {
        (void)std::fprintf(stderr, "[FAIL] %s\n", message);
    }
    return condition;
}

struct CommaWhitespace : std::ctype<char> {
    CommaWhitespace() : std::ctype<char>(classification()) {
    }

    static const mask* classification() {
        static const auto masks = [] {
            std::array<mask, table_size> result{};
            const auto& classic = std::use_facet<std::ctype<char>>(std::locale::classic());
            // classic_table() can be null on musl; query the facet instead.
            for (size_t i = 0; i < result.size(); ++i) {
                const char character = static_cast<char>(i);
                classic.is(&character, &character + 1, &result[i]);
            }
            result[','] |= space;
            result[' '] &= ~space;
            return result;
        }();
        return masks.data();
    }
};

bool test_whitespace_and_locale() {
    using shell_validation::internal::tokenize_and_get_first;
    using shell_validation::internal::tokenize_whitespace;
    const std::locale previous = std::locale::global(std::locale::classic());
    bool ok = true;
    const std::vector<std::pair<std::string, std::vector<std::string>>> cases = {
        {"", {}},
        {" \t\r\n\v\f", {}},
        {"  for\ti\nin\vone\ftwo\r\n", {"for", "i", "in", "one", "two"}},
        {"if; then", {"if;", "then"}},
        {"\"one two\" 'three four'", {"\"one", "two\"", "'three", "four'"}},
        {std::string("a\0b c", 5), {std::string("a\0b", 3), "c"}},
        {"caf\xc3\xa9 next", {"caf\xc3\xa9", "next"}},
    };
    for (const auto& [input, expected] : cases) {
        const auto [tokens, first] = tokenize_and_get_first(input);
        ok = expect(tokens == expected, "validation preserves whitespace token boundaries") && ok;
        ok = expect(first == (expected.empty() ? "" : expected.front()),
                    "validation preserves the first token") &&
             ok;
    }
    std::locale::global(std::locale(std::locale::classic(), new CommaWhitespace));
    ok = expect(tokenize_whitespace(",one two,,three,") ==
                    std::vector<std::string>({"one two", "three"}),
                "validation honors the current C++ locale's whitespace") &&
         ok;
    std::locale::global(previous);
    return ok;
}

bool test_variable_diagnostics() {
    auto* interpreter = shell->get_interpreter();
    const std::vector<std::string> lines = {
        "export __audit_export='two words'; read -r -p 'prompt words' __audit_read; "
        "declare __audit_declared=value",
        ": \"$__audit_export\" \"$__audit_read\" \"$__audit_declared\" \"$__audit_missing\"",
    };
    auto errors = interpreter->validate_variable_usage(lines);
    bool ok = expect(errors.size() == 1 && errors.front().error_code == "VAR002" &&
                         errors.front().position.line_number == 2 &&
                         errors.front().message.find("__audit_missing") != std::string::npos,
                     "declarations and read operands retain undefined-variable diagnostics");
    interpreter->get_variable_manager().set_environment_variable("__audit_missing", "defined");
    ok = expect(interpreter->validate_variable_usage(lines).empty(),
                "a subsequent validation sees newly defined variables") &&
         ok;

    const std::vector<std::string> parameter_expansions = {
        "__audit_limit=125460",
        "__audit_digit=1",
        "__audit_product=125460",
        "__audit_fangs=123456",
        "__audit_limit=${__audit_limit#\"${__audit_limit%%[^0]*}\"}",
        "__audit_limit=${__audit_limit:-0}",
        "__audit_product_rest=${__audit_product//$__audit_digit/}",
        "__audit_fangs_rest=${__audit_fangs//$__audit_digit/}",
        "if [[ ${#__audit_product_rest} != \"${#__audit_fangs_rest}\" ]]; then :; fi",
    };
    ok = expect(interpreter->validate_variable_usage(parameter_expansions).empty(),
                "parameter length, nested, and replacement expansions read base variables") &&
         ok;

    const auto multiline_parameter = interpreter->validate_variable_usage(
        {"value=1", "fallback=2", "printf \"%s\\n\" \"${value:-${fallback}", "}\""});
    ok = expect(multiline_parameter.empty(),
                "a nested parameter expansion can close across input lines") &&
         ok;

    const auto arithmetic_loop = interpreter->validate_variable_usage(
        {"__audit_limit=3; for ((__audit_i=0; __audit_i<__audit_limit; __audit_i++)); do "
         ": $__audit_i; done"});
    ok = expect(arithmetic_loop.empty(),
                "C-style loop headers define and use their arithmetic variables") &&
         ok;

    const auto arithmetic_forms = interpreter->validate_variable_usage(
        {"((__audit_arith++)); __audit_result=$((__audit_arith + 0xAB + 16#AB)); "
         ": $__audit_result"});
    ok = expect(arithmetic_forms.empty(),
                "arithmetic commands and expansions track assignments and skip base digits") &&
         ok;

    const auto array_assignment = interpreter->validate_pipeline_syntax(
        {"__audit_matches[$__audit_product]=${__audit_matches[$__audit_product]}"});
    ok = expect(array_assignment.empty(), "array assignments accept variable index expressions") &&
         ok;

    const auto real_diagnostics =
        interpreter->validate_variable_usage({"__audit_unused=1; : $__audit_still_missing"});
    ok = expect(real_diagnostics.size() == 2 &&
                    std::any_of(real_diagnostics.begin(), real_diagnostics.end(),
                                [](const auto& error) { return error.error_code == "VAR002"; }) &&
                    std::any_of(real_diagnostics.begin(), real_diagnostics.end(),
                                [](const auto& error) { return error.error_code == "VAR003"; }),
                "undefined reads and unused assignments retain diagnostics") &&
         ok;

    const auto malformed = interpreter->validate_variable_usage({": \"${__audit_unclosed\""});
    bool found = false;
    for (const auto& error : malformed) {
        found =
            found || (error.error_code == "SYN008" && error.severity == ErrorSeverity::CRITICAL);
    }
    ok = expect(found, "unclosed parameter expansion remains a critical syntax error") && ok;
    return ok;
}

bool test_execution_variable_syntax() {
    auto* interpreter = shell->get_interpreter();
    const std::vector<std::string> cases = {
        ": literal",
        "value=unused",
        ": $missing",
        ": ${missing:-fallback}",
        ": \"${missing\"",
        ": ${first ${second",
        ": '${literal'",
        ": \\${escaped",
        ": ignored # ${comment",
        ": $((1 + 2)) ${unclosed",
        ": $((1 + ${nested}))",
        ": \"${closed}\" ${open",
        ": \"one\ntwo ${open\"",
    };
    bool ok = true;
    for (const auto& line : cases) {
        const auto complete = interpreter->validate_variable_usage({line});
        const auto syntax = interpreter->validate_variable_usage({line}, false);
        size_t index = 0;
        for (const auto& error : complete) {
            if (error.severity != ErrorSeverity::CRITICAL) {
                continue;
            }
            ok = expect(index < syntax.size(), "execution retains every blocking variable error") &&
                 ok;
            if (index < syntax.size()) {
                const auto& actual = syntax[index];
                ok = expect(actual.error_code == error.error_code &&
                                actual.severity == error.severity &&
                                actual.message == error.message &&
                                actual.position.line_number == error.position.line_number &&
                                actual.suggestion == error.suggestion,
                            "execution preserves variable syntax diagnostics and source lines") &&
                     ok;
            }
            ++index;
        }
        ok = expect(index == syntax.size(), "execution omits advisory variable diagnostics") && ok;
    }
    ok = expect(shell->execute(": \"${missing\"") == 2,
                "normal execution rejects unclosed parameter expansions") &&
         ok;
    cjsh_env::clear_exit_request();
    ok = expect(shell->execute(": ${missing:-fallback}") == 0,
                "normal execution accepts default expansion of an unset variable") &&
         ok;
    return ok;
}

bool test_assignment_diagnostics() {
    auto* interpreter = shell->get_interpreter();
    const std::vector<std::string> defined = {
        "__audit_first=1; __audit_second=2; : $__audit_first $__audit_second",
        "__audit_first=1 __audit_second=2; : $__audit_first $__audit_second",
        "true && __audit_value=1; : $__audit_value",
        "false || __audit_value=1; : $__audit_value",
        "for __audit_item in one; do __audit_value=1; : $__audit_item $__audit_value; done",
        "for __audit_item in one; do\n: $__audit_item\n__audit_value=1\n: $__audit_value\ndone",
        "if __audit_condition=1; then __audit_value=2; : $__audit_condition $__audit_value; fi",
        "if false; then :; elif __audit_value=1; then : $__audit_value; else "
        "__audit_other=2; : $__audit_other; fi",
        "while __audit_value=1; do : $__audit_value; break; done",
        "until __audit_value=1; do : $__audit_value; done",
        "{ __audit_value=1; : $__audit_value; }",
        "(__audit_value=1; : $__audit_value)",
        "__audit_value='two; words'; : $__audit_value",
        "__audit_value==literal; : $__audit_value",
        "__audit_value=~literal; : $__audit_value",
    };
    bool ok = true;
    for (const auto& script : defined) {
        const auto lines = source_lines(script);
        ok = expect(interpreter->validate_variable_usage(lines).empty(),
                    ("assignments are recognized throughout command lists: " + script).c_str()) &&
             ok;
    }

    const std::vector<std::string> arguments = {
        "echo __audit_argument=1",
        "echo '__audit_argument=1'",
        "echo \"text; __audit_argument=1\"",
        "echo do __audit_argument=1",
        "echo then __audit_argument=1",
        "echo else __audit_argument=1",
        "echo if __audit_argument=1",
        "echo { __audit_argument=1 }",
        "echo $((1 + 2)) __audit_argument=1",
        "echo ${PATH:-fallback} __audit_argument=1",
        "echo $(printf literal) __audit_argument=1",
        "echo `printf literal` __audit_argument=1",
        "[ __audit_argument=1 = text ]",
        "[[ yes = yes && __audit_argument=1 = text ]]",
        "test __audit_argument=1 = text",
        "for __audit_item in do __audit_argument=1; do : $__audit_item; done",
        ": # __audit_argument=1",
    };
    for (const auto& command : arguments) {
        const auto errors =
            interpreter->validate_variable_usage(source_lines(command + "\n: $__audit_argument"));
        ok = expect(errors.size() == 1 && errors.front().error_code == "VAR002" &&
                        errors.front().position.line_number == 2 &&
                        errors.front().message.find("__audit_argument") != std::string::npos,
                    ("assignment-like arguments do not define variables: " + command).c_str()) &&
             ok;
    }

    const auto unused = interpreter->validate_variable_usage({"if __audit_unused=1; then :; fi"});
    ok = expect(unused.size() == 1 && unused.front().error_code == "VAR003",
                "a conditional assignment produces one unused-variable diagnostic") &&
         ok;
    const auto multiline_unused =
        interpreter->validate_variable_usage({"printf '%s' 'first\nsecond';\n__audit_unused=1"});
    ok = expect(multiline_unused.size() == 1 && multiline_unused.front().error_code == "VAR003" &&
                    multiline_unused.front().position.line_number == 3,
                "assignments after multiline quotes retain their source line") &&
         ok;
    return ok;
}

bool test_inline_prime_loop_diagnostics() {
    bool ok = true;
    for (const std::string suffix : {"", "\n     "}) {
        const std::string script =
            "for n in $(seq 2 100); do d=2; p=1; while [ $((d*d)) -le $n ]; do "
            "if [ $((n%d)) -eq 0 ]; then p=0; break; fi; d=$((d+1)); done; "
            "[ $p -eq 1 ] && printf '%s ' \"$n" +
            suffix + "\"; done; echo";
        ok = expect(syntax_accepts(script),
                    "the syntax tree accepts the prime loop with either quote layout") &&
             ok;
    }
    return ok;
}

bool test_control_validator_filter() {
    auto* interpreter = shell->get_interpreter();
    bool ok = true;
    for (const auto& line : {": ordinary words", ": before select while until if case", "'for' x",
                             "different argument", "casework word"}) {
        ok = expect(interpreter->validate_loop_syntax({line}).empty() &&
                        interpreter->validate_conditional_syntax({line}).empty(),
                    "keyword substrings and quoted words remain ordinary commands") &&
             ok;
    }
    for (const auto& line : {"for;", "for", "select", "while", "until"}) {
        ok = expect(!interpreter->validate_loop_syntax({line}).empty(),
                    "all loop leaders retain incomplete-header diagnostics") &&
             ok;
    }
    for (const auto& line : {"if", "case"}) {
        ok = expect(!interpreter->validate_conditional_syntax({line}).empty(),
                    "conditional leaders retain incomplete-header diagnostics") &&
             ok;
    }
    const std::locale previous =
        std::locale::global(std::locale(std::locale::classic(), new CommaWhitespace));
    ok = expect(!interpreter->validate_loop_syntax({",while,"}).empty() &&
                    !interpreter->validate_conditional_syntax({",if,"}).empty(),
                "keyword filtering preserves custom locale tokenization") &&
         ok;
    std::locale::global(previous);
    return ok;
}

bool test_literal_control_keywords() {
    auto* interpreter = shell->get_interpreter();
    const std::string marker_text =
        std::string("\x1E__SUBST_LITERAL_START__\x1Ehidden\x1E__SUBST_LITERAL_END__\x1E") +
        "__NOENV_START__hidden__NOENV_END____CJSH_SUBST__";
    bool ok = true;
    const std::string input = "echo " + marker_text + " $(echo if)";
    const std::string expected = "echo " + marker_text + " $(       )";
    const std::string masked =
        shell_validation::internal::sanitize_command_substitutions_for_validation(input);
    ok = expect(
             masked == expected && masked.size() == input.size(),
             "validation masks parsed substitutions without changing literal markers or columns") &&
         ok;
    const std::string multiline = "echo \"$(echo if\nthen)\" then";
    const std::string masked_multiline =
        shell_validation::internal::sanitize_command_substitutions_for_validation(multiline);
    ok = expect(masked_multiline.size() == multiline.size() &&
                    std::count(masked_multiline.begin(), masked_multiline.end(), '\n') == 1 &&
                    masked_multiline.back() == 'n' &&
                    syntax::QuoteMap(masked_multiline).quote(6) == syntax::Quote::Double,
                "validation preserves line breaks, columns, and enclosing quotes") &&
         ok;
    const std::vector<std::pair<std::string, std::string>> blocks = {
        {"if true; then", "fi"},      {"while false; do", "done"}, {"until true; do", "done"},
        {"for i in one; do", "done"}, {"case x in x)", "esac"},
    };
    for (const auto& [header, closer] : blocks) {
        for (const auto& argument :
             {closer, std::string("'").append(closer).append("'"),
              std::string("\"text ").append(closer).append(" text\""), "\\" + closer,
              "ok # " + closer, std::string("\"; ").append(closer).append("\"")}) {
            std::string unfinished = header;
            unfinished += " echo ";
            unfinished += argument;
            syntax::CompletenessCheck check;
            ok = expect(!check.complete(unfinished + "\n", syntax::current_grammar_rules()),
                        ("literal keyword should not close a block: " + unfinished).c_str()) &&
                 ok;
        }
        std::string closed = header;
        closed += " echo '";
        closed += closer;
        closed += '\'';
        closed += closer == "esac" ? ";; " : "; ";
        closed += closer;
        syntax::CompletenessCheck check;
        ok = expect(check.complete(closed + "\n", syntax::current_grammar_rules()),
                    ("a real terminator should close the block: " + closed).c_str()) &&
             ok;
    }
    for (const auto& line : {"if echo then", "if echo 'a then b'", "if echo ok # then"}) {
        ok = expect(!interpreter->validate_conditional_syntax({line}).empty(),
                    "a literal then should not satisfy the if header") &&
             ok;
    }
    return ok;
}

bool test_unexpected_then() {
    auto* interpreter = shell->get_interpreter();
    bool ok = true;
    const std::vector<std::string> typo = {"while false; do", "    f [ 1 -eq 1 ]; then",
                                           "        echo BODY", "    fi", "done"};
    const auto errors = interpreter->validate_script_syntax(typo);
    ok = expect(errors.size() == 1 && errors.front().position.line_number == 2 &&
                    errors.front().position.column_start == 4 &&
                    errors.front().position.column_end == 5 &&
                    errors.front().message.find("'f' instead of 'if'") != std::string::npos,
                "the malformed header points at f without a cascading fi diagnostic") &&
         ok;

    for (const auto& script : {
             "f [ 1 -eq 1 ]; then :; fi",
             "while false; do f [ 1 -eq 1 ]; then :; fi; done",
             "if true; then f [ 1 -eq 1 ]; then :; fi; fi",
             "f() { f [ 1 -eq 1 ]; then :; fi; }; f",
             "[ 1 -eq 1 ]; then :; fi",
             "if true; then :; fi; true; then :; fi",
         }) {
        ok = expect(!syntax_accepts(script),
                    "the syntax tree rejects an unexpected then in every layout") &&
             ok;
    }
    for (const auto& script : {
             "f() { :; }; f [ 1 -eq 1 ]",
             "if true; then if false; then :; elif true; then :; else :; fi; fi",
             "if f [ 1 -eq 1 ]; then\n:\nfi",
             "if true\nthen\n:\nfi",
             "printf '%s' 'f [ 1 -eq 1 ]; then'; echo then",
             "echo \\then; echo th'en'; echo {then}",
             "echo ok # f [ 1 -eq 1 ]; then",
             "case x in then | if) :;; x) if true; then :; fi;; esac",
             "if (if true; then :; fi); then :; fi",
             "if if true; then :; fi | cat; then :; fi",
             "if case x in fi) :;; x) :;; esac; then :; fi",
             "(( then = 1 )); for ((if=0; if<1; if++)); do :; done",
             "[[ yes = yes && then = then ]]",
             "[[ x = \" ]] \" && then = then ]]",
             "cat <<EOF\nf [ 1 -eq 1 ]; then\nEOF",
         }) {
        ok = expect(
                 syntax_accepts(script),
                 ("valid conditional and literal keywords remain accepted: " + std::string(script))
                     .c_str()) &&
             ok;
    }
    return ok;
}

}  // namespace

// The lexer decides the quotes in validation, so these inputs are not errors.
bool test_lexer_quotes() {
    auto* interpreter = shell->get_interpreter();
    const auto has_code = [](const auto& errors, const std::string& code) {
        return std::any_of(errors.begin(), errors.end(),
                           [&code](const auto& error) { return error.error_code == code; });
    };
    bool ok = expect(!has_code(interpreter->validate_script_syntax({"echo $'it\\'s'"}), "SYN001"),
                     "\\' does not end a $'...' string");
    ok = expect(interpreter->validate_heredoc_syntax({"echo $((1 << 2)) # x <<E"}).empty(),
                "a << in a comment starts no here-document") &&
         ok;
    ok = expect(command_analysis::find_command_end("echo $(a; b); c", 0) == 12,
                "a ; inside $( ) does not end the command") &&
         ok;
    ok = expect(command_analysis::find_command_end("echo `a; b`; c", 0) == 11,
                "a ; inside a backquote does not end the command") &&
         ok;
    for (const char* line :
         {"echo hi # $(this)", "echo hi # `date", "echo \"price: \\$(cost)\"", "echo \\`date"}) {
        const auto errors = interpreter->validate_parameter_expansions({line});
        ok = expect(!has_code(errors, "SYN005") && !has_code(errors, "SYN006"),
                    "an escaped or commented $( or ` is no substitution") &&
             ok;
    }
    // One scan for each line. A line 4 times as long must take less than 8 times as
    // long. A scan for each occurrence takes about 16 times as long.
    const auto line_of = [](const char* item, int count) {
        std::string line = "true";
        for (int i = 0; i < count; ++i) {
            line += item;
        }
        return line;
    };
    const auto grows_linearly = [&](const char* item, auto&& validate) {
        const std::string small = line_of(item, 750);
        const std::string large = line_of(item, 3000);
        const double small_seconds = fastest_run([&] { (void)validate(small); });
        const double large_seconds = fastest_run([&] { (void)validate(large); });
        return large_seconds < 8 * small_seconds;
    };
    ok = expect(grows_linearly(" \\$(a",
                               [&](const std::string& line) {
                                   return interpreter->validate_parameter_expansions({line});
                               }),
                "escaped substitutions validate in linear time") &&
         ok;
    ok = expect(grows_linearly(" >/dev/null",
                               [&](const std::string& line) {
                                   return interpreter->validate_redirection_syntax({line});
                               }),
                "redirections validate in linear time") &&
         ok;
    ok = expect(grows_linearly(" a=(1)",
                               [&](const std::string& line) {
                                   return interpreter->validate_array_syntax({line});
                               }),
                "array literals validate in linear time") &&
         ok;
    ok = expect(has_code(interpreter->validate_parameter_expansions({"echo $(date"}), "SYN005") &&
                    has_code(interpreter->validate_parameter_expansions({"echo `date"}), "SYN006"),
                "an open substitution is still an error") &&
         ok;
    // extract_next_token reads the tokens with the rules of the current dialect.
    const auto tokens_of = [](const std::string& text) {
        std::vector<std::string> tokens;
        size_t cursor = 0;
        size_t start = 0;
        size_t end = 0;
        while (command_analysis::extract_next_token(text, cursor, start, end)) {
            tokens.push_back(text.substr(start, end - start));
        }
        return tokens;
    };
    const std::string array = "x a=(1 2)";
    const auto native_tokens = tokens_of(array);
    config::set_shell_dialect(config::ShellDialect::Posix);
    const auto posix_tokens = tokens_of(array);
    config::set_shell_dialect(config::ShellDialect::Cjsh);
    ok = expect(native_tokens.size() == 2 && posix_tokens.size() == 3,
                "a dialect change reads the same text again") &&
         ok;
    ok = expect(tokens_of("echo `a b` c").size() == 3, "a backquote is one token") && ok;
    std::vector<command_analysis::CommentRange> comments;
    (void)command_analysis::sanitize_input_for_analysis("echo \"a # b\" c # it's", &comments);
    ok = expect(comments.size() == 1 && comments.front().start == 15,
                "a # in quotes starts no comment") &&
         ok;
    return ok;
}

int main() {
    test_support::initialize_shell(shell);
    const bool tokens_ok = test_whitespace_and_locale();
    const bool diagnostics_ok = test_variable_diagnostics();
    const bool execution_ok = test_execution_variable_syntax();
    const bool assignments_ok = test_assignment_diagnostics();
    const bool prime_loop_ok = test_inline_prime_loop_diagnostics();
    const bool control_ok = test_control_validator_filter();
    const bool literal_keywords_ok = test_literal_control_keywords();
    const bool unexpected_then_ok = test_unexpected_then();
    const bool lexer_quotes_ok = test_lexer_quotes();
    shell.reset();
    if (tokens_ok && diagnostics_ok && execution_ok && assignments_ok && prime_loop_ok &&
        control_ok && literal_keywords_ok && unexpected_then_ok && lexer_quotes_ok) {
        std::puts("All 9 validation token tests passed");
        return 0;
    }
    (void)std::fprintf(stderr, "%d/9 validation token tests failed\n",
                       !tokens_ok + !diagnostics_ok + !execution_ok + !assignments_ok +
                           !prime_loop_ok + !control_ok + !literal_keywords_ok +
                           !unexpected_then_ok + !lexer_quotes_ok);
    return 1;
}
