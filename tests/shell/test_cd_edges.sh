#!/usr/bin/env sh

# test_cd_edges.sh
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
echo "Test: cd edge cases..."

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

"$CJSH_PATH" -c "cd /definitely/not/a/real/path"
CD_STATUS=$?
if [ "$CD_STATUS" -eq 1 ]; then
  pass_test "cd to non-existent path returns status 1"
else
  fail_test "cd to non-existent path expected status 1, got $CD_STATUS"
fi

HOME_OUT=$("$CJSH_PATH" -c "cd; pwd")
HOME_OS=${HOME#/private}
HOME_OUT_OS=${HOME_OUT#/private}
if [ "$HOME_OUT_OS" != "$HOME_OS" ]; then
  fail_test "cd to HOME expected '$HOME', got '$HOME_OUT'"
  exit 1
else
  pass_test "cd to HOME directory"
fi

if HOME=/tmp "$CJSH_PATH" --posix --no-config -c 'unset HOME; HOME=/; cd && [ "$PWD" = / ]'; then
  pass_test "POSIX cd uses current unexported HOME"
else
  fail_test "POSIX cd did not use the new HOME"
fi

if HOME=/tmp "$CJSH_PATH" --posix --no-config -c 'cd / && HOME= && cd && [ "$PWD" = / ]'; then
  pass_test "POSIX cd stays in the current directory when HOME is empty"
else
  fail_test "POSIX cd with empty HOME"
fi

if OUTPUT=$(CDPATH=/usr HOME=/tmp "$CJSH_PATH" --posix --no-config -c 'cd / && HOME=bin && cd && pwd') &&
    [ "$OUTPUT" = "$(printf '/usr/bin\n/usr/bin')" ]; then
  pass_test "POSIX cd searches CDPATH for a relative HOME"
else
  fail_test "POSIX cd with relative HOME returned '$OUTPUT'"
fi

echo ""
echo "CD Edge Cases Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
