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
#include <string_view>
#include <utility>
#include <vector>

#include "command_analysis.h"
#include "error_out.h"
#include "grammar_rules.h"
#include "interpreter.h"
#include "parser_utils.h"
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
using test_support::paired_growth;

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

bool test_validation_scanning_edges() {
    using shell_validation::internal::analyze_for_loop_syntax;
    using shell_validation::internal::for_each_effective_char;
    using shell_validation::internal::IterationAction;
    using shell_validation::internal::QuoteState;
    using shell_validation::internal::validate_array_index_expression;

    const struct {
        const char* input;
        bool valid;
        const char* issue;
    } index_cases[] = {
        {"", false, "Empty array index"},
        {"item+2*(value-1)%size", true, ""},
        {"$name_2", true, ""},
        {"${name_2}", true, ""},
        {"item value", false, "Array index cannot contain whitespace"},
        {"${unclosed", false, "Invalid characters in array index"},
        {"name[index]", false, "Invalid characters in array index"},
        {"$", false, "Invalid characters in array index"},
    };
    bool ok = true;
    for (const auto& test : index_cases) {
        std::string issue;
        const bool valid = validate_array_index_expression(test.input, issue);
        ok = expect(valid == test.valid, "array index scanner returns the expected validity") && ok;
        ok = expect(issue == test.issue, "array index scanner returns the exact diagnostic") && ok;
    }

    const std::string line = "for x; do echo x; done";
    std::string scanned;
    std::vector<size_t> offsets;
    for_each_effective_char(line, true, false,
                            [&](size_t offset, char character, QuoteState, size_t&) {
                                if (character == ';') {
                                    return IterationAction::Break;
                                }
                                offsets.push_back(offset);
                                scanned.push_back(character);
                                return IterationAction::Continue;
                            });
    ok = expect(scanned == "for x" && offsets == std::vector<size_t>({0, 1, 2, 3, 4}),
                "effective character scanning preserves byte offsets and stops at the callback") &&
         ok;

    const auto incomplete_loop =
        analyze_for_loop_syntax({"for", "((i=0;", "i<3;", "i++"}, "for ((i=0; i<3; i++");
    ok = expect(incomplete_loop.incomplete,
                "an unfinished C-style loop header remains incomplete") &&
         ok;
    return ok;
}

