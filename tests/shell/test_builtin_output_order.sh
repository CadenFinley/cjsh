#!/usr/bin/env sh

# test_builtin_output_order.sh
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

echo "Test: builtin output order on a pipe..."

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

TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM
cd "$TMP_DIR" || exit 1

run_cjsh() {
    HOME="$TMP_DIR" CJSH_HISTORY_FILE="$TMP_DIR/history" "$CJSH_PATH" --no-config "$@"
}

# Standard output is a pipe here, so the C library buffers it. Each builtin must
# write its text before the next command writes.
for builtin_command in \
    'umask' 'umask -S' 'type cd' 'type -t cd' 'command -v cd' 'command -V cd' \
    'x=1; declare -p x' 'alias a=b; alias' 'trap "echo" INT; trap' 'x=1; export x; export -p' \
    'readonly r=1; readonly -p' 'times' 'ulimit -n' 'shopt extglob' 'kill -l 1' 'kill -l' \
    'trap -l' 'hash -r; hash' 'dirs' 'cd /; cd -' 'set -o' 'which cd' 'help cd' \
    'compgen -W "a b" -- a' 'f() { local -p; }; f' 'declare -F' 'pwd' 'printf "%s\n" p' \
    'echo e' 'x=1; set | grep "^x="'; do
    last=$(run_cjsh -c "$builtin_command; echo MARK | cat" 2>/dev/null | tail -1)
    if [ "$last" = "MARK" ]; then
        pass_test "output order after: $builtin_command"
    else
        fail_test "output order after: $builtin_command (last line: '$last')"
    fi
done

out=$(run_cjsh -c 'umask 022; umask; /bin/echo external; umask; echo builtin; umask; echo piped | cat; umask; (echo subshell); umask' 2>&1 | tr '\n' ' ')
expected='0022 external 0022 builtin 0022 piped 0022 subshell 0022 '
if [ "$out" = "$expected" ]; then
    pass_test "builtin output keeps its order and has no copies"
else
    fail_test "builtin output keeps its order and has no copies (got '$out')"
fi

out=$(run_cjsh -c 'f() { :; }; type -t f; type f | head -1' 2>&1 | tr '\n' ' ')
if [ "$out" = "function f is a function " ]; then
    pass_test "a pipeline child does not repeat pending builtin output"
else
    fail_test "a pipeline child does not repeat pending builtin output (got '$out')"
fi

out=$(run_cjsh -c 'umask; echo next >&2' 2>&1 >&-)
status=$?
case "$out" in
    *"umask"*"write error"*next*)
        if [ "$status" -eq 0 ]; then
            pass_test "a builtin reports a write error on a closed standard output"
        else
            fail_test "a builtin reports a write error on a closed standard output (status $status)"
        fi
        ;;
    *) fail_test "a builtin reports a write error on a closed standard output (got '$out')" ;;
esac

run_cjsh -c 'umask' >&- 2>/dev/null
status=$?
if [ "$status" -eq 1 ]; then
    pass_test "a write error gives status 1"
else
    fail_test "a write error gives status 1 (status $status)"
fi

echo ""
echo "Builtin Output Order Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=0"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
