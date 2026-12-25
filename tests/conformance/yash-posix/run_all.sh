#!/bin/sh

# run_all.sh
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

# Run the yash POSIX (-p) test files against one shell.
# Usage: run_all.sh LABEL TESTEE
#   LABEL   name of the result directory under $WORK
#   TESTEE  absolute path of the shell to test. For cjsh, pass a wrapper that sets HOME.
# Environment: YASH_SRC (yash checkout, default ~/Documents/GitHub/yash), WORK (default /tmp/cjsh-yash).
set -u
label=$1; testee=$2
YASH_SRC=${YASH_SRC:-$HOME/Documents/GitHub/yash}
WORK=${WORK:-/tmp/cjsh-yash}
here=$(cd "$(dirname "$0")" && pwd)
base=$WORK/base
if [ ! -x "$base/resetsig" ]; then
    rm -rf "$base"; mkdir -p "$WORK"; cp -R "$YASH_SRC/tests" "$base"
    # resetsig.c includes ../siglist.h. In the copy, that file is in $WORK.
    cp "$YASH_SRC/siglist.h" "$WORK/siglist.h"
    (cd "$base" && cc -O1 -o checkfg checkfg.c && cc -O1 -o ptwrap ptwrap.c && cc -O1 -I"$YASH_SRC" -o resetsig resetsig.c) || exit 1
fi
d=$WORK/$label
rm -rf "$d"; cp -R "$base" "$d"; mkdir -p "$WORK/home"; cd "$d" || exit 1
yash_jobs=${CJSH_YASH_JOBS:-6}
ls *-p.tst | WORK=$WORK xargs -P "$yash_jobs" -n 1 "$here/one.sh" "$testee"
# The suite expects yash to fail some checks. A shell that meets one passes it.
ok=$(cat *-p.trs 2>/dev/null | grep -c -e '^%%% OK\[' -e '^%%% ERROR\[PASSED_UNEXPECTEDLY\]')
err=$(cat *-p.trs 2>/dev/null | grep '^%%% ERROR\[' | grep -vc '^%%% ERROR\[PASSED_UNEXPECTEDLY\]')
skip=$(cat *-p.trs 2>/dev/null | grep -c '^%%% SKIPPED')
missing=$(for f in *-p.tst; do [ -f "${f%.tst}.trs" ] || echo "$f"; done | wc -l | tr -d ' ')
echo "$label ok=$ok error=$err skipped=$skip missing_trs=$missing"
