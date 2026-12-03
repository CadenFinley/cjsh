#!/bin/sh

# test_forked_child_errors.sh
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

# An error in a command substitution ends its forked child. The error must not unwind
# into the child's copy of the parent shell: that printed the error twice, and on
# x86_64 release builds the child crashed with SIGSEGV (status 139).
CJSH=${1:-./build/release/cjsh}
passed=0
failed=0
for dialect in "" --posix; do
    label=${dialect:-native}
    expected=1
    [ -n "$dialect" ] && expected=2
    out=$("$CJSH" --no-config --no-system-paths $dialect \
        -c 'set -u; x=$(echo $y); echo "status=$?"' 2>"${TMPDIR:-/tmp}/cjsh-child-err.$$")
    count=$(grep -c 'parameter not set' "${TMPDIR:-/tmp}/cjsh-child-err.$$")
    rm -f "${TMPDIR:-/tmp}/cjsh-child-err.$$"
    if [ "$out" = "status=$expected" ] && [ "$count" -eq 1 ]; then
        passed=$((passed + 1))
    else
        printf 'FAIL: %s: set -u in a command substitution (output <%s>, %s error lines)\n' \
            "$label" "$out" "$count"
        failed=$((failed + 1))
    fi
done
printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$passed" "$failed"
[ "$failed" -eq 0 ]