bool test_variable_diagnostics() {
    auto* interpreter = shell->get_interpreter();
    const std::pair<const char*, const char*> identifier_cases[] = {
        {"[red]=#ff0000", "red"},
        {"[blue]=#0000ff", "blue"},
        {"map[key]=value", "map"},
        {"123", ""},
        {"", ""},
    };
    bool ok = true;
    for (const auto& [token, expected] : identifier_cases) {
        ok = expect(shell_validation::internal::extract_identifier_from_token(token) == expected,
                    "validation extracts the identifier from associative key/value tokens") &&
             ok;
    }
    for (const auto& word : {"name+=value", "map[key]+=value", "[key]=value"}) {
        ok = expect(looks_like_assignment(word), word) && ok;
    }
    for (const auto& word :
         {"+=value", "[]=value", "[key=value", "1map[key]=value", "map[]=value", "=value"}) {
        ok = expect(!looks_like_assignment(word), word) && ok;
    }
    const std::vector<std::string> lines = {
        "export __audit_export='two words'; read -r -p 'prompt words' __audit_read; "
        "declare __audit_declared=value",
        ": \"$__audit_export\" \"$__audit_read\" \"$__audit_declared\" \"$__audit_missing\"",
    };
    auto errors = interpreter->validate_variable_usage(lines);
    ok = expect(errors.size() == 1 && errors.front().error_code == "VAR002" &&
                    errors.front().position.line_number == 2 &&
                    errors.front().message.find("__audit_missing") != std::string::npos,
                "declarations and read operands retain undefined-variable diagnostics") &&
         ok;
    volatile size_t error_count = 0;
    test_support::report_function_time(
        "ShellScriptInterpreter::validate_variable_usage", "undefined_variable",
        [&] { error_count = interpreter->validate_variable_usage(lines).size(); });
    (void)error_count;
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

    const auto associative = interpreter->validate_variable_usage(
        {"declare -A __audit_colors=([red]='#ff0000' [blue]='#0000ff')",
         ": \"${__audit_colors[red]}\" \"${__audit_colors[blue]}\""});
    ok = expect(associative.empty(),
                "associative array keys and values preserve the declared variable name") &&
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

    ok = expect(interpreter->validate_variable_usage({"HISTSIZE=10; HISTFILESIZE=20"}).empty(),
                "the shell reads the history limits") &&
         ok;

    const auto declaration_query = interpreter->validate_variable_usage(
        {"declare -p __audit_declared; declare -f __audit_function; : $__audit_declared"});
    ok = expect(std::any_of(declaration_query.begin(), declaration_query.end(),
                            [](const auto& e) {
                                return e.error_code == "VAR002" &&
                                       e.message.find("__audit_declared") != std::string::npos;
                            }),
                "declare query options do not define queried variable names") &&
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
        return paired_growth(line_of(item, 750), line_of(item, 3000),
                             [&](std::string_view line) { (void)validate(std::string(line)); }) < 8;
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

bool test_expression_and_redirection_diagnostics() {
    using Interpreter = ShellScriptInterpreter;
    using Validator =
        std::vector<Interpreter::SyntaxError> (Interpreter::*)(const std::vector<std::string>&);
    auto* interpreter = shell->get_interpreter();
    const struct {
        Validator validate;
        const char* source;
        const char* code;
        ErrorSeverity severity = ErrorSeverity::ERROR;
    } cases[] = {
        {&Interpreter::validate_arithmetic_expressions, "echo $((1 + 2)", "ARITH001"},
        {&Interpreter::validate_arithmetic_expressions, "echo $(())", "ARITH002"},
        {&Interpreter::validate_arithmetic_expressions, "echo $((1 + ))", "ARITH003"},
        {&Interpreter::validate_arithmetic_expressions, "echo $((1/0))", "ARITH004",
         ErrorSeverity::WARNING},
        {&Interpreter::validate_arithmetic_expressions, "echo $((1) + 2)", "ARITH005"},
        {&Interpreter::validate_arithmetic_expressions, "echo $[1+2]", "ARITH006",
         ErrorSeverity::WARNING},
        {&Interpreter::validate_pipeline_syntax, "a[]=value", "VAR005"},
        {&Interpreter::validate_pipeline_syntax, "a[inner[1]]=value", "VAR005"},
        {&Interpreter::validate_pipeline_syntax, "a[${bad]=value", "VAR005"},
        {&Interpreter::validate_parameter_expansions, "9name=value", "VAR004"},
        {&Interpreter::validate_parameter_expansions, "item= value", "VAR005"},
        {&Interpreter::validate_array_syntax, "items=(zero", "SYN009"},
        {&Interpreter::validate_pipeline_syntax, "items[1 2]=value", "VAR005"},
        {&Interpreter::validate_pipeline_syntax, "| grep pattern", "PIPE002"},
        {&Interpreter::validate_pipeline_syntax, "echo ok || | cat", "PIPE001"},
        {&Interpreter::validate_pipeline_syntax, "echo ok | &", "PIPE001"},
        {&Interpreter::validate_redirection_syntax, "echo text >", "RED001"},
        {&Interpreter::validate_redirection_syntax, "echo text >&bad", "RED002"},
        {&Interpreter::validate_redirection_syntax, "echo text > >out", "RED005"},
        {&Interpreter::validate_redirection_syntax, "cat < <in", "RED005"},
        {&Interpreter::validate_redirection_syntax, "echo text >> >out", "RED005"},
        {&Interpreter::validate_redirection_syntax, "cat << <EOF", "RED005"},
    };
    bool ok = true;
    for (const auto& test : cases) {
        const auto errors = (interpreter->*test.validate)({"# line one", test.source});
        const auto found = std::find_if(errors.begin(), errors.end(), [&](const auto& error) {
            return error.error_code == test.code && error.severity == test.severity;
        });
        ok = expect(found != errors.end() && found->position.line_number == 2 &&
                        found->position.column_end > found->position.column_start &&
                        !found->suggestion.empty(),
                    (std::string(test.code) + " describes " + test.source).c_str()) &&
             ok;
    }
    const auto nested_arithmetic =
        interpreter->validate_arithmetic_expressions({"echo $((1 + (2 * (3 + 4))))"});
    ok = expect(nested_arithmetic.empty(),
                "balanced nested arithmetic groups pass expression validation") &&
         ok;
    const auto closed =
        interpreter->validate_array_syntax({R"SH(items=(zero '(' "$(echo text)" escaped\)))SH"});
    const auto descriptors = interpreter->validate_redirection_syntax(
        {R"SH(echo text >&2 3<&$source 4>&- >"path with spaces" >$(printf '%s' 'other path'))SH"});
    ok = expect(closed.empty() && descriptors.empty(),
                "Quoted delimiters and valid redirection operands pass validation") &&
         ok;
    return ok;
}

bool test_posix_extension_diagnostics() {
    auto* interpreter = shell->get_interpreter();
    config::set_shell_dialect(config::ShellDialect::Posix);
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"echo off; [[ -n test ]]", "POSIX001"},
        {"function demo { :; }", "POSIX002"},
        {"echo data |& cat", "POSIX007"},
        {"echo data &>>file", "POSIX008"},
        {"source file", "POSIX009"},
        {"local sample=1", "POSIX010"},
        {"typeset sample=1", "POSIX011"},
        {"sleep 1 &^!", "POSIX012"},
        {"case x in x) : ;;& esac", "POSIX013"},
        {"((sample += 1))", "POSIX015"},
        {"for ((i=0; i<1; ++i)); do :; done", "POSIX015"},
        {"select sample in value; do :; done", "POSIX016"},
    };
    bool ok = true;
    for (const auto& test : cases) {
        const auto errors = interpreter->validate_script_syntax({"# line one", test.first});
        ok = expect(std::any_of(errors.begin(), errors.end(),
                                [&](const auto& error) {
                                    return error.error_code == test.second &&
                                           error.position.line_number == 2 &&
                                           error.severity == ErrorSeverity::ERROR &&
                                           !error.suggestion.empty();
                                }),
                    (test.second + " describes " + test.first).c_str()) &&
             ok;
    }
    const auto plain = interpreter->validate_script_syntax(
        {R"SH(printf '%s\n' '[[ |& &^ &> ;;&' $((1 << 2)) # |&)SH"});
    ok = expect(plain.empty(),
                "POSIX validation accepts quoted operators and arithmetic expansion") &&
         ok;
    const auto redirections =
        interpreter->validate_redirection_syntax({"cat <(echo text)", "cat <<<text"});
    ok = expect(redirections.size() == 2 && redirections[0].error_code == "POSIX003" &&
                    redirections[1].error_code == "POSIX004",
                "POSIX validation reports process substitution and here-strings separately") &&
         ok;
    const auto array = interpreter->validate_array_syntax({"items=(one two)"});
    ok = expect(array.size() == 1 && array[0].error_code == "POSIX005",
                "POSIX validation reports array declarations") &&
         ok;
    const auto parameter = interpreter->validate_parameter_expansions({R"(: "${item:1}")"});
    ok = expect(parameter.size() == 1 && parameter[0].error_code == "POSIX014",
                "POSIX validation reports substring expansion") &&
         ok;
    config::set_shell_dialect(config::ShellDialect::Cjsh);
    return ok;
}

