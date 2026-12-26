#!/usr/bin/env sh

# test_mapfile.sh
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


# mapfile reads input in blocks. These cases check that it consumes the same bytes as
# Bash 5.3: a count or a callback must leave the remaining input for the next reader.

if [ -n "$CJSH" ]; then
    CJSH_PATH="$CJSH"
else
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

echo "Test: mapfile input handling..."

PASSED=0
FAILED=0
WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-mapfile.XXXXXX") || exit 1
trap 'rm -rf "$WORK_DIR"' EXIT INT TERM
cd "$WORK_DIR" || exit 1

printf 'l1\nl2\nl3\nl4\nl5\nl6\nl7\n' > seven
printf 'a\r\nb\r\n' > crlf
printf 'x\ny\nlast' > nonl
: > empty
printf 'n1\000n2\000n3\000' > nul
# Records that cross the 8192-byte read block.
awk 'BEGIN { for (i = 0; i < 3000; i++) print "line" i }' > many
awk 'BEGIN { s = ""; for (i = 0; i < 20000; i++) s = s "x"; print s; print "tail" }' > long

check() {
    actual=$("$CJSH_PATH" --no-config -c "$3" 2>&1 < /dev/null)
    if [ "$actual" = "$2" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: %s\n  expected: <%s>\n  actual:   <%s>\n' "$1" "$2" "$actual"
        FAILED=$((FAILED + 1))
    fi
}

check "count leaves the file offset after the last record" "<l1><l2><l3><l4><l5><l6><l7>" \
    '{ mapfile -t -n 2 a; IFS= read -r r; mapfile -t b; printf "<%s>" "${a[@]}" "$r" "${b[@]}"; } < seven'
check "count leaves the rest of the file for cat" "l4
l5
l6
l7" '{ mapfile -n 3 a; cat; } < seven'
check "count stops after the first read block" "1500:1500:line1499:line1500" \
    '{ mapfile -t -n 1500 a; mapfile -t b; printf "%s:%s:%s:%s" "${#a[@]}" "${#b[@]}" "${a[1499]}" "${b[0]}"; } < many'
check "mapfile reads after read" "<l1><l2><l3><l4><l5><l6><l7>" \
    '{ IFS= read -r first; mapfile -t rest; printf "<%s>" "$first" "${rest[@]}"; } < seven'
check "read and mapfile alternate" "<l1><l2><l3><l4><l5><l6><l7>" \
    '{ IFS= read -r first; mapfile -t -n 2 mid; IFS= read -r nxt; mapfile -t rest; printf "<%s>" "$first" "${mid[@]}" "$nxt" "${rest[@]}"; } < seven'
check "count leaves the rest of a pipe for cat" "<l1><l2>l3
l4
l5
l6
l7" 'cat seven | { mapfile -t -n 2 a; printf "<%s>" "${a[@]}"; cat; }'
check "pipe to end of input" "<l1><l2><l3><l4><l5><l6><l7>" \
    'cat seven | { mapfile -t a; printf "<%s>" "${a[@]}"; }'
check "callback reads the same file" "[1 l2 l3][3 l5 l6]<l1><l2><l4><l5><l7>" \
    'cb() { IFS= read -r got; printf "[%s %s %s]" "$1" "$2" "$got"; }; { mapfile -t -C cb -c 2 a; printf "<%s>" "${a[@]}"; } < seven'
check "callback reads the same pipe" "[1 l2 l3][3 l5 l6]<l1><l2><l4><l5><l7>" \
    'cb() { IFS= read -r got; printf "[%s %s %s]" "$1" "$2" "$got"; }; cat seven | { mapfile -t -C cb -c 2 a; printf "<%s>" "${a[@]}"; }'
check "callback quantum" "[2 l3][5 l6]<l1><l2><l3><l4><l5><l6><l7>" \
    'cb() { printf "[%s %s]" "$1" "$2"; }; mapfile -t -C cb -c 3 a < seven; printf "<%s>" "${a[@]}"'
check "descriptor option with count" "<l1><l2><l3>" \
    'exec 3< seven; mapfile -t -u 3 -n 2 a; IFS= read -r -u 3 z; exec 3<&-; printf "<%s>" "${a[@]}" "$z"'
check "skip and origin" "<l3><l4><0><1><5><6><7><8><9><10><11>" \
    'mapfile -t -s 2 -n 2 a < seven; printf "<%s>" "${a[@]}"; mapfile -t -O 5 a < seven; printf "<%s>" "${!a[@]}"'
check "strip keeps carriage returns" "2:2" \
    'mapfile -t a < crlf; printf "%s:%s" "${#a[0]}" "${#a[1]}"'
check "final record without a delimiter" "<x><y><last><x
><y
><last>" 'mapfile -t a < nonl; printf "<%s>" "${a[@]}"; mapfile a < nonl; printf "<%s>" "${a[@]}"'
check "empty file" "n=0" 'mapfile -t a < empty; printf "n=%s" "${#a[@]}"'
check "NUL delimiter" "<n1><n2><n3>" 'mapfile -t -d "" a < nul; printf "<%s>" "${a[@]}"'
check "comma delimiter" "<p><q><r
>" 'mapfile -t -d , a <<< "p,q,r"; printf "<%s>" "${a[@]}"'
check "record longer than a read block" "2:20000:tail" \
    'mapfile -t a < long; printf "%s:%s:%s" "${#a[@]}" "${#a[0]}" "${a[1]}"'
check "callback runs before element assignment" "[0 l1 UNSET][1 l2 UNSET]<l1><l2>" \
    'cb() { printf "[%s %s %s]" "$1" "$2" "${a[$1]-UNSET}"; }; mapfile -t -n 2 -c 1 -C cb a < seven; printf "<%s>" "${a[@]}"'
check "callback runs before assignment with origin and quantum" "[11 l2 UNSET]<l1><l2><l3>" \
    'cb() { printf "[%s %s %s]" "$1" "$2" "${a[$1]-UNSET}"; }; mapfile -t -n 3 -O 10 -c 2 -C cb a < seven; printf "<%s>" "${a[@]}"'
check "assignment after callback overwrites callback write" "<l1>" \
    'cb() { a[$1]=override; }; mapfile -t -n 1 -c 1 -C cb a < seven; printf "<%s>" "${a[@]}"'

printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
