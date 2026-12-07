#!/usr/bin/env sh

# test_environment_vars.sh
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

echo "Test: environment variables..."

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

OUT=$("$CJSH_PATH" -c "TEST_VAR=hello; echo \$TEST_VAR")
if [ "$OUT" = "hello" ]; then
    pass_test "basic variable assignment"
else
    fail_test "basic variable assignment (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "TEST_VAR='hello world'; echo \$TEST_VAR")
if [ "$OUT" = "hello world" ]; then
    pass_test "variable with spaces"
else
    fail_test "variable with spaces (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "A=hello; B=world; echo \${A}\${B}")
if [ "$OUT" = "helloworld" ]; then
    pass_test "variable concatenation"
else
    fail_test "variable concatenation (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "NAME=test; echo \${NAME}ing")
if [ "$OUT" = "testing" ]; then
    pass_test "variable in braces"
else
    fail_test "variable in braces (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo [\$UNDEFINED_VAR]")
if [ "$OUT" = "[]" ]; then
    pass_test "undefined variable should be empty"
else
    fail_test "undefined variable should be empty (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "export TEST_EXPORT=exported; echo \$TEST_EXPORT")
if [ "$OUT" = "exported" ]; then
    pass_test "export command"
else
    fail_test "export command (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "export PARENT_VAR=parent; /bin/sh -c 'echo \$PARENT_VAR'")
if [ "$OUT" = "parent" ]; then
    pass_test "environment variable inheritance"
else
    fail_test "environment variable inheritance (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo \$\$")
if [ -n "$OUT" ]; then
    pass_test "\$\$ (PID) has value"
else
    fail_test "\$\$ (PID) should have value"
fi

for mode in native posix; do
    set --
    if [ "$mode" = posix ]; then set -- --posix; fi
    if env -u PPID "$CJSH_PATH" "$@" -c '
        test "$PPID" = "$1" && (test "$PPID" = "$1") && ! env | grep -q "^PPID="
    ' cjsh "$$"; then
        pass_test "$mode shell and subshell retain the parent PID"
    else
        fail_test "$mode shell and subshell retain the parent PID"
    fi
    if env PPID=stale "$CJSH_PATH" "$@" -c '
        test "$PPID" = "$1" && env | grep -qx "PPID=$1"
    ' cjsh "$$"; then
        pass_test "$mode shell updates the inherited parent PID"
    else
        fail_test "$mode shell updates the inherited parent PID"
    fi
done

OUT=$("$CJSH_PATH" -c "echo \$?")
if [ "$OUT" = "0" ]; then
    pass_test "\$? should be 0 after successful command"
else
    fail_test "\$? should be 0 after successful command (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo \$PATH")
if [ -n "$OUT" ]; then
    pass_test "PATH variable should be set"
else
    fail_test "PATH variable should be set"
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

OUT=$("$CJSH_PATH" -c "TEST_VAR=value echo \$TEST_VAR")
if [ "$OUT" = "" ]; then
    pass_test "temporary variable assignment"
else
    fail_test "temporary variable assignment (got '$OUT')"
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
