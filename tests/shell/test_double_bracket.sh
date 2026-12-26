#!/usr/bin/env sh

# test_double_bracket.sh
#
# This file is part of cjsh, CJ's Shell
#
# MIT License
#
# Copyright (c) 2026 Caden Finley
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

if [ -n "$CJSH" ]; then CJSH_PATH="$CJSH"; else CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"; fi
echo "Test: double bracket expressions..."

TESTS_PASSED=0
TESTS_FAILED=0

pass_test() {
    echo "PASS: $1"
    TESTS_PASSED=$((TESTS_PASSED + 1))
}

fail_test() {
    echo "FAIL: $1"
    TESTS_FAILED=$((TESTS_FAILED + 1))
}

if "$CJSH_PATH" -c '[[ -z "" ]]'; then
    pass_test "double bracket -z empty string"
else
    fail_test "double bracket -z empty string"
fi

if "$CJSH_PATH" -c '[[ -n "hello" ]]'; then
    pass_test "double bracket -n non-empty string"
else
    fail_test "double bracket -n non-empty string"
fi

if "$CJSH_PATH" -c '[[ ! -n "" ]]'; then
    pass_test "double bracket negation -n empty string"
else
    fail_test "double bracket negation -n empty string"
fi

if "$CJSH_PATH" -c '[[ "hello" == "hello" ]]'; then
    pass_test "double bracket string equality =="
else
    fail_test "double bracket string equality =="
fi

if "$CJSH_PATH" -c '[[ "hello" = "hello" ]]'; then
    pass_test "double bracket string equality ="
else
    fail_test "double bracket string equality ="
fi

if "$CJSH_PATH" -c '[[ "hello" != "world" ]]'; then
    pass_test "double bracket string inequality"
else
    fail_test "double bracket string inequality"
fi

if "$CJSH_PATH" -c "[[ 'bar' =~ foo|bar ]] && [[ a =~ c|a ]]"; then
    pass_test "regex alternation keeps an unquoted pipe"
else
    fail_test "regex alternation keeps an unquoted pipe"
fi

if "$CJSH_PATH" -c "[[ '|' =~ \$\"|\" ]]"; then
    pass_test "localized double quotes keep a literal regex pipe"
else
    fail_test "localized double quotes keep a literal regex pipe"
fi

if "$CJSH_PATH" -c "shopt -s extglob
prefix=no
[[ --no-long-option == --@(help|\$prefix-@(long|short)-'option') ]] &&
[[ 'no-\$tail' == @(\$prefix-'\$tail'|other) ]]"; then
    pass_test "mixed quotes and variables in an extended glob"
else
    fail_test "mixed quotes and variables in an extended glob"
fi

if "$CJSH_PATH" -c "shopt -s extglob
g=--@(help|verbose)
[[ --help == \$g ]] && [[ --verbose == \$g ]]"; then
    pass_test "extended glob assignment remains a pattern in a test"
else
    fail_test "extended glob assignment remains a pattern in a test"
fi

for dialect in cjsh bash; do
    if "$CJSH_PATH" --no-config --dialect "$dialect" -n -c '[[ a == @(a|b) && b != !(a) ]]' \
        2>/dev/null; then
        pass_test "the syntax check accepts an extended glob in a pattern ($dialect)"
    else
        fail_test "the syntax check accepts an extended glob in a pattern ($dialect)"
    fi
done

comparison_dir=$(mktemp -d) || exit 1
diagnostic=$(PATH="$comparison_dir" "$CJSH_PATH" --no-config --no-system-paths -c 'name=[[; $name foo == foo ]]' 2>&1)
if [ "$?" -eq 127 ] && printf '%s\n' "$diagnostic" | grep -Fq '[[: command not found'; then
    pass_test "expanded command name uses command lookup"
else
    fail_test "expanded command name uses command lookup"
fi

diagnostic=$("$CJSH_PATH" --no-config -c 'eval "[[ x =~ ^)x( ]]"' 2>&1)
if [ "$?" -eq 2 ] && printf '%s\n' "$diagnostic" | grep -q 'syntax error'; then
    pass_test "unmatched parenthesis in a conditional expression"
else
    fail_test "unmatched parenthesis in a conditional expression"
fi

diagnostic=$("$CJSH_PATH" --no-config -c 'eval "[[ x == (x ]]"' 2>&1)
if [ "$?" -eq 2 ] && printf '%s\n' "$diagnostic" | grep -q 'syntax error'; then
    pass_test "missing closing parenthesis in a conditional expression"
else
    fail_test "missing closing parenthesis in a conditional expression"
fi

if "$CJSH_PATH" --no-config -c 'x="a b"; pattern="a*"; n=0
[[ $x == "a b" && $x == $pattern && $x != "$pattern" ]] &&
[[ $x == a" b" || $((n+=1)) == 5 ]] && test "$n" = 0'; then
    pass_test "string comparisons preserve operand quotes and skip unused operands"
