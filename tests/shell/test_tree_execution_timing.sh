#!/usr/bin/env sh

# test_tree_execution_timing.sh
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

# Linear-scaling timing checks for parsed tree execution.
if [ -n "$CJSH" ]; then
    CJSH_BIN="$CJSH"
else
    CJSH_BIN="$(cd "$(dirname "$0")/../../build/release" && pwd)/cjsh"
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-tree-timing.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
export HOME="$work" CJSH_HISTORY_FILE="$work/history"

PASSED=0
FAILED=0

# Short-lived children can report zero CPU time on WSL. Measure batches with a monotonic clock.
# With "file" as the second argument, cjsh reads FILE as a script instead.
fastest_stdin_run() {
    python3 -c '
import os, signal, subprocess, sys, time

def run_once(argv, source_path, mode):
    stdin_file = open(source_path, "rb") if mode != "file" else None
    try:
        proc = subprocess.Popen(
            argv,
            stdin=stdin_file if stdin_file is not None else subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            start_new_session=True,
        )
        try:
            rc = proc.wait(timeout=120)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()
            raise
        if rc != 0:
            raise subprocess.CalledProcessError(rc, argv)
    finally:
        if stdin_file is not None:
            stdin_file.close()

argv = [sys.argv[1], "--no-config"] + ([sys.argv[2]] if sys.argv[3] == "file" else [])
best = None
for _ in range(3):
    start = time.perf_counter()
    calls = 0
    while True:
        run_once(argv, sys.argv[2], sys.argv[3])
        calls += 1
        duration = time.perf_counter() - start
        if duration >= 0.05:
            break
    elapsed = duration / calls
    best = elapsed if best is None else min(best, elapsed)
print(best)' "$CJSH_BIN" "$1" "${2:-stdin}"
}

# Write a script to FILE that defines a function of LINES lines and calls it.
write_function_script() {
    {
        echo 'big() {'
        i=0
        while [ "$i" -lt "$2" ]; do
            echo "  x=$i"
            i=$((i + 1))
        done
        echo '}'
        echo 'big; echo "$x"'
    } > "$1"
}

# The completeness check reads each line of an open function a constant number
# of times. A new parse of the whole text after each line takes about 16 times
# as long for 4 times the lines.
for lines in 250 1000; do
    write_function_script "$work/big$lines.sh" "$lines"
done
small=$(fastest_stdin_run "$work/big250.sh")
large=$(fastest_stdin_run "$work/big1000.sh")
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[2]) < 8 * float(sys.argv[1]) else 1)' \
    "$small" "$large"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a piped function of 1,000 lines took %s s, and 250 lines %s s (limit 8 times)\n' \
        "$large" "$small"
    FAILED=$((FAILED + 1))
fi

# The parser finds the end of a function definition with one scan. A scan
# after each added line took about 50 times as long for 8 times the lines.
write_function_script "$work/def1000.sh" 1000
write_function_script "$work/def8000.sh" 8000
small=$(fastest_stdin_run "$work/def1000.sh" file)
large=$(fastest_stdin_run "$work/def8000.sh" file)
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[2]) < 24 * float(sys.argv[1]) else 1)' \
    "$small" "$large"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a function file of 8,000 lines took %s s, and 1,000 lines %s s (limit 24 times)\n' \
        "$large" "$small"
    FAILED=$((FAILED + 1))
fi

# Appending to a long string takes time proportional to the suffix length.
ratio=$(python3 -c '
import resource, subprocess, sys
def child_cpu_seconds():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime
def run(count):
    script = "s=; i=0; while [ $i -lt %d ]; do s=\"${s}x\"; i=$((i+1)); done; echo ${#s}" % count
    best = None
    for _ in range(3):
        start = child_cpu_seconds()
        out = subprocess.run([sys.argv[1], "--no-config", "-c", script], check=True, capture_output=True, text=True).stdout
        elapsed = child_cpu_seconds() - start
        if out.strip() != str(count):
            sys.exit("wrong length " + out)
        best = elapsed if best is None else min(best, elapsed)
    return best
print("%.2f" % (run(40000) / run(20000)))' "$CJSH_BIN")
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[1]) <= 2.5 else 1)' "$ratio"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: 40,000 appends take %s times as long as 20,000 (limit 2.5)\n' "$ratio"
    FAILED=$((FAILED + 1))
fi

printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
