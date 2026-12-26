#!/usr/bin/env bash
# test_job_control.sh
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

status=0

log() {
    echo "$1"
}

cleanup_pid() {
    local pid="$1"
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null || true
    fi
}

wait_for_pid_file() {
    local pid_file="$1"
    local retries=0
    local pid=""

    while [ $retries -lt 60 ]; do
        if [ -s "$pid_file" ]; then
            pid="$(cat "$pid_file" 2>/dev/null)"
            if [ -n "$pid" ]; then
                echo "$pid"
                return 0
            fi
        fi
        sleep 0.05
        retries=$((retries + 1))
    done

    return 1
}

wait_for_process_exit() {
    local pid="$1"
    local retries=0

    while kill -0 "$pid" 2>/dev/null; do
        if [ $retries -ge 200 ]; then
            return 1
        fi
        sleep 0.05
        retries=$((retries + 1))
    done

    return 0
}

test_background_persists() {
    log "Test: background job survives without huponexit"
    local pid_file
    pid_file="$(mktemp /tmp/cjsh_job_pid.XXXXXX)"

    "$CJSH_PATH" -c "sleep 5 & echo \$! > $pid_file; sleep 0.2" >/dev/null 2>&1

    local pid
    pid="$(cat "$pid_file" 2>/dev/null)"
    rm -f "$pid_file"

    if [ -z "$pid" ]; then
        echo "FAIL: no PID recorded"
        return 1
    fi

    if kill -0 "$pid" 2>/dev/null; then
        cleanup_pid "$pid"
        echo "PASS"
        return 0
    else
        echo "FAIL: background PID $pid not running"
        return 1
    fi
}

test_huponexit_kills_jobs() {
    log "Test: shopt -s huponexit terminates jobs on exit"
    local pid_file
    pid_file="$(mktemp /tmp/cjsh_job_pid.XXXXXX)"

    "$CJSH_PATH" -c "shopt -s huponexit; sleep 5 & echo \$! > $pid_file; sleep 0.2" >/dev/null 2>&1

    local pid
    pid="$(cat "$pid_file" 2>/dev/null)"
    rm -f "$pid_file"

    if [ -z "$pid" ]; then
        echo "FAIL: no PID recorded"
        return 1
    fi

    if kill -0 "$pid" 2>/dev/null; then
        cleanup_pid "$pid"
        echo "FAIL: PID $pid should have been terminated"
        return 1
    fi

    echo "PASS"
    return 0
}

test_disown_removes_job() {
    log "Test: disown detaches current job"
    local pid_file log_file
    pid_file="$(mktemp /tmp/cjsh_job_pid.XXXXXX)"
    log_file="$(mktemp /tmp/cjsh_jobs.XXXXXX)"

    "$CJSH_PATH" -c "sleep 5 & echo \$! > $pid_file; sleep 0.2; disown; jobs" >"$log_file" 2>&1

    local pid
    pid="$(cat "$pid_file" 2>/dev/null)"
    rm -f "$pid_file"

    if [ -z "$pid" ]; then
        rm -f "$log_file"
        echo "FAIL: no PID recorded"
        return 1
    fi

    local result=0
    local remaining
    remaining=$(grep -v '^\[' "$log_file" | sed '/^[[:space:]]*$/d')

    if [ -n "$remaining" ]; then
        echo "FAIL: expected no jobs after disown, got: $remaining"
        result=1
    elif ! kill -0 "$pid" 2>/dev/null; then
        echo "FAIL: disowned PID $pid was not running"
        result=1
    else
        echo "PASS"
    fi

    rm -f "$log_file"
    cleanup_pid "$pid"
    return $result
}

test_disown_pid_and_hup_mark() {
    log "Test: disown accepts PID and -h protects from huponexit"
    local pid_file log_file
    pid_file="$(mktemp /tmp/cjsh_disown_pid.XXXXXX)"
    log_file="$(mktemp /tmp/cjsh_disown_jobs.XXXXXX)"

    "$CJSH_PATH" -c "shopt -s huponexit; sleep 5 & p=\$!; echo \$p > $pid_file; disown -h \$p; jobs -l" >"$log_file" 2>&1

    local pid
    pid="$(cat "$pid_file" 2>/dev/null)"
    local result=0
    if [ -z "$pid" ]; then
        echo "FAIL: no PID recorded"
        result=1
    elif ! grep -q "Running" "$log_file"; then
        echo "FAIL: disown -h removed the job from jobs output"
        result=1
    elif ! kill -0 "$pid" 2>/dev/null; then
        echo "FAIL: disown -h job did not survive huponexit"
        result=1
    else
        echo "PASS"
    fi

    cleanup_pid "$pid"
    rm -f "$pid_file" "$log_file"
    return $result
}

