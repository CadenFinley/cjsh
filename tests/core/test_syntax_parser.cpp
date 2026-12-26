/*
  test_syntax_parser.cpp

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
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "grammar_rules.h"
#include "shell.h"
#include "shell_dialect.h"
#include "syntax_parser.h"
#include "syntax_tree.h"
#include "test_support.h"
#include "word_scanner.h"

std::unique_ptr<Shell> shell;

namespace {

// The time of one call of function, in seconds. A time check compares two inputs
// on the same machine, so that a slow test machine does not change the result.
using test_support::fastest_run;
using test_support::paired_growth;

test_support::Counts counts;

void expect(bool condition, const std::string& message) {
    if (!counts.check(condition)) {
        (void)std::fprintf(stderr, "[FAIL] %s\n", message.c_str());
    }
}

syntax::GrammarRules native() {
    return syntax::grammar_rules(config::ShellDialect::Cjsh, false);
}

syntax::GrammarRules posix() {
    return syntax::grammar_rules(config::ShellDialect::Posix, false);
}

// The error message, or an empty string when the source parses.
std::string error_of(std::string_view source, const syntax::GrammarRules& rules) {
    try {
        (void)syntax::parse_program(source, rules);
    } catch (const syntax::SyntaxError& error) {
        return error.what();
    }
    return {};
}

std::string text(std::string_view source, syntax::Span span) {
    return std::string(source.substr(span.begin, span.end - span.begin));
}

void test_quoted_pipeline() {
    constexpr std::string_view source = "printf '%s' \"left|right\" | cat";
    const auto rules = native();
    const auto parse = [&] { return syntax::parse_program(source, rules); };
    const auto scan = [&] { return syntax::scan_words(source, rules); };

    const auto program = parse();
    expect(program.items.size() == 1 && program.items[0].and_or.pipelines.size() == 1 &&
               program.items[0].and_or.pipelines[0].commands.size() == 2,
           "only the unquoted pipe starts another command");
    const auto words = scan();
    expect(words.complete && words.tokens.size() == 5 &&
               text(source, words.tokens[2].span) == "\"left|right\"" &&
               words.tokens[3].kind == syntax::ScanTokenKind::Operator,
           "the scanner keeps the quoted pipe inside one word");

    // Consume each result so an optimized build still performs the call.
    volatile size_t result_size = 0;
    test_support::report_function_time("syntax::parse_program", "quoted_pipeline",
                                       [&] { result_size = parse().items.size(); });
    test_support::report_function_time("syntax::scan_words", "quoted_pipeline",
                                       [&] { result_size = scan().tokens.size(); });

    constexpr std::string_view control_flow_source =
        "f() {\n"
        "  for item in alpha beta gamma; do\n"
        "    if [ \"$item\" != beta ]; then\n"
        "      case $item in a*) echo hit;; *) echo miss;; esac\n"
        "    fi\n"
        "  done\n"
        "}\n";
    const auto parsed_control = syntax::parse_program(control_flow_source, rules);
    expect(parsed_control.items.size() == 1, "control flow script parses as one function item");
    syntax::CompletenessCheck check;
    expect(check.complete(control_flow_source, rules), "control flow script is complete");
    test_support::report_function_time("syntax::parse_program", "control_flow_script", [&] {
        result_size = syntax::parse_program(control_flow_source, rules).items.size();
    });
    volatile bool complete_flag = false;
    test_support::report_function_time(
        "syntax::CompletenessCheck::complete", "control_flow_script", [&] {
            syntax::CompletenessCheck checker;
            complete_flag = checker.complete(control_flow_source, rules);
        });
    (void)complete_flag;
    (void)result_size;
}

void test_quote_map_positions() {
    using syntax::Quote;
    constexpr std::string_view source = R"(echo 'a b' c\ d "e f" # tail)";
    const auto rules = native();
    const syntax::QuoteMap map(source, rules);
    struct Position {
        size_t offset;
        Quote quote;
        bool mark;
        bool escaped;
    };
    for (const auto& position : {
             Position{0, Quote::None, false, false},
             Position{5, Quote::None, true, false},
             Position{7, Quote::Single, false, false},
             Position{9, Quote::None, true, false},
             Position{12, Quote::None, true, false},
             Position{13, Quote::None, false, true},
             Position{14, Quote::None, false, false},
             Position{16, Quote::None, true, false},
             Position{18, Quote::Double, false, false},
             Position{20, Quote::None, true, false},
             Position{22, Quote::Comment, false, false},
             Position{27, Quote::Comment, false, false},
         }) {
        const size_t i = position.offset;
        const std::string offset = std::to_string(i);
        expect(map.quote(i) == position.quote, "quote at byte " + offset);
        expect(map.mark(i) == position.mark, "quote mark at byte " + offset);
        expect(map.escaped(i) == position.escaped, "escape at byte " + offset);
    }
    expect(map.plain(14) && !map.plain(22) && !map.quoted(22), "comment bytes are distinct");
    expect(!map.plain(13) && map.quoted(13), "an escaped space is quoted");
    expect(map.quote(source.size() + 1) == map.quote(source.size()), "quote at end of input");

    volatile Quote result = Quote::None;
    test_support::report_function_time("syntax::QuoteMap", "mixed_quotes_and_comment",
                                       [&] { result = syntax::QuoteMap(source, rules).quote(18); });
    (void)result;
}

void test_tree() {
    const auto coprocess = syntax::parse_program("coproc WORKER { echo one; } | cat", native());
    const auto& node = coprocess.items.at(0).and_or.pipelines.at(0).commands.at(0);
    expect(node.kind == syntax::CommandKind::Coprocess && node.name == "WORKER" &&
               node.lists.at(0).items.at(0).and_or.pipelines.at(0).commands.size() == 2,
           "a named coprocess owns its pipeline");

    const std::string source =
        "a=1 b=2 cmd x 2>err <in && ! c | d &\n"
        "if t; then u; elif v; then w; else x; fi >out\n";
    const syntax::List program = syntax::parse_program(source, native());
    expect(program.items.size() == 2, "two complete commands");
    if (program.items.size() != 2) {
        return;
    }
    const syntax::ListItem& first = program.items[0];
    expect(first.background, "& runs the list in the background");
    expect(first.and_or.operators == std::vector<std::string>{"&&"}, "and-or operator");
    const syntax::Command& simple = first.and_or.pipelines[0].commands[0];
    expect(simple.kind == syntax::CommandKind::Simple, "simple command");
    expect(simple.assignments.size() == 2 && text(source, simple.assignments[1].span) == "b=2",
           "assignments before the command name");
    expect(simple.words.size() == 2 && text(source, simple.words[0].span) == "cmd",
           "command name and argument");
    expect(simple.redirections.size() == 2 && simple.redirections[0].fd == 2 &&
               simple.redirections[0].op == ">" &&
               text(source, simple.redirections[0].target.span) == "err" &&
               simple.redirections[1].fd == -1 && simple.redirections[1].op == "<",
           "redirections with and without a descriptor");
    const syntax::Pipeline& pipeline = first.and_or.pipelines[1];
    expect(pipeline.negated && pipeline.commands.size() == 2 &&
               pipeline.operators == std::vector<std::string>{"|"},
           "negated pipeline");

    const syntax::Command& conditional = program.items[1].and_or.pipelines[0].commands[0];
    expect(conditional.kind == syntax::CommandKind::If && conditional.lists.size() == 5,
           "if, elif, and else lists");
    expect(conditional.redirections.size() == 1 && conditional.redirections[0].op == ">",
           "redirection after a compound command");
    expect(text(source, conditional.span) == "if t; then u; elif v; then w; else x; fi >out",
           "compound command span");
}

void test_word_parts() {
    const std::string source = "echo 'a b'\"c $x $(d e) `f` $((1+(2))) ${g:-h}\" $'i\\'j' \\k";
    const syntax::List program = syntax::parse_program(source, native());
    const auto& words = program.items[0].and_or.pipelines[0].commands[0].words;
    expect(words.size() == 4, "four words");
    if (words.size() != 4) {
        return;
    }
    using Kind = syntax::WordPartKind;
    const auto& parts = words[1].parts;
    expect(parts.size() == 2 && parts[0].kind == Kind::SingleQuoted &&
               parts[1].kind == Kind::DoubleQuoted,
           "quote spans");
    if (parts.size() == 2) {
        const auto& inner = parts[1].parts();
        expect(inner.size() == 5 && inner[0].kind == Kind::Parameter &&
                   inner[1].kind == Kind::CommandSubstitution && inner[2].kind == Kind::Backquote &&
                   inner[3].kind == Kind::Arithmetic && inner[4].kind == Kind::Parameter &&
                   text(source, inner[4].span) == "${g:-h}",
               "expansions inside double quotes");
        if (inner.size() == 5) {
            const auto& substitution = std::get<syntax::WordPart::Substitution>(inner[1].payload)
                                           .body->items[0]
                                           .and_or.pipelines[0]
                                           .commands[0];
            expect(substitution.words.size() == 2, "command substitution body");
            const auto& backquote = std::get<syntax::WordPart::Substitution>(inner[2].payload);
            expect(backquote.text == "f" && backquote.body->items.size() == 1, "backquote body");
        }
    }
    expect(words[2].parts.size() == 1 && words[2].parts[0].kind == Kind::DollarSingleQuoted,
           "$'...' with an escaped quote");
    expect(words[3].parts.size() == 1 && words[3].parts[0].kind == Kind::Escape, "backslash");
}

const syntax::Redirection& first_redirection(const syntax::List& program, size_t item,
                                             size_t index = 0) {
    return program.items[item].and_or.pipelines[0].commands[0].redirections[index];
}

void test_here_documents() {
    const std::string source = "cat <<A <<-'B'; echo two\nbody a\nA\n\tbody b\n\tB\necho after\n";
    const syntax::List program = syntax::parse_program(source, native());
    expect(program.items.size() == 3, "here-documents end at their delimiters");
    if (program.items.size() == 3) {
        const auto& first = *first_redirection(program, 0, 0).here_document;
        const auto& second = *first_redirection(program, 0, 1).here_document;
        expect(text(source, first.body) == "body a\n" && !first.quoted, "unquoted body");
        expect(second.delimiter == "B" && second.quoted && second.strip_tabs &&
                   text(source, second.body) == "\tbody b\n",
               "<<- body with a quoted delimiter");
    }

    const std::string joined = "cat <<E\nx\\\nE\nE\necho after\n";
    const syntax::List joined_program = syntax::parse_program(joined, posix());
    expect(joined_program.items.size() == 2 &&
               text(joined, first_redirection(joined_program, 0).here_document->body) == "x\\\nE\n",
           "a backslash-newline joins an unquoted body line with the next line");

    const std::string split = "cat <<EO\\\nF\nx\\\nEOF\n(\nEOF\necho after\n";
    const std::string split_error = error_of(split, posix());
    expect(split_error.empty(),
           "a line continuation in a delimiter does not quote it (" + split_error + ")");
    if (split_error.empty()) {
        const syntax::List split_program = syntax::parse_program(split, posix());
        const auto& split_document = *first_redirection(split_program, 0).here_document;
        expect(split_document.delimiter == "EOF" && !split_document.quoted &&
                   text(split, split_document.body) == "x\\\nEOF\n(\n",
               "the split delimiter is EOF, without quotes");
    }

    expect(!error_of("cat <<\"E\\\nOF\"\nx\nEOF\n)\n", posix()).empty(),
           "a line continuation inside a quoted delimiter is removed, so EOF ends the body");

    const std::string nested = "x=$(cat <<E\nhi\nE\n)\necho \"$x\"\n";
    expect(syntax::parse_program(nested, posix()).items.size() == 2,
           "a here-document inside a command substitution");
    // The body of a here-document starts after the line that ends its command,
    // even when a substitution on that line spans several lines.
    for (const char* source : {
             "cat <<EOF; echo $(echo 1\n)\nbody\nEOF\n",
             "cat <<EOF; echo $(( $(echo 1\n) ))\nbody\nEOF\n",
             "cat <<EOF; ( ( $(echo 1\n) ) )\nbody\nEOF\n",
             "cat <<EOF; (( $(echo 1\n) ) )\nbody\nEOF\n",
             "cat <<A; echo $(cat <<B)\na\nA\nb\nB\n",
         }) {
        for (const auto& rules : {native(), posix()}) {
            const std::string error = error_of(source, rules);
            expect(error.empty(), std::string("here-document after a multiline substitution: ") +
                                      source + " (" + error + ")");
        }
    }
    const std::string after = "cat <<EOF; echo $(echo 1\n)\nbody\nEOF\n";
    if (error_of(after, posix()).empty()) {
        const syntax::List program = syntax::parse_program(after, posix());
        expect(text(after, first_redirection(program, 0).here_document->body) == "body\n",
               "the body follows the substitution");
    }

    expect(error_of("cat <<E\nno delimiter\n", posix()).empty(),
           "a body can end at the end of the input");
    expect(!error_of("cat <<\n", posix()).empty(), "<< needs a delimiter");
}

// Rows from the brief 06 snapshot. bash and dash parse each one.
void test_brief_rows() {
    for (const char* source : {
             "x=`echo a; echo b`; echo \"$x\"",
             "echo `echo -n l; echo -n s`",
             "x=$(case a in a) echo A;; esac); echo \"$x\"",
             "echo $(foo=a; case $foo in [0-9]) echo number;; [a-z]) echo letter ;; esac)",
             "echo $(echo a # comment )\n)",
             "echo $(<<EOF tac\none\ntwo\nEOF\n)",
             "echo \"x `echo \\\"hi\\\"`\"",
             "cat 0<<EOF\none\nEOF",
             "cat <<EOF \\\n; echo two\none\nEOF",
             "cat <<EOF; echo \"two\nthree\"\none\nEOF",
             "<<EOF1 cat <<EOF2\nhello\nEOF1\nthere\nEOF2",
             "case x in\n  x)\n\tcat > d.c <<EOF\n\tint main() {\n\t  if (1) return 0;\n\t}\nEOF\n"
             "\tif true\n\tthen\n\t\techo ok\n\tfi\n\t;;\nesac\n",
             "true && {\n  false ||\n    echo inner\n}\necho ok\n",
             "echo hi >&\"2\"",
             "x=2; /bin/echo C >&\"$x\"",
             "{ $doit $mvcmd -f x y 2>/dev/null \\\n  || {\n  :\n  }\n  }\\\n  || { :; }\n",
         }) {
        for (const auto& rules : {native(), posix()}) {
            const std::string error = error_of(source, rules);
            expect(error.empty(), std::string("parses: ") + source + " (" + error + ")");
        }
    }
    for (const char* source : {"echo hi; while", "echo hi; for", "echo hi; if"}) {
        expect(!error_of(source, posix()).empty(), std::string("rejects: ") + source);
    }
}

void test_errors() {
    struct Case {
        const char* source;
        const char* message;
        size_t line;
    };
    for (const Case& item : {
             Case{"f [ 1 ]; then echo; fi", "'then' without matching 'if'", 1},
             Case{"for i n one; do :; done", "unexpected token 'n' (expected 'do')", 1},
             Case{"if true; then\necho x\n", "unexpected end of file (expected 'fi')", 3},
             Case{"echo 'abc", "unterminated single quote", 1},
             Case{"echo ok\necho \"abc", "unterminated double quote", 2},
             Case{"echo `abc", "unterminated backquote", 1},
             Case{"echo ${abc", "unterminated parameter expansion: missing '}'", 1},
             Case{"for bad-name in a; do :; done", "invalid loop variable 'bad-name'", 1},
             Case{"{ }", "unexpected token '}' (expected a command)", 1},
             Case{"echo `echo )`", "unexpected token ')' in backquote substitution", 1},
             Case{"true |", "unexpected end of file", 1},
             Case{"f() echo hi",
                  "unexpected token 'echo' (expected a compound command for "
                  "the function body)",
                  1},
         }) {
        syntax::Parser parser(item.source, posix());
        std::string message;
        size_t line = 0;
        try {
            while (parser.next_complete_command()) {
            }
        } catch (const syntax::SyntaxError& error) {
            message = error.what();
            line = parser.line_of(error.offset());
        }
        expect(message == item.message && line == item.line,
               std::string(item.source) + " reports '" + message + "' on line " +
                   std::to_string(line));
    }

    std::string nested;
    for (int i = 0; i < 1000; ++i) {
        nested += "$(";
    }
    expect(error_of(nested, native()) == "commands are nested too deeply",
           "deep nesting is a syntax error, not a stack overflow");

    // bash 5.3 counts raw parentheses in $(( text that is not arithmetic.
    expect(error_of("echo $((cat <<EOF\n+(\nEOF\n))\n", native()) ==
               "unexpected end of file (expected ')')",
           "$(( with an unbalanced here-document body is a syntax error");
    expect(error_of("echo $((echo ')') )\n", native()).empty(),
           "$(( as a command substitution with a quoted )");

    // The parentheses in [[ ]] must balance, also in a regular expression (bash 5.3).
    expect(error_of("[[ 'a b' =~ ^)a\\ b($ ]]", native()) == "unexpected token ')' (expected ']]')",
           "[[ ]] rejects an unbalanced ')'");
    expect(error_of("[[ ( a == a ]]", native()) == "unexpected token ']]' (expected ')')",
           "[[ ]] rejects an unclosed '('");
    expect(error_of("[[ x =~ ^(a|x)$ ]] && [[ ( a == a ) && ( b ) ]]", native()).empty(),
           "[[ ]] accepts balanced parentheses");
}

void test_dialect_rules() {
    struct Case {
        const char* source;
        bool native;
        bool posix;
    };
    for (const Case& item : {
             Case{"[[ ( -n x ) && y < z ]]", true, false},
             Case{"function f { :; }", true, false},
             Case{"for ((i = 0; i < 2; i++)); do :; done", true, false},
             Case{"select x in a; do :; done", true, false},
             Case{"a=(1 2) b[1]=(3) c+=(4)", true, false},
             Case{"declare -a d=(1 2)", true, false},
             Case{"ls e=(1 2)", false, false},
             Case{"a=( inside=() )", false, false},
             Case{"[[ a =~ a=(x) ]]", true, false},
             Case{"x+=1", true, false},
             Case{"x+=$y", true, false},
             Case{"a[0]=1", true, false},
             Case{"echo ${a[0]} ${#a[1]}", true, false},
             Case{"echo ${x:1:2} ${x/a/b} ${x^^} ${x,,} ${x@Q} ${!x}", true, false},
             Case{"echo ${x:-a} ${x#a} ${#x} ${#} ${!} ${10} ${@} ${x:+'b'}", true, true},
             Case{"sleep 1 &^", true, false},
             Case{"cat <<< word", true, false},
             Case{"a |& b", true, false},
             Case{"cat <(echo) >(cat)", true, false},
             Case{"case a in a) :;& b) :;; esac", true, true},
             Case{"case a in a) :;;& b) :;; esac", true, false},
             Case{"! ! true", true, false},
             Case{"foo-bar() { :; }", true, false},
             Case{"eval() { :; }", true, false},
             Case{"for in in a; do :; done", false, true},
             Case{"time -p { :; }", true, false},
             Case{"time", true, true},
             Case{"true && time -p; time &", true, true},
             Case{"time | cat", false, true},
             Case{"if true; then time fi", false, false},
             Case{"{ time }", false, false},
             Case{"(time)", false, true},
             Case{"time && echo", false, true},
             Case{"time &^", true, false},
             Case{"{ :; } {fd}>x", true, false},
             Case{"echo \"${x:-'}\"", false, true},
             Case{"echo \"${x%'}'}\"", true, true},
             Case{"echo \"${x%d'}\"", false, false},
             Case{"echo $'\\c''", false, true},
             Case{"((x = 1 + (2)))", true, false},
             Case{"((x = 1))", true, false},
             Case{"x=$((1 + (2)))", true, true},
             Case{"x=$( (echo a); (echo b) )", true, true},
             Case{"x=$((echo a); (echo b))", true, true},
             Case{"((cd x) && y)", true, true},
             Case{"a &> b", true, false},
             Case{"f() { local x y=1; local; }", true, true},
             Case{"local -r x", true, false},
             Case{"if a; then local +x y; fi", true, false},
             Case{"echo local -r; local x -r", true, true},
         }) {
        expect(error_of(item.source, native()).empty() == item.native,
               std::string("native: ") + item.source);
        expect(error_of(item.source, posix()).empty() == item.posix,
               std::string("POSIX: ") + item.source);
    }

    const syntax::List native_program = syntax::parse_program("a &> b", native());
    expect(native_program.items.size() == 1 && first_redirection(native_program, 0).op == "&>",
           "native &> redirects output and errors");
    for (const char* op : {">", ">>"}) {
        const std::string source = std::string("a &") + op + " b";
        const syntax::List split =
            syntax::parse_program(source, syntax::with_runtime_extensions(posix()));
        expect(split.items.size() == 2 && split.items[0].background &&
                   first_redirection(split, 1).op == op,
               "POSIX execution ends the command at the ampersand: " + source);
    }
    for (const char* source : {"[[ -n x ]]", "function f { :; }", "((x = 1))", "a=(1)",
                               "cat <(echo)", "a &> b", "echo ${x:1}", "local -r x"}) {
        const std::string error = error_of(source, posix());
        expect(error.find("is not available in POSIX mode") != std::string::npos,
               std::string("POSIX reports the extension: ") + source + " (" + error + ")");
    }

    expect(error_of("echo @(a|b)", syntax::grammar_rules(config::ShellDialect::Cjsh, true)).empty(),
           "extglob groups with the option");
    expect(!error_of("echo @(a|b)", native()).empty(), "no extglob groups without the option");
    // Bash reads the pattern of =, ==, and != in [[ ]] as if the option were set.
    for (const char* source :
         {"[[ a == @(a|b) ]]", "[[ a != !(b) ]]", "[[ ( -5 = ?(-)+([0-9]) && a == *(a) ) ]]"}) {
        expect(error_of(source, native()).empty(),
               std::string("extglob group in a [[ ]] pattern without the option: ") + source);
    }
    for (const char* source : {"[[ @(a) == a ]]", "[[ a == b ]]; echo @(a|b)", "[[ -n @(a) ]]"}) {
        expect(!error_of(source, native()).empty(),
               std::string("no extglob group outside a [[ ]] pattern: ") + source);
    }
}

// After an arithmetic parse fails, the parser reads the input as a command substitution.
// Repeated retries once made 24 levels take about 20 seconds.
void test_nested_arithmetic_retries() {
    const auto nested = [](int levels) {
        std::string source = "true";
        for (int level = 0; level < levels; ++level) {
            source.insert(0, "$((echo ");
            source += ") )";
        }
        return "echo " + source;
    };
    const std::string deep = nested(24);
    const std::string shallow = nested(12);
    const std::string error = error_of(deep, native());
    expect(error.empty(), "nested $(( command substitutions parse (" + error + ")");
    const auto rules = native();
    const double ratio = paired_growth(shallow, deep, [&](std::string_view source) {
        (void)syntax::parse_program(source, rules);
    });
    expect(ratio < 8, "24 nested $(( retries take " + std::to_string(ratio) +
                          " times as long as 12 (limit 8)");

    // Each attempt saves the size of the pending here-document list, not a copy.
    const auto documents = [](int count) {
        std::string source = "cat";
        for (int i = 0; i < count; ++i) {
            source += " <<E";
        }
        source += "; echo";
        for (int i = 0; i < count; ++i) {
            source += " $((1))";
        }
        return source + "\nE\n";
    };
    const std::string many = documents(30000);
    const std::string few = documents(3750);
    const std::string many_error = error_of(many, native());
    expect(many_error.empty(),
           "30,000 here-documents and $(( on one line parse (" + many_error + ")");
    const double document_ratio = paired_growth(
        few, many, [&](std::string_view source) { (void)error_of(source, native()); });
    expect(document_ratio < 16, "30,000 here-documents and $(( take " +
                                    std::to_string(document_ratio) +
                                    " times as long as 3,750 (limit 16)");

    // Arithmetic has no comments or here-documents. A quote in either one ends
    // the attempt, and the text is read again as subshells, as in dash.
    for (const char* text : {"((echo a # it's\n) )", "((cat <<EOF\nit's\nEOF\n))"}) {
        const std::string message = error_of(text, posix());
        expect(message.empty(),
               std::string("subshells after a failed (( attempt: ") + text + " (" + message + ")");
    }
    for (const auto& rules : {native(), posix()}) {
        expect(error_of("echo $((echo a # it's\n) )", rules) == "unterminated single quote",
               "a $(( substitution keeps the error, as in dash and bash");
    }
}

// POSIX removes each backslash-newline before it reads an operator or the
// character after $. dash and bash accept each line.
void test_line_continuations() {
    for (const char* source : {
             "echo $\\\n(echo hi)",
             "echo $\\\n(\\\n(1 + 2))",
             "echo $\\\n{x} $\\\nx",
             "cat <\\\n<EOF\nx\nEOF\n",
             "echo a &\\\n& echo b",
             "echo a |\\\n| echo b",
             "if true; then :; f\\\ni",
             "whi\\\nle false; do :; do\\\nne",
             "i\\\nf true; then :; f\\\ni\nwhi\\\nle false; do :; do\\\nne\n",
             "echo $((1 + (2))\\\n)",
         }) {
        for (const auto& rules : {native(), posix()}) {
            const std::string error = error_of(source, rules);
            expect(error.empty(), std::string("continuation: ") + source + " (" + error + ")");
        }
    }
}

// The native extensions read a ( after line continuations too, as bash does.
void test_native_line_continuations() {
    for (const char* source : {
             "(\\\n(1 + (2)))",
             "for (\\\n(i = 0; i < 1; i++)); do :; done",
             "cat <\\\n(echo) >\\\n(cat)",
         }) {
        const std::string error = error_of(source, native());
        expect(error.empty(), std::string("native continuation: ") + source + " (" + error + ")");
    }
}

void test_interrupts() {
    std::string source;
    for (int i = 0; i < 25000; ++i) {
        source += "x=" + std::to_string(i) + "\n";
    }
    syntax::Parser lines(source, native(), [] { return false; });
    while (lines.next_complete_command()) {
    }
    expect(lines.interrupt_checks() >= 25000 / 10000, "one check for each 10,000 lines");

    const std::string here_document = "cat <<E\n" + source + "E\n";
    syntax::Parser body(here_document, native(), [] { return false; });
    while (body.next_complete_command()) {
    }
    expect(body.interrupt_checks() >= 25000 / 10000,
           "one check for each 10,000 here-document lines");

    size_t calls = 0;
    syntax::Parser stopped(source, native(), [&calls] { return ++calls == 1; });
    size_t commands = 0;
    bool interrupted = false;
    try {
        while (stopped.next_complete_command()) {
            ++commands;
        }
    } catch (const syntax::ParseInterrupted&) {
        interrupted = true;
    }
    expect(interrupted && calls == 1 && commands < 25000, "a true check stops the parse");
}

// The verdict after each line of a text that grows one line at a time.
std::string verdicts(std::string_view source, const syntax::GrammarRules& rules) {
    syntax::CompletenessCheck check;
    std::string result;
    for (size_t end = source.find('\n'); end != std::string_view::npos;
         end = source.find('\n', end + 1)) {
        result += check.complete(source.substr(0, end + 1), rules) ? 'C' : '.';
    }
    return result;
}

double completeness_growth(std::string_view small, std::string_view large) {
    const auto rules = native();
    bool complete_at_end = true;
    const auto measure = [&](std::string_view source) {
        const std::string result = verdicts(source, rules);
        complete_at_end =
            complete_at_end && !result.empty() && result.find('C') == result.size() - 1;
    };

    const double ratio = paired_growth(small, large, measure);
    expect(complete_at_end, "the text is complete after the last line only");
    return ratio;
}

std::string waiting_documents_source(size_t documents, bool continued) {
    std::string source = continued ? "cat \\\n" : "";
    for (size_t i = 0; i < documents; ++i) {
        source += continued ? "<<E \\\n" : ": <<E && ";
    }
    source += continued ? ">/dev/null\n" : ":\n";
    for (size_t i = 0; i < documents; ++i) {
        source += "b\nE\n";
    }
    return source;
}

void test_completeness() {
    struct Row {
        const char* source;
        const char* verdicts;  // C: complete after this line, .: more input
    };
    for (const Row& row : {
             Row{"echo a\n", "C"},
             Row{"if true\nthen echo a\nfi\n", "..C"},
             Row{"f() {\n  echo a\n\n  echo b\n}\n", "....C"},
             Row{"f() {\n  { echo a\n  }\n  echo b\n}\n", "....C"},
             Row{"{ echo a\nfi\n", ".C"},
             Row{"while :\ndo\n  if x; then\n    y\n  fi\ndone\n", ".....C"},
             Row{"cat <<E\nbody\nE\n", "..C"},
             Row{"cat <<E; cat <<F\nx\nE\ny\nF\n", "....C"},
             Row{"echo a \\\nb\n", ".C"},
             Row{"echo a\\\\\n", "C"},
             Row{"# comment \\\necho b\n", "CC"},
             Row{"echo 'a\nb'\n", ".C"},
             Row{"x=$(\necho a\n)\n", "..C"},
             Row{"echo a |\ncat\n", ".C"},
             Row{"echo a &&\necho b\n", ".C"},
             Row{"case a in\na) echo a;;\nesac\n", "..C"},
             Row{"case x in a) :;;\n\n# next item\nx) :;;\n\nesac\n", ".....C"},
             // The check jumps over the lines before the last &&, |, or continuation.
             Row{"a &&\nb ||\nc\n", "..C"},
             Row{"a |\nb |\nc\n", "..C"},
             Row{"echo a \\\n'b' \\\nc\n", "..C"},
             Row{"declare x \\\ny \\\na=(1 2)\n", "..C"},
             Row{"cat <<EOF\nx\nEO\\\nF\n", "...C"},
             Row{"cat <<-E\nx\n\tE\n", "..C"},
             Row{"true \\\n&& false \\\n|| true\n", "..C"},
             Row{"a=1 \\\n>/dev/null \\\nb\n", "..C"},
             Row{"for i in 1 \\\n2\ndo :; done\n", "..C"},
             Row{"f \\\n() {\n:\n}\n", "...C"},
             // A resume restores the command as it was at the saved line.
             Row{">/dev/null \\\nb=(1 2) eval \"echo x\necho y\n\"\n", "...C"},
             Row{"a=1 \\\nb=(1 2) cat <<E \\\n\nbody\nE\n", "....C"},
             Row{"cat <<E \\\nw \\\n&& cat <<F\nbody\nE\nf\nF\n", "......C"},
             // Several bodies wait on one line. Each delimiter ends one body in order.
             Row{"cat <<A <<B\nx\nA\ny\nB\n", "....C"},
             Row{": <<E && : <<E\nb\nE\nb\nE\n", "....C"},
             Row{"cat <<A <<B\nB\nA\nB\n", "...C"},
             Row{"cat <<-A <<'B'\n\tx\n\tA\n\tB\nB\n", "....C"},
             Row{"cat <<A <<B\nA\\\nx\nA\nB\n", "....C"},
             // A continued body line at the end waits for the line that it joins.
             Row{"cat <<A\nA\\\nx\nA\n", "...C"},
             Row{"cat <<A <<B\na\nA\nB\\\nx\nB\n", ".....C"},
             Row{"cat <<-A\n\\\n\tA\n", "..C"},
             Row{"cat <<-AB\nA\\\n\tB\nAB\n", "...C"},
             // An extension that POSIX mode rejects does not end the command.
             Row{"case a in\na) echo a;;&\nb) echo b;;\nesac\n", "...C"},
             // An error that more input cannot correct ends the command.
             Row{"fi\n", "C"},
             Row{"echo )\n", "C"},
             Row{"if true; then fi\n", "C"},
             // An unexpected newline at the end of the text is an error, as in bash.
             Row{"echo <\necho next\n", "CC"},
             Row{"for\n", "C"},
             Row{"cat <<\n", "C"},
         }) {
        for (const auto& rules : {native(), posix()}) {
            const std::string actual = verdicts(row.source, rules);
            expect(actual == row.verdicts, std::string("completeness of ") + row.source + ": " +
                                               actual + " (expected " + row.verdicts + ")");
        }
    }

    // A check after each line reads each line a constant number of times. For
    // 8 times the lines, that takes about 8 times as long. A new parse of the
    // whole text after each line takes about 28 times as long.
    struct Growth {
        const char* name;
        std::string first;
        std::string line;
        std::string last;
    };
    for (const Growth& growth : {
             Growth{"a function", "f() {\n", "  x=1\n", "}\n"},
             Growth{"line continuations", ":", " \"a\" \\\n", " end\n"},
             Growth{"an && list", "", "true &&\n", "true\n"},
             Growth{"a pipeline", "", "cat |\n", "cat\n"},
             Growth{"a continued here-document body", "cat <<E\n", "body\\\n", "x\nE\n"},
             Growth{"a here-document", "cat <<E\n", "body\n", "E\n"},
             Growth{"&& after a continuation", "true", " \\\n&& true", "\n"},
             Growth{"continued redirections", "echo a", " \\\n>/dev/null", "\n"},
             Growth{"continued assignments", "a=1", " \\\nb=1", " true\n"},
             Growth{"a for word list", "for i in 1", " \\\n2", "; do :; done\n"},
             Growth{"a waiting here-document", "cat <<E", " w \\\n", "\nbody\nE\n"},
             Growth{"&& after a waiting here-document", "cat <<E", " \\\n&& true", "\nbody\nE\n"},
             Growth{"case items", "case x in\n", "a) :;;\n", "esac\n"},
             Growth{"an elif chain", "if false; then :\n", "elif false; then :\n", "fi\n"},
         }) {
        const auto source = [&growth](size_t lines) {
            std::string text = growth.first;
            for (size_t i = 0; i < lines; ++i) {
                text += growth.line;
            }
            text += growth.last;
            return text;
        };
        const double ratio = completeness_growth(source(250), source(2000));
        expect(ratio < 16, std::string("completeness checks of 2,000 lines of ") + growth.name +
                               " take " + std::to_string(ratio) +
                               " times as long as 250 lines (limit 16)");
    }
    // Each saved position shares the list of waiting here-documents.
    for (bool continued : {false, true}) {
        const size_t small = continued ? 1000 : 250;
        const double ratio = completeness_growth(waiting_documents_source(small, continued),
                                                 waiting_documents_source(8 * small, continued));
        const std::string layout = continued ? "on continued lines" : "on one line";
        expect(ratio < 16, "8 times as many waiting here-documents " + layout + " take " +
                               std::to_string(ratio) + " times as long (limit 16)");
    }
}

void test_word_scanner() {
    using syntax::Quote;
    const auto at = [](const syntax::QuoteMap& map, std::string_view source, std::string_view what,
                       size_t nth = 0) {
        size_t index = source.find(what);
        while (nth-- > 0) {
            index = source.find(what, index + 1);
        }
        return map.quote(index);
    };

    const std::string mixed = "echo 'a b' \"c$(echo ')')\" \\x # it's";
    const syntax::QuoteMap map(mixed, native());
    expect(at(map, mixed, "a b") == Quote::Single && map.mark(mixed.find('\'')),
           "single quotes and their marks");
    expect(at(map, mixed, "c$") == Quote::Double, "double quotes");
    expect(at(map, mixed, "echo", 1) == Quote::None && map.plain(mixed.find("echo", 6)),
           "a command substitution body inside double quotes is shell syntax");
    expect(at(map, mixed, "')'") != Quote::Single && map.mark(mixed.find("')'")) &&
               at(map, mixed, ")'") == Quote::Single,
           "a quote inside the substitution");
    expect(map.mark(mixed.find("\\x")) && map.escaped(mixed.find("\\x") + 1), "an escape");
    expect(at(map, mixed, "it's") == Quote::Comment && map.quote(mixed.size()) == Quote::None,
           "a quote in a comment opens nothing");

    const auto open_at_end = [](std::string_view source) {
        return syntax::QuoteMap(source, native()).quote(source.size());
    };
    expect(open_at_end("echo \"abc") == Quote::Double, "an unclosed double quote");
    expect(open_at_end("echo 'abc") == Quote::Single, "an unclosed single quote");
    expect(open_at_end("echo $'a\\'b") == Quote::DollarSingle, "\\' does not close $'");
    expect(open_at_end("echo `ls") == Quote::None, "a backquote body is shell syntax");
    expect(open_at_end("echo `ls 'a") == Quote::Single, "a quote in an unclosed backquote");
    const std::string backquoted = "echo `echo 'a b'` c";
    expect(syntax::QuoteMap(backquoted, native()).quote(backquoted.find("a b")) == Quote::Single &&
               syntax::QuoteMap(backquoted, native()).plain(backquoted.find(" c")),
           "a quote inside a closed backquote");
    const std::string escaped_body = "echo `echo 'a b' \\$x` c";
    expect(
        syntax::QuoteMap(escaped_body, native()).quote(escaped_body.find("a b")) == Quote::Single,
        "a quote inside a backquote with a backslash");
    const std::string single_in_body = "echo `printf '%s\\n' a` b";
    expect(!syntax::QuoteMap(single_in_body, native()).escaped(single_in_body.find("n'")),
           "a backslash in single quotes in a backquote body escapes nothing");
    // A quote that a closed backquote body leaves open ends with the body. The
    // command after the backquote is shell syntax, as for the grammar.
    const std::string after_body = "echo \"`echo \\\"it's\\\"`\" ; ls";
    expect(syntax::QuoteMap(after_body, native()).plain(after_body.find(';')),
           "the command after a backquote with an open quote is shell syntax");
    expect(open_at_end("echo $(ls \"a") == Quote::Double, "a quote in an unclosed substitution");
    expect(open_at_end("echo \"$(ls ") == Quote::None, "an unclosed substitution in quotes");
    expect(syntax::QuoteMap("echo a\\", native()).escaped(7), "a backslash at the end");
    const std::string closed = "x=$(case a in a) echo \")\";; esac) ')'";
    expect(open_at_end(closed) == Quote::None &&
               syntax::QuoteMap(closed, native()).quote(closed.size() - 2) == Quote::Single,
           "a case pattern does not close the substitution");
    // The grammar rejects "|)", so the scan reads the tokens again. An argument
    // case starts no case command there.
    const auto substitution_closes = [](std::string_view source, size_t end) {
        for (const auto& region : syntax::scan_words(source, native()).regions) {
            if (region.kind == syntax::RegionKind::CommandSubstitution) {
                return region.closed && region.span.end == end;
            }
        }
        return false;
    };
    const std::string argument = "echo $(grep -e case -e x |) ; ls";
    expect(substitution_closes(argument, argument.find(')') + 1),
           "a word case as an argument does not keep the substitution open");
    const std::string in_then = "x=$(if :; then case a in a) echo;; esac; fi |) ; ls";
    expect(substitution_closes(in_then, in_then.rfind(')') + 1),
           "a case command after then is still a case command");

    const auto here_documents = [](std::string_view source) {
        const auto regions = syntax::scan_words(source, native()).regions;
        return std::count_if(regions.begin(), regions.end(), [](const syntax::Region& region) {
            return region.kind == syntax::RegionKind::HereDocumentDelimiter;
        });
    };
    expect(here_documents("cat <<'E") == 0 && here_documents("cat <<'E'\nx\nE") == 2,
           "a delimiter with an unclosed quote starts no here-document");
    expect(open_at_end("cat <<E") == Quote::None && open_at_end("cat <<E\n") == Quote::HereDocument,
           "a here-document body starts after the newline");
    const std::string here = "cat <<E\n'body\nE\necho \"x";
    const syntax::QuoteMap here_map(here, native());
    expect(at(here_map, here, "'body") == Quote::HereDocument &&
               here_map.quote(here.size()) == Quote::Double,
           "a quote in a here-document body opens nothing");

    // In "${x-'}'}", the single quotes are quotes in native mode only.
    const std::string parameter = "echo \"${x-'}'}\"";
    const size_t brace = parameter.find("'}") + 1;
    expect(syntax::QuoteMap(parameter, native()).quote(brace) == Quote::Single &&
               syntax::QuoteMap(parameter, posix()).quote(brace) == Quote::Double,
           "the dialect rules decide the quotes in a parameter");

    const auto kinds = [](std::string_view source, const syntax::GrammarRules& rules) {
        std::string result;
        for (const auto& token : syntax::scan_words(source, rules).tokens) {
            result += token.kind == syntax::ScanTokenKind::Word       ? 'w'
                      : token.kind == syntax::ScanTokenKind::Operator ? 'o'
                      : token.kind == syntax::ScanTokenKind::Newline  ? 'n'
                                                                      : 'a';
        }
        return result;
    };
    expect(kinds("a|&b\n", native()) == "wown" && kinds("a|&b\n", posix()) == "woown",
           "a POSIX scan reads |& as two operators");
    expect(kinds("(( x = \"1\" )); y", native()) == "aow", "an arithmetic command");
    expect(kinds("x=(1 2", native()) == "w" && kinds("x=(1 2", posix()) == "woww",
           "an array literal in native mode only");

    const auto split_quoted_words = [] {
        return syntax::split_words("echo 'a b' c\\ d \"e\" ''", true);
    };
    expect(split_quoted_words() == std::vector<std::string>{"echo", "a b", "c d", "e", ""},
           "split words and remove quotes");
    volatile size_t word_count = 0;
    test_support::report_function_time("syntax::split_words", "quoted_and_escaped_words",
                                       [&] { word_count = split_quoted_words().size(); });
    (void)word_count;
    expect(syntax::split_words("echo 'a b'|x \"c", false) ==
               std::vector<std::string>{"echo", "'a b'|x", "\"c"},
           "split words and keep quotes");
    expect(syntax::split_words("echo $(a b) c # d\ne", false) ==
               std::vector<std::string>{"echo", "$(a b)", "c", "e"},
           "a substitution is one word, and a comment is no word");

    // Cover tolerant scan_word_discard_ast with line-continued keywords, extglob,
    // process substitution, array literals, and nested quotes/backquotes.
    const auto continued_case = syntax::scan_words("c\\\nase x in a) echo ok;; e\\\nsac", native());
    expect(continued_case.complete && continued_case.tokens.size() == 9,
           "line-continued case and esac keywords scan cleanly");
    auto ext_rules = native();
    ext_rules.extended_glob = true;
    const auto ext_scan =
        syntax::scan_words("arr=(one two) @(foo|bar) <(echo hi) \"`echo z`\" $", ext_rules);
    expect(ext_scan.complete && ext_scan.tokens.size() == 5 && !ext_scan.regions.empty(),
           "tolerant scan records array, extglob, process substitution, and backquote regions");
    const auto decl_prog = syntax::parse_program(
        "declare a=(1 2); local b=3; export c=4; readonly d=5; let x=1", native());
    expect(decl_prog.items.size() == 5, "declaration commands parse array and scalar arguments");

    std::string nested;
    for (int i = 0; i < 300; ++i) {
        nested += "$(";
    }
    const auto start = std::chrono::steady_clock::now();
    const syntax::WordScan deep = syntax::scan_words(nested, native());
    std::string unclosed;
    for (int i = 0; i < 60; ++i) {
        unclosed += "$(echo \"";
    }
    const syntax::QuoteMap unclosed_map(unclosed, native());
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    expect(!deep.complete, "deep input ends the scan without an exception");
    expect(unclosed_map.scan().complete && unclosed_map.quote(unclosed.size()) == Quote::Double,
           "nested unclosed substitutions and quotes below the nesting limit");
    // A failed grammar attempt is not tried again. Without that record, the 60
    // levels did not finish in 30 seconds. The nesting limit caps the input.
    expect(seconds < 1.0,
           "deep unclosed input scans within one second (" + std::to_string(seconds) + " s)");

    // An enclosing retry reads each backquote body again. Keep the first result.
    // The control input has single-quoted strings in place of the backquotes. A
    // new parse of each body for each retry takes about 50 times as long as it.
    const auto deep_input = [](const char* item) {
        std::string text = ": ";
        for (int i = 0; i < 80; ++i) {
            text += "$(\"";
        }
        for (int i = 0; i < 240; ++i) {
            text += item;
        }
        return text;
    };
    const std::string backquotes = deep_input("`a $(b \"c` ");
    const std::string control = deep_input("'a $(b \"c' ");
    const double backquote_seconds =
        fastest_run([&] { (void)syntax::QuoteMap(backquotes, posix()); });
    const double control_seconds = fastest_run([&] { (void)syntax::QuoteMap(control, posix()); });
    expect(backquote_seconds < 15 * control_seconds,
           "deep input with 240 backquotes against single quotes (" +
               std::to_string(backquote_seconds) + " s, " + std::to_string(control_seconds) +
               " s)");

    // The here-document check reads only the regions of the delimiter word. Input 4
    // times as long must take less than 8 times as long.
    const auto operators = [](int count) {
        std::string text;
        for (int i = 0; i < count; ++i) {
            text += "<<a \"x\" ";
        }
        return text;
    };
    const std::string few = operators(5000);
    const std::string many = operators(20000);
    const double operator_ratio = paired_growth(
        few, many, [&](std::string_view source) { (void)syntax::QuoteMap(source, native()); });
    expect(operator_ratio < 8, "20,000 here-document operators take " +
                                   std::to_string(operator_ratio) +
                                   " times as long as 5,000 (limit 8)");
}

}  // namespace

int main() {
    test_quoted_pipeline();
    test_quote_map_positions();
    test_tree();
    test_word_parts();
    test_here_documents();
    test_brief_rows();
    test_errors();
    test_dialect_rules();
    test_nested_arithmetic_retries();
    test_line_continuations();
    test_native_line_continuations();
    test_interrupts();
    test_completeness();
    test_word_scanner();
    counts.report();
    return counts.failed == 0 ? 0 : 1;
}
