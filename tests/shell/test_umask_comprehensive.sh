#!/usr/bin/env sh

# test_umask_comprehensive.sh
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

echo "Test: umask comprehensive..."
TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-umask.XXXXXX")
trap 'rm -rf "$TEST_TMPDIR"' EXIT INT TERM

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

ORIGINAL_UMASK=$(umask)

OUT=$("$CJSH_PATH" -c "umask")
if [ -z "$OUT" ]; then
    fail_test "umask get current value"
else
    pass_test "umask get current value"
fi

"$CJSH_PATH" -c "umask 0022; touch '$TEST_TMPDIR/test_umask_file1'; ls -l '$TEST_TMPDIR/test_umask_file1'" >/dev/null 2>&1
if [ -f "$TEST_TMPDIR/test_umask_file1" ]; then
    PERMS=$(ls -l "$TEST_TMPDIR/test_umask_file1" | awk '{print $1}')
    rm -f "$TEST_TMPDIR/test_umask_file1"
    if echo "$PERMS" | grep -q "rw-r--r--"; then
        pass_test "umask set octal value 0022"
    else
        fail_test "umask set octal value 0022 (got permissions: $PERMS)"
    fi
else
    fail_test "umask set octal value 0022 (file not created)"
fi

"$CJSH_PATH" -c "umask 022; touch '$TEST_TMPDIR/test_umask_file2'; ls -l '$TEST_TMPDIR/test_umask_file2'" >/dev/null 2>&1
if [ -f "$TEST_TMPDIR/test_umask_file2" ]; then
    PERMS=$(ls -l "$TEST_TMPDIR/test_umask_file2" | awk '{print $1}')
    rm -f "$TEST_TMPDIR/test_umask_file2"
    if echo "$PERMS" | grep -q "rw-r--r--"; then
        pass_test "umask set 3-digit octal"
    else
        fail_test "umask set 3-digit octal (got permissions: $PERMS)"
    fi
else
    fail_test "umask set 3-digit octal (file not created)"
fi

"$CJSH_PATH" -c "umask 0077; touch '$TEST_TMPDIR/test_umask_file3'; ls -l '$TEST_TMPDIR/test_umask_file3'" >/dev/null 2>&1
if [ -f "$TEST_TMPDIR/test_umask_file3" ]; then
    PERMS=$(ls -l "$TEST_TMPDIR/test_umask_file3" | awk '{print $1}')
    rm -f "$TEST_TMPDIR/test_umask_file3"
    if echo "$PERMS" | grep -q "rw-------"; then
        pass_test "umask restrictive 0077"
    else
        fail_test "umask restrictive 0077 (got permissions: $PERMS)"
    fi
else
    fail_test "umask restrictive 0077 (file not created)"
fi

OUT=$("$CJSH_PATH" -c "umask -S" 2>&1)
if [ $? -eq 0 ]; then
    if echo "$OUT" | grep -q "[ugoa]"; then
        pass_test "umask -S symbolic output"
    else
        fail_test "umask -S format different than expected (got '$OUT')"
    fi
else
    fail_test "umask -S not supported"
fi

