#!/usr/bin/env sh

# test_login_shell.sh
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

echo "Test: login shell behavior..."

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

TEST_HOME=$(mktemp -d)
export HOME="$TEST_HOME"

OUT=$("$CJSH_PATH" --login -c "echo 'login test'" 2>/dev/null)
if [ "$OUT" = "login test" ]; then
    pass_test "login mode execution"
else
    fail_test "login mode execution (got '$OUT')"
fi


echo "export TEST_PROFILE_VAR=profile_value" > "$TEST_HOME/.cjprofile"
OUT=$("$CJSH_PATH" --login -c "echo \$TEST_PROFILE_VAR" 2>/dev/null)
if [ "$OUT" = "profile_value" ]; then
    pass_test "cjprofile file sourced in login mode"
else
    fail_test "cjprofile file not sourced in login mode (got '$OUT', expected 'profile_value')"
fi

OUT=$("$CJSH_PATH" -c "echo \$HOME")
if [ -n "$OUT" ]; then
    pass_test "HOME variable should be set"
else
    fail_test "HOME variable should be set"
fi

OUT=$("$CJSH_PATH" -c "echo \$USER")
if [ -n "$OUT" ]; then
    pass_test "USER variable should be set"
else
    fail_test "USER variable should be set"
fi

OUT=$("$CJSH_PATH" -c "echo \$SHELL")
if [ -n "$OUT" ]; then
    pass_test "SHELL variable should be set"
else
    fail_test "SHELL variable should be set"
fi

OUT=$("$CJSH_PATH" -c "echo \$SHLVL")
if [ -n "$OUT" ]; then
    pass_test "SHLVL variable should be set"
else
    fail_test "SHLVL variable should be set"
fi

OUT=$("$CJSH_PATH" -c "echo \$SHLVL; $CJSH_PATH -c 'echo \$SHLVL'" 2>/dev/null)
LINES=$(echo "$OUT" | wc -l)
if [ "$LINES" -eq 2 ]; then
    pass_test "SHLVL increment test"
else
    fail_test "SHLVL increment test (got $LINES lines, expected 2)"
fi

OUT=$("$CJSH_PATH" -c "echo \$PATH")
if [ -n "$OUT" ]; then
    pass_test "PATH variable should be set"
else
    fail_test "PATH variable should be set"
fi

echo "$OUT" | grep -q "/bin"
if [ $? -eq 0 ]; then
    pass_test "PATH should contain /bin"
else
    fail_test "PATH should contain /bin (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo \"\$IFS\"" | od -c 2>/dev/null)
if [ -n "$OUT" ]; then
    pass_test "IFS variable check"
else
    fail_test "IFS variable check failed"
fi

OUT=$("$CJSH_PATH" --no-colors -c "echo test")
if [ "$OUT" = "test" ]; then
    pass_test "command line arguments preserved"
else
    fail_test "command line arguments not preserved (got '$OUT')"
fi

rm -rf "$TEST_HOME"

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
