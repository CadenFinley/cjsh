#!/usr/bin/env sh

# test_performance_advanced.sh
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

echo "Test: performance and resource usage..."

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

skip_test() {
    echo "SKIP: $1"
    TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
}

command_exists() {
    command -v "$1" >/dev/null 2>&1
}

echo "Testing startup time..."
start_time=$(date +%s%N)
"$CJSH_PATH" -c "echo startup test" >/dev/null 2>&1
end_time=$(date +%s%N)
startup_time=$((($end_time - $start_time) / 1000000))  # Convert to milliseconds

if [ $startup_time -lt 1000 ]; then  # Less than 1 second
    pass_test "startup time reasonable (${startup_time}ms)"
else
    fail_test "startup time (${startup_time}ms, may be system dependent)"
fi

echo "Testing memory usage..."
if [ "${CJSH_TEST_SANITIZERS:-0}" = 1 ]; then
    skip_test "release memory budget does not apply to sanitizer instrumentation"
elif command_exists ps; then
    "$CJSH_PATH" -c "sleep 1" &
    shell_pid=$!
    sleep 0.1  # Give it time to start
    
    if ps -p $shell_pid >/dev/null 2>&1; then
        memory_kb=$(ps -o rss= -p $shell_pid 2>/dev/null | tr -d ' ')
        wait $shell_pid
        
        if [ -n "$memory_kb" ] && [ "$memory_kb" -lt 50000 ]; then  # Less than 50MB
            pass_test "memory usage reasonable (${memory_kb}KB)"
        else
            fail_test "memory usage (${memory_kb}KB, may be system dependent)"
        fi
    else
        fail_test "memory measurement (process not found)"
    fi
else
    fail_test "memory usage test (ps not available)"
fi

echo "Testing command execution speed..."
start_time=$(date +%s%N)
for i in 1 2 3 4 5 6 7 8 9 10; do
    "$CJSH_PATH" -c "echo test $i" >/dev/null 2>&1
done
end_time=$(date +%s%N)
total_time=$((($end_time - $start_time) / 1000000))  # Convert to milliseconds
avg_time=$((total_time / 10))

if [ $avg_time -lt 100 ]; then  # Less than 100ms per command
    pass_test "command execution speed (${avg_time}ms avg)"
else
    fail_test "command execution speed (${avg_time}ms avg, may be system dependent)"
fi

TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_perf_advanced.XXXXXX") || exit 1
trap 'rm -rf "$TEST_TMPDIR"' EXIT HUP INT TERM

echo "Testing concurrent shell instances..."
for i in 1 2 3 4 5; do
    "$CJSH_PATH" -c "sleep 0.5; echo concurrent $i" >"$TEST_TMPDIR/concurrent_$i.out" 2>&1 &
done

wait

concurrent_pass=0
for i in 1 2 3 4 5; do
    if [ -f "$TEST_TMPDIR/concurrent_$i.out" ] && grep -q "concurrent $i" "$TEST_TMPDIR/concurrent_$i.out"; then
        concurrent_pass=$((concurrent_pass + 1))
    fi
done

if [ $concurrent_pass -eq 5 ]; then
    pass_test "concurrent shell instances"
else
    fail_test "concurrent shell instances ($concurrent_pass/5 succeeded)"
fi

echo "Testing file handling performance..."
mkdir -p "$TEST_TMPDIR/file_test"
for i in $(seq 1 100); do
    echo "file content $i" > "$TEST_TMPDIR/file_test/file$i.txt"
done

start_time=$(date +%s%N)
"$CJSH_PATH" -c "ls '$TEST_TMPDIR/file_test'/*.txt | wc -l" >"$TEST_TMPDIR/file_count.out" 2>&1
end_time=$(date +%s%N)
file_time=$((($end_time - $start_time) / 1000000))

if [ $? -eq 0 ]; then
    file_count=$(cat "$TEST_TMPDIR/file_count.out" | tr -d ' ')
    if [ "$file_count" -eq 100 ]; then
        pass_test "file handling performance (${file_time}ms)"
    else
        fail_test "file handling (wrong count: $file_count)"
    fi
else
    fail_test "file handling performance"
fi

echo "Testing process creation overhead..."
start_time=$(date +%s%N)
"$CJSH_PATH" -c "true; true; true; true; true" >/dev/null 2>&1
end_time=$(date +%s%N)
process_time=$((($end_time - $start_time) / 1000000))

if [ $? -eq 0 ]; then
    if [ $process_time -lt 500 ]; then  # Less than 500ms for 5 commands
        pass_test "process creation overhead (${process_time}ms)"
    else
        fail_test "process creation overhead (${process_time}ms, may be system dependent)"
    fi
else
    fail_test "process creation test"
fi

echo "Testing resource cleanup..."
"$CJSH_PATH" -c "
    for i in \$(seq 1 100); do
        VAR\$i=value\$i
    done
    echo cleanup test
" >"$TEST_TMPDIR/cleanup_test.out" 2>&1

if [ $? -eq 0 ] && grep -q "cleanup test" "$TEST_TMPDIR/cleanup_test.out"; then
    pass_test "resource cleanup"
else
    fail_test "resource cleanup"
fi

echo "Testing stress with loops..."
start_time=$(date +%s%N)
"$CJSH_PATH" -c "
    count=0
    while [ \$count -lt 1000 ]; do
        count=\$((count + 1))
    done
    echo \$count
" >"$TEST_TMPDIR/stress_test.out" 2>&1
end_time=$(date +%s%N)
stress_time=$((($end_time - $start_time) / 1000000))

if [ $? -eq 0 ] && grep -q "1000" "$TEST_TMPDIR/stress_test.out"; then
    if [ $stress_time -lt 5000 ]; then  # Less than 5 seconds
        pass_test "stress test with loops (${stress_time}ms)"
    else
        fail_test "stress test (${stress_time}ms, may be slow system)"
    fi
else
    fail_test "stress test with loops"
fi

echo ""
echo "Performance and Resource Usage Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
echo "Skipped: $TESTS_SKIPPED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