bool test_parser_delimiter_helpers() {
    bool ok = true;
    size_t end = 0;
    const std::string substitution =
        R"SH($(case x in (x) printf '%s' "$(echo ')')";; (*) :;; esac) suffix)SH";
    ok = expect(parser_find_matching_command_substitution_end(substitution, 2, end) &&
                    substitution.substr(end) == ") suffix",
                "Command substitution skips case patterns and quoted closers") &&
         ok;
    ok = expect(!parser_find_matching_command_substitution_end("$(echo missing", 2, end),
                "An unfinished command substitution has no closing delimiter") &&
         ok;
    const std::string group =
        "(if true; then case x in (x) case y in y) echo case;; esac;& (*) :;; esac; fi) tail";
    ok = expect(find_matching_paren(group, 0) == group.rfind(')'),
                "Case patterns and nested cases preserve the outer group delimiter") &&
         ok;
    ok = expect(find_matching_paren("(case x in x) :;; esac", 0) == std::string::npos,
                "A case pattern cannot close an unfinished group") &&
         ok;
    const std::string loop = "for item in do re mi; do echo ok; done";
    ok = expect(parser_find_inline_do_position(loop) == loop.find("; do") + 2,
                "A loop item named do does not start the body") &&
         ok;
    const std::string arithmetic = R"SH((( "ignored ))" + 'ignored ((' + ((1)) + \) )) tail)SH";
    size_t start = 0;
    size_t after = 0;
    ok = expect(parser_find_balanced_double_parens(arithmetic, 0, start, end, after) &&
                    start == 2 && end + 2 == after && arithmetic.substr(after) == " tail",
                "Arithmetic delimiters skip quotes, escapes, and nested groups") &&
         ok;
    ok = expect(!parser_find_balanced_double_parens("((1 + ((2))", 0, start, end, after),
                "An inner pair cannot close an unfinished arithmetic expression") &&
         ok;
    const std::string expansion = R"(${name:-${other:-'{x}'}\}} suffix)";
    ok = expect(parser_find_matching_parameter_expansion_end(expansion, 1, end) &&
                    expansion.substr(end) == "} suffix",
                "Parameter expansion skips escaped and nested braces") &&
         ok;
    ok = expect(!parser_find_matching_parameter_expansion_end(R"(${name:-${other)", 1, end),
                "An unfinished nested expansion has no closing delimiter") &&
         ok;
    const std::string block =
        "while echo done; do until true; do echo 'done'; done; echo done; done; echo suffix";
    int depth = 0;
    end = parser_find_block_end(block, {"while", "until"}, "done", depth);
    ok = expect(end == block.rfind("done") && depth == 0,
                "Block scanning skips literal keywords and matches the outer closer") &&
         ok;
    depth = 0;
    ok = expect(parser_find_block_end("while true; do :\n", {"while"}, "done", depth) ==
                        std::string::npos &&
                    depth == 1,
                "Block scanning preserves the depth of an unfinished loop") &&
         ok;
    ok = expect(parser_is_command_group_brace("then { :; }", 5) &&
                    parser_is_command_group_brace("echo value; { :; }", 12) &&
                    parser_is_command_group_brace("echo value\n  { :; }", 13) &&
                    !parser_is_command_group_brace("echo value {x,y}", 11) &&
                    !parser_is_command_group_brace("echo value {", 11),
                "Group braces are separate tokens at command boundaries") &&
         ok;
    const std::string escapes = R"($'\a\b\f\v\c\\\u20ac\U0001f600\xZZ' tail)";
    std::string quoted;
    ok = expect(decode_dollar_single_quote(escapes, 0, end, quoted) &&
                    escapes.substr(end) == " tail" &&
                    quoted == "'\a\b\f\v\x1c\xe2\x82\xac\xf0\x9f\x98\x80\\xZZ'",
                "Dollar quotes decode controls and multibyte Unicode") &&
         ok;
    ok = expect(!decode_dollar_single_quote("$'unfinished", 0, end, quoted),
                "An unfinished dollar quote has no decoded word") &&
         ok;
    return ok;
}

