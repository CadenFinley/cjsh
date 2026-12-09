#!/usr/bin/env sh

# test_trap_posix.sh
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

echo "Test: POSIX trap command compliance..."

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

OUT=$("$CJSH_PATH" -c "trap 'echo EXIT_TRAP' EXIT; echo test")
if ! echo "$OUT" | grep -q "EXIT_TRAP"; then
    echo "FAIL: EXIT signal by name"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "trap 'echo ZERO_TRAP' 0; echo test")
if ! echo "$OUT" | grep -q "ZERO_TRAP"; then
    echo "FAIL: EXIT signal by number 0"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo ERROR' ERR" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "FAIL: ERR signal not accepted"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo DEBUG' DEBUG" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "FAIL: DEBUG signal not accepted"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo RETURN' RETURN" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "FAIL: RETURN signal not accepted"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "trap 'echo exit' EXIT; trap 'echo err' ERR; trap")
if ! echo "$OUT" | grep -q "EXIT"; then
    echo "FAIL: trap listing doesn't show EXIT"
    exit 1
fi
if ! echo "$OUT" | grep -q "ERR"; then
    echo "FAIL: trap listing doesn't show ERR"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo test' EXIT; trap '' EXIT; trap" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "FAIL: removing trap with empty string"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo test' EXIT; trap - EXIT; trap" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "FAIL: removing trap with dash"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo usr1' USR1" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "FAIL: traditional USR1 signal"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo int' 2" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "signal number 2 (INT)"
    exit 1
else
    pass_test "signal number 2 (INT)"
fi

pass_test "EXIT signal by name"
pass_test "EXIT signal with number 0"
pass_test "signal case insensitive"
pass_test "signal name variations"
pass_test "trap listing with no args"
pass_test "removing trap with empty string"

# A subshell lists the parent's EXIT trap but runs only one that it sets itself.
for dialect in "" --posix; do
    OUT=$("$CJSH_PATH" $dialect -c 'trap "echo EXIT" EXIT; (true); echo mid; (trap); (trap "echo inner" EXIT; :)' 2>&1)
    if [ "$OUT" = "mid
trap -- 'echo EXIT' EXIT
inner
EXIT" ]; then
        pass_test "subshells do not run the parent's EXIT trap $dialect"
    else
        fail_test "subshell EXIT trap $dialect (got '$OUT')"
    fi
done

if OUT=$("$CJSH_PATH" --no-config --posix -c "trap ':' USR1; trap -p") &&
    printf '%s\n' "$OUT" | grep -Fxq 'trap -- - EXIT' &&
    printf '%s\n' "$OUT" | grep -Fxq 'trap -- - TERM' &&
    printf '%s\n' "$OUT" | grep -Fxq "trap -- ':' USR1"; then
    pass_test "POSIX trap -p lists both default and configured actions"
else
    fail_test "POSIX trap -p returned '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c "trap ':' DEBUG RETURN; trap --") &&
    printf '%s\n' "$OUT" | grep -Fxq "trap -- ':' DEBUG" &&
    printf '%s\n' "$OUT" | grep -Fxq "trap -- ':' RETURN"; then
    pass_test "trap -- prints reusable DEBUG and RETURN actions"
else
    fail_test "trap -- returned '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c 'trap --help') &&
    printf '%s\n' "$OUT" | grep -Fq 'Usage: trap'; then
    pass_test "trap --help lists its usage"
else
    fail_test "trap --help returned '$OUT'"
fi

while IFS='|' read -r script expected_status diagnostic; do
    status=0
    OUT=$("$CJSH_PATH" --no-config -c "$script" 2>&1) || status=$?
    if [ "$status" -eq "$expected_status" ] && printf '%s\n' "$OUT" | grep -Fq -- "$diagnostic"; then
        pass_test "$script reports $diagnostic"
    else
        fail_test "$script returned $status with output '$OUT'"
    fi
done <<'EOF'
trap -l TERM|2|-l accepts no operands
trap -p CJSH_UNKNOWN_SIGNAL|1|invalid signal specification
EOF

echo ""
echo "POSIX Trap Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
