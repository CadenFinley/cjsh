#!/usr/bin/env sh

# test_printf_comprehensive.sh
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

echo "Test: printf comprehensive..."

TESTS_PASSED=0
TESTS_FAILED=0
TESTS_SKIPPED=0

pass_test() {
    echo "PASS: $1"
    TESTS_PASSED=$((TESTS_PASSED + 1))
}

fail_test() {
    echo "FAIL: $1"
    TESTS_FAILED=$((TESTS_FAILED + 1))
}

check_printf() {
    description=$1
    script=$2
    expected=$3
    output=$("$CJSH_PATH" --secure -c "$script" 2>&1)
    status=$?
    if [ "$status" -eq 0 ] && [ "$output" = "$expected" ]; then
        pass_test "$description"
    else
        fail_test "$description (status=$status, output='$output', expected='$expected')"
    fi
}

# Missing values count as format slots, but must not advance past the argument array.
check_printf 'printf defaults with no operands' "printf '%s:%d'" ':0'
check_printf 'printf defaults after the last operand' \
    "printf '%s:%d:%s' value" 'value:0:'
check_printf 'printf defaults after format reuse' \
    "printf '%s:%s;' a b c" 'a:b;c:;'
check_printf 'printf missing width and precision operands' \
    "printf '[%*.*s]'" '[]'

check_printf 'printf ignores the zero flag for strings' \
    "printf '[%06s][%-06.2s][%0.*s][%0.s]' abc abc 0 abc abc" '[   abc][ab    ][][]'

check_printf 'printf emits exact control and Unicode bytes' \
    "set -o pipefail; printf '\a\b\e\f\r\v\u0041\u00e9\u20ac\U0001f603' | od -An -tx1 | tr -d '[:space:]'" \
    '07081b0c0d0b41c3a9e282acf09f9883'
check_printf 'printf hexadecimal floats preserve values in both cases' \
    'LC_ALL=C; lower=$(printf "%a" 1.5) && upper=$(printf "%A" 2.25) && printf "%.2f|%.2f" "$lower" "$upper"' \
    '1.50|2.25'
check_printf 'printf omits a negative positional precision' \
    "printf '[%1\$*2\$.*3\$s]' abc 6 -1" '[   abc]'
check_printf 'printf combines positional width and precision' \
    "printf '[%3\$*1\$.*2\$s][%3\$*1\$.2s]' 6 2 abcdef" '[    ab][    ab]'
check_printf 'printf formats floats with positional precision' \
    "LC_ALL=C; printf '[%3\$*1\$.*2\$f]' 9 2 1.03125" '[     1.03]'
check_printf 'printf converts quoted characters to signed, unsigned and floating values' \
    "printf '%d/%u/%.0f' '\"Q' '\"Q' '\"Q'" '81/81/81'
check_printf 'printf gives a bare quote the numeric value zero' \
    "printf '%d/%u/%.0f' '\"' '\"' '\"'" '0/0/0'
utf8_locale=$(locale -a | awk 'tolower($0) ~ /^(en_us|c)\.utf-?8$/ { print; exit }')
if [ -n "$utf8_locale" ]; then
    LC_ALL="$utf8_locale" check_printf 'printf converts a complete UTF-8 character' \
        "printf '%d/%u/%.0f' '\"é' '\"é' '\"é'" '233/233/233'
fi

PRINTF_ERROR=$(mktemp) || exit 1
trap 'rm "$PRINTF_ERROR"' EXIT
trap 'exit 1' INT TERM
if [ "$CJSH_TEST_SANITIZERS" = 1 ]; then
    echo "SKIP: printf descriptor exhaustion under sanitizers"
    TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
