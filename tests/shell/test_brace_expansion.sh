#!/usr/bin/env sh

# test_brace_expansion.sh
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

if [ -n "$CJSH" ]; then 
    CJSH_PATH="$CJSH"
else 
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

echo "Test: brace expansion..."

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

OUT=$("$CJSH_PATH" -c "echo {1..3}" 2>&1)
if [ "$OUT" = "1 2 3" ]; then
    pass_test "integer range 1..3"
else
    fail_test "integer range 1..3 (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {5..1}" 2>&1)
if [ "$OUT" = "5 4 3 2 1" ]; then
    pass_test "integer range 5..1"
else
    fail_test "integer range 5..1 (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {0..0}" 2>&1)
if [ "$OUT" = "0" ]; then
    pass_test "single digit range 0..0"
else
    fail_test "single digit range 0..0 (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a..c}" 2>&1)
if [ "$OUT" = "a b c" ]; then
    pass_test "character range a..c"
else
    fail_test "character range a..c (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {z..x}" 2>&1)
if [ "$OUT" = "z y x" ]; then
    pass_test "character range z..x"
else
    fail_test "character range z..x (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {A..C}" 2>&1)
if [ "$OUT" = "A B C" ]; then
    pass_test "uppercase character range A..C"
else
    fail_test "uppercase character range A..C (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a..a}" 2>&1)
if [ "$OUT" = "a" ]; then
    pass_test "single character range a..a"
else
    fail_test "single character range a..a (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {foo,bar,baz}" 2>&1)
if [ "$OUT" = "foo bar baz" ]; then
    pass_test "comma-separated {foo,bar,baz}"
else
    fail_test "comma-separated {foo,bar,baz} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a,,c}" 2>&1)
if [ "$OUT" = "a c" ]; then
    pass_test "comma with empty element {a,,c} (bash-like)"
else
    fail_test "comma with empty element {a,,c} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo file{1..3}.txt" 2>&1)
if [ "$OUT" = "file1.txt file2.txt file3.txt" ]; then
    pass_test "range with prefix/suffix file{1..3}.txt"
else
    fail_test "range with prefix/suffix file{1..3}.txt (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo test{a..c}.log" 2>&1)
if [ "$OUT" = "testa.log testb.log testc.log" ]; then
    pass_test "character range with prefix/suffix test{a..c}.log"
else
    fail_test "character range with prefix/suffix test{a..c}.log (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo pre{one,two,three}post" 2>&1)
if [ "$OUT" = "preonepost pretwopost prethreepost" ]; then
    pass_test "comma expansion with prefix/suffix"
else
    fail_test "comma expansion with prefix/suffix (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a,b}{1,2}" 2>&1)
if [ "$OUT" = "a1 a2 b1 b2" ]; then
    pass_test "nested braces {a,b}{1,2}"
else
    fail_test "nested braces {a,b}{1,2} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {1..2} and {a..b}" 2>&1)
if [ "$OUT" = "1 2 and a b" ]; then
    pass_test "multiple separate brace expansions"
else
    fail_test "multiple separate brace expansions (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {-2..0}" 2>&1)
if [ "$OUT" = "-2 -1 0" ]; then
    pass_test "negative integer range {-2..0}"
else
    fail_test "negative integer range {-2..0} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {1..5}" 2>&1)
if [ "$OUT" = "1 2 3 4 5" ]; then
    pass_test "moderate integer range {1..5}"
else
    fail_test "moderate integer range {1..5} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a..3}" 2>&1)
if [ "$OUT" = "{a..3}" ]; then
    pass_test "invalid mixed range {a..3} returns literal"
else
    fail_test "invalid mixed range {a..3} should return literal (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {}" 2>&1)
if [ "$OUT" = "{}" ]; then
    pass_test "empty braces {} return literal"
else
    fail_test "empty braces {} should return literal (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'printf "<%s>" {a} HEAD@{0} {x{a,b}} {a}{b,c}')
if [ "$OUT" = "<{a}><HEAD@{0}><{xa}><{xb}><{a}b><{a}c>" ]; then
    pass_test "literal braces preserve nested and following expansions"
else
    fail_test "literal braces changed nested or following expansions (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {,,,}" 2>&1)
if [ "$OUT" = "" ]; then
    pass_test "comma-only braces {,,,} (bash-like - filtered)"
else
    fail_test "comma-only braces {,,,} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {1..3" 2>&1)
if [ "$OUT" = "{1..3" ]; then
    pass_test "unmatched opening brace returns literal"
else
    fail_test "unmatched opening brace should return literal (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo '{1..3}'" 2>&1)
if [ "$OUT" = "{1..3}" ]; then
    pass_test "quoted braces do not expand"
else
    fail_test "quoted braces should not expand (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "var='{1..3}'; echo \$var" 2>&1)
if [ "$OUT" = "{1..3}" ]; then
    pass_test "range in variable assignment stays literal"
else
    fail_test "range in variable assignment (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a,b{1,2},c}" 2>&1)
if [ "$OUT" = "a b1 b2 c" ]; then
    pass_test "complex nested expansion {a,b{1,2},c}"
else
    fail_test "complex nested expansion {a,b{1,2},c} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {01..03}" 2>&1)