else
    fail_test "string comparisons preserve operand quotes and skip unused operands"
fi

if LC_ALL=C "$CJSH_PATH" --no-config -c 'cd "$1" && [[ a < z ]] && [[ z > a ]] && ! [[ z < a ]] && ! [[ a > z ]] && ! [[ a < a ]] && ! [[ a > a ]]' script "$comparison_dir" &&
   [ ! -e "$comparison_dir/a" ] && [ ! -e "$comparison_dir/z" ]; then
    pass_test "double bracket string ordering"
else
    fail_test "double bracket string ordering"
fi
rm -rf "$comparison_dir"

if "$CJSH_PATH" -c '[[ "hello" == h* ]]'; then
    pass_test "double bracket pattern matching with *"
else
    fail_test "double bracket pattern matching with *"
fi

if "$CJSH_PATH" -c '[[ "hello" == h?llo ]]'; then
    pass_test "double bracket pattern matching with ?"
else
    fail_test "double bracket pattern matching with ?"
fi

if "$CJSH_PATH" -c '[[ "hello" == h[aeiou]llo ]]'; then
    pass_test "double bracket pattern matching with character class"
else
    fail_test "double bracket pattern matching with character class"
fi

if "$CJSH_PATH" -c '[[ "hello123" =~ [0-9]+ ]]'; then
    pass_test "double bracket regex matching"
else
    fail_test "double bracket regex matching"
fi

if "$CJSH_PATH" -c '[[ "hello" =~ ^h.*o$ ]]'; then
    pass_test "double bracket regex anchors"
else
    fail_test "double bracket regex anchors"
fi

if "$CJSH_PATH" -c '[[ "literalXdot" =~ "literal.dot" ]]'; then
    fail_test "quoted regex operators stay literal"
else
    pass_test "quoted regex operators stay literal"
fi

SHORT_CIRCUIT_FILE=$(mktemp "${TMPDIR:-/tmp}/cjsh-test-short-circuit.XXXXXX")
rm -f "$SHORT_CIRCUIT_FILE"
"$CJSH_PATH" -c "[[ a == b && \$(touch '$SHORT_CIRCUIT_FILE') ]]"
if [ ! -e "$SHORT_CIRCUIT_FILE" ]; then
    pass_test "double bracket skips a short-circuited substitution"
else
    fail_test "double bracket skips a short-circuited substitution"
fi
rm -f "$SHORT_CIRCUIT_FILE"

if "$CJSH_PATH" -c '[[ 5 -eq 5 ]]'; then
    pass_test "double bracket numeric equality"
else
    fail_test "double bracket numeric equality"
fi

if "$CJSH_PATH" -c '[[ 5 -ne 3 ]]'; then
    pass_test "double bracket numeric inequality"
else
    fail_test "double bracket numeric inequality"
fi

if "$CJSH_PATH" -c '[[ 5 -gt 3 ]]'; then
    pass_test "double bracket greater than"
else
    fail_test "double bracket greater than"
fi

if "$CJSH_PATH" -c '[[ 3 -lt 5 ]]'; then
    pass_test "double bracket less than"
else
    fail_test "double bracket less than"
fi

if "$CJSH_PATH" -c '[[ 5 -ge 5 ]]'; then
    pass_test "double bracket greater than or equal"
else
    fail_test "double bracket greater than or equal"
fi

if "$CJSH_PATH" -c '[[ 3 -le 5 ]]'; then
    pass_test "double bracket less than or equal"
else
    fail_test "double bracket less than or equal"
fi

TEMP_FILE="/tmp/cjsh_test_file_$$"
TEMP_DIR="/tmp/cjsh_test_dir_$$"
touch "$TEMP_FILE"
mkdir -p "$TEMP_DIR"
echo "test content" > "$TEMP_FILE"

if "$CJSH_PATH" -c "[[ -f \"$TEMP_FILE\" ]]"; then
    pass_test "double bracket file existence -f"
else
    fail_test "double bracket file existence -f"
fi

if "$CJSH_PATH" -c "[[ -d \"$TEMP_DIR\" ]]"; then
    pass_test "double bracket directory existence -d"
else
    fail_test "double bracket directory existence -d"
fi

if "$CJSH_PATH" -c "[[ -e \"$TEMP_FILE\" ]]"; then
    pass_test "double bracket path existence -e"
else
    fail_test "double bracket path existence -e"
fi

if "$CJSH_PATH" -c "[[ -r \"$TEMP_FILE\" ]]"; then
    pass_test "double bracket readable -r"
else
    fail_test "double bracket readable -r"
fi

if "$CJSH_PATH" -c "[[ -s \"$TEMP_FILE\" ]]"; then
    pass_test "double bracket non-empty file -s"
else
    fail_test "double bracket non-empty file -s"
