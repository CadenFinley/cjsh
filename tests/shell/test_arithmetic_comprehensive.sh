#!/usr/bin/env sh
# test_arithmetic_comprehensive.sh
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

if [ ! -x "$CJSH_PATH" ]; then
    echo "FAIL: cjsh binary not found at $CJSH_PATH"
    echo "Please build the project before running this test."
    exit 1
fi

TOTAL=0
PASSED=0
FAILED=0

pass() {
    PASSED=$((PASSED + 1))
    printf "PASS: %s\n" "$1"
}

fail() {
    FAILED=$((FAILED + 1))
    printf "FAIL: %s -- %s\n" "$1" "$2"
}

expect_output() {
    desc=$1
    script=$2
    expected=$3
    TOTAL=$((TOTAL + 1))
    output=$("$CJSH_PATH" -c "$script" 2>&1)
    if [ "$output" = "$expected" ]; then
        pass "$desc"
    else
        fail "$desc" "expected: [$expected], got: [$output]"
    fi
}

expect_exit() {
    desc=$1
    script=$2
    expected_exit=$3
    TOTAL=$((TOTAL + 1))
    "$CJSH_PATH" -c "$script" >/dev/null 2>&1
    exit_code=$?
    if [ "$exit_code" -eq "$expected_exit" ]; then
        pass "$desc"
    else
        fail "$desc" "expected exit $expected_exit, got $exit_code"
    fi
}

expect_output "Arithmetic precedence and grouping" \
    'echo $((2 + 3 * 4 - 5))' \
    "9"

expect_output "Unary minus with nested parentheses" \
    'echo $((-(2 + 3) * 4))' \
    "-20"

expect_output "Hexadecimal and octal literals" \
    'echo $((0xff + 010))' \
    "263"

expect_output "Logical combination of comparisons" \
    'echo $(((5 > 3) && (2 < 1) || (4 == 4)))' \
    "1"

expect_output "Bitwise chain operations" \
    'echo $(((13 & 11) ^ 3))' \
    "10"

expect_output "Shift operations chained" \
    'echo $(((3 << 4) >> 2))' \
    "12"

expect_output "Compound assignment sequence" \
    'a=5; a=$((a + 3)); a=$((a * 2)); echo $a' \
    "16"

expect_output "Pre-increment evaluation" \
    'a=4; a=$((a + 1)); echo "$a $a"' \
    "5 5"

expect_output "Post-increment evaluation" \
    'a=4; original=$a; a=$((a + 1)); echo "$original $a"' \
    "4 5"

expect_output "Pre-decrement inside expression" \
    'a=10; a=$((a - 1)); echo $((8 + a))' \
    "17"

expect_output "Post-decrement returns original" \
    'a=3; original=$a; a=$((a - 1)); echo "$original $a"' \
    "3 2"

expect_output "Arithmetic with exported environment" \
    'export RATE=7; echo $((RATE * 3))' \
    "21"

expect_output "Unset variable defaults to zero" \
    'unset nope; echo $((nope + 5))' \
    "5"

expect_output "Positional parameter arithmetic" \
    'set -- 9 6; echo $(( $1 * $2 ))' \
    "54"

expect_output "Nested arithmetic referencing variable" \
    'X=3; echo $(((X + 2) * 2))' \
    "10"

even_output=$(printf "2\n4\n6\n8\n10\n")
expect_output "For loop even filter using test arithmetic" \
    'for i in {1..10}; do if [ $((i % 2)) -eq 0 ]; then echo $i; fi; done' \
    "$even_output"

while_output=$(printf "5\n3\n1\n")
expect_output "While loop decrement with arithmetic guard" \
    'count=5; while [ $((count)) -gt 0 ]; do echo $count; count=$((count-2)); done' \
    "$while_output"

until_output=$(printf "1\n2\n3\n")
expect_output "Until loop growth with arithmetic guard" \
    'count=0; until [ $((count)) -ge 3 ]; do count=$((count+1)); echo $count; done' \
    "$until_output"

expect_output "Arithmetic command assignment" \
    'a=0; a=$((a + 5)); echo $a' \
    "5"

expect_exit "Arithmetic guard success" 'if [ $((3 * 3 == 9)) -ne 0 ]; then exit 0; else exit 1; fi' 0
expect_exit "Arithmetic guard failure" 'if [ $((0)) -ne 0 ]; then exit 0; else exit 1; fi' 1

expect_output "Ternary operator basic" \
    'a=4; b=7; echo $((a > b ? a : b))' \
    "7"

expect_output "Nested ternary logic" \
    'x=5; y=10; z=15; echo $((x>y?100:(y>z?200:300)))' \
    "300"

expect_output "Conditional assignment from arithmetic comparison" \
    'a=0; if [ $a -eq 0 ]; then a=$((a + 42)); fi; echo $a' \
    "42"

expect_output "Function scoped accumulation" \
    'foo(){ sum=0; for i in 1 2 3 4; do sum=$((sum+i)); done; echo $sum; }; foo' \
    "10"

expect_output "Function arithmetic updates global" \
    'counter=1; foo(){ counter=$((counter+1)); }; foo; result=$counter; unset counter; echo $result' \
    "2"

