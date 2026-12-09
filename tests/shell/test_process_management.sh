#!/usr/bin/env sh

# test_process_management.sh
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

. "$(dirname "$0")/process_cleanup_helpers.sh"

TESTS_PASSED=0
TESTS_FAILED=0
TESTS_SKIPPED=0

pass_test() {
    echo "PASS: $1"
    TESTS_PASSED=$((TESTS_PASSED + 1))
}

fail_test() {
    echo "FAIL: $1"
    TESTS_FAILED=$((TESTS_FAILED + 1))
}

"$CJSH_PATH" -c "true"
if [ $? -ne 0 ]; then
    fail_test "true command should exit with 0"
    exit 1
else
    pass_test "true command"
fi

"$CJSH_PATH" -c "false"
if [ $? -ne 1 ]; then
    fail_test "false command should exit with 1"
    exit 1
else
    pass_test "false command"
fi

OUT=$("$CJSH_PATH" -c "false; echo \$?")
if [ "$OUT" != "1" ]; then
    fail_test "exit status propagation (got '$OUT')"
    exit 1
else
    pass_test "exit status propagation"
fi

PROCESS_TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$PROCESS_TMP"' EXIT
trap 'exit 1' INT TERM
mkdir "$PROCESS_TMP/fifos" || exit 1

expect_substitution() {
    if OUT=$(TMPDIR="$PROCESS_TMP/fifos" PROCESS_OUTPUT="$PROCESS_TMP/output" \
        "$CJSH_PATH" --no-config -c "$2" 2>"$PROCESS_TMP/error") &&
        [ "$OUT" = "$3" ] && [ ! -s "$PROCESS_TMP/error" ] &&
        [ -z "$(ls -A "$PROCESS_TMP/fifos")" ]; then
        pass_test "$1"
    else
        fail_test "$1 produced '$OUT' with errors '$(cat "$PROCESS_TMP/error")'"
    fi
}

expect_substitution "a pipeline reads from an input substitution" \
    'cat <(echo hello) | cat' 'hello'
expect_substitution "a pipeline writes to an output substitution" \
    'printf "%s\n" cedar | cat > >(tr a-z A-Z > "$PROCESS_OUTPUT"); cat "$PROCESS_OUTPUT"' 'CEDAR'
expect_substitution "a builtin writes to an output substitution" \
    'printf "%s\n" birch > >(tr a-z A-Z > "$PROCESS_OUTPUT"); cat "$PROCESS_OUTPUT"' 'BIRCH'
expect_substitution "the shell cleans up an unused input substitution" \
    'true <(echo unexpected); echo ready' 'ready'
expect_substitution "an unused output substitution receives EOF" \
    'true >(if read -r line; then echo unexpected; else echo EOF; fi > "$PROCESS_OUTPUT"); cat "$PROCESS_OUTPUT"' 'EOF'

if OUT=$(TMPDIR="$PROCESS_TMP/fifos" "$CJSH_PATH" --no-config -c \
    'time -p cat <(echo payload)' 2>"$PROCESS_TMP/error") &&
    [ "$OUT" = "payload" ] && grep -q '^real [0-9]' "$PROCESS_TMP/error" &&
    [ -z "$(ls -A "$PROCESS_TMP/fifos")" ]; then
    pass_test "time preserves process substitution arguments"
else
    fail_test "time produced '$OUT' with errors '$(cat "$PROCESS_TMP/error")'"
fi

while IFS='~' read -r script expected_status; do
    SUB_STATUS=0
    OUT=$(TMPDIR="$PROCESS_TMP/missing" "$CJSH_PATH" --no-config -c "$script" \
        2>"$PROCESS_TMP/error") || SUB_STATUS=$?
    if [ "$SUB_STATUS" -eq "$expected_status" ] && [ -z "$OUT" ] &&
        [ "$(grep -Fc 'failed to create private process substitution directory' "$PROCESS_TMP/error")" -eq 1 ]; then
        pass_test "$script reports unavailable temporary storage once"
    else
        fail_test "$script returned $SUB_STATUS with output '$OUT' and errors '$(cat "$PROCESS_TMP/error")'"
    fi
done <<'EOF'
echo unexpected <(echo hidden)~71
/bin/cat <(echo hidden)~71
true | cat <(echo hidden)~1
EOF

