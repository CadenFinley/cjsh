#!/usr/bin/env sh

# test_mapfile_performance.sh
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

echo "Test: mapfile performance..."

PASSED=0
FAILED=0
WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-mapfile-perf.XXXXXX") || exit 1
trap 'rm -rf "$WORK_DIR"' EXIT INT TERM

# 50,000 records of 100 bytes each.
awk 'BEGIN { for (i = 0; i < 50000; i++) printf "%06d%094d\n", i, 0 }' > "$WORK_DIR/records"

# mapfile does less work than a while-read loop over the same file. When mapfile read
# one byte for each read(2) call, it took 60 times as long as the loop on macOS. Now it
# takes less than half as long. Compare the two on this machine with a monotonic clock.
ratio=$(python3 -c '
import subprocess, sys, time
def fastest(script, expected):
    best = None
    for _ in range(3):
        start = time.perf_counter()
        out = subprocess.run([sys.argv[1], "--no-config", "-c", script, "cjsh", sys.argv[2]],
                             check=True, capture_output=True, text=True).stdout
        elapsed = time.perf_counter() - start
        if out.strip() != expected:
            sys.exit("unexpected output: " + out)
        best = elapsed if best is None else min(best, elapsed)
    return best
last = "049999" + "0" * 94
mapfile_time = fastest("mapfile -t a < \"$1\"; echo \"${#a[@]} ${a[49999]}\"", "50000 " + last)
loop_time = fastest("n=0; while IFS= read -r l; do n=$((n+1)); k=$l; done < \"$1\"; echo \"$n $k\"",
                    "50000 " + last)
print("%.2f" % (mapfile_time / loop_time))' "$CJSH_PATH" "$WORK_DIR/records")
status=$?
echo "mapfile/loop time ratio: $ratio"
if [ "$status" -eq 0 ] &&
    python3 -c 'import sys; sys.exit(0 if float(sys.argv[1]) <= 2.0 else 1)' "$ratio"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: mapfile takes %s times as long as a while-read loop (limit 2.0)\n' "$ratio"
    FAILED=$((FAILED + 1))
fi

printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