fi

if "$CJSH_PATH" -c '[[ "hello" == "hello" && "world" == "world" ]]' 2>/dev/null; then
    pass_test "double bracket logical AND (&&) - both true"
else
    fail_test "double bracket logical AND (&&) - both true"
fi

if "$CJSH_PATH" -c '[[ "hello" == "hello" && "world" == "foo" ]]'; then
    fail_test "double bracket logical AND (&&) - second false"
else
    pass_test "double bracket logical AND (&&) - second false"
fi

if "$CJSH_PATH" -c '[[ "hello" == "hello" || "world" == "foo" ]]'; then
    pass_test "double bracket logical OR (||) - first true"
else
    fail_test "double bracket logical OR (||) - first true"
fi

if "$CJSH_PATH" -c '[[ "hello" == "foo" || "world" == "bar" ]]'; then
    fail_test "double bracket logical OR (||) - both false"
else
    pass_test "double bracket logical OR (||) - both false"
fi

if "$CJSH_PATH" -c '[[ "hello" == "hello" && 5 -gt 3 ]]' 2>/dev/null; then
    pass_test "double bracket complex expression"
else
    fail_test "double bracket complex expression"
fi

if "$CJSH_PATH" -c '[[ ! "hello" == "world" ]]'; then
    pass_test "double bracket negation with !"
else
    fail_test "double bracket negation with !"
fi

if "$CJSH_PATH" -c '[[ ! -f "/nonexistent/file" ]]'; then
    pass_test "double bracket negation of file test"
else
    fail_test "double bracket negation of file test"
fi

if "$CJSH_PATH" -c '[[ "" ]]'; then
    fail_test "double bracket empty string truthiness"
else
    pass_test "double bracket empty string truthiness"
fi

if "$CJSH_PATH" -c '[[ "nonempty" ]]'; then
    pass_test "double bracket non-empty string truthiness"
else
    fail_test "double bracket non-empty string truthiness"
fi

VAR1="hello"
VAR2="world"
export VAR1 VAR2

if "$CJSH_PATH" -c '[[ "$VAR1" == "hello" ]]'; then
    pass_test "double bracket with variable expansion"
else
    fail_test "double bracket with variable expansion"
fi

if "$CJSH_PATH" -c '[[ "$VAR1$VAR2" == "helloworld" ]]'; then
    pass_test "double bracket with concatenated variables"
else
    fail_test "double bracket with concatenated variables"
fi

if "$CJSH_PATH" -c '[[ $((5 + 3)) -eq 8 ]]'; then
    pass_test "double bracket with arithmetic expansion"
else
    fail_test "double bracket with arithmetic expansion"
fi

if "$CJSH_PATH" -c '[[ "hello world" == "hello world" ]]'; then
    pass_test "double bracket with spaces in strings"
else
    fail_test "double bracket with spaces in strings"
fi

if "$CJSH_PATH" -c '[[ "hello\ttab" == "hello\ttab" ]]'; then
    pass_test "double bracket with escaped characters"
else
    fail_test "double bracket with escaped characters"
fi

if "$CJSH_PATH" -c '[[ abc -invalidop def ]]' 2>/dev/null; then
    fail_test "double bracket invalid operator handling"
else
    pass_test "double bracket invalid operator handling"
fi

if "$CJSH_PATH" -c '[[ 0 -eq 0 ]]'; then
    pass_test "double bracket zero equality"
else
    fail_test "double bracket zero equality"
fi

if "$CJSH_PATH" -c '[[ -5 -lt 0 ]]'; then
    pass_test "double bracket negative number comparison"
else
    fail_test "double bracket negative number comparison"
fi

if "$CJSH_PATH" -c '[[ "abc" -eq 123 ]]' 2>/dev/null; then
    fail_test "double bracket string/number type mismatch"
else
    pass_test "double bracket string/number type mismatch"
fi

rm -f "$TEMP_FILE"
rm -rf "$TEMP_DIR"

# =~ uses POSIX extended regular expressions: no unbounded backtracking, and an
# invalid expression returns 2, as in bash. Without the alarm a hang ends the suite.
OUT=$(perl -e 'alarm 30; exec @ARGV' "$CJSH_PATH" -c 's=$(printf "a%.0s" $(seq 30000)); [[ $s =~ (a|b)*c ]]; r1=$?; re="(a"; [[ abc =~ $re ]]; r2=$?; [[ abc =~ ^a(b)c$ ]]; echo "$r1 $r2 $?"' 2>/dev/null)
if [ "$OUT" = "1 2 0" ]; then
    pass_test "=~ uses POSIX extended regular expressions"
else
    fail_test "=~ regular expressions (got '$OUT')"
fi

echo
echo "Double Bracket Test Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "All double bracket tests passed!"
    exit 0
else
    echo "Some double bracket tests failed!"
    exit 1
fi