while IFS='~' read -r limit script expected_status diagnostic; do
    if [ -n "$limit" ]; then
        if [ "${CJSH_TEST_SANITIZERS:-0}" = 1 ]; then
            echo "SKIP: Linux sanitizers need file descriptors to check $script"
            TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
            continue
        fi
        script="ulimit -n $limit && $script"
    fi
    SUB_STATUS=0
    OUT=$(TMPDIR="$PROCESS_TMP/fifos" "$CJSH_PATH" --no-config -c "$script" \
        2>"$PROCESS_TMP/error") || SUB_STATUS=$?
    if [ "$SUB_STATUS" -eq "$expected_status" ] && [ -z "$OUT" ] &&
        grep -Fq "$diagnostic" "$PROCESS_TMP/error" &&
        [ -z "$(ls -A "$PROCESS_TMP/fifos")" ]; then
        pass_test "$script reports $diagnostic"
    else
        fail_test "$script returned $SUB_STATUS with output '$OUT' and errors '$(cat "$PROCESS_TMP/error")'"
    fi
done <<'EOF'
3~coproc /bin/true~1~failed to create pipes
3~printf unexpected | cat~71~failed to create pipe
3~/bin/cat > >(printf unexpected)~71~failed to create process-substitution readiness pipe
3~cat <<< unexpected~1~Cannot redirect here string
~printf unexpected >&2147483647~71~file descriptor is too large
EOF

OUT=$("$CJSH_PATH" -c "echo first; echo second")
EXPECTED="first
second"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "multiple commands with semicolon (got '$OUT')"
    exit 1
else
    pass_test "multiple commands with semicolon"
fi

"$CJSH_PATH" -c "sleep 0.1 &"
if [ $? -ne 0 ]; then
    fail_test "background process execution"
    exit 1
else
    pass_test "background process execution"
fi

"$CJSH_PATH" -c "nonexistent_command_12345" 2>/dev/null
if [ $? -eq 0 ]; then
    fail_test "nonexistent command should return non-zero"
    exit 1
else
    pass_test "nonexistent command handling"
fi

if cleanup_output=$(check_process_cleanup "$CJSH_PATH" TERM); then
    pass_test "SIGTERM interrupts long-running command and reaps it"
else
    fail_test "SIGTERM should interrupt long-running command: $cleanup_output"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "exec echo 'exec test'")
if [ "$OUT" != "exec test" ]; then
    fail_test "exec command (got '$OUT')"
    exit 1
else
    pass_test "exec command"
fi

if OUT=$("$CJSH_PATH" --no-config -s <<'EOF'
set -m
value=$(exec /bin/sh -c 'printf replaced; exit 42')
printf '%s|%s' "$value" "$?"
EOF
) && [ "$OUT" = "replaced|42" ]; then
    pass_test "exec in a monitored substitution preserves output and child status"
else
    fail_test "exec in a monitored substitution produced '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c "
set -m
value=\$(exec '$PROCESS_TMP/missing-executable' 2>/dev/null)
printf '%s|%s' \"\$value\" \"\$?\"
") && [ "$OUT" = "|127" ]; then
    pass_test "failed exec in a monitored substitution returns 127"
else
    fail_test "failed exec in a monitored substitution produced '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c "exec --help") &&
    printf '%s\n' "$OUT" | grep -Fq "Usage: exec "; then
    pass_test "exec --help lists its usage"
else
    fail_test "exec --help produced '$OUT'"
fi

"$CJSH_PATH" -c "exit 42"
if [ $? -ne 42 ]; then
    fail_test "exit builtin with custom code"
    exit 1
else
    pass_test "exit builtin with custom code"
fi

export TEST_PROC_VAR="inherited"
OUT=$("$CJSH_PATH" -c "echo \$TEST_PROC_VAR")
if [ "$OUT" != "inherited" ]; then
    fail_test "process environment inheritance (got '$OUT')"
    exit 1
else
    pass_test "process environment inheritance"
fi

OUT=$("$CJSH_PATH" -c "echo \$(echo substituted)")
if [ "$OUT" != "substituted" ]; then
    fail_test "command substitution in process (got '$OUT')"
    exit 1
else
    pass_test "command substitution in process"
fi

OUT=$("$CJSH_PATH" -c "echo \$(echo \$(echo nested))")
if [ "$OUT" != "nested" ]; then
    fail_test "nested command execution (got '$OUT')"
    exit 1
else
    pass_test "nested command execution"
fi

OUT=$("$CJSH_PATH" -c "which echo")
if [ -z "$OUT" ]; then
    fail_test "PATH resolution for which command"
    exit 1
else
    pass_test "PATH resolution"
fi

echo ""
echo "Process Management Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=$TESTS_SKIPPED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
