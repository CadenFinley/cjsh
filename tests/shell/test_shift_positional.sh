#!/usr/bin/env sh

# test_shift_positional.sh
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
# Check shift and the positional parameters around the point where shift
# compacts its storage, and check that a shift loop takes linear time.
if [ -n "$CJSH" ]; then CJSH_PATH="$CJSH"; else CJSH_PATH="$(cd "$(dirname "$0")/../../build/release" && pwd)/cjsh"; fi
work=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-shift-positional.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
export HOME="$work" CJSH_HISTORY_FILE="$work/history"

PASSED=0
FAILED=0

check() {
    if [ "$2" = "$3" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: %s\n  expected: <%s>\n  actual:   <%s>\n' "$1" "$3" "$2"
        FAILED=$((FAILED + 1))
    fi
}

# Remove the "<shell name>: line N: " prefix from error messages.
run() {
    "$CJSH_PATH" --no-config -c "$1" 2>&1 < /dev/null | sed 's/^[^:]*: line [0-9]*: //'
}

# One shift of ten parameters leaves a shifted prefix in the storage.
check "parameters after one shift" \
    "$(run 'set -- a b c d e f g h i j; shift; echo "$# $1 ${9} ${10-unset} $*"')" \
    "9 b j unset b c d e f g h i j"

check "a function call after one shift restores the caller parameters" \
    "$(run 'f() { echo "f: $# $*"; shift 2; echo "f: $# $1"; }
set -- a b c d e f g h i j; shift; f 1 2 3; echo "$# $1 $9"; shift; echo "$# $1"')" \
    "f: 3 1 2 3
f: 1 3
9 b j
8 c"

printf 'echo "s: $# $*"; shift; echo "s: $# $*"\n' > "$work/sourced.sh"
check "a sourced file with arguments after one shift restores the caller parameters" \
    "$(run "set -- a b c d e f; shift; . '$work/sourced.sh' x y z; echo \"\$# \$1 \$5\"")" \
    "s: 3 x y z
s: 2 y z
5 b f"

check "quoted at-sign and a for loop after shifts" \
    "$(run 'set -- "a 1" b "c 3" d e f g; shift; for p in "$@"; do printf "[%s]" "$p"; done; echo
shift 2; for p; do printf "[%s]" "$p"; done; echo; printf "<%s>" "$*"; echo')" \
    "[b][c 3][d][e][f][g]
[d][e][f][g]
<d e f g>"

check "shifts that reach half of the storage" \
    "$(run 'set -- 1 2 3 4 5 6 7 8; shift 3; echo "$# $1 $5"; shift; echo "$# $1 $4"; shift 3; echo "$# $1"; shift; echo "$# [$1]"')" \
    "5 4 8
4 5 8
1 8
0 []"

check "set after a shift replaces every parameter" \
    "$(run 'set -- a b c d e f; shift; set -- "$@" g; echo "$# $1 $6"; shift; set -- x y; echo "$# $1 $2 ${3-unset}"')" \
    "6 b g
2 x y unset"

check "shift 0 and shift beyond the count" \
    "$(run 'set -- a b c; shift; shift 0; echo "$# $*"; shift 5; echo "rc=$? $# $*"; shift 2; echo "rc=$? $#"; shift; echo "rc=$?"')" \
    "2 b c
shift: invalid argument: shift count out of range
rc=1 2 b c
rc=0 0
shift: invalid argument: shift count out of range
rc=1"

check "shifts in nested functions keep each scope separate" \
    "$(run 'outer() { shift; inner p q r s; echo "outer: $# $*"; }
inner() { shift 3; echo "inner: $# $*"; }
set -- a b c d e; shift; outer 1 2 3 4; echo "top: $# $*"')" \
    "inner: 1 s
outer: 3 2 3 4
top: 4 b c d e"

check "getopts after a shift reads the shifted parameters" \
    "$(run 'set -- skip -a -b val rest; shift; while getopts ab: o; do printf "%s%s " "$o" "${OPTARG-}"; done; shift $((OPTIND - 1)); echo "| $# $1"')" \
    "a bval | 1 rest"

# A shift loop over N parameters must take time in proportion to N. Shift used to
# erase the first element of the storage, so 16 times the parameters took about 75
# times as long. Compare two runs on this machine by child CPU time.
shift_loop_ratio() {
    python3 -c '
import resource, subprocess, sys
def child_cpu_seconds():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime
def run(count):
    script = "set -- $(seq 1 %d); n=0; while [ $# -gt 0 ]; do n=$((n+1)); %s; done; echo $n" % (count, sys.argv[2])
    best = None
    for _ in range(3):
        start = child_cpu_seconds()
        out = subprocess.run([sys.argv[1], "--no-config", "-c", script], check=True, capture_output=True, text=True).stdout
        elapsed = child_cpu_seconds() - start
        if out.strip() != str(count):
            sys.exit("wrong count " + out)
        best = elapsed if best is None else min(best, elapsed)
    return best
print("%.2f" % (run(48000) / run(3000)))' "$CJSH_PATH" "$1"
}

for body in 'shift' 'f "$1"; shift'; do
    ratio=$(shift_loop_ratio "f() { :; }; $body")
    printf 'ratio for "%s": %s\n' "$body" "$ratio"
    if python3 -c 'import sys; sys.exit(0 if float(sys.argv[1]) <= 32 else 1)' "$ratio"; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: a loop of "%s" over 48,000 parameters takes %s times as long as over 3,000 (limit 32)\n' \
            "$body" "$ratio"
        FAILED=$((FAILED + 1))
    fi
done

printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