test_wait_next_and_pipeline_lifetime() {
    log "Test: wait -n and pipeline lifetime/status tracking"
    local output gate_dir
    gate_dir=$(mktemp -d) || return 1
    # Keep the first stage alive until jobs has inspected the pipeline, even
    # when sanitizer overhead or a busy runner delays the parent shell.
    output=$(CJSH_TEST_PIPELINE_GATE="$gate_dir/release" "$CJSH_PATH" -c '
        sh -c '\''while [ ! -e "$CJSH_TEST_PIPELINE_GATE" ]; do sleep 0.01; done'\'' | sh -c '\''exit 7'\'' & p=$!
        sleep 0.05; jobs -r; touch "$CJSH_TEST_PIPELINE_GATE"
        wait $p; pipeline=$?
        sleep 0.01 & wait -n -p winner
        printf "%s|%s|%s" "$pipeline" "$?" "$winner"
    ' 2>/dev/null)
    rm -f "$gate_dir/release"
    rmdir "$gate_dir"

    if echo "$output" | grep -q "Running" && echo "$output" | grep -Eq '7\|0\|[0-9]+'; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected running pipeline, status 7, and wait -n PID; got: $output"
    return 1
}

test_jobs_options_and_jobspecs() {
    log "Test: jobs option filters and relative/substring job specs"
    local output ids first second
    output=$("$CJSH_PATH" -c "set -m; \
        sh -c 'exec sleep 2' alpha-jobs-token & first=\$!; \
        sh -c 'exec sleep 2' beta-jobs-token & second=\$!; \
        kill -STOP \$second; sleep 0.1; \
        printf 'ids=%s,%s\\n' \"\$first\" \"\$second\"; \
        printf 'plus='; jobs -p %+; \
        printf 'minus='; jobs -p %-; \
        printf 'substring='; jobs -p %?alpha-jobs-token; \
        printf 'long='; jobs -l %?beta-jobs-token; \
        printf 'running='; jobs -r %?alpha-jobs-token; \
        printf 'stopped='; jobs -s %?beta-jobs-token; \
        kill \$first; kill -CONT \$second; kill \$second; \
        wait \$first \$second 2>/dev/null || true" 2>&1)

    ids=$(printf '%s\n' "$output" | sed -n 's/^ids=//p' | tail -n 1)
    first=${ids%,*}
    second=${ids#*,}

    if [ -z "$ids" ] || [ "$first" = "$ids" ] || [ "$second" = "$ids" ]; then
        echo "FAIL: could not recover job PIDs: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -q "^plus=$second$"; then
        echo "FAIL: jobs -p %+ did not select the current job: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -q "^minus=$first$"; then
        echo "FAIL: jobs -p %- did not select the previous job: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -q "^substring=$first$"; then
        echo "FAIL: jobs did not resolve %?substring: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -Eq "^long=\\[2\\][+-]?[[:space:]]+$second[[:space:]]+Stopped.*beta-jobs-token"; then
        echo "FAIL: jobs -l did not show the stopped job and process group: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -Eq '^running=\[1\][+-]?[[:space:]]+Running.*alpha-jobs-token'; then
        echo "FAIL: jobs -r did not select the running job: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -Eq '^stopped=\[2\][+-]?[[:space:]]+Stopped.*beta-jobs-token'; then
        echo "FAIL: jobs -s did not select the stopped job: $output"
        return 1
    fi

    echo "PASS"
    return 0
}

test_disown_all_and_running_filters() {
    log "Test: disown -r removes running jobs and disown -a removes the rest"
    local output ids running stopped
    output=$("$CJSH_PATH" -c "set -m; \
        sh -c 'exec sleep 2' running-disown-token & running=\$!; \
        sh -c 'exec sleep 2' stopped-disown-token & stopped=\$!; \
        kill -STOP \$stopped; sleep 0.1; \
        printf 'ids=%s,%s\\n' \"\$running\" \"\$stopped\"; \
        disown -r; printf 'after-r='; jobs -p; \
        disown -a; printf 'after-a='; jobs -p; printf 'done\\n'; \
        kill \$running; kill -CONT \$stopped; kill \$stopped; \
        wait \$running \$stopped 2>/dev/null || true" 2>&1)

    ids=$(printf '%s\n' "$output" | sed -n 's/^ids=//p' | tail -n 1)
    running=${ids%,*}
    stopped=${ids#*,}

    if [ -z "$ids" ] || [ "$running" = "$ids" ] || [ "$stopped" = "$ids" ]; then
        echo "FAIL: could not recover disowned job PIDs: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -q "^after-r=$stopped$"; then
        echo "FAIL: disown -r did not leave only the stopped job: $output"
        return 1
    fi
    if ! printf '%s\n' "$output" | grep -q '^after-a=done$'; then
        echo "FAIL: disown -a did not remove all remaining jobs: $output"
        return 1
    fi

    echo "PASS"
    return 0
}

test_wait_multi_job_and_jobspec_matrix() {
    log "Test: multi-job wait -n, operand-less wait, and substring job specs"
    local output tmp_dir shell_status
    tmp_dir=$(mktemp -d /tmp/cjsh_wait_matrix.XXXXXX) || return 1
    if ! mkfifo "$tmp_dir/release"; then
        rmdir "$tmp_dir"
        echo "FAIL: could not create wait matrix release FIFO"
        return 1
    fi

    # Keep the first operand running until wait -n selects the second, regardless
    # of how long CI takes to launch either child or reach the wait command.
    output=$("$CJSH_PATH" -c "set -m; \
        sh -c 'read release < \"\$1\"; exit 8' slow-wait-token '$tmp_dir/release' & slow=\$!; \
        sh -c 'exit 3' fast-wait-token & fast=\$!; \
        wait -n -p winner \$slow \$fast; first=\$?; \
        printf 'release\\n' > '$tmp_dir/release'; \
        wait \$slow; slow_status=\$?; \
        sh -c 'exit 7' failed-wait-token & wait; all_status=\$?; \
        sh -c 'exit 6' substring-wait-token & spec=\$!; \
        wait %?substring-wait-token; spec_status=\$?; \
        printf 'wait-results=%s,%s,%s,%s,%s,%s\\n' \
            \"\$first\" \"\$winner\" \"\$fast\" \"\$slow_status\" \
            \"\$all_status\" \"\$spec_status\"" 2>&1)
    shell_status=$?
    rm -f "$tmp_dir/release"
    rmdir "$tmp_dir"

    if [ "$shell_status" -eq 0 ] && \
        printf '%s\n' "$output" | grep -Eq '^wait-results=3,([0-9]+),\1,8,0,6$'; then
        echo "PASS"
        return 0
    fi

    # The suite runner only retains lines containing FAIL; preserve the statuses
    # and any shell diagnostics on that same line.
    echo "FAIL: wait matrix returned unexpected statuses or selected PID (shell status $shell_status): $(printf '%s\n' "$output" | tr '\n' ' ')"
    return 1
}

jobs_reports_when_empty() {
    log "Test: jobs prints nothing when no jobs exist (POSIX, bash, and dash)"
    local output
    output=$("$CJSH_PATH" -c "jobs; echo rc=\$?" 2>&1)

    if [ "$output" = "rc=0" ]; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected no output and status 0, got: $output"
    return 1
}

jobs_p_option_stays_silent_when_empty() {
    log "Test: jobs -p stays silent when empty"
    local output
    output=$("$CJSH_PATH" -c "jobs -p" 2>&1)

    if [ -n "$output" ]; then
        echo "FAIL: jobs -p should produce no output when empty, got: $output"
        return 1
    fi

    echo "PASS"
    return 0
}

# POSIX: jobs prints the command that the user gave. Bash, yash, and zsh print the words
# before expansion, with the quotes and the redirections.
jobs_shows_the_command_as_given() {
    log "Test: jobs prints a simple command as the user gave it"
    local output expected dialect
    expected="sleep \$x '5 0' > /dev/null 2>&1"
    for dialect in "" "--posix" "--dialect bash"; do
        output=$("$CJSH_PATH" --no-config $dialect -c \
            "x=1; sleep \$x '5 0' >/dev/null 2>&1 & jobs; kill %1; wait" 2>&1)
        case $output in
            *"Running"*"$expected"*) ;;
            *)
                echo "FAIL: jobs text (${dialect:-native}), expected '$expected', got: $output"
                return 1
                ;;
        esac
    done
    # Bash also prints the text of a here-document. dash and yash print one line.
    for dialect in "" "--posix" "--dialect bash"; do
        output=$("$CJSH_PATH" --no-config $dialect -c 'sleep 5 <<END >/dev/null 2>&1 & jobs
text $HOME
END
kill %1; wait' 2>&1)
        expected='sleep 5 <<END > /dev/null 2>&1'
        if [ "$dialect" = "--dialect bash" ]; then
            expected="$expected
text \$HOME
END
 &"
        fi
        case $output in
            *"Running"*"$expected" | *"Running"*"$expected &") ;;
            *)
                echo "FAIL: here-document job text (${dialect:-native}), got: $output"
                return 1
                ;;
        esac
    done
    echo "PASS"
    return 0
}

