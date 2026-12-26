#!/usr/bin/env sh

# test_builtin_usage_status.sh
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

echo "Test: builtin usage error statuses..."

TESTS_PASSED=0
TESTS_FAILED=0

TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM
cd "$TMP_DIR" || exit 1

# check DESCRIPTION EXPECTED SCRIPT [OPTION ...]: compare the standard output.
check() {
    desc=$1
    expected=$2
    script=$3
    shift 3
    actual=$(HOME="$TMP_DIR" CJSH_HISTORY_FILE="$TMP_DIR/history" \
        "$CJSH_PATH" --no-config "$@" -c "$script" 2>/dev/null)
    if [ "$actual" = "$expected" ]; then
        echo "PASS: $desc"
        TESTS_PASSED=$((TESTS_PASSED + 1))
    else
        echo "FAIL: $desc (expected '$expected', got '$actual')"
        TESTS_FAILED=$((TESTS_FAILED + 1))
    fi
}

check "cjshopt lists its subcommands for an unknown name" '1 1' \
    'text=$(cjshopt nosuch 2>&1); status=$?
     case $text in *"unknown subcommand '\''nosuch'\''"*"Available subcommands: "*", keybind, "*) echo "1 $status" ;; esac'
# Bash 5.3 and dash return 2 for an operand that is not a number.
check "shift with a word operand returns 2" 'status=2' 'shift word; echo "status=$?"'
# POSIX requires the collation order of the locale for the string order of test.
# Outside POSIX mode, Bash uses the byte order.
collate_locale=
for candidate in en_US.UTF-8 en_US.utf8; do
    if [ "$(printf 'B\na\n' | LC_ALL=$candidate sort 2>/dev/null | head -n 1)" = a ]; then
        collate_locale=$candidate
        break
    fi
done
if [ -n "$collate_locale" ]; then
    LC_ALL=$collate_locale check "test orders strings by the locale in POSIX mode" '0 1 0' \
        'test a \< B; printf "$? "; [ a \> B ]; printf "$? "; [ B \> a ]; echo "$?"' --posix
    for dialect in cjsh bash; do
        LC_ALL=$collate_locale check "test orders strings by bytes in the $dialect dialect" \
            '1 0 1' \
            'test a \< B; printf "$? "; [ a \> B ]; printf "$? "; [ B \> a ]; echo "$?"' \
            --dialect $dialect
    done
else
    echo "SKIP: no locale has a collation order that differs from the byte order"
fi
check "shift with a word operand returns 2 in the bash dialect" 'status=2' \
    'shift word; echo "status=$?"' --dialect bash
check "shift past the last parameter returns 1" 'status=1' 'set -- a; shift 3; echo "status=$?"'
check "history with a word operand returns 2" 'status=2' 'history word; echo "status=$?"'
check "history with a negative count returns 2" 'status=2' 'history -5; echo "status=$?"'
check "eval with an option returns 2" 'status=2
status=127
ok' 'eval -z; echo "status=$?"; eval -; echo "status=$?"; eval -- "echo ok"'
check "eval runs a dash word as a command in POSIX mode" 'status=127' \
    'eval -z; echo "status=$?"' --posix
check "wait with a word operand returns 2" 'status=2' 'wait word; echo "status=$?"'
check "wait with a word operand returns 1 in the bash dialect" 'status=1' \
    'wait word; echo "status=$?"' --dialect bash
check "wait with a word operand returns 2 in POSIX mode" 'status=2' \
    'wait word; echo "status=$?"' --posix
check "wait for a process that is not a child returns 127" 'status=127' \
    'wait 999999; echo "status=$?"'
# No process has the ID 0. POSIX gives the status 127 for an unknown process ID.
for dialect in '' '--posix' '--dialect bash'; do
    # shellcheck disable=SC2086
    check "wait for the process ID 0 returns 127 ($dialect)" 'status=127 last=3' \
        'wait 0; printf "status=$? "; (exit 3) & wait 0 $!; echo "last=$?"' $dialect
done
# With -f and -v, dash, ksh, and yash use the last option. Bash gives an error.
check "unset uses the last of -f and -v in POSIX mode" '0 [unset] fn
0 [1] 127' \
    'x=1; x() { echo fn; }; unset -fv x; echo "$? [${x-unset}] $(x)"; x=1; unset -v -f x; echo "$? [${x-unset}] $(x; echo $?)"' \
    --posix
for dialect in cjsh bash; do
    check "unset with -f and -v is an error in the $dialect dialect" '1 [1] fn' \
        'x=1; x() { echo fn; }; unset -fv x; echo "$? [${x-unset}] $(x)"' --dialect $dialect
done
check "unset takes its options in separate words" '0 [unset] [unset]' \
    'x=1; y=2; unset -v -- x y; echo "$? [${x-unset}] [${y-unset}]"'
check "unset with an invalid option returns 2" 'status=2' 'unset -Z x; echo "status=$?"'
# A function name can have characters that a variable name cannot have.
for dialect in '' '--posix' '--dialect bash'; do
    # shellcheck disable=SC2086
    check "unset -f accepts a name that no function has ($dialect)" '0 0 0 0 continued' \
        'unset -f a-b; printf "$? "; unset -f 1a; printf "$? "; unset -f a=b; printf "$? "; unset -f ""; echo "$? continued"' \
        $dialect
done
for dialect in cjsh bash; do
    check "unset -f removes a function with a dash in its name in the $dialect dialect" \
        'run 0 127' \
        'a-b() { printf "run "; }; a-b; unset -f a-b; printf "$? "; a-b 2>/dev/null; echo "$?"' \
        --dialect $dialect
done
# An operand that names nothing does not stop the wait for the other operands.
for dialect in cjsh bash; do
    check "wait still waits for a valid operand after a bad one in the $dialect dialect" \
        'last=3 done
last=3 done' \
        'for bad in word %9; do rm -f done; (sleep 0.1; echo done > done; exit 3) & wait $bad $!; echo "last=$? $(cat done)"; done' \
        --dialect $dialect
    check "wait returns the status of the last operand in the $dialect dialect" 'last=127' \
        '(exit 3) & wait $! %9; echo "last=$?"' --dialect $dialect
    check "wait -n skips an operand that names nothing in the $dialect dialect" 'pid=3
none=127' \
        '(exit 3) & wait -n word $!; echo "pid=$?"; wait -n word; echo "none=$?"' --dialect $dialect
done
check "read with a count that is not a number returns 1" 'status=1' \
    'read -n word x </dev/null; echo "status=$?"'
# These usage errors end a POSIX shell with status 2, as in dash.
check "set with an invalid option ends a POSIX subshell with status 2" 'shell=2' \
    '(set -o nosuch_option; echo continued); echo "shell=$?"' --posix
check "exit with two operands ends a POSIX subshell with status 2" 'shell=2' \
    '(exit 7 8; echo continued); echo "shell=$?"' --posix

echo ""
echo "Builtin Usage Status Tests Summary:"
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
