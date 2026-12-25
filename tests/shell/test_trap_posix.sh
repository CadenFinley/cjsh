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

for dialect in "" "--posix" "--dialect bash"; do
    label=${dialect:-native}
    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c 'trap "echo trapped \$?" USR1; sh -c "kill -s USR1 $$; sleep 0.3; echo child; exit 3"; echo "after $?"' 2>&1)
    if [ "$OUT" = "child
trapped 3
after 3" ]; then
        pass_test "a trap action waits for the foreground command ($label)"
    else
        fail_test "a trap action waits for the foreground command ($label, got '$OUT')"
    fi

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c 'trap "echo trapped \$?" USR1; sh -c "kill -s USR1 $$; exit 2" | cat; x=$(kill -s USR1 $$; exit 4); echo "after $?"' 2>&1)
    if [ "$OUT" = "trapped 0
trapped 4
after 4" ]; then
        pass_test "a trap action sees the status of the complete command ($label)"
    else
        fail_test "a trap action sees the status of the complete command ($label, got '$OUT')"
    fi

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c 'trap "test \$? -gt 128 && echo above" USR1; (sleep 0.3; kill -s USR1 $$) & wait; test $? -gt 128 && echo after' 2>&1)
    if [ "$OUT" = "above
after" ]; then
        pass_test "wait returns before the trap action ($label)"
    else
        fail_test "wait returns before the trap action ($label, got '$OUT')"
    fi

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c 'trap "(exit 1); return" USR1; f() { (kill -s USR1 $$; exit 2); echo not-reached; }; f; echo "status $?"' 2>&1)
    if [ "$OUT" = "status 2" ]; then
        pass_test "return in a trap action uses the status from before the action ($label)"
    else
        fail_test "return in a trap action uses the status from before the action ($label, got '$OUT')"
    fi

    # The trap of another signal runs inside a trap action, as in dash, Bash, ksh, and zsh.
    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        trap "(exit 7); kill -USR2 \$\$; echo \"outer \$?\"" USR1
        trap "echo \"inner \$?\"; false" USR2
        kill -USR1 $$; echo "after $?"
        trap "sh -c \"kill -USR2 \$\$\"; echo external" USR1
        kill -USR1 $$
        trap "kill -USR2 \$\$; echo not-reached" USR1; trap "exit 4" USR2; trap "echo \"exit \$?\"" EXIT
        kill -USR1 $$; echo not-reached' 2>&1)
    if [ "$OUT" = "inner 0
outer 0
after 0
inner 0
external
exit 4" ]; then
        pass_test "the trap of another signal runs inside a trap action ($label)"
    else
        fail_test "the trap of another signal runs inside a trap action ($label, got '$OUT')"
    fi

    # A signal that arrives in its own action starts that action again, as in dash and Bash.
    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        n=0
        trap "n=\$((n+1)); if [ \$n -lt 4 ]; then kill -USR1 \$\$; fi; echo \"leave \$n\"" USR1
        kill -USR1 $$; echo "after $n"
        trap "kill -WINCH \$\$; echo winch" WINCH; kill -WINCH $$; echo end' 2>&1)
    if [ "$OUT" = "leave 4
leave 4
leave 4
leave 4
after 4
winch
end" ]; then
        pass_test "a signal starts its own action again, but not WINCH ($label)"
    else
        fail_test "a signal starts its own action again, but not WINCH ($label, got '$OUT')"
    fi

    # dash and Bash crash here. cjsh stops the script with an error.
    status=0
    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        trap "echo exit-trap" EXIT
        trap "kill -USR1 \$\$; echo not-reached" USR1; kill -USR1 $$; echo not-reached' 2>&1) ||
        status=$?
    if [ "$status" -eq 1 ] && [ "$OUT" = "cjsh: runtime error: trap: maximum nesting depth exceeded
exit-trap" ]; then
        pass_test "trap actions that nest without end stop the script ($label)"
    else
        fail_test "trap actions that nest without end stop the script ($label, got $status '$OUT')"
    fi

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        for name in HUP INT QUIT ALRM TERM; do trap "echo $name" $name; done
        (kill -TERM $$; kill -ALRM $$; kill -QUIT $$; kill -INT $$; kill -HUP $$); echo done' 2>&1)
    if [ "$OUT" = "HUP
INT
QUIT
ALRM
TERM
done" ]; then
        pass_test "pending trap actions run in signal number order ($label)"
    else
        fail_test "pending trap actions run in signal number order ($label, got '$OUT')"
    fi

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        trap "echo \"chld \$?\"" CHLD; (exit 5); echo "s=$?"
        n=0; trap "n=\$((n+1))" CHLD; (exit 0); (exit 0); x=$( (exit 0) ); trap - CHLD; (exit 0)
        echo "n=$n"
        trap "echo chld; (exit 9)" CHLD; (exit 4); echo "s=$?"
        trap "echo chld; kill -USR1 \$\$" CHLD; trap "echo usr1" USR1; (exit 0); echo done
        trap "echo chld; exit 6" CHLD; (exit 0); echo not-reached' 2>&1) && status=0 || status=$?
    if [ "$status" -eq 6 ] && [ "$OUT" = "chld 5
s=5
n=3
chld
s=4
chld
usr1
done
chld" ]; then
        pass_test "the CHLD action runs after a child process ends ($label)"
    else
        fail_test "the CHLD action runs after a child process ends ($label, got $status '$OUT')"
    fi

    # The shell keeps its SIGCHLD handler, so it can still wait for child processes.
    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        trap "" CHLD; (exit 3); echo "s=$?"; (exit 4) & wait $!; echo "w=$?"
        x=$(/bin/echo text); echo "$x"; /bin/echo a | /bin/cat
        trap - CHLD; (exit 2); echo "s=$?"; (exit 7) & wait $!; echo "w=$?"' 2>&1)
    if [ "$OUT" = "s=3
w=4
text
a
s=2
w=7" ]; then
        pass_test "an ignored CHLD does not stop the wait for child processes ($label)"
    else
        fail_test "an ignored CHLD does not stop the wait for child processes ($label, got '$OUT')"
    fi

    # As in dash, POSIX mode stops wait when it must wait longer. As in Bash, the other
    # dialects run the action and continue.
    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $dialect -c '
        stopped=$((128 + $(kill -l CHLD)))
        trap "echo chld" CHLD
        (exit 3) & wait $!; echo "w=$?"
        sleep 0.2 >/dev/null 2>&1 & sleep 0.7 >/dev/null 2>&1 & wait
        [ "$?" -eq "$stopped" ] && echo stopped || echo complete' 2>&1)
    if [ "$dialect" = "--posix" ]; then
        expected="chld
w=3
chld
stopped"
    else
        expected="chld
w=3
chld
chld
complete"
    fi
    if [ "$OUT" = "$expected" ]; then
        pass_test "wait and the CHLD action ($label)"
    else
        fail_test "wait and the CHLD action ($label, got '$OUT')"
    fi
done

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