# With job control, a subshell runs as a job in the child that the executor starts. A
# subshell in its body is a new process, so its exit does not end the body.
nested_subshell_in_a_subshell_job_ends_only_itself() {
    log "Test: a subshell in a subshell job ends only itself"
    local output expected dialect
    expected='after 3
end 0
a
b
c
inner more
second
after'
    for dialect in "" "--posix" "--dialect bash"; do
        output=$("$CJSH_PATH" --no-config $dialect -c 'set -m
( (exit 3); echo "after $?" ); echo "end $?"
( ( (echo a); echo b ); echo c ) | cat
( x=$( (echo inner); echo more ); echo $x; (echo second); echo after )' 2>&1)
        if [ "$output" != "$expected" ]; then
            echo "FAIL: nested subshell (${dialect:-native}), got: $output"
            return 1
        fi
    done
    echo "PASS"
    return 0
}

fg_command_name_resolves_job() {
    log "Test: fg resolves job by command name"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 1 & fg sleep" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: fg sleep via command name failed (exit $exit_code): $output"
        return 1
    fi

    echo "PASS"
    return 0
}

fg_without_arg_resolves_only_job() {
    log "Test: fg without args resolves the only job"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 0.2 & fg" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: fg without args failed with one job (exit $exit_code): $output"
        return 1
    fi

    echo "PASS"
    return 0
}

bg_without_arg_resolves_only_stopped_job() {
    log "Test: bg without args resolves the only stopped job"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid=\$!; kill -STOP \$pid; sleep 0.05; bg; bg_status=\$?; kill \$pid 2>/dev/null; wait \$pid 2>/dev/null || true; exit \$bg_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: bg without args failed with one stopped job (exit $exit_code): $output"
        return 1
    fi

    echo "PASS"
    return 0
}

fg_command_prefix_resolves_job() {
    log "Test: fg resolves job by command prefix"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 0.2 & fg sl" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 0 ]; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: fg sl via prefix failed (exit $exit_code): $output"
    return 1
}

fg_command_name_requires_disambiguation() {
    log "Test: fg requires job id when command name is ambiguous"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid1=\$!; sleep 5 & pid2=\$!; fg sleep; fg_status=\$?; kill \$pid1 \$pid2 2>/dev/null; wait \$pid1 \$pid2 2>/dev/null; exit \$fg_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 1 ] && echo "$output" | grep -q "multiple jobs match command"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: fg sleep should require disambiguation (exit $exit_code): $output"
    return 1
}