bool test_control_diagnostics() {
    auto* interpreter = shell->get_interpreter();
    const struct {
        const char* source;
        const char* code;
        const char* message;
    } cases[] = {
        {"elif false", "SYN001", "'elif' without matching"},
        {"else", "SYN001", "'else' without matching"},
        {"done", "SYN001", "'done' without matching"},
        {"esac", "SYN001", "'esac' without matching"},
        {"}", "SYN001", "Unmatched closing brace"},
        {"until", "SYN003", "missing condition expression and 'do'"},
        {"until [ -n value; do :; done", "SYN003", "Unclosed test expression"},
        {"case x", "SYN008", "missing 'in' keyword"},
        {"if", "SYN004", "missing condition and 'then'"},
        {"select item in; do :; done", "SYN002", "missing selection list"},
        {"select item in value", "SYN002", "missing 'do'"},
        {"select item in value; do :", "SYN002", "missing closing 'done'"},
        {"select 9item in value; do :; done", "SYN002", "invalid loop variable"},
        {"function", "FUNC001", "missing name"},
        {"9name() { :; }", "FUNC002", "Invalid function name"},
        {"cat <<EOF", "SYN010", "missing 'EOF'"},
    };
    bool ok = true;
    for (const auto& test : cases) {
        const auto errors = interpreter->validate_comprehensive_syntax({"# line one", test.source});
        ok = expect(std::any_of(errors.begin(), errors.end(),
                                [&](const auto& error) {
                                    return error.error_code == test.code &&
                                           error.position.line_number == 2 &&
                                           error.message.find(test.message) != std::string::npos;
                                }),
                    (std::string(test.code) + " describes " + test.source).c_str()) &&
             ok;
    }
    const auto conditional = interpreter->validate_script_syntax(
        {"if false; then", "  :", "elif true; then", "  :", "else", "  :", "fi"});
    ok = expect(conditional.empty(), "Each branch belongs to the same conditional") && ok;
    const std::vector<std::string> clean_script = {
        "for item in one two three; do",
        "  if [ -n \"$item\" ]; then",
        "    printf '%s\\n' \"$item\"",
        "  fi",
        "done",
    };
    ok = expect(interpreter->validate_script_syntax(clean_script).empty(),
                "Clean multiline script validates with no diagnostics") &&
         ok;
    volatile size_t clean_errors = 0;
    test_support::report_function_time(
        "ShellScriptInterpreter::validate_script_syntax", "clean_multiline_script",
        [&] { clean_errors = interpreter->validate_script_syntax(clean_script).size(); });
    (void)clean_errors;
    const auto case_lines =
        interpreter->validate_script_syntax({"case item", "in", "item) :;;", "esac"});
    ok = expect(case_lines.empty(), "A case header accepts 'in' on the next line") && ok;
    const auto complex_control = interpreter->validate_script_syntax({
        "if [[ $x == then ]] && (( x + 1 > 0 )); then # comment with fi",
        "  case $x in",
        "    if|then|esac) echo $(if true; then echo ok; fi) ;;",
        "    @(a|b)) echo ext ;;",
        "  esac",
        "fi",
    });
    ok = expect(
             complex_control.empty(),
             "Single-pass control keyword scanner ignores [[ ]], (( )), comments, and patterns") &&
         ok;
    const auto typo_then = interpreter->validate_script_syntax({"f true; then echo bad; fi"});
    ok = expect(!typo_then.empty() && typo_then.front().error_code == "SYN004" &&
                    typo_then.front().message.find("possible typo 'f'") != std::string::npos,
                "Unexpected then still diagnoses leading typo 'f'") &&
         ok;
    const auto bg_usage = interpreter->validate_variable_usage({"x=1 &^! echo $x"});
    ok = expect(bg_usage.empty(), "Auto-background silent separator tokenizes cleanly") && ok;
    const auto closed_doc =
        interpreter->validate_heredoc_syntax({"cat <<-'END'", "\tbody", "\tEND"});
    ok = expect(closed_doc.empty(), "A quoted heredoc delimiter matches after tab stripping") && ok;
    return ok;
}

