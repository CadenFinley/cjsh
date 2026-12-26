#!/usr/bin/env sh

# test_signal_messages_and_inherited_options.sh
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

echo "Test: signal messages, inherited options, and prefix bindings..."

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

WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_signal_messages.XXXXXX") || exit 1
trap 'rm -rf "$WORK_DIR"' EXIT
CJSH_CHILD=$CJSH_PATH
export CJSH_CHILD
# An assignment for the environment of the shell under test. The sh that runs this file can have
# a readonly SHELLOPTS.
INHERITED=

# run NAME EXPECTED SCRIPT [OPTION...]: compare standard output and standard error.
run() {
    name=$1
    expected=$2
    printf '%s\n' "$3" >"$WORK_DIR/case.sh"
    shift 3
    actual=$(env -u SHELLOPTS HOME="$WORK_DIR" $INHERITED "$CJSH_PATH" --no-config "$@" "$WORK_DIR/case.sh" 2>&1 </dev/null)
    if [ "$actual" = "$expected" ]; then
        pass_test "$name"
    else
        fail_test "$name: expected '$expected', got '$actual'"
    fi
}

# contains NAME TEXT SCRIPT [OPTION...]: search standard output and standard error for TEXT.
contains() {
    name=$1
    text=$2
    printf '%s\n' "$3" >"$WORK_DIR/case.sh"
    shift 3
    actual=$(env -u SHELLOPTS HOME="$WORK_DIR" $INHERITED "$CJSH_PATH" --no-config "$@" "$WORK_DIR/case.sh" 2>&1 </dev/null)
    case $actual in
        *"$text"*) pass_test "$name" ;;
        *) fail_test "$name: no '$text' in '$actual'" ;;
    esac
}

for dialect in cjsh bash posix; do
    contains "$dialect: a foreground command that SIGHUP ends gives a message" "Hangup" \
        'sh -c '"'"'kill -HUP $$'"'"'' --dialect "$dialect"
    run "$dialect: SIGINT and SIGPIPE give no message" "130 141" \
        'sh -c '"'"'kill -INT $$'"'"'; a=$?; sh -c '"'"'kill -PIPE $$'"'"'; echo "$a $?"' \
        --dialect "$dialect"
    # "; :" keeps the subshell process as the parent of sh.
    contains "$dialect: a subshell that SIGHUP ends gives a message" \
        "( sh -c 'kill -HUP \$PPID'; : ): Hangup" \
        '( sh -c '"'"'kill -HUP $PPID'"'"'; : ); echo "status $?"' --dialect "$dialect"
    contains "$dialect: the shell continues after a signal ends a subshell" "status 129" \
        '( sh -c '"'"'kill -HUP $PPID'"'"'; : ); echo "status $?"' --dialect "$dialect"
    contains "$dialect: a redirected subshell that SIGHUP ends gives a message" \
        "( sh -c 'kill -HUP \$PPID'; : ) >/dev/null: Hangup" \
        '( sh -c '"'"'kill -HUP $PPID'"'"'; : ) >/dev/null' --dialect "$dialect"
    contains "$dialect: the message names the last stage of a pipeline" \
        "( sh -c 'kill -HUP \$PPID'; : ): Hangup" \
        ': | ( sh -c '"'"'kill -HUP $PPID'"'"'; : )' --dialect "$dialect"
    run "$dialect: SIGINT and SIGPIPE give no message for a subshell" "130 141" \
        '( sh -c '"'"'kill -INT $PPID'"'"'; : ); a=$?; ( sh -c '"'"'kill -PIPE $PPID'"'"'; : ); echo "$a $?"' \
        --dialect "$dialect"
done

for dialect in cjsh bash; do
    contains "$dialect: wait gives a message for a job that SIGHUP ends" "Hangup" \
        'sleep 30 & kill -HUP $!; wait $!' --dialect "$dialect"
    run "$dialect: wait gives no message for a job that SIGTERM ends" "143" \
        'sleep 30 & kill -TERM $!; wait $!; echo $?' --dialect "$dialect"
    run "$dialect: a child process gets the options of an exported SHELLOPTS" "yes" \
        'export SHELLOPTS; set -f; "$CJSH_CHILD" --no-config -c '"'"'case $- in *f*) echo yes ;; *) echo no ;; esac'"'"'' \
        --dialect "$dialect"
    run "$dialect: declare -F gives the line and the file with extdebug" \
        "f 3 $WORK_DIR/case.sh" 'shopt -s extdebug

f() { :; }
declare -F f' --dialect "$dialect"
    run "$dialect: unset shows the variable that a prefix assignment hides" "outer outer" \
        'f() { unset x; printf "%s " "$x"; }; x=outer; x=prefix f; echo "$x"' \
        --dialect "$dialect"
    run "$dialect: readonly -a without a value creates no array" "declare -r r" \
        'readonly -a r; declare -p r' --dialect "$dialect"
done

run "posix: wait gives no message" "129" 'sleep 30 & kill -HUP $!; wait $!; echo $?' --posix

INHERITED=SHELLOPTS=noglob
run "posix: the environment does not set options" "no" \
    'case $- in *f*) echo yes ;; *) echo no ;; esac' --posix
run "cjsh: the environment sets options" "yes" \
    'case $- in *f*) echo yes ;; *) echo no ;; esac'

echo ""
echo "Signal Message and Inherited Option Tests Summary:"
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