sum_output=$(printf "10\n10\n")
expect_output "Augmented assignment echoes new value" \
    'value=3; echo $((value+=7)); echo $value' \
    "$sum_output"

expect_output "Deeply nested parentheses spacing" \
    'echo $((( (10) - (3) ) * (2 + 1)))' \
    "21"

squares_output=$(printf "1\n4\n9\n")
expect_output "Squared values in list" \
    'for i in 1 2 3; do echo $((i*i)); done' \
    "$squares_output"

expect_output "Even parity detection using arithmetic test" \
    'value=4; if [ $((value % 2)) -ne 0 ]; then echo odd; else echo even; fi' \
    "even"

expect_output "Odd parity detection using arithmetic test" \
    'value=5; if [ $((value % 2)) -ne 0 ]; then echo odd; else echo even; fi' \
    "odd"

comparison_output=$(printf "3\n2\n1\n")
expect_output "Chained decrements inside arithmetic pipeline" \
    'count=3; while [ $count -gt 0 ]; do echo $count; count=$((count-1)); done' \
    "$comparison_output"

# LLONG_MIN / -1 overflows; bash wraps it. On x86_64 the bare division traps.
expect_output "Compound division and remainder of the minimum by -1 wrap" \
    'x=-9223372036854775808; ((x/=-1)); y=-9223372036854775808; ((y%=-1)); echo "$x $y"' \
    "-9223372036854775808 0"

expect_output "Compound bitwise and shift assignments" \
    'x=6; ((x<<=2)); a=$x; x=6; ((x>>=1)); b=$x; x=6; ((x|=1)); c=$x; x=6; ((x&=3)); d=$x; x=6; ((x^=3)); echo "$a $b $c $d $x"' \
    "24 3 7 2 5"

expect_output "Chained unary operators" \
    'x=5; echo $((- -x)) $((!!5)) $((~5)) $((++5)) $((-2**2))' \
    "5 1 -6 5 4"

expect_output "Comma operator" \
    'echo $((a=1, b=2, a+b)) $a $b' \
    "3 1 2"

expect_output "Base prefixes" \
    'echo $((2#1010 + 16#ff + 36#z)) $((0x1F)) $((017)) $((64#_))' \
    "300 31 15 63"

expect_output "Binary minus before a negative operand" \
    'x=5; echo $((a = x - -1)) $x' \
    "6 5"

# $(($x-$y)) becomes 7--3 for a negative y. bash and dash read a binary sign and a unary sign.
expect_output "Doubled signs after an operand that is not a variable" \
    'x=7; y=-3; echo $(($x-$y)) $((1--1)) $((1++1)) $((7---3)) $((7+++3)) $((7 -- 3)) $(((x)--3))' \
    "10 2 2 4 10 10 10"

expect_output "Doubled signs in a command, a subscript, and a slice" \
    '(( z = 7--3 )); a=(10 20 30 40); s=abcdef; echo "$z ${a[1--1]} ${a[2++1]} ${s:1--1:1++1}"' \
    "10 30 40 cd"

# bash keeps ++ and -- as one operator next to a variable, so these stay errors. The second
# expression decrements x before the error.
expect_output "Doubled signs next to a variable stay one operator" \
    'x=5
{ echo $((7--x)); } 2>/dev/null
echo "status=$? x=$x"
{ echo $((x--3)); } 2>/dev/null
echo "status=$? x=$x"' \
    "status=1 x=5
status=1 x=4"

expect_output "Short-circuit operators skip side effects" \
    'x=0; y=0; echo $((0 && x++)) $((1 || (y=5))) $((1 ? 2 : (x=9))) $x $y' \
    "0 1 2 0 0"

expect_output "Right-grouping power and conditional" \
    'echo $((2**3**2)) $((0?2:0?4:5))' \
    "512 5"

expect_output "Variable values are expressions" \
    'x=1+2; y=z; z=4; echo $((x*2)) $((y+1))' \
    "6 5"

expect_output "Arithmetic variable reads preserve numeric forms and evaluate expressions" \
    'zero=0; x=123456789; octal=012; expr="2+3"; wrap=18446744073709551615; echo $((zero)) $((x)) $((octal)) $((expr)) $((wrap))' \
    "0 123456789 10 5 -1"

expect_output "Array elements in arithmetic" \
    'a=(5 6); ((a[1]+=10)); echo $((a[0]*a[1])) ${a[1]}' \
    "80 16"

# x and y use the same cache slot. The inner y compiles at a nesting depth of 256 x runs.
expect_output "Arithmetic cache keeps an expression that runs 256 levels deep" \
    'ww=5; n=256; x="((n-=1) > 0 ? x : (y)) + ww"; y="((m-=1) > 0 ? q : (r)) + vw"; echo $((x))' \
    "1280"

expect_exit "Invalid octal digit is an error" 'echo $((08))' 1
expect_exit "Unknown operator is an error" 'echo $((1 @ 2))' 1
expect_exit "Missing operand is an error" 'echo $((1 +))' 1

printf "\nArithmetic comprehensive test summary: %d passed, %d failed, %d total\n" \
    "$PASSED" "$FAILED" "$TOTAL"

if [ "$FAILED" -eq 0 ]; then
    exit 0
else
    exit 1
fi
