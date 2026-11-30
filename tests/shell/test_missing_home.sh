#!/usr/bin/env sh

# test_missing_home.sh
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

echo "Test: an unset or empty HOME..."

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

# A scratch configuration directory keeps the real startup files out of the test.
TEST_DIR=$(mktemp -d)
cleanup() {
    rm -rf "$TEST_DIR"
}
trap cleanup EXIT INT TERM

check_home() {
    label=$1
    shift
    OUT=$(env "$@" CJSH_CONFIG_HOME="$TEST_DIR" "$CJSH_PATH" -c 'echo ok' 2>"$TEST_DIR/stderr")
    STATUS=$?
    ERR=$(cat "$TEST_DIR/stderr")
    if [ "$OUT" = "ok" ] && [ -z "$ERR" ] && [ "$STATUS" -eq 0 ]; then
        pass_test "$label"
    else
        fail_test "$label (status $STATUS, stdout '$OUT', stderr '$ERR')"
    fi
}

check_home "unset HOME gives no warning" -u HOME
check_home "empty HOME gives no warning" HOME=

echo ""
echo "=== Test Summary ==="
TOTAL_TESTS=$((TESTS_PASSED + TESTS_FAILED))

if [ $TESTS_FAILED -eq 0 ]; then
    echo "All tests passed! ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 0
else
    echo "Some tests failed. ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 1
fi
