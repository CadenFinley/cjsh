#!/usr/bin/env sh

# test_performance_commands.sh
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

# Test suite for performance benchmark commands
# This validates all commands used in time_test_binaries.py

if [ -n "$CJSH" ]; then 
    CJSH_PATH="$CJSH"
else 
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

echo "Test: Performance benchmark commands validation..."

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

# Test 9: high-iteration loop (5000 iterations)
echo "Running 5000-iteration loop test (this may take a moment)..."
OUT=$("$CJSH_PATH" -c 'for i in {1..5000}; do echo $i; done' 2>&1)
LINE_COUNT=$(echo "$OUT" | wc -l | tr -d ' ')
if [ "$LINE_COUNT" = "5000" ]; then
    pass_test "5000-iteration loop"
else
    fail_test "5000-iteration loop (expected 5000 lines, got $LINE_COUNT)"
fi

# Test 10: loop with conditional filtering (even numbers)
echo "Running loop with conditional filtering test..."
OUT=$("$CJSH_PATH" -c 'for i in {1..5000}; do if [ $((i % 2)) -eq 0 ]; then echo $i; fi; done' 2>&1)
LINE_COUNT=$(echo "$OUT" | wc -l | tr -d ' ')
if [ "$LINE_COUNT" = "2500" ]; then
    pass_test "loop with conditional filtering (even numbers)"
else
    fail_test "loop with conditional filtering (expected 2500 lines, got $LINE_COUNT)"
fi

# Test 11: branching with nested conditionals
echo "Running nested conditionals test..."
OUT=$("$CJSH_PATH" -c 'count=0; for i in {1..2000}; do if [ $((i % 15)) -eq 0 ]; then count=$((count+1)); elif [ $((i % 3)) -eq 0 ]; then :; elif [ $((i % 5)) -eq 0 ]; then :; fi; done; echo $count' 2>&1)
if [ "$OUT" = "133" ]; then
    pass_test "nested conditionals with arithmetic (count divisible by 15)"
else
    fail_test "nested conditionals with arithmetic (expected 133, got '$OUT')"
fi

# Test 12: function definition and repeated calls
echo "Running function call test..."
OUT=$("$CJSH_PATH" -c 'sum(){ out=0; for n in "$@"; do out=$((out+n)); done; echo "$out"; }; for i in {1..400}; do sum 1 2 3 4 5 >/dev/null; done; echo "done"' 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "done"; then
    pass_test "function definition and repeated calls (400 iterations)"
else
    fail_test "function definition and repeated calls"
fi

# Test 14: verify arithmetic in loops works correctly
OUT=$("$CJSH_PATH" -c 'sum=0; for i in {1..100}; do sum=$((sum + i)); done; echo $sum')
if [ "$OUT" = "5050" ]; then
    pass_test "arithmetic accumulation in loop (sum 1-100)"
else
    fail_test "arithmetic accumulation in loop (expected 5050, got '$OUT')"
fi

# Print summary
echo ""
echo "  PASSED: $TESTS_PASSED"
echo "  FAILED: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    exit 0
else
    exit 1
fi
