#!/usr/bin/env sh

# test_error_edge_cases.sh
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

echo "Test: error handling and edge cases..."
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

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

OUT=$("$CJSH_PATH" -c "" 2>/dev/null)
if [ $? -eq 0 ]; then
    pass_test "empty command should not error"
else
    fail_test "empty command should not error"
fi

OUT=$("$CJSH_PATH" -c "   " 2>/dev/null)
if [ $? -eq 0 ]; then
    pass_test "whitespace-only command should not error"
else
    fail_test "whitespace-only command should not error"
fi

LONG_CMD="echo $(printf '%*s' 1000 '' | tr ' ' 'a')"
OUT=$("$CJSH_PATH" -c "$LONG_CMD" 2>/dev/null)
if [ $? -eq 0 ]; then
    pass_test "very long command line"
else
    fail_test "very long command failed (acceptable)"
fi

"$CJSH_PATH" -c "if" 2>/dev/null
if [ $? -ne 0 ]; then
    pass_test "incomplete if statement should error"
else
    fail_test "incomplete if statement should error"
fi

"$CJSH_PATH" -c "echo 'unmatched" 2>/dev/null
EXIT_CODE=$?
if [ $EXIT_CODE -ne 0 ]; then
    pass_test "unmatched quotes should error"
else
    fail_test "unmatched quotes should error"
fi

"$CJSH_PATH" -c "echo test > /invalid/path/file" 2>/dev/null
if [ $? -ne 0 ]; then
    pass_test "invalid redirection should error"
else
    fail_test "invalid redirection should error"
fi

OUT1=$("$CJSH_PATH" -c "echo \$(echo test)" 2>/dev/null)
OUT2=$("$CJSH_PATH" -c "echo \$(echo \$(echo test))" 2>/dev/null)
if [ "$OUT1" = "test" ] && [ "$OUT2" = "test" ]; then
    pass_test "nested command substitution"
else
    fail_test "nested command substitution (OUT1='$OUT1', OUT2='$OUT2', both should be 'test')"
fi

LONG_VAR=$(printf '%*s' 1000 | tr ' ' 'a')
OUT=$("$CJSH_PATH" -c "TEST_LONG='$LONG_VAR'; echo \${#TEST_LONG}" 2>/dev/null)
if [ "$OUT" = "1000" ]; then
    pass_test "long environment variable"
else
    fail_test "long environment variable test failed (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo '!@#\$%^&*()_+-={}[]|\\:;\"<>?,./'" 2>/dev/null)
if [ $? -eq 0 ]; then
    pass_test "special characters in echo command"
else
    fail_test "special characters in echo command"
fi

"$CJSH_PATH" -c ":" 2>/dev/null
if [ $? -eq 0 ]; then
    pass_test "null command (:) should succeed"
else
    fail_test "null command (:) should succeed"
fi

OUT=$("$CJSH_PATH" -c "echo test 2>/dev/null >/dev/null" 2>/dev/null)
if [ $? -eq 0 ]; then
    pass_test "multiple redirections should work"
else
    fail_test "multiple redirections should work"
fi

MANY_ARGS=""
for i in $(seq 1 100); do
    MANY_ARGS="$MANY_ARGS arg$i"
done
OUT=$("$CJSH_PATH" -c "echo $MANY_ARGS | wc -w" 2>/dev/null | tr -d ' ')
if [ "$OUT" = "100" ]; then
    pass_test "command with many arguments"
else
    fail_test "command with many arguments (got '$OUT', expected 100)"
fi

"$CJSH_PATH" -c "alias test_alias='test_alias'; test_alias" 2>/dev/null
if [ $? -ne 0 ]; then
    pass_test "recursive alias handled gracefully"
else
    fail_test "recursive alias should error"
fi

echo -e '\x7fELF' > /tmp/fake_binary
chmod +x /tmp/fake_binary
"$CJSH_PATH" -c "/tmp/fake_binary" 2>/dev/null
EXIT_CODE=$?
rm -f /tmp/fake_binary
if [ $EXIT_CODE -ne 0 ]; then
    pass_test "binary file execution attempt should error"
else
    fail_test "binary file execution test behavior varies"
fi

OUT=$("$CJSH_PATH" -c "echo -e 'line1\nline2\tword'" 2>/dev/null)
if [ $? -eq 0 ]; then
    pass_test "control characters in echo"
else
    fail_test "control characters in echo"
fi

echo ""
echo "=== Test Summary ==="
TOTAL_TESTS=$((TESTS_PASSED + TESTS_FAILED))

if [ $TESTS_FAILED -eq 0 ]; then
    printf "${GREEN}All tests passed! ${NC}($TESTS_PASSED/$TOTAL_TESTS)\n"
    exit 0
elif [ $TESTS_FAILED -eq 0 ]; then
    printf "${YELLOW}All tests passed with some skipped. ${NC}($TESTS_PASSED/$TOTAL_TESTS)\n"
    exit 0
else
    printf "${RED}Some tests failed. ${NC}($TESTS_PASSED/$TOTAL_TESTS)\n"
    printf "Passed: ${GREEN}$TESTS_PASSED${NC}, Failed: ${RED}$TESTS_FAILED${NC}\n"
    exit 1
fi