else
    output=$("$CJSH_PATH" --no-config -c 'value=saved; ulimit -n 3 || exit 2
        printf -v value changed; status=$?; echo "$status:$value"' 2>"$PRINTF_ERROR")
    if [ "$output" = "0:changed" ] && [ ! -s "$PRINTF_ERROR" ]; then
        pass_test "printf -v captures output without a free file descriptor"
    else
        fail_test "unexpected printf capture result '$output' with errors '$(cat "$PRINTF_ERROR")'"
    fi
fi
if [ "$CJSH_TEST_SANITIZERS" = 1 ] || [ "$(uname -s)" != Linux ]; then
    echo "SKIP: printf -v memory exhaustion needs an enforced address space limit"
    TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
else
    output=$("$CJSH_PATH" --no-config -c 'value=saved; fields=()
        for i in {1..200}; do fields+=(a); done
        ulimit -v 150000 || exit 2
        printf -v value "%1000000s" "${fields[@]}"; echo "$?:${#value}"' 2>"$PRINTF_ERROR")
    if [ "$output" = "1:5" ] && grep -Fq 'cannot capture formatted output' "$PRINTF_ERROR"; then
        pass_test "printf -v preserves the variable when memory runs out"
    else
        fail_test "printf -v without memory gave '$output' with errors '$(cat "$PRINTF_ERROR")'"
    fi
fi
PRINTF_TMPDIR=$(mktemp -d) || exit 1
chmod 500 "$PRINTF_TMPDIR"
output=$(TMPDIR="$PRINTF_TMPDIR" "$CJSH_PATH" --no-config -c 'printf -v value "%05d" 42; echo "$?:$value"' 2>"$PRINTF_ERROR")
chmod 700 "$PRINTF_TMPDIR"
rmdir "$PRINTF_TMPDIR"
if [ "$output" = "0:00042" ] && [ ! -s "$PRINTF_ERROR" ]; then
    pass_test "printf -v does not need a writable TMPDIR"
else
    fail_test "printf -v with a read-only TMPDIR gave '$output' with errors '$(cat "$PRINTF_ERROR")'"
fi
while IFS='|' read -r script expected diagnostic; do
    status=0
    output=$("$CJSH_PATH" --no-config -c "$script" 2>"$PRINTF_ERROR") || status=$?
    if [ -n "$diagnostic" ]; then
        grep -Fq "$diagnostic" "$PRINTF_ERROR" || status="$status, no diagnostic"
    elif [ -s "$PRINTF_ERROR" ]; then
        status="$status, errors '$(cat "$PRINTF_ERROR")'"
    fi
    if [ "$status" = 0 ] && [ "$output" = "$expected" ]; then
        pass_test "printf -v: $script"
    else
        fail_test "printf -v: $script gave '$output' with status $status, expected '$expected'"
    fi
done <<'EOF_CAPTURE_CASES'
printf -v x 'a%db' zz; echo "$?:$x"|1:a0b|expected a numeric value: zz
printf -v x 'a\0b'; echo "${#x}"|3
printf -v x '%s-' 1 2 3; echo "$x"|1-2-3-
printf -v x 'a%bc' 'q\cz' tail; echo "$?:$x"|0:aq
a=(); printf -v 'a[3]' %s hi; echo "${a[3]}:${#a[@]}"|hi:1
printf -v x -- '%s' -n; echo "[$x]"|[-n]
printf -v x '%1000000s' a; echo "${#x}"|1000000
EOF_CAPTURE_CASES
while IFS='|' read -r script diagnostic; do
    status=0
    output=$("$CJSH_PATH" --secure -c "$script" 2>"$PRINTF_ERROR") || status=$?
    if [ "$status" -eq 1 ] && [ "$output" = "before" ] &&
        grep -Fq -- "$diagnostic" "$PRINTF_ERROR"; then
        pass_test "$script reports $diagnostic"
    else
        fail_test "$script returned $status with output '$output' and errors '$(cat "$PRINTF_ERROR")'"
    fi
done <<'EOF'
printf 'before\x-after'|missing hexadecimal number in escape
printf 'before\u-after'|missing hexadecimal number in escape
printf 'before\U-after'|missing hexadecimal number in escape
printf 'before%.*s-after' 1000001 abc|precision too large
printf 'before%.1000001s-after' abc|precision too large
printf 'before%1025$s-after' abc|positional argument index too large
printf 'before%*1025$s-after' abc|positional argument index too large
printf 'before%.*1025$s-after' abc|positional argument index too large
printf "before%'s-after" abc|invalid conversion specification
EOF

if help_output=$("$CJSH_PATH" --secure -c 'printf --help') &&
    printf '%s\n' "$help_output" | grep -Fq 'Usage: printf [-v VAR]'; then
    pass_test 'printf help describes variable assignment'
else
    fail_test "printf --help returned '$help_output'"
fi

OUT=$("$CJSH_PATH" -c "printf '%s\n' hello")
if [ "$OUT" != "hello" ]; then
    fail_test "printf basic string (got '$OUT')"
else
    pass_test "printf basic string"
fi

OUT=$("$CJSH_PATH" -c "printf '%d\n' 42")
if [ "$OUT" != "42" ]; then
    fail_test "printf integer decimal (got '$OUT')"
else
    pass_test "printf integer decimal"
fi

OUT=$("$CJSH_PATH" -c "printf '%i\n' 123")
if [ "$OUT" != "123" ]; then
    fail_test "printf integer %i format (got '$OUT')"
else
    pass_test "printf integer %i format"
fi

OUT=$("$CJSH_PATH" -c "printf '%o\n' 8")
if [ "$OUT" != "10" ]; then
    fail_test "printf octal format (got '$OUT', expected '10')"
else
    pass_test "printf octal format"
fi

OUT=$("$CJSH_PATH" -c "printf '%x\n' 255")
if [ "$OUT" != "ff" ]; then
    fail_test "printf hex lowercase (got '$OUT', expected 'ff')"
else
    pass_test "printf hex lowercase"
fi

OUT=$("$CJSH_PATH" -c "printf '%X\n' 255")
if [ "$OUT" != "FF" ]; then
    fail_test "printf hex uppercase (got '$OUT', expected 'FF')"
else
    pass_test "printf hex uppercase"
fi

OUT=$("$CJSH_PATH" -c "printf '%u\n' 42")
if [ "$OUT" != "42" ]; then
    fail_test "printf unsigned integer (got '$OUT')"
else
    pass_test "printf unsigned integer"
fi

OUT=$("$CJSH_PATH" -c "printf '%f\n' 3.14")
if [ "$OUT" != "3.140000" ]; then
    fail_test "printf float default precision (got '$OUT', expected '3.140000')"
else
    pass_test "printf float default precision"
fi

OUT=$("$CJSH_PATH" -c "printf '%.2f\n' 3.14159")
if [ "$OUT" != "3.14" ]; then
    fail_test "printf float with precision (got '$OUT', expected '3.14')"
else
    pass_test "printf float with precision"
fi

OUT=$("$CJSH_PATH" -c "printf '%e\n' 1000")
EXPECTED="1.000000e+03"
if [ "$OUT" != "$EXPECTED" ] && [ "$OUT" != "1.000000e+3" ]; then
    fail_test "printf exponential lowercase (got '$OUT', expected '$EXPECTED' or '1.000000e+3')"
else
    pass_test "printf exponential lowercase"
fi

OUT=$("$CJSH_PATH" -c "printf '%E\n' 1000")
EXPECTED="1.000000E+03"
if [ "$OUT" != "$EXPECTED" ] && [ "$OUT" != "1.000000E+3" ]; then
    fail_test "printf exponential uppercase (got '$OUT', expected '$EXPECTED' or '1.000000E+3')"
else
    pass_test "printf exponential uppercase"
fi

OUT=$("$CJSH_PATH" -c "printf '%c\n' A")
if [ "$OUT" != "A" ]; then
    fail_test "printf character (got '$OUT')"
else
    pass_test "printf character"
fi

OUT=$("$CJSH_PATH" -c "printf '%s %d %x\n' hello 10 15")
if [ "$OUT" != "hello 10 f" ]; then
    fail_test "printf multiple specifiers (got '$OUT', expected 'hello 10 f')"
else
    pass_test "printf multiple specifiers"
fi

OUT=$("$CJSH_PATH" -c "printf '%0100000000000d' 0" 2>&1)
status=$?
if [ $status -ne 0 ]; then
    pass_test "printf rejects extremely large field widths"
else
    fail_test "printf accepted huge field width (status=$status, output: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "printf 'hello\nworld\n'")
EXPECTED="hello
world"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "printf newline escape (output mismatch)"
else
    pass_test "printf newline escape"
fi

OUT=$("$CJSH_PATH" -c "printf 'col1\tcol2\n'")
EXPECTED="col1	col2"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "printf tab escape (output mismatch)"
else
    pass_test "printf tab escape"
fi

OUT=$("$CJSH_PATH" -c "printf 'back\\\\slash\n'")
if [ "$OUT" != "back\\slash" ]; then
    fail_test "printf backslash escape (got '$OUT')"
else
    pass_test "printf backslash escape"
fi

OUT=$("$CJSH_PATH" -c "printf '100%% complete\n'")
if [ "$OUT" != "100% complete" ]; then
    fail_test "printf percent literal (got '$OUT')"
else
    pass_test "printf percent literal"
fi

OUT=$("$CJSH_PATH" -c "printf '%10s\n' hello")
if [ "$OUT" != "     hello" ]; then
    fail_test "printf width specifier (got '$OUT', expected '     hello')"
else
    pass_test "printf width specifier"
fi

OUT=$("$CJSH_PATH" -c "printf '%-10s|\n' hello")
if [ "$OUT" != "hello     |" ]; then
    fail_test "printf left-align (got '$OUT', expected 'hello     |')"
else
    pass_test "printf left-align"
fi

OUT=$("$CJSH_PATH" -c "printf '%05d\n' 42")
if [ "$OUT" != "00042" ]; then
    fail_test "printf zero-padding (got '$OUT', expected '00042')"
else
    pass_test "printf zero-padding"
fi

OUT=$("$CJSH_PATH" -c "printf 'just text\n'")
if [ "$OUT" != "just text" ]; then
    fail_test "printf no arguments (got '$OUT')"
else
    pass_test "printf no arguments"
fi

OUT=$("$CJSH_PATH" -c "printf '%s %d\n' hello")
if [ "$OUT" != "hello 0" ]; then
    fail_test "printf missing argument defaults to 0 (got '$OUT')"
else
    pass_test "printf missing argument defaults to 0"
fi

OUT=$("$CJSH_PATH" -c "printf '%s\n' one two three")
EXPECTED="one
two
three"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "printf format reuse (output mismatch)"
else
    pass_test "printf format reuse"
fi

OUT=$("$CJSH_PATH" -c "printf ''")
if [ "$OUT" != "" ]; then
    fail_test "printf empty format string (got '$OUT')"
else
    pass_test "printf empty format string"
fi

OUT=$("$CJSH_PATH" -c "printf \"%s\n\" \"it's\"")
if [ "$OUT" != "it's" ]; then
    fail_test "printf single quote in string (got '$OUT')"
else
    pass_test "printf single quote in string"
fi

"$CJSH_PATH" -c "printf 'test\n' >/dev/null"
if [ $? -ne 0 ]; then
    fail_test "printf exit status on success"
else
    pass_test "printf exit status on success"
fi

# A negative * precision counts as omitted; n$ positions are not field widths; the
# glibc-only I flag is not a flag; the minimum width must not overflow llabs.
OUT=$("$CJSH_PATH" -c 'printf "[%.*s]" -1 abcdef; printf "[%2\$s %1\$s]" a b; printf "[%Id]" 5 2>/dev/null; printf "[%*s]" -9223372036854775808 x 2>/dev/null; echo' 2>&1)
if [ "$OUT" = "[abcdef][b a][[" ]; then
    pass_test "printf precision, positions, flags, and width limits"
else
    fail_test "printf precision, positions, flags, and width limits (got '$OUT')"
fi

# POSIX: %c writes the first byte of its operand, also for a multibyte character.
OUT=$("$CJSH_PATH" -c 'printf -- "%c|%c|%3c|%c" 65 éclair 日 "" | od -An -tx1 | tr -d "[:space:]"; ! printf -- 2>/dev/null')
if [ "$?" -eq 0 ] && [ "$OUT" = "367cc37c2020e67c00" ]; then
    pass_test "printf ends options and prints the first byte"
else
    fail_test "printf option terminator or character conversion (got '$OUT')"
fi

# An empty or absent %c operand prints a null byte, as in dash, Bash, ksh, and zsh.
check_printf 'printf %c prints a null byte for an empty or absent operand' \
    "set -o pipefail; { printf '%c' ''; printf '[%c]'; printf '[%3c][%-3c]' '' ''; } | od -An -tx1 | tr -d '[:space:]'" \
    '005b005d5b2020005d5b0020205d'
check_printf 'printf keeps \c in a format as text' \
    "printf 'a\\cb|'; printf 'c\\c'; echo" 'a\cb|c\c'
check_printf 'printf %b stops all output at \c' \
    "printf '%b|%s' 'x\\cy' z; echo AFTER" 'xAFTER'
check_printf 'printf reads \" as a quote only in the format' \
    "printf 'a\\\"b|%b|%b' 'c\\\"d' '\\\"'" 'a"b|c\"d|\"'

OUT=$("$CJSH_PATH" --no-config -c 'printf -v value "hello %s" world; printf "<%s>" "$value"')
if [ "$OUT" = "<hello world>" ]; then
    pass_test "printf -v stores formatted output"
else
    fail_test "printf -v output or stdout changed (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'printf -v value "%05d|%b|%q" 12 "a\\nb" "a b"; printf "%s" "$value"')
EXPECTED=$(printf "00012|a\nb|'a b'")
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "printf -v preserves width, %b, and %q formatting"
else
    fail_test "printf -v formatting changed (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'exec 1>&-; printf -v value "hello %s" world; printf "%s" "$value" >&2' 2>&1)
if [ "$OUT" = "hello world" ]; then
    pass_test "printf -v works with standard output closed"
else
    fail_test "printf -v failed with standard output closed (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'value=global; f() { local value=local; printf -v value changed; printf "%s:" "$value"; }; f; printf "%s" "$value"')
if [ "$OUT" = "changed:global" ]; then
    pass_test "printf -v assigns in the active scope"
else
    fail_test "printf -v changed the wrong scope (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'readonly value; printf -v value changed 2>/dev/null; echo "$?"')
if [ "$OUT" = "1" ]; then
    pass_test "printf -v rejects readonly variables"
else
    fail_test "printf -v accepted a readonly variable (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config --posix -c 'printf -v value changed' 2>&1)
status=$?
if [ "$status" -eq 2 ]; then
    pass_test "printf -v is rejected in POSIX mode"
else
    fail_test "printf -v POSIX rejection status was $status (output '$OUT')"
fi

"$CJSH_PATH" --no-config -c 'printf' 2>/dev/null
if [ $? -eq 2 ]; then
    pass_test "printf without operands is a usage error"
else
    fail_test "printf without operands is a usage error"
fi

# %b supports flags, field width, precision, missing operands, \c, NUL, and multibyte bytes.
OUT=$("$CJSH_PATH" --no-config --dialect bash -c '
    printf "[%5b]|" a
    printf "[%-5b]|" a
    printf "[%.2b]|" abc
    printf "[%5.1b]|" xyz
    printf "[%*b]|" 4 z
    printf "[%5b]|"
    printf "[%05b]|" a
    printf "[%#5b]|" a
    printf "[%+5b]|" a
    printf "[% 5b]|" a
    printf "[%.0b]|" abc
    printf "[%5.0b]|" abc
    printf "[%5b]" "a\x41b"
')
EXPECTED='[    a]|[a    ]|[ab]|[    x]|[   z]|[     ]|[    a]|[    a]|[    a]|[    a]|[]|[     ]|[  aAb]'
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "printf %b applies flags, width, and precision after escape decoding"
else
    fail_test "printf %b formatting (got '$OUT', expected '$EXPECTED')"
fi

OUT=$("$CJSH_PATH" --no-config --dialect bash -c "printf '[%5b]' 'a\cb' X")
if [ "$OUT" = "[    a" ]; then
    pass_test "printf %5b with \\c stops after padded text"
else
    fail_test "printf %5b with \\c (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config --dialect bash -c "printf '[%-5b]' 'a\cb' X")
if [ "$OUT" = "[a    " ]; then
    pass_test "printf %-5b with \\c stops after left-padded text"
else
    fail_test "printf %-5b with \\c (got '$OUT')"
fi

HEX=$("$CJSH_PATH" --no-config --dialect bash -c "printf '[%5b][%.3b][%-5.2b]' 'a\0b' 'a\0b' 'a\0b'" | od -An -tx1 | tr -d ' \n')
EXPECTED_HEX="5b20206100625d5b6100625d5b61002020205d"
if [ "$HEX" = "$EXPECTED_HEX" ]; then
    pass_test "printf %b width and precision preserve embedded NUL bytes"
else
    fail_test "printf %b embedded NUL bytes (got '$HEX', expected '$EXPECTED_HEX')"
fi

HEX=$(LC_ALL=C.UTF-8 "$CJSH_PATH" --no-config --dialect bash -c "printf '[%5b][%.2b][%.1b]' '\xc3\xa9' '\xc3\xa9a' '\xc3\xa9'" | od -An -tx1 | tr -d ' \n')
EXPECTED_HEX="5b202020c3a95d5bc3a95d5bc35d"
if [ "$HEX" = "$EXPECTED_HEX" ]; then
    pass_test "printf %b width and precision count multibyte UTF-8 bytes like Bash"
else
    fail_test "printf %b multibyte UTF-8 (got '$HEX', expected '$EXPECTED_HEX')"
fi

OUT=$("$CJSH_PATH" --no-config --dialect bash -c 'printf "\u41|\U41|\u41x|%b" "\u41"')
if [ "$OUT" = "A|A|Ax|A" ]; then
    pass_test "printf accepts 1 to 4 digits for \\u and 1 to 8 for \\U"
else
    fail_test "printf short \\u/\\U escapes (got '$OUT')"
fi

HEX=$("$CJSH_PATH" --no-config --dialect bash -c 'printf "\E"; printf "%b" "\E"' | od -An -tx1 | tr -d ' \n')
if [ "$HEX" = "1b1b" ]; then
    pass_test "printf decodes \\E as ESC"
else
    fail_test "printf \\E decode (got '$HEX')"
fi

echo ""
echo "Printf Comprehensive Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=$TESTS_SKIPPED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
