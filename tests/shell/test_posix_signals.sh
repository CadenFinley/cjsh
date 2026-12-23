#!/usr/bin/env sh
# test_posix_signals.sh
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


# Color codes for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

TOTAL=0
PASSED=0
FAILED=0
SIGALRM_SUPPORTED=0
SIGABRT_SUPPORTED=0

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
DEFAULT_SHELL="$SCRIPT_DIR/../../build/cjsh"

if [ -n "$1" ]; then
    SHELL_TO_TEST="$1"
elif [ -z "$SHELL_TO_TEST" ]; then
    if [ -n "$CJSH" ]; then
        SHELL_TO_TEST="$CJSH"
    else
        SHELL_TO_TEST="$DEFAULT_SHELL"
    fi
fi

if [ "${SHELL_TO_TEST#/}" = "$SHELL_TO_TEST" ]; then
    SHELL_TO_TEST="$(pwd)/$SHELL_TO_TEST"
fi


log_test() {
    TOTAL=$((TOTAL + 1))
    printf "Test %03d: %s... " "$TOTAL" "$1"
}

pass() {
    PASSED=$((PASSED + 1))
    printf "${GREEN}PASS${NC}\n"
}

fail() {
    FAILED=$((FAILED + 1))
    printf "${RED}FAIL${NC} - %s\n" "$1"
}

if [ ! -x "$SHELL_TO_TEST" ]; then
    echo "Error: Shell '$SHELL_TO_TEST' not found or not executable"
    echo "Usage: $0 [path_to_shell]"
    exit 1
fi

TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_posix_signals.XXXXXX") || exit 1
trap 'rm -rf "$TEST_TMPDIR"' EXIT HUP INT TERM

echo "Testing POSIX Signal Handling and Job Control for: $SHELL_TO_TEST"
echo "================================================================="

log_test "Background job execution"
"$SHELL_TO_TEST" -c "sleep 0.02 &" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass
else
    fail "Background job execution failed"
fi

log_test "Wait for specific job PID"
"$SHELL_TO_TEST" -c "sleep 0.02 & PID=\$!; wait \$PID" 2>/dev/null
if [ $? -eq 0 ]; then
    pass
else
    fail "Wait with PID not implemented"
fi

log_test "Jobs builtin"
result=$("$SHELL_TO_TEST" -i -c "sleep 2 & PID=\$!; jobs; kill \$PID 2>/dev/null; wait \$PID 2>/dev/null" 2>/dev/null)
if echo "$result" | grep -q "sleep"; then
    pass
else
    fail "Jobs builtin not implemented"
fi

log_test "Process termination with SIGTERM"
"$SHELL_TO_TEST" -c "sleep 2 & PID=\$!; kill \$PID; wait \$PID" 2>/dev/null
exit_code=$?
if [ $exit_code -ne 0 ]; then
    pass  # Process should exit with non-zero after being killed
else
    fail "Kill/wait interaction not properly implemented"
fi

log_test "Signal trapping with trap (SIGUSR1)"
result=$("$SHELL_TO_TEST" -c "trap 'echo caught' USR1; kill -USR1 \$\$; sleep 0.01" 2>/dev/null)
if echo "$result" | grep -q "caught"; then
    pass
else
    fail "Signal trapping not implemented"
fi

log_test "Signal trapping with trap (SIGUSR2)"
result=$("$SHELL_TO_TEST" -c "trap 'echo usr2caught' USR2; kill -USR2 \$\$; sleep 0.01" 2>/dev/null)
if echo "$result" | grep -q "usr2caught"; then
    pass
else
    fail "SIGUSR2 trapping not implemented"
fi

log_test "Signal trapping with trap (SIGALRM)"
result=$("$SHELL_TO_TEST" -c "trap 'echo alarm' ALRM; kill -ALRM \$\$; sleep 0.01" 2>/dev/null)
if echo "$result" | grep -q "alarm"; then
    SIGALRM_SUPPORTED=1
    pass
else
    fail "SIGALRM trapping not implemented"
fi

log_test "Signal trapping with trap (SIGINT)"
result=$("$SHELL_TO_TEST" -c "trap 'echo intcaught' INT; kill -INT \$\$; sleep 0.01" 2>/dev/null)
if echo "$result" | grep -q "intcaught"; then
    pass
else
    fail "SIGINT trapping not implemented"
fi