if [ "$OUT" = "01 02 03" ]; then
    pass_test "range with leading zeros {01..03}"
else
    fail_test "range with leading zeros {01..03} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {z..A}" 2>&1)
if [ "$OUT" = "{z..A}" ]; then
    pass_test "cross-case range {z..A} returns literal"
else
    fail_test "cross-case range {z..A} should return literal (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {0..2}" 2>&1)
if [ "$OUT" = "0 1 2" ]; then
    pass_test "zero-based range {0..2}"
else
    fail_test "zero-based range {0..2} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a..e}" 2>&1)
if [ "$OUT" = "a b c d e" ]; then
    pass_test "larger character range {a..e}"
else
    fail_test "larger character range {a..e} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {10..12}" 2>&1)
if [ "$OUT" = "10 11 12" ]; then
    pass_test "double-digit range {10..12}"
else
    fail_test "double-digit range {10..12} (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo \$(echo {1..2})" 2>&1)
if [ "$OUT" = "1 2" ]; then
    pass_test "range in command substitution"
else
    fail_test "range in command substitution (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'IFS=x; printf "<%s>" pre{x1,x2}post')
if [ "$OUT" = "<prex1post><prex2post>" ]; then
    pass_test "brace alternatives preserve literal IFS characters"
else
    fail_test "brace alternatives changed literal characters (got '$OUT')"
fi

# An escaped brace is literal. The other braces of the word still expand.
OUT=$("$CJSH_PATH" -c 'printf "<%s>" x\{br,ace\} a\{b,c} {a,b\}c}' 2>&1)
if [ "$OUT" = "<x{br,ace}><a{b,c}><a><b}c>" ]; then
    pass_test "escaped braces are literal"
else
    fail_test "escaped braces are literal (got: '$OUT')"
fi

# Ranges at the limits of the integer type must end. Stop a runaway expansion.
BRACE_OUT=$(mktemp "${TMPDIR:-/tmp}/cjsh-brace.XXXXXX")
"$CJSH_PATH" -c 'printf "<%s>" {-2147483648..-2147483648} {-2147483648..-2147483647..5} {2147483646..2147483647} {1..5..-2147483648} {1..10..2147483648} {2147483648..2147483649} {-02147483648..-2147483647} {9223372036854775806..9223372036854775807} {-9223372036854775807..9223372036854775807..9223372036854775807} {1..3..-9223372036854775808} {1..3..9223372036854775808}' >"$BRACE_OUT" 2>&1 &
BRACE_PID=$!
WAITED=0
while kill -0 "$BRACE_PID" 2>/dev/null && [ "$WAITED" -lt 300 ]; do
    sleep 0.1
    WAITED=$((WAITED + 1))
done
kill -9 "$BRACE_PID" 2>/dev/null
wait "$BRACE_PID" 2>/dev/null
OUT=$(head -c 2000 "$BRACE_OUT")
rm -f "$BRACE_OUT"
if [ "$OUT" = "<-2147483648><-2147483648><2147483646><2147483647><1><1><2147483648><2147483649><-02147483648><-02147483647><9223372036854775806><9223372036854775807><{-9223372036854775807..9223372036854775807..9223372036854775807}><{1..3..-9223372036854775808}><{1..3..9223372036854775808}>" ]; then
    pass_test "numeric ranges at the integer limits"
else
    fail_test "numeric ranges at the integer limits (got: '$OUT')"
fi

# A leading zero pads each value to the longer endpoint, and the sign counts.
OUT=$("$CJSH_PATH" -c 'echo {-05..5..5} {05..-3..4} {+05..7} {-0..2} {-01..1} {-1..02}' 2>&1)
if [ "$OUT" = "-05 000 005 05 01 -3 5 6 7 0 1 2 -01 000 001 -1 00 01 02" ]; then
    pass_test "zero-padded ranges count the sign in the width"
else
    fail_test "zero-padded ranges count the sign in the width (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config --dialect bash -c 'printf "<%s>" {a{b,c} {a{b,c}d {a{1..3} {a,b{c,d} {a,{b,c} {a{b,c}{d,e} {1..{2..3}}')
EXPECTED='<{ab><{ac><{abd><{acd><{a1><{a2><{a3><{a,bc><{a,bd><{a,b><{a,c><{abd><{abe><{acd><{ace><{1..2}><{1..3}>'
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "nested braces expand inside unmatched outer braces"
else
    fail_test "nested braces inside unmatched outer braces (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config --dialect bash -c 'set -- {a,b}{1..1000}{1..5001}; echo $#')
if [ "$OUT" = "10002000" ]; then
    pass_test "multi-group brace product above per-group limit still expands"
else
    fail_test "multi-group brace product above per-group limit (got: '$OUT')"
fi

# A step larger than the letter range gives only the first letter.
OUT=$("$CJSH_PATH" -c 'printf "<%s>" {a..z..256} {z..a..-30} {a..e..9223372036854775807} {a..e..-9223372036854775808}' 2>&1)
if [ "$OUT" = "<a><z><a><{a..e..-9223372036854775808}>" ]; then
    pass_test "letter ranges with a large step"
else
    fail_test "letter ranges with a large step (got: '$OUT')"
fi

echo ""
echo "Brace Expansion Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
