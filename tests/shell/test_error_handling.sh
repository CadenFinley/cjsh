#!/usr/bin/env sh

# test_error_handling.sh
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
echo "Test: error and exit codes..."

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

"$CJSH_PATH" -c "exit 42"
if [ $? -ne 42 ]; then
  fail_test "exit 42 returned $?"
  exit 1
else
  pass_test "exit 42"
fi

"$CJSH_PATH" -c "false"
if [ $? -ne 1 ]; then
  fail_test "false returned $?"
  exit 1
else
  pass_test "false command"
fi

err=$("$CJSH_PATH" --no-config -c 'unset cjsh_missing; set -eu; echo "$cjsh_missing"' 2>&1 >/dev/null)
status=$?
if [ "$status" -ne 127 ] || ! printf '%s\n' "$err" | grep -q 'cjsh_missing: parameter not set'; then
    fail_test "nounset under errexit returned $status"
else
    pass_test "nounset under errexit returns 127"
fi

err=$("$CJSH_PATH" --no-config -c 'unset cjsh_missing; set -u; echo "${#cjsh_missing}"' 2>&1 >/dev/null)
if [ "$?" -eq 127 ] && printf '%s\n' "$err" | grep -q 'cjsh_missing: parameter not set'; then
    pass_test "nounset checks the length of an unset variable"
else
    fail_test "nounset checks the length of an unset variable"
fi

for mode in --dialect=cjsh --posix; do
    if [ "$mode" = --posix ]; then
        expected_status=2
    else
        expected_status=127
    fi
    for message in 'command not found: foo' 'Failed to open bar'; do
        out=$("$CJSH_PATH" --no-config "$mode" -c \
            'unset cjsh_missing; : "${cjsh_missing:?'"$message"'}"; echo continued' \
            2>&1)
        status=$?
        if [ "$status" -eq "$expected_status" ] &&
           printf '%s\n' "$out" | grep -Fq "$message" &&
           ! printf '%s\n' "$out" | grep -q '^continued$'; then
            pass_test "parameter error preserves its status and stops the script ($mode, $message)"
        else
            fail_test "parameter error returned $status ($mode, $out)"
        fi
    done
done

echo ""
echo "Error Handling Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