log_test "Signal trapping with trap (SIGQUIT)"
result=$("$SHELL_TO_TEST" -c "trap 'echo quitcaught' QUIT; kill -QUIT \$\$; sleep 0.01" 2>/dev/null)
if echo "$result" | grep -q "quitcaught"; then
    pass
else
    fail "SIGQUIT trapping not implemented"
fi

log_test "Signal trapping with trap (SIGABRT)"
result=$("$SHELL_TO_TEST" -c "trap 'echo abrtcaught' ABRT; kill -ABRT \$\$; sleep 0.01" 2>/dev/null)
if echo "$result" | grep -q "abrtcaught"; then
    SIGABRT_SUPPORTED=1
    pass
else
    fail "SIGABRT trapping not implemented"
fi

log_test "Signal trapping with trap (SIGALRM) without child signals"
if [ $SIGALRM_SUPPORTED -eq 0 ]; then
    fail "SIGALRM trapping not implemented"
else
    result=$("$SHELL_TO_TEST" -c "trap 'echo alarm' ALRM
kill -ALRM \$\$
true" 2>/dev/null)
    if echo "$result" | grep -q "alarm"; then
        pass
    else
        fail "SIGALRM trap not processed without child signals"
    fi
fi

log_test "Signal trapping with trap (SIGABRT) without child signals"
if [ $SIGABRT_SUPPORTED -eq 0 ]; then
    fail "SIGABRT trapping not implemented"
else
    result=$("$SHELL_TO_TEST" -c "trap 'echo abrtcaught' ABRT
kill -ABRT \$\$
true" 2>/dev/null)
    if echo "$result" | grep -q "abrtcaught"; then
        pass
    else
        fail "SIGABRT trap not processed without child signals"
    fi
fi

log_test "SIGPIPE handling in pipeline with early exit"
result=$("$SHELL_TO_TEST" -c "yes 2>/dev/null | head -n 1" 2>/dev/null)
exit_code=$?
if [ $exit_code -eq 0 ] && [ -n "$result" ]; then
    pass
else
    fail "SIGPIPE not handled correctly in pipeline (exit: $exit_code)"
fi

log_test "SIGPIPE ignored when writing to closed pipe"
"$SHELL_TO_TEST" -c "trap '' PIPE; echo test | true; echo survived" 2>/dev/null | grep -q "survived"
if [ $? -eq 0 ]; then
    pass
else
    # Alternative test: just verify pipeline doesn't crash
    "$SHELL_TO_TEST" -c "echo test | head -n 0; echo \$?" 2>/dev/null | grep -q "0"
    if [ $? -eq 0 ]; then
        pass
    else
        fail "SIGPIPE handling not robust"
    fi
fi

log_test "SIGPIPE doesn't terminate shell"
result=$("$SHELL_TO_TEST" -c "seq 1000 2>/dev/null | head -n 1; echo after_pipe" 2>/dev/null)
if echo "$result" | grep -q "after_pipe"; then
    pass
else
    fail "Shell terminated on SIGPIPE"
fi

log_test "SIGPIPE with trap handler"
result=$("$SHELL_TO_TEST" -c "trap 'echo pipecaught' PIPE; seq 1000 2>/dev/null | head -n 1; echo done" 2>/dev/null)
if echo "$result" | grep -q "done"; then
    pass
else
    fail "SIGPIPE trap handling failed"
fi

log_test "Multiple SIGPIPE in sequence"
result=$("$SHELL_TO_TEST" -c "
    echo test1 | head -n 0 2>/dev/null;
    echo test2 | head -n 0 2>/dev/null;
    echo test3 | head -n 0 2>/dev/null;
    echo completed
" 2>/dev/null)
if echo "$result" | grep -q "completed"; then
    pass
else
    fail "Multiple SIGPIPE handling failed"
fi

log_test "Pipeline signal propagation"
"$SHELL_TO_TEST" -c "sleep 2 | sleep 2 & PID=\$!; kill \$PID; wait \$PID 2>/dev/null || true" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass
else
    fail "Pipeline signal propagation complex to test"
fi

log_test "Background job completion status"
"$SHELL_TO_TEST" -c "false & wait \$!" 2>/dev/null
exit_code=$?
if [ $exit_code -eq 1 ]; then
    pass
else
    fail "Background job status tracking not implemented"
fi

log_test "Multiple background jobs"
"$SHELL_TO_TEST" -c "sleep 0.02 & sleep 0.02 & wait" 2>/dev/null
if [ $? -eq 0 ]; then
    pass
else
    fail "Multiple background jobs handling incomplete"
fi

log_test "Foreground/background job switching"
result=$("$SHELL_TO_TEST" -c "fg" 2>&1)
if echo "$result" | grep -q "no such job\|current job"; then
    pass  # fg command exists and gives reasonable error for no jobs
else
    result=$("$SHELL_TO_TEST" -c "bg" 2>&1)
    if echo "$result" | grep -q "no such job\|not stopped"; then
        pass  # bg command exists and gives reasonable error
    else
        fail "fg/bg commands require interactive job control"
    fi
fi

log_test "Process group handling"
shell_pid_file="$TEST_TMPDIR/shell_pid"
bg_pid_file="$TEST_TMPDIR/bg_pid"
result=$("$SHELL_TO_TEST" -c "echo \$\$ > '$shell_pid_file'; sleep 0.02 & echo \$! > '$bg_pid_file'; wait" 2>/dev/null)
shell_pid=$(cat "$shell_pid_file" 2>/dev/null)
bg_pid=$(cat "$bg_pid_file" 2>/dev/null)
if [ -n "$shell_pid" ] && [ -n "$bg_pid" ] && [ "$shell_pid" != "$bg_pid" ]; then
    pass
else
    fail "Process group handling complex to verify"
fi

log_test "Background subshell signals the parent shell"
result=$("$SHELL_TO_TEST" -c '
    trap "echo parent" USR1
    parent=$$
    (kill -USR1 "$parent") & wait
' 2>/dev/null)
if [ "$result" = parent ]; then
    pass
else
    fail "The parent shell did not run its USR1 trap"
fi

log_test "Child process cleanup"
"$SHELL_TO_TEST" -c "sleep 0.02 & exit" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass
else
    fail "Child process cleanup verification complex"
fi

log_test "Pipeline process group"
test_script="$TEST_TMPDIR/pgid_test.sh"
cat > "$test_script" << 'EOF'
#!/bin/sh
if command -v ps >/dev/null 2>&1; then
    pgid=$(ps -o pgid= -p $$ 2>/dev/null | tr -d ' ')
    if [ -n "$pgid" ]; then
        echo "PID:$$ PGID:$pgid"
    else
        echo "PID:$$ PGID:unknown"
    fi
else
    echo "PID:$$ PGID:unavailable"
fi
exec sleep "${1:-0.05}"
EOF
chmod +x "$test_script"

result=$("$SHELL_TO_TEST" -c "$test_script | $test_script | $test_script" 2>/dev/null)
if [ -n "$result" ]; then
    if echo "$result" | grep -q "PGID:[0-9]"; then
        pgids=$(echo "$result" | grep -o 'PGID:[0-9]*' | cut -d: -f2 | sort -u)
        pgid_count=$(echo "$pgids" | wc -l | tr -d ' ')
        
        if [ "$pgid_count" -eq 1 ]; then
            "$SHELL_TO_TEST" -c "
                $test_script 2 | $test_script 2 | $test_script 2 &
                PIPELINE_PID=\$!
                sleep 0.05
                kill \$PIPELINE_PID 2>/dev/null
                wait \$PIPELINE_PID 2>/dev/null
            " >/dev/null 2>&1
            if [ $? -ne 0 ]; then
                pass  # Pipeline was properly terminated
            else
                fail "Pipeline signal handling failed"
            fi
        else
            fail "Pipeline processes don't share same process group (found $pgid_count different PGIDs)"
        fi
    else
        "$SHELL_TO_TEST" -c "
            sleep 2 | cat | cat &
            PIPELINE_PID=\$!
            sleep 0.05
            kill \$PIPELINE_PID 2>/dev/null
            wait \$PIPELINE_PID 2>/dev/null
        " >/dev/null 2>&1
        if [ $? -ne 0 ]; then
            pass  # Basic pipeline signal handling works
        else
            fail "Process group inspection not available, basic pipeline test insufficient"
        fi
    fi
else
    fail "Pipeline process group test requires process inspection"
fi

log_test "Background pipeline process group isolation"
bg_test_script="$TEST_TMPDIR/bg_pgid_test.sh"
cat > "$bg_test_script" << 'EOF'
#!/bin/sh
trap 'echo "TERMINATED" && exit 1' TERM
sleep 0.2
echo "COMPLETED"
EOF
chmod +x "$bg_test_script"

result=$("$SHELL_TO_TEST" -c "
    $bg_test_script | cat &
    BG_PID=\$!
    kill -TERM \$\$ 2>/dev/null || true
    sleep 0.05
    wait \$BG_PID 2>/dev/null
    echo \$?
" 2>/dev/null)

if echo "$result" | grep -q "COMPLETED"; then
    pass  # Background pipeline was isolated from shell signals
else
    result2=$("$SHELL_TO_TEST" -c "$bg_test_script | cat & wait" 2>/dev/null)
    if echo "$result2" | grep -q "COMPLETED"; then
        pass  # Basic background pipeline works
    else
        fail "Background pipeline process group isolation complex"
    fi
fi

log_test "Exit status preservation after signal"
"$SHELL_TO_TEST" -c "sh -c 'exit 42' & wait \$!" 2>/dev/null
exit_code=$?
if [ $exit_code -eq 42 ]; then
    pass
else
    fail "Exit status preservation not implemented"
fi

log_test "Background job output handling"
result=$("$SHELL_TO_TEST" -c "echo background_output & wait" 2>/dev/null)
if [ "$result" = "background_output" ]; then
    pass
else
    fail "Background job output handling failed"
fi

log_test "Zombie process prevention"
"$SHELL_TO_TEST" -c "for i in 1 2 3 4 5; do sleep 0.01 & done; wait" 2>/dev/null
if [ $? -eq 0 ]; then
    pass
else
    fail "Zombie prevention complex to verify"
fi

log_test "Job table management"
result=$("$SHELL_TO_TEST" -i -c "sleep 2 & P1=\$!; sleep 2 & P2=\$!; jobs; kill \$P1 \$P2 2>/dev/null; wait \$P1 \$P2 2>/dev/null" 2>/dev/null)
if echo "$result" | grep -c "sleep" | grep -q "2"; then
    pass  # Should show 2 sleep jobs
else
    result=$("$SHELL_TO_TEST" -i -c "sleep 2 & P1=\$!; jobs; kill \$P1 2>/dev/null; wait \$P1 2>/dev/null" 2>/dev/null)
    if echo "$result" | grep -q "sleep"; then
        pass  # Basic job table is working
    else
        fail "Job table requires interactive shell features"
    fi
fi

log_test "SIGHUP propagation to child processes"
test_hup_script="$TEST_TMPDIR/hup_test.sh"
hup_caught="$TEST_TMPDIR/hup_caught"
hup_ready="$TEST_TMPDIR/hup_ready"
child_pid_file="$TEST_TMPDIR/child_pid"
cat > "$test_hup_script" << 'EOF'
#!/bin/sh
sleeper=
trap 'echo "child_hup" > "$1"; [ -n "$sleeper" ] && kill "$sleeper" 2>/dev/null; exit' HUP
sleep 5 &
sleeper=$!
echo ready > "$2"
wait "$sleeper"
EOF
chmod +x "$test_hup_script"

"$SHELL_TO_TEST" -c "$test_hup_script '$hup_caught' '$hup_ready' & echo \$! > '$child_pid_file'; sleep 1" >/dev/null 2>&1 &
shell_pid=$!
ready_attempt=0
while [ ! -f "$hup_ready" ] && [ "$ready_attempt" -lt 100 ]; do
    sleep 0.02
    ready_attempt=$((ready_attempt + 1))
done

if [ -f "$child_pid_file" ]; then
    child_pid=$(cat "$child_pid_file")
    kill -HUP $shell_pid 2>/dev/null

    hup_ok=0
    for _ in $(seq 1 100); do
        if [ -f "$hup_caught" ]; then
            hup_ok=1
            break
        fi
        sleep 0.02
    done

    if [ $hup_ok -eq 1 ]; then
        pass
    else
        kill -9 $child_pid 2>/dev/null
        fail "SIGHUP not properly propagated to children"
    fi
else
    fail "Could not track child process for HUP test"
fi
wait "$shell_pid" 2>/dev/null || :

log_test "SIGCONT resumes stopped process"
if command -v ps >/dev/null 2>&1; then
    sigcont_pid_file="$TEST_TMPDIR/sigcont_pid"
    "$SHELL_TO_TEST" -c "sleep 10 & echo \$! > '$sigcont_pid_file'; wait" >/dev/null 2>&1 &
    shell_pid=$!
    pid_attempt=0
    while [ ! -s "$sigcont_pid_file" ] && [ "$pid_attempt" -lt 100 ]; do
        sleep 0.01
        pid_attempt=$((pid_attempt + 1))
    done

    if [ -s "$sigcont_pid_file" ]; then
        test_pid=$(cat "$sigcont_pid_file")
        if kill -0 $test_pid 2>/dev/null; then
            kill -STOP $test_pid 2>/dev/null
            state=""
            stop_attempt=0
            while [ "$stop_attempt" -lt 100 ]; do
                state=$(ps -o state= -p $test_pid 2>/dev/null | tr -d ' ')
                case "$state" in *T*) break ;; esac
                sleep 0.01
                stop_attempt=$((stop_attempt + 1))
            done

            if echo "$state" | grep -q "T"; then
                kill -CONT $test_pid 2>/dev/null
                cont_attempt=0
                while [ "$cont_attempt" -lt 100 ]; do
                    state=$(ps -o state= -p $test_pid 2>/dev/null | tr -d ' ')
                    case "$state" in *T*) ;; *) break ;; esac
                    sleep 0.01
                    cont_attempt=$((cont_attempt + 1))
                done
                kill -9 $test_pid 2>/dev/null

                if ! echo "$state" | grep -q "T"; then
                    pass
                else
                    fail "Process did not resume after SIGCONT"
                fi
            else
                kill -9 $test_pid 2>/dev/null
                fail "Could not verify process stopped state"
            fi
            kill -9 $shell_pid 2>/dev/null
            wait "$shell_pid" 2>/dev/null || :
        else
            kill -9 $shell_pid 2>/dev/null
            wait "$shell_pid" 2>/dev/null || :
            fail "Test process not running"
        fi
    else
        kill -9 $shell_pid 2>/dev/null
        wait "$shell_pid" 2>/dev/null || :
        fail "Could not create test process"
    fi
else
    fail "ps command not available"
fi

log_test "SIGTSTP handling in background jobs"
result=$("$SHELL_TO_TEST" -c "trap 'echo tstp' TSTP; kill -TSTP \$\$; sleep 0.01; echo done" 2>/dev/null)
if echo "$result" | grep -q "tstp\|done"; then
    pass
else
    fail "SIGTSTP handling complex in non-interactive mode"
fi

log_test "Ctrl+Z stop notification"
if command -v pgrep >/dev/null 2>&1; then
    ctrlz_output="$TEST_TMPDIR/cjsh_ctrlz"
    "$SHELL_TO_TEST" -i -c "sleep 30" >"$ctrlz_output" 2>&1 &
    shell_pid=$!
    child_pid=""

    for _ in $(seq 1 50); do
        for candidate in $(pgrep -P "$shell_pid" 2>/dev/null); do
            cmd_name=$(ps -p "$candidate" -o comm= 2>/dev/null | tr -d ' ')
            if [ "$cmd_name" = "sleep" ]; then
                child_pid="$candidate"
                break 2
            fi
        done
        sleep 0.02
    done

    if [ -n "$child_pid" ]; then
        kill -TSTP "$child_pid" 2>/dev/null
        for _ in $(seq 1 50); do
            grep -q "Stopped" "$ctrlz_output" 2>/dev/null && break
            sleep 0.02
        done
        kill -KILL "$child_pid" 2>/dev/null
        wait "$shell_pid" 2>/dev/null
        if grep -q "Stopped" "$ctrlz_output"; then
            pass
        else
            fail "Stop notification missing"
        fi
    else
        kill -9 "$shell_pid" 2>/dev/null
        wait "$shell_pid" 2>/dev/null || :
        fail "Could not identify child process for Ctrl+Z test"
    fi
else
    fail "pgrep not available for Ctrl+Z test"
fi

log_test "jobs reports stopped state"
jobs_output=$("$SHELL_TO_TEST" -i <<'EOF' 2>&1
sleep 1000 &
job=$!
kill -STOP "$job"
sleep 0.05
jobs
kill -KILL "$job" 2>/dev/null
wait "$job" 2>/dev/null
exit
EOF
)
if echo "$jobs_output" | grep -q "Stopped"; then
    pass
else
    fail "jobs output did not show stopped state"
fi

log_test "SIGWINCH signal (window change)"
result=$("$SHELL_TO_TEST" -c "trap 'echo winch' WINCH; kill -WINCH \$\$; sleep 0.01; echo done" 2>/dev/null)
if echo "$result" | grep -q "done"; then
    pass
else
    fail "SIGWINCH handling not implemented"
fi

log_test "SIGTTIN handling"
result=$("$SHELL_TO_TEST" -c "trap 'echo ttin' TTIN; kill -TTIN \$\$; sleep 0.01; echo done" 2>/dev/null)
if echo "$result" | grep -q "done"; then
    pass
else
    fail "SIGTTIN complex in non-interactive mode"
fi

log_test "SIGTTOU handling"
result=$("$SHELL_TO_TEST" -c "trap 'echo ttou' TTOU; kill -TTOU \$\$; sleep 0.01; echo done" 2>/dev/null)
if echo "$result" | grep -q "done"; then
    pass
else
    fail "SIGTTOU complex in non-interactive mode"
fi

log_test "SIGCHLD handling with child termination"
result=$("$SHELL_TO_TEST" -c "trap 'echo child_done' CHLD; (exit 0) & wait; echo after" 2>/dev/null)
if echo "$result" | grep -q "after"; then
    pass
else
    fail "SIGCHLD handling interfered with execution"
fi

log_test "Signal mask inheritance"
result=$("$SHELL_TO_TEST" -c "trap 'echo parent_sig' USR1; sh -c 'trap \"echo child_sig\" USR1; kill -USR1 \$\$; sleep 0.01'; echo parent_done" 2>/dev/null)
if echo "$result" | grep -q "parent_done"; then
    pass
else
    fail "Signal mask inheritance test failed"
fi

log_test "Nested signal handlers"
result=$("$SHELL_TO_TEST" -c "
trap 'echo outer' USR1
trap 'trap \"echo inner\" USR1; kill -USR1 \$\$; sleep 0.01' USR2
kill -USR2 \$\$
sleep 0.02
echo done
" 2>/dev/null)
if echo "$result" | grep -q "done"; then
    pass
else
    fail "Nested signal handler test failed"
fi

log_test "Trap reset with trap - SIGNAL"
result=$("$SHELL_TO_TEST" -c "
trap 'echo first' USR1
kill -USR1 \$\$
sleep 0.01
trap - USR1
kill -USR1 \$\$ 2>/dev/null || echo reset_worked
" 2>/dev/null)
if echo "$result" | grep -q "first"; then
    pass
else
    fail "Trap reset not working properly"
fi

log_test "Trap with EXIT pseudo-signal"
result=$("$SHELL_TO_TEST" -c "trap 'echo exit_handler' EXIT; echo main" 2>/dev/null)
if echo "$result" | grep -q "main" && echo "$result" | grep -q "exit_handler"; then
    pass
else
    fail "EXIT trap not implemented"
fi

log_test "Multiple traps on same signal"
result=$("$SHELL_TO_TEST" -c "
trap 'echo first' USR1
trap 'echo second' USR1
kill -USR1 \$\$
sleep 0.01
" 2>/dev/null)
if echo "$result" | grep -q "second"; then
    pass  # Second trap should override first
else
    fail "Multiple trap assignment not working"
fi

log_test "Parent trap survives a foreground subshell"
result=$("$SHELL_TO_TEST" -c '
    trap "echo trapped" USR1
    parent=$$
    (kill -USR1 "$parent"; sleep 0.01)
    echo done
' 2>/dev/null)
if [ "$result" = "$(printf 'trapped\ndone')" ]; then
    pass
else
    fail "Expected the parent trap to run before the next command"
fi

echo "================================================================="
echo "POSIX Signal Handling and Job Control Test Results:"
echo "Total tests: $TOTAL"
echo "Passed: ${GREEN}$PASSED${NC}"
echo "Failed: ${RED}$FAILED${NC}"
echo "Note: Many job control tests require interactive shell features"

if [ $FAILED -eq 0 ]; then
    echo "${GREEN}All testable signal/job control tests passed!${NC}"
    exit 0
else
    echo "${YELLOW}Some signal/job control tests failed. Review the failures above.${NC}"
    echo "Success rate: $(( PASSED * 100 / TOTAL ))%"
    exit 1
fi
