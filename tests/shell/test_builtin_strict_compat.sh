#!/usr/bin/env sh

# test_builtin_strict_compat.sh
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

echo "Test: strict builtin bash-compat checks..."

if ! command -v bash >/dev/null 2>&1; then
    echo "SKIP: bash is unavailable; skipping strict compatibility checks"
    echo "CJSH_TEST_COUNTS passed=0 failed=0 skipped=1"
    exit 0
fi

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

REAL_DIR="$TMP_DIR/real"
LINK_DIR="$TMP_DIR/link"
mkdir -p "$REAL_DIR"
ln -s "$REAL_DIR" "$LINK_DIR"

echo "Check: cd default keeps logical path"
EXPECTED=$(LINK_DIR="$LINK_DIR" bash -lc 'cd "$LINK_DIR"; printf "%s" "$PWD"' 2>/dev/null)
ACTUAL=$(LINK_DIR="$LINK_DIR" "$CJSH_PATH" -c 'cd "$LINK_DIR"; printf "%s" "$PWD"' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "cd default logical mode"
else
    fail_test "cd default logical mode (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: cd -P resolves to physical path"
EXPECTED=$(LINK_DIR="$LINK_DIR" bash -lc 'cd -P "$LINK_DIR"; printf "%s" "$PWD"' 2>/dev/null)
ACTUAL=$(LINK_DIR="$LINK_DIR" "$CJSH_PATH" -c 'cd -P "$LINK_DIR"; printf "%s" "$PWD"' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "cd -P physical mode"
else
    fail_test "cd -P physical mode (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: pwd default output matches bash logical mode"
EXPECTED=$(LINK_DIR="$LINK_DIR" bash -lc 'cd "$LINK_DIR"; pwd' 2>/dev/null)
ACTUAL=$(LINK_DIR="$LINK_DIR" "$CJSH_PATH" -c 'cd "$LINK_DIR"; pwd' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "pwd default logical output"
else
    fail_test "pwd default logical output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: pwd -P output matches bash physical mode"
EXPECTED=$(LINK_DIR="$LINK_DIR" bash -lc 'cd "$LINK_DIR"; pwd -P' 2>/dev/null)
ACTUAL=$(LINK_DIR="$LINK_DIR" "$CJSH_PATH" -c 'cd "$LINK_DIR"; pwd -P' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "pwd -P physical output"
else
    fail_test "pwd -P physical output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: type -P resolves executable path"
EXPECTED=$(bash -lc 'type -P ls' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'type -P ls' 2>/dev/null)
STATUS=$?
if [ $STATUS -eq 0 ] && [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "type -P executable resolution"
else
    fail_test "type -P executable resolution (status=$STATUS, expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: command -v builtin output matches bash"
EXPECTED=$(bash -lc 'command -v cd' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'command -v cd' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "command -v builtin output"
else
    fail_test "command -v builtin output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: command -v external output matches bash"
EXPECTED=$(bash -lc 'command -v ls' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'command -v ls' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "command -v external output"
else
    fail_test "command -v external output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: command -v missing status matches bash"
EXPECTED_STATUS=$(bash -lc 'command -v __cjsh_missing_builtin_strict__ >/dev/null 2>&1; printf "%s" "$?"' 2>/dev/null)
ACTUAL_STATUS=$("$CJSH_PATH" -c 'command -v __cjsh_missing_builtin_strict__ >/dev/null 2>&1; printf "%s" "$?"' 2>/dev/null)
if [ "$ACTUAL_STATUS" = "$EXPECTED_STATUS" ]; then
    pass_test "command -v missing status"
else
    fail_test "command -v missing status (expected '$EXPECTED_STATUS', got '$ACTUAL_STATUS')"
fi

echo "Check: command -V builtin output matches bash"
EXPECTED=$(bash -lc 'command -V cd' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'command -V cd' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "command -V builtin output"
else
    fail_test "command -V builtin output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: command -V external output matches bash"
EXPECTED=$(bash -lc 'command -V ls' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'command -V ls' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "command -V external output"
else
    fail_test "command -V external output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: type -t classification matches bash"
EXPECTED=$(bash -lc 'compat_func(){ :; }; type -t compat_func; type -t cd; type -t ls' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'compat_func(){ :; }; type -t compat_func; type -t cd; type -t ls' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "type -t classification"
else
    fail_test "type -t classification (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: command -p fallback and PATH restore match bash"
EXPECTED=$(bash -lc 'PATH=/tmp; command -p ls >/dev/null 2>&1; printf "%s|%s" "$?" "$PATH"' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'PATH=/tmp; command -p ls >/dev/null 2>&1; printf "%s|%s" "$?" "$PATH"' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "command -p fallback and PATH restore"
else
    fail_test "command -p fallback and PATH restore (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: umask -p output matches bash"
EXPECTED=$(bash -lc 'umask 022; umask -p' 2>/dev/null)
ACTUAL=$("$CJSH_PATH" -c 'umask 022; umask -p' 2>/dev/null)
if [ "$ACTUAL" = "$EXPECTED" ]; then
    pass_test "umask -p output"
else
    fail_test "umask -p output (expected '$EXPECTED', got '$ACTUAL')"
fi

echo "Check: export -p succeeds"
"$CJSH_PATH" -c 'export -p >/dev/null' >/dev/null 2>&1
STATUS=$?
if [ $STATUS -eq 0 ]; then
    pass_test "export -p support"
else
    fail_test "export -p support (status=$STATUS)"
fi

echo "Check: export NAME marks unset variable for export"
OUT=$(
    "$CJSH_PATH" -c '
        unset CJSH_STRICT_EXPORT
        export CJSH_STRICT_EXPORT
        export_status=$?
        /usr/bin/env | grep "^CJSH_STRICT_EXPORT=" >/dev/null
        grep_status=$?
        printf "%s:%s" "$export_status" "$grep_status"
    ' 2>/dev/null
)
if [ "$OUT" = "0:1" ]; then
    pass_test "export defers publishing an unset variable"
else
    fail_test "export NAME on unset variable (expected '0:1', got '$OUT')"
fi

echo "Check: alias -p prints aliases"
OUT=$(
    "$CJSH_PATH" -c "
        alias compat_alias='printf ok'
        alias -p
    " 2>/dev/null
)
if printf "%s" "$OUT" | grep -q "alias compat_alias='printf ok'"; then
    pass_test "alias -p support"
else
    fail_test "alias -p support (output='$OUT')"
fi

echo "Check: unalias -a clears all aliases"
OUT=$(
    "$CJSH_PATH" -c "
        alias compat_a='echo a'
        alias compat_b='echo b'
        unalias -a
        alias
    " 2>/dev/null
)
if [ -z "$OUT" ]; then
    pass_test "unalias -a support"
else
    fail_test "unalias -a support (output='$OUT')"
fi

echo "Check: getopts requires NAME operand"
"$CJSH_PATH" -c 'getopts ab' >/dev/null 2>&1
STATUS=$?
if [ $STATUS -eq 2 ]; then
    pass_test "getopts missing NAME status"
else
    fail_test "getopts missing NAME status (expected 2, got $STATUS)"
fi

echo "Check: test -a works as file-exists unary operator"
REAL_DIR="$REAL_DIR" "$CJSH_PATH" -c 'test -a "$REAL_DIR"' >/dev/null 2>&1
STATUS=$?
if [ $STATUS -eq 0 ]; then
    pass_test "test -a unary operator"
else
    fail_test "test -a unary operator (status=$STATUS)"
fi

echo "Check: exec replaces shell process"
OUT=$(
    "$CJSH_PATH" -c 'exec /bin/sh -c "printf replaced"; printf after' 2>/dev/null
)
if [ "$OUT" = "replaced" ]; then
    pass_test "exec process replacement"
else
    fail_test "exec process replacement (expected 'replaced', got '$OUT')"
fi

for mode in '' --posix; do
    if OUT=$(cd "$TMP_DIR" && "$CJSH_PATH" $mode -c '
        command -v exec >description &&
        printf before &&
        command -p -- command exec 3>descriptor &&
        printf saved >&3 &&
        command exec >result &&
        printf after
    ') && [ "$OUT" = before ] && [ "$(cat "$TMP_DIR/description")" = exec ] &&
        [ "$(cat "$TMP_DIR/descriptor")" = saved ] && [ "$(cat "$TMP_DIR/result")" = after ]; then
        pass_test "command exec keeps redirections (${mode:-native})"
    else
        fail_test "command exec redirections (${mode:-native}, stdout='$OUT')"
    fi
done

# The sh of BusyBox selects an applet by the name that exec gives, so the target is cjsh.
for dialect in cjsh bash; do
    OUT=$(HOME="$TMP_DIR" "$CJSH_PATH" --no-config --dialect "$dialect" -c '
        (exec -a other "$1" --no-config -c "echo \$0")
        (exec -l "$1" --no-config -c "echo \$0")
        (exec -la x "$1" --no-config -c "echo \$0")
        (exec -a n -- "$1" --no-config -c "echo \$0")
    ' cjsh "$CJSH_PATH" 2>&1)
    if [ "$OUT" = "other
-$CJSH_PATH
-x
n" ]; then
        pass_test "exec -a and -l set the name of the command ($dialect)"
    else
        fail_test "exec -a and -l set the name of the command ($dialect, got '$OUT')"
    fi
done

echo ""
echo "================================"
echo "Strict Builtin Compatibility Summary:"
echo "  PASSED: $TESTS_PASSED"
echo "  FAILED: $TESTS_FAILED"
echo "================================"
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=0"

if [ $TESTS_FAILED -gt 0 ]; then
    exit 1
fi

exit 0