int main() {
    test_support::initialize_shell(shell);
    const bool tokens_ok = test_whitespace_and_locale();
    const bool scanning_edges_ok = test_validation_scanning_edges();
    const bool diagnostics_ok = test_variable_diagnostics();
    const bool execution_ok = test_execution_variable_syntax();
    const bool assignments_ok = test_assignment_diagnostics();
    const bool prime_loop_ok = test_inline_prime_loop_diagnostics();
    const bool control_ok = test_control_validator_filter();
    const bool literal_keywords_ok = test_literal_control_keywords();
    const bool unexpected_then_ok = test_unexpected_then();
    const bool lexer_quotes_ok = test_lexer_quotes();
    const bool expressions_ok = test_expression_and_redirection_diagnostics();
    const bool posix_ok = test_posix_extension_diagnostics();
    const bool delimiters_ok = test_parser_delimiter_helpers();
    const bool control_diagnostics_ok = test_control_diagnostics();
    shell.reset();
    if (tokens_ok && scanning_edges_ok && diagnostics_ok && execution_ok && assignments_ok &&
        prime_loop_ok && control_ok && literal_keywords_ok && unexpected_then_ok &&
        lexer_quotes_ok && expressions_ok && posix_ok && delimiters_ok && control_diagnostics_ok) {
        std::puts("All 14 validation token tests passed");
        return 0;
    }
    (void)std::fprintf(stderr, "%d/14 validation token tests failed\n",
                       !tokens_ok + !scanning_edges_ok + !diagnostics_ok + !execution_ok +
                           !assignments_ok + !prime_loop_ok + !control_ok + !literal_keywords_ok +
                           !unexpected_then_ok + !lexer_quotes_ok + !expressions_ok + !posix_ok +
                           !delimiters_ok + !control_diagnostics_ok);
    return 1;
}