fg_command_prefix_requires_disambiguation() {
    log "Test: fg requires job id when command prefix is ambiguous"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid1=\$!; sleep 5 & pid2=\$!; fg sl; fg_status=\$?; kill \$pid1 \$pid2 2>/dev/null; wait \$pid1 \$pid2 2>/dev/null; exit \$fg_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 1 ] && echo "$output" | grep -q "multiple jobs match command"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: fg sl should require disambiguation (exit $exit_code): $output"
    return 1
}

kill_command_name_resolves_job() {
    log "Test: kill resolves job by command name"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid=\$!; kill sleep; kill_status=\$?; kill \$pid 2>/dev/null; wait \$pid 2>/dev/null; exit \$kill_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 0 ]; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: kill sleep via command name failed (exit $exit_code): $output"
    return 1
}

kill_command_prefix_resolves_job() {
    log "Test: kill resolves job by command prefix"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid=\$!; kill sl; kill_status=\$?; wait \$pid 2>/dev/null; exit \$kill_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 0 ]; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: kill sl via prefix failed (exit $exit_code): $output"
    return 1
}

kill_command_name_requires_disambiguation() {
    log "Test: kill requires job id when command name is ambiguous"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid1=\$!; sleep 5 & pid2=\$!; kill sleep; kill_status=\$?; kill \$pid1 \$pid2 2>/dev/null; wait \$pid1 \$pid2 2>/dev/null; exit \$kill_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 1 ] && echo "$output" | grep -q "multiple jobs match command"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: kill sleep should require disambiguation (exit $exit_code): $output"
    return 1
}

kill_command_prefix_requires_disambiguation() {
    log "Test: kill requires job id when command prefix is ambiguous"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 5 & pid1=\$!; sleep 5 & pid2=\$!; kill sl; kill_status=\$?; kill \$pid1 \$pid2 2>/dev/null; wait \$pid1 \$pid2 2>/dev/null; exit \$kill_status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 1 ] && echo "$output" | grep -q "multiple jobs match command"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: kill sl should require disambiguation (exit $exit_code): $output"
    return 1
}