OUT=$("$CJSH_PATH" --no-config -c "umask 0077; umask -p; umask -p -S; umask 0022; umask -S" 2>&1)
if [ "$OUT" = "umask 0077
umask -S u=rwx,g=,o=
u=rwx,g=rx,o=rx" ]; then
    pass_test "umask -p emits reusable octal and symbolic values"
else
    fail_test "umask -p output or state transition (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "umask 0027; umask")
if echo "$OUT" | grep -q "0027\|027"; then
    pass_test "umask preserves value"
else
    fail_test "umask preserves value (got '$OUT')"
fi

"$CJSH_PATH" -c "umask 0999" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    pass_test "umask rejects invalid octal (0999)"
else
    fail_test "umask should reject 0999"
fi

"$CJSH_PATH" -c "umask 089" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    pass_test "umask rejects non-octal characters"
else
    fail_test "umask should reject 089"
fi

OUT=$("$CJSH_PATH" -c "umask u=rwx,g=rx,o=rx; umask" 2>&1)
if [ $? -eq 0 ]; then
    if echo "$OUT" | grep -q "0022\|022"; then
        pass_test "umask symbolic mode u=rwx,g=rx,o=rx"
    else
        fail_test "umask symbolic mode format differs (got '$OUT', expected '0022')"
    fi
else
    fail_test "umask symbolic mode not supported"
fi

OUT=$("$CJSH_PATH" -c "umask u=rwx,g=,o=; umask" 2>&1)
if [ $? -eq 0 ]; then
    if echo "$OUT" | grep -q "0077\|077"; then
        pass_test "umask symbolic mode u=rwx,g=,o="
    else
        fail_test "umask symbolic mode restrictive differs (got '$OUT', expected '0077')"
    fi
else
    fail_test "umask symbolic mode restrictive not supported"
fi

"$CJSH_PATH" -c "umask 0022; mkdir '$TEST_TMPDIR/test_umask_dir1'" >/dev/null 2>&1
if [ -d "$TEST_TMPDIR/test_umask_dir1" ]; then
    PERMS=$(ls -ld "$TEST_TMPDIR/test_umask_dir1" | awk '{print $1}')
    rmdir "$TEST_TMPDIR/test_umask_dir1"
    if echo "$PERMS" | grep -q "rwxr-xr-x"; then
        pass_test "umask applies to directory creation"
    else
        fail_test "umask directory creation (got permissions: $PERMS)"
    fi
else
    fail_test "umask directory not created"
fi

touch "$TEST_TMPDIR/test_umask_exist"
chmod 777 "$TEST_TMPDIR/test_umask_exist"
"$CJSH_PATH" -c "umask 0077; chmod 777 '$TEST_TMPDIR/test_umask_exist'" >/dev/null 2>&1
PERMS=$(ls -l "$TEST_TMPDIR/test_umask_exist" | awk '{print $1}')
rm -f "$TEST_TMPDIR/test_umask_exist"
if echo "$PERMS" | grep -q "rwxrwxrwx"; then
    pass_test "umask doesn't affect existing files"
else
    fail_test "umask affected existing file (got: $PERMS)"
fi

OUT=$("$CJSH_PATH" -c "umask 0; umask")
if echo "$OUT" | grep -q "^0*$"; then
    pass_test "umask 0 (most permissive)"
else
    fail_test "umask 0 (got '$OUT')"
fi

"$CJSH_PATH" -c "umask 0022" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass_test "umask exit status on success"
else
    fail_test "umask exit status on success"
fi

"$CJSH_PATH" -c "umask ''" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    pass_test "umask rejects empty argument"
else
    fail_test "umask should reject empty argument"
fi

# A clause may chain operators, and each keeps the clause's who (bash and dash agree).
OUT=$("$CJSH_PATH" -c "umask 077; umask u=r+w; umask; umask 000; umask a=rx,u+w; umask" 2>&1)
if [ "$OUT" = "0177
0022" ]; then
    pass_test "umask chained operators keep the who of the clause"
else
    fail_test "umask chained operators (got '$OUT')"
fi

for dialect in native posix; do
    set --
    if [ "$dialect" = posix ]; then
        set -- --posix
    fi
    if OUT=$("$CJSH_PATH" "$@" --no-config -c '
        umask 0177 && umask g=u,o=g && umask &&
        umask 0177 && umask g+u,o+rwx-u && umask u=o && umask || exit 1
        if umask g=u,o=gr 2>/dev/null; then exit 1; fi
        umask
    ' 2>&1) && [ "$OUT" = "0111
0616
0616" ]; then
        pass_test "umask copies permissions in $dialect mode"
    else
        fail_test "umask permission copies in $dialect mode (got '$OUT')"
    fi
done

"$CJSH_PATH" -c "umask u=r," >/dev/null 2>&1
if [ $? -ne 0 ]; then
    pass_test "umask rejects a trailing comma"
else
    fail_test "umask should reject a trailing comma"
fi

for mode in "" --posix "--dialect bash"; do
    OUT=$("$CJSH_PATH" --no-config $mode -c 'umask 1022; echo "s=$?"; umask 7777; echo "s=$?"; umask 10000 2>/dev/null; echo "s=$?"')
    if [ "$OUT" = "$(printf 's=0\ns=0\ns=1')" ]; then
        pass_test "umask accepts four octal digits (${mode:-native})"
    else
        fail_test "umask with four octal digits returned '$OUT' (${mode:-native})"
    fi
done

OUT=$("$CJSH_PATH" --no-config --dialect bash -c 'umask -S 077; umask -S u=rwx,g=rx,o=rx; umask')
if [ "$OUT" = "$(printf 'u=rwx,g=,o=\nu=rwx,g=rx,o=rx\n0022')" ]; then
    pass_test "umask -S with a mode prints the new mask in the bash dialect"
else
    fail_test "umask -S with a mode returned '$OUT' in the bash dialect"
fi

OUT=$("$CJSH_PATH" --no-config --posix -c 'umask -S 077; umask')
if [ "$OUT" = "0077" ]; then
    pass_test "umask -S with a mode prints nothing in POSIX mode"
else
    fail_test "umask -S with a mode returned '$OUT' in POSIX mode"
fi

for mode in "" --posix "--dialect bash"; do
    out_file="$TEST_TMPDIR/umask_ver_out"
    err_file="$TEST_TMPDIR/umask_ver_err"
    "$CJSH_PATH" --no-config $mode -c 'umask --version' >"$out_file" 2>"$err_file"
    rc=$?
    if [ "$rc" -eq 2 ] && [ ! -s "$out_file" ] && [ -s "$err_file" ]; then
        pass_test "umask --version fails with status 2 (${mode:-native})"
    else
        fail_test "umask --version returned status $rc (${mode:-native})"
    fi
done

umask "$ORIGINAL_UMASK"

echo ""
echo "Umask Comprehensive Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