background_failure_prints_exit_code() {
    log "Test: background command failure reports exit status"
    local output
    # Keep personal command_not_found_handler functions from replacing the background job.
    # Poll for completion so a slow command lookup cannot be killed at shutdown.
    # Waiting with the wait builtin while the job is running suppresses its notification.
    output=$("$CJSH_PATH" -i -N -c '
        slepp 0.01 & failed_pid=$!
        attempts=0
        while kill -0 "$failed_pid" 2>/dev/null; do
            if [ "$attempts" -ge 200 ]; then
                exit --force 1
            fi
            sleep 0.05
            attempts=$((attempts + 1))
        done
        wait "$failed_pid"
        test "$?" -eq 127
    ' 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code"
        return 1
    fi

    if echo "$output" | grep -q "Exit 127"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected Exit 127 notification, got: $output"
    return 1
}

jobname_updates_jobs_output() {
    log "Test: jobname changes display in jobs"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 2 & pid=\$!; if ! jobname \$pid renamed-job; then exit \$?; fi; jobs; kill \$pid 2>/dev/null; wait \$pid 2>/dev/null || true" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: jobname command failed (exit $exit_code): $output"
        return 1
    fi

    if echo "$output" | grep -q "Running[[:space:]]\+renamed-job"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected jobs output to include renamed job, got: $output"
    return 1
}

jobname_affects_command_matching() {
    log "Test: jobname affects fg command resolution"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 0.2 & pid=\$!; if ! jobname \$pid special-name; then exit \$?; fi; fg special-name" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 0 ]; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: fg special-name failed (exit $exit_code): $output"
    return 1
}

jobname_rejects_empty_name() {
    log "Test: jobname rejects empty rename"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 1 & pid=\$!; jobname \$pid ' '; status=\$?; kill \$pid 2>/dev/null; wait \$pid 2>/dev/null || true; exit \$status" 2>&1)
    local exit_code=$?

    if [ $exit_code -eq 1 ] && echo "$output" | grep -qi "cannot be empty"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: jobname should reject empty names (exit $exit_code): $output"
    return 1
}

jobname_clear_restores_original_name() {
    log "Test: jobname --clear restores original name"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 2 & pid=\$!; jobname \$pid custom-name >/dev/null; jobname \$pid --clear >/dev/null; jobs; kill \$pid 2>/dev/null; wait \$pid 2>/dev/null || true" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: jobname --clear failed (exit $exit_code): $output"
        return 1
    fi

    if echo "$output" | grep -q "sleep 2"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: jobs output missing original command after clear: $output"
    return 1
}

jobname_clear_short_flag() {
    log "Test: jobname -c clears name"
    local output
    output=$("$CJSH_PATH" -i -c "sleep 2 & pid=\$!; jobname \$pid renamed >/dev/null; jobname \$pid -c >/dev/null; jobs; kill \$pid 2>/dev/null; wait \$pid 2>/dev/null || true" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: jobname -c failed (exit $exit_code): $output"
        return 1
    fi

    if echo "$output" | grep -q "sleep 2"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: jobs output missing original command after -c: $output"
    return 1
}

auto_background_on_stop() {
    log "Test: &^ auto-backgrounds on SIGTSTP"
    local pid_file output_file
    pid_file="$(mktemp /tmp/cjsh_autobg_pid.XXXXXX)"
    output_file="$(mktemp /tmp/cjsh_autobg_out.XXXXXX)"

    "$CJSH_PATH" -i -c "sh -c 'echo \$\$ > $pid_file; sleep 5' &^; jobs; kill -9 %1 2>/dev/null; wait %1 2>/dev/null || true" >"$output_file" 2>&1 &
    local cjsh_pid=$!

    local target_pid
    target_pid="$(wait_for_pid_file "$pid_file")"

    if [ -z "$target_pid" ]; then
        kill "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file"
        echo "FAIL: no foreground PID recorded"
        return 1
    fi

    kill -TSTP "-$target_pid" 2>/dev/null || kill -TSTP "$target_pid" 2>/dev/null

    if ! wait_for_process_exit "$cjsh_pid"; then
        kill -CONT "$cjsh_pid" 2>/dev/null || true
        kill -9 "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file"
        echo "FAIL: cjsh did not exit after SIGTSTP"
        return 1
    fi

    wait "$cjsh_pid"
    local exit_code=$?
    local output
    output="$(cat "$output_file" 2>/dev/null)"

    rm -f "$pid_file" "$output_file"

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code: $output"
        return 1
    fi

    if echo "$output" | grep -q "Stopped"; then
        echo "FAIL: job reported stopped instead of running: $output"
        return 1
    fi

    if echo "$output" | grep -q "Running"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected Running job output, got: $output"
    return 1
}

auto_background_no_caret_command() {
    log "Test: &^ does not spawn caret command"
    local output
    output=$("$CJSH_PATH" -c "sleep 0.05 &^; sleep 0.05 &^ && echo ok" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code: $output"
        return 1
    fi

    if echo "$output" | grep -q "cjsh: \^"; then
        echo "FAIL: caret command spawned: $output"
        return 1
    fi

    if echo "$output" | grep -q "command not found"; then
        echo "FAIL: unexpected command not found: $output"
        return 1
    fi

    if echo "$output" | grep -q "ok"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected ok output, got: $output"
    return 1
}

auto_background_literal_amp_caret() {
    log "Test: quoted &^ stays literal"
    local output
    output=$("$CJSH_PATH" -c "echo '&^'; echo \\&^" 2>&1)
    local exit_code=$?

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code: $output"
        return 1
    fi

    if echo "$output" | grep -q "command not found"; then
        echo "FAIL: unexpected command not found: $output"
        return 1
    fi

    local count
    count=$(echo "$output" | grep -c "&^")
    if [ "$count" -ge 2 ]; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected literal &^ output, got: $output"
    return 1
}

auto_background_ignores_sigstop() {
    log "Test: &^ does not auto-background on SIGSTOP"
    local pid_file output_file
    pid_file="$(mktemp /tmp/cjsh_autobg_pid.XXXXXX)"
    output_file="$(mktemp /tmp/cjsh_autobg_out.XXXXXX)"

    "$CJSH_PATH" -i -c "sh -c 'echo \$\$ > $pid_file; sleep 5' &^; jobs; kill -9 %1 2>/dev/null; wait %1 2>/dev/null || true" >"$output_file" 2>&1 &
    local cjsh_pid=$!

    local target_pid
    target_pid="$(wait_for_pid_file "$pid_file")"
    if [ -z "$target_pid" ]; then
        kill "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file"
        echo "FAIL: no foreground PID recorded"
        return 1
    fi

    kill -STOP "-$target_pid" 2>/dev/null || kill -STOP "$target_pid" 2>/dev/null

    if ! wait_for_process_exit "$cjsh_pid"; then
        kill -CONT "$cjsh_pid" 2>/dev/null || true
        kill -9 "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file"
        echo "FAIL: cjsh did not exit after SIGSTOP"
        return 1
    fi

    wait "$cjsh_pid"
    local exit_code=$?
    local output
    output="$(cat "$output_file" 2>/dev/null)"

    rm -f "$pid_file" "$output_file"

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code: $output"
        return 1
    fi

    if echo "$output" | grep -q "Running"; then
        echo "FAIL: job reported running after SIGSTOP: $output"
        return 1
    fi

    if echo "$output" | grep -q "Stopped"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected Stopped job output, got: $output"
    return 1
}

auto_background_pipeline() {
    log "Test: &^ auto-backgrounds pipeline"
    local pid_file output_file
    pid_file="$(mktemp /tmp/cjsh_autobg_pid.XXXXXX)"
    output_file="$(mktemp /tmp/cjsh_autobg_out.XXXXXX)"

    "$CJSH_PATH" -i -c "sh -c 'echo \$\$ > $pid_file; sleep 5' | cat &^; jobs; kill -9 %1 2>/dev/null; wait %1 2>/dev/null || true" >"$output_file" 2>&1 &
    local cjsh_pid=$!

    local target_pid
    target_pid="$(wait_for_pid_file "$pid_file")"
    if [ -z "$target_pid" ]; then
        kill "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file"
        echo "FAIL: no foreground PID recorded"
        return 1
    fi

    kill -TSTP "-$target_pid" 2>/dev/null || kill -TSTP "$target_pid" 2>/dev/null

    if ! wait_for_process_exit "$cjsh_pid"; then
        kill -CONT "$cjsh_pid" 2>/dev/null || true
        kill -9 "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file"
        echo "FAIL: cjsh did not exit after SIGTSTP"
        return 1
    fi

    wait "$cjsh_pid"
    local exit_code=$?
    local output
    output="$(cat "$output_file" 2>/dev/null)"

    rm -f "$pid_file" "$output_file"

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code: $output"
        return 1
    fi

    if echo "$output" | grep -q "Stopped"; then
        echo "FAIL: job reported stopped instead of running: $output"
        return 1
    fi

    if echo "$output" | grep -q "Running"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected Running job output, got: $output"
    return 1
}

auto_background_with_redirection() {
    log "Test: &^ works with redirection"
    local pid_file output_file redir_file
    pid_file="$(mktemp /tmp/cjsh_autobg_pid.XXXXXX)"
    output_file="$(mktemp /tmp/cjsh_autobg_out.XXXXXX)"
    redir_file="$(mktemp /tmp/cjsh_autobg_redir.XXXXXX)"

    "$CJSH_PATH" -i -c "sh -c 'echo \$\$ > $pid_file; sleep 5' > $redir_file &^; jobs; kill -9 %1 2>/dev/null; wait %1 2>/dev/null || true" >"$output_file" 2>&1 &
    local cjsh_pid=$!

    local target_pid
    target_pid="$(wait_for_pid_file "$pid_file")"
    if [ -z "$target_pid" ]; then
        kill "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file" "$redir_file"
        echo "FAIL: no foreground PID recorded"
        return 1
    fi

    kill -TSTP "-$target_pid" 2>/dev/null || kill -TSTP "$target_pid" 2>/dev/null

    if ! wait_for_process_exit "$cjsh_pid"; then
        kill -CONT "$cjsh_pid" 2>/dev/null || true
        kill -9 "$cjsh_pid" 2>/dev/null || true
        wait "$cjsh_pid" 2>/dev/null || true
        rm -f "$pid_file" "$output_file" "$redir_file"
        echo "FAIL: cjsh did not exit after SIGTSTP"
        return 1
    fi

    wait "$cjsh_pid"
    local exit_code=$?
    local output
    output="$(cat "$output_file" 2>/dev/null)"

    rm -f "$pid_file" "$output_file" "$redir_file"

    if [ $exit_code -ne 0 ]; then
        echo "FAIL: cjsh exited with $exit_code: $output"
        return 1
    fi

    if echo "$output" | grep -q "Stopped"; then
        echo "FAIL: job reported stopped instead of running: $output"
        return 1
    fi

    if echo "$output" | grep -q "Running"; then
        echo "PASS"
        return 0
    fi

    echo "FAIL: expected Running job output, got: $output"
    return 1
}

auto_background_discards_output() (
    log "Test: &^! drains output after it resumes a background job"
    local sandbox cjsh_pid target_pid target_group pipeline
    sandbox=$(mktemp -d) || exit 1
    cjsh_pid=
    target_group=
    trap '
        if [ -n "$target_group" ]; then
            kill -KILL "-$target_group" 2>/dev/null || true
        fi
        if [ -n "$cjsh_pid" ]; then
            kill -KILL "$cjsh_pid" 2>/dev/null || true
            wait "$cjsh_pid" 2>/dev/null || true
        fi
        rm -rf "$sandbox"
    ' EXIT
    trap 'exit 1' INT TERM

    cat >"$sandbox/writer" <<'EOF'
#!/bin/sh
[ -t 1 ] && [ -t 2 ] || exit 1
printf '%s\n' "$$"
i=0
while [ "$i" -lt 100 ]; do
    [ -f "$1/release" ] && break
    sleep 0.05
    i=$((i + 1))
done
[ -f "$1/release" ] || exit 1
echo discarded-stdout
echo discarded-stderr >&2
dd if=/dev/zero bs=4096 count=64 2>/dev/null || exit 1
: >"$1/completed"
EOF

    for pipeline in '' 'true |'; do
        rm -f "$sandbox/release" "$sandbox/completed" "$sandbox/output"
        "$CJSH_PATH" --no-config --no-titleline -i -c "
            $pipeline /bin/sh '$sandbox/writer' '$sandbox' &^!
            jobs
            : >'$sandbox/release'
            wait -f %1
        " >"$sandbox/output" 2>&1 &
        cjsh_pid=$!

        target_pid=$(wait_for_pid_file "$sandbox/output") || {
            echo "FAIL: output relay did not forward the foreground PID"
            exit 1
        }
        target_pid=$(printf '%s' "$target_pid" | tr -d '[:space:]')
        case "$target_pid" in
            ''|*[!0-9]*) echo "FAIL: invalid foreground PID '$target_pid'"; exit 1 ;;
        esac
        target_group=$(ps -o pgid= -p "$target_pid" | tr -d '[:space:]')
        if [ -z "$target_group" ] || ! kill -TSTP "-$target_group"; then
            echo "FAIL: could not stop the foreground job"
            exit 1
        fi

        if ! wait_for_process_exit "$cjsh_pid"; then
            echo "FAIL: the background job did not finish"
            exit 1
        fi
        wait "$cjsh_pid"
        local result=$?
        cjsh_pid=
        target_group=
        if [ "$result" -ne 0 ] || [ ! -f "$sandbox/completed" ] ||
            ! grep -q 'Running' "$sandbox/output" ||
            grep -Eq 'discarded-stdout|discarded-stderr' "$sandbox/output"; then
            echo "FAIL: silent auto-background did not drain and discard output"
            head -c 1024 "$sandbox/output"
            exit 1
        fi
    done
    echo "PASS: silent auto-background drains single commands and pipelines"
)

if ! test_background_persists; then
    status=1
fi

if ! test_huponexit_kills_jobs; then
    status=1
fi

if ! test_disown_removes_job; then
    status=1
fi

if ! test_disown_pid_and_hup_mark; then
    status=1
fi

if ! test_wait_next_and_pipeline_lifetime; then
    status=1
fi

if ! test_jobs_options_and_jobspecs; then
    status=1
fi

if ! test_disown_all_and_running_filters; then
    status=1
fi

if ! test_wait_multi_job_and_jobspec_matrix; then
    status=1
fi

if ! jobs_reports_when_empty; then
    status=1
fi

if ! jobs_p_option_stays_silent_when_empty; then
    status=1
fi

if ! jobs_shows_the_command_as_given; then
    status=1
fi

if ! nested_subshell_in_a_subshell_job_ends_only_itself; then
    status=1
fi

if ! fg_command_name_resolves_job; then
    status=1
fi

if ! fg_without_arg_resolves_only_job; then
    status=1
fi

if ! bg_without_arg_resolves_only_stopped_job; then
    status=1
fi

if ! fg_command_prefix_resolves_job; then
    status=1
fi

if ! fg_command_name_requires_disambiguation; then
    status=1
fi

if ! fg_command_prefix_requires_disambiguation; then
    status=1
fi

if ! kill_command_name_resolves_job; then
    status=1
fi

if ! kill_command_prefix_resolves_job; then
    status=1
fi

if ! kill_command_name_requires_disambiguation; then
    status=1
fi

if ! kill_command_prefix_requires_disambiguation; then
    status=1
fi

if ! background_failure_prints_exit_code; then
    status=1
fi

if ! jobname_updates_jobs_output; then
    status=1
fi

if ! jobname_affects_command_matching; then
    status=1
fi

if ! jobname_rejects_empty_name; then
    status=1
fi

if ! jobname_clear_restores_original_name; then
    status=1
fi

if ! jobname_clear_short_flag; then
    status=1
fi

if ! auto_background_on_stop; then
    status=1
fi

if ! auto_background_no_caret_command; then
    status=1
fi

if ! auto_background_literal_amp_caret; then
    status=1
fi

if ! auto_background_ignores_sigstop; then
    status=1
fi

if ! auto_background_pipeline; then
    status=1
fi

if ! auto_background_with_redirection; then
    status=1
fi

if ! auto_background_discards_output; then
    status=1
fi

for command in bg fg jobs wait disown jobname suspend kill; do
    if help_output=$("$CJSH_PATH" --no-config -c "$command --help") &&
        printf '%s\n' "$help_output" | grep -q "Usage: $command "; then
        echo "PASS: $command describes its usage"
    else
        echo "FAIL: $command --help returned '$help_output'"
        status=1
    fi
done

while IFS='|' read -r command expected_status diagnostic; do
    command_status=0
    output=$("$CJSH_PATH" --no-config -c "$command" 2>&1) || command_status=$?
    if [ "$command_status" -eq "$expected_status" ] &&
        printf '%s\n' "$output" | grep -Fq -- "$diagnostic"; then
        echo "PASS: $command reports $diagnostic"
    else
        echo "FAIL: $command returned $command_status with output '$output'"
        status=1
    fi
done <<'EOF'
suspend|1|requires an interactive shell with a controlling terminal
suspend -z|2|Usage: suspend [-f]
wait -p|2|option requires an argument: -p
wait -pbad-name|2|'bad-name' is not a valid variable name
kill|2|no targets specified
kill --|2|no targets specified
kill -s|2|-s requires a signal
kill -n x $$|1|invalid signal number: x
fg a b|1|too many arguments
jobname|1|missing job spec or new name
disown -x|2|invalid option: -x
disown -- %42|1|%42: no such job
disown|1|no current job
jobname %42 missing-target|1|%42: no such job
wait 2147483647|127|2147483647: not a child of this shell
EOF

wait_output=$("$CJSH_PATH" --no-config -c \
    "sh -c 'exit 42' & child=\$!; wait -- \$child; waited=\$?; printf 'wait-status=%s\\n' \$waited")
if [ "$wait_output" = "wait-status=42" ]; then
    echo "PASS: wait -- accepts a child PID and preserves its exit status"
else
    echo "FAIL: wait -- returned '$wait_output'"
    status=1
fi

if "$CJSH_PATH" --no-config -c 'disown --all && disown --running'; then
    echo "PASS: disown accepts empty job selections"
else
    echo "FAIL: disown rejected an empty job selection"
    status=1
fi

kill_output=$("$CJSH_PATH" -c 'kill -s 0 -- "$$" && kill -l 130 INT && ! kill -l "" 2>/dev/null')
if [ "$?" -ne 0 ] || [ "$kill_output" != "INT
2" ]; then
    echo "FAIL: kill option terminator or signal translation"
    status=1
fi

wait_status=$("$CJSH_PATH" --no-config -c 'false & wait %+; echo "$? [$PIPESTATUS]"
(exit 3) & wait $!; echo "$? [$PIPESTATUS]"')
if [ "$wait_status" != "1 [1]
3 [3]" ]; then
    echo "FAIL: wait sets PIPESTATUS to its own status (got '$wait_status')"
    status=1
fi

for dialect in "" --posix "--dialect bash"; do
    fg_status=$("$CJSH_PATH" --no-config $dialect -c 'set -m; sleep 0.5 & fg >/dev/null
wait $! 2>/dev/null; echo "$?"')
    if [ "$fg_status" != 127 ]; then
        echo "FAIL: fg removes the process from the list that wait knows (${dialect:-native}, got '$fg_status')"
        status=1
    fi
    fg_order=$("$CJSH_PATH" --no-config $dialect -c 'set -m
sh -c "kill -s STOP \$\$; echo two"
fg' 2>/dev/null | tail -n 2 | tr '\n' '|')
    # fg prints the command as the user gave it, with its quotes.
    case $fg_order in
        *'echo two"|two|') ;;
        *)
            echo "FAIL: fg writes the command before the job continues (${dialect:-native}, got '$fg_order')"
            status=1
            ;;
    esac
done

for dialect in "" --posix "--dialect bash"; do
    # A subshell has the job list of its parent. wait without operands ignores those jobs.
    sub_wait=$("$CJSH_PATH" --no-config $dialect -c 'sleep 0.2 &
(wait; echo "$?")
(sleep 0.1 & wait; echo "$?")
x=$(wait; echo "$?"); echo "$x"
wait; echo "$?"' 2>&1 | tr '\n' ' ')
    if [ "$sub_wait" != "0 0 0 0 " ]; then
        echo "FAIL: wait in a subshell ignores a job of the parent (${dialect:-native}, got '$sub_wait')"
        status=1
    fi

    # The text of $(set +o) must restore the monitor option.
    monitor=$("$CJSH_PATH" --no-config $dialect -c 'set -m
saved=$(set +o); flags=$(echo "$-"); set +m; eval "$saved"
case $-/$flags in *m*/*m*) echo kept ;; *) echo "lost $-/$flags" ;; esac' 2>&1)
    if [ "$monitor" != kept ]; then
        echo "FAIL: a command substitution reports the monitor option (${dialect:-native}, got '$monitor')"
        status=1
    fi

    # A subshell cannot wait for a job of its parent, so fg and bg fail there.
    sub_fg=$("$CJSH_PATH" --no-config $dialect -c 'set -m; sleep 0.2 &
(fg) 2>/dev/null; echo "$?"
(bg) 2>/dev/null; echo "$?"
fg 2>/dev/null | cat; echo "$?"
wait' 2>&1 | tr '\n' ' ')
    if [ "$sub_fg" != "1 1 0 " ]; then
        echo "FAIL: fg and bg in a subshell refuse a job of the parent (${dialect:-native}, got '$sub_fg')"
        status=1
    fi

    # With job control, the terminal sends Ctrl-C to the foreground job only. A script that
    # does not trap or ignore SIGINT ends too, as in dash, Bash, and ksh.
    int_output=$("$CJSH_PATH" --no-config $dialect -c 'set -m; trap "echo exit-trap" EXIT
sh -c "kill -s INT \$\$"; echo continued' 2>/dev/null)
    int_status=$?
    if [ "$int_output/$int_status" != "exit-trap/130" ]; then
        echo "FAIL: a script with job control ends after SIGINT ends its foreground job (${dialect:-native}, got '$int_output/$int_status')"
        status=1
    fi
    int_output=$("$CJSH_PATH" --no-config $dialect -c 'set -m; (sh -c "kill -s INT \$\$")
echo continued' 2>/dev/null)
    int_status=$?
    if [ "$int_output/$int_status" != "/130" ]; then
        echo "FAIL: a script with job control ends after SIGINT ends its foreground subshell (${dialect:-native}, got '$int_output/$int_status')"
        status=1
    fi
    # The shell did not receive the signal, so a trap action does not run.
    int_output=$("$CJSH_PATH" --no-config $dialect -c 'set -m; trap "echo trapped" INT
sh -c "kill -s INT \$\$"; echo "status $?"
sh -c "sleep 0.2; kill -s INT \$\$" & fg >/dev/null; echo "status $?"' 2>/dev/null | tr '\n' ' ')
    if [ "$int_output" != "status 130 status 130 " ]; then
        echo "FAIL: a script that traps SIGINT continues after SIGINT ends its foreground job (${dialect:-native}, got '$int_output')"
        status=1
    fi
    int_output=$("$CJSH_PATH" --no-config $dialect -c 'set -m; trap "echo exit-trap" EXIT
sh -c "sleep 0.2; kill -s INT \$\$" & fg >/dev/null; echo continued' 2>/dev/null)
    int_status=$?
    if [ "$int_output/$int_status" != "exit-trap/130" ]; then
        echo "FAIL: a script with job control ends after SIGINT ends the job of fg (${dialect:-native}, got '$int_output/$int_status')"
        status=1
    fi
    # A subshell has no job control, so its commands continue.
    int_output=$("$CJSH_PATH" --no-config $dialect -c 'set -m
sh -c "kill -s INT \$\$" & wait $!; echo "status $?"
x=$(sh -c "kill -s INT \$\$"); echo "status $?"
sh -c "exit 130"; echo "status $?"
(sh -c "kill -s INT \$\$"; echo "status $?")' 2>/dev/null | tr '\n' ' ')
    if [ "$int_output" != "status 130 status 130 status 130 status 130 " ]; then
        echo "FAIL: only a foreground job that SIGINT ended interrupts a script (${dialect:-native}, got '$int_output')"
        status=1
    fi
done

exit $status
