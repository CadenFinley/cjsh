#!/usr/bin/env sh
# test_missing_pwd.sh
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

echo "Test: resilience when the working directory vanishes"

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

ensure_cjsh_available() {
    if [ ! -x "$CJSH_PATH" ]; then
        fail_test "cjsh binary not found at $CJSH_PATH"
        return 1
    fi
    return 0
}

run_in_deleted_directory() {
    tmp_dir=$(mktemp -d 2>/dev/null)
    if [ -z "$tmp_dir" ] || [ ! -d "$tmp_dir" ]; then
        return 1
    fi

    (
        cd "$tmp_dir" || exit 1
        mkdir ghost && cd ghost || exit 2
        deleted_pwd=$(pwd)
        rm -rf "$tmp_dir" || exit 3
        DELETED_DIR_PATH="$deleted_pwd" "$@"
    )

    return $?
}

scenario_echo_ready() {
    output=$("$CJSH_PATH" -c 'echo READY' 2>&1) || return 10
    printf "%s\n" "$output" | grep -q '^READY$' || return 11
}

scenario_cd_and_pwd() {
    output=$("$CJSH_PATH" -c 'cd / && pwd' 2>&1) || return 20
    [ "$output" = "/" ] || return 21
}

scenario_pwd_only() {
    output=$("$CJSH_PATH" -c 'pwd' 2>&1) || return 30
    if [ -n "$DELETED_DIR_PATH" ]; then
        [ "$output" = "$DELETED_DIR_PATH" ] || return 31
    fi
}

scenario_pwd_physical_deleted() (
    tmp_home=$(mktemp -d) || exit 1
    tmp_base=$(mktemp -d) || exit 1
    trap 'rm -rf "$tmp_home" "$tmp_base"' EXIT
    for mode in "" "--dialect bash" "--posix"; do
        out_file="$tmp_home/out"
        err_file="$tmp_home/err"
        HOME="$tmp_home" "$CJSH_PATH" --no-config $mode -c "
            mkdir -p '$tmp_base/g' && cd '$tmp_base/g' && rmdir '$tmp_base/g' && pwd -P
        " >"$out_file" 2>"$err_file"
        rc=$?
        if [ "$rc" -ne 1 ] || [ -s "$out_file" ] || [ ! -s "$err_file" ]; then
            exit 1
        fi
    done
)

scenario_pwd_logical_deleted_by_dialect() (
    tmp_home=$(mktemp -d) || exit 1
    tmp_base=$(mktemp -d) || exit 1
    trap 'rm -rf "$tmp_home" "$tmp_base"' EXIT
    for mode in "" "--dialect bash"; do
        out=$(HOME="$tmp_home" "$CJSH_PATH" --no-config $mode -c "
            mkdir -p '$tmp_base/g' && cd '$tmp_base/g' || exit 2
            expected=\$(pwd -L)
            rmdir '$tmp_base/g' || exit 3
            a=\$(pwd) || exit 4
            b=\$(pwd -L) || exit 5
            unset PWD
            c=\$(pwd) || exit 6
            [ \"\$a\" = \"\$expected\" ] && [ \"\$b\" = \"\$expected\" ] && [ \"\$c\" = \"\$expected\" ]
        " 2>/dev/null) || exit 1
        [ -z "$out" ] || exit 1
    done
    for cmd in "pwd" "pwd -L" "pwd -P"; do
        out_file="$tmp_home/posix_out"
        err_file="$tmp_home/posix_err"
        HOME="$tmp_home" "$CJSH_PATH" --no-config --posix -c "
            mkdir -p '$tmp_base/g' && cd '$tmp_base/g' && rmdir '$tmp_base/g' && $cmd
        " >"$out_file" 2>"$err_file"
        rc=$?
        if [ "$rc" -ne 1 ] || [ -s "$out_file" ] || [ ! -s "$err_file" ]; then
            exit 1
        fi
    done
)

test_noninteractive_command_after_cwd_removal() {
    TEST_NAME="non-interactive command still runs after cwd deletion"

    run_in_deleted_directory scenario_echo_ready

    if [ $? -eq 0 ]; then
        pass_test "$TEST_NAME"
    else
        fail_test "$TEST_NAME"
    fi
}

test_change_directory_and_pwd_after_cwd_removal() {
    TEST_NAME="can cd away from deleted cwd and run pwd"

    run_in_deleted_directory scenario_cd_and_pwd

    if [ $? -eq 0 ]; then
        pass_test "$TEST_NAME"
    else
        fail_test "$TEST_NAME"
    fi
}

test_pwd_in_deleted_dir() {
    TEST_NAME="pwd reports previous location even when directory is gone"

    run_in_deleted_directory scenario_pwd_only

    if [ $? -eq 0 ]; then
        pass_test "$TEST_NAME"
    else
        fail_test "$TEST_NAME"
    fi
}

# pwd -L prints the logical path that the shell keeps. A change to PWD does not affect it,
# as in bash, dash, ksh, and zsh.
test_logical_pwd_fallback() (
    tmp_dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$tmp_dir"' EXIT
    cd "$tmp_dir" || exit 1
    mkdir physical || exit 1
    ln -s physical .logical || exit 1
    physical=$(cd physical && pwd -P) || exit 1
    logical=$(pwd -P)/.logical
    cd "$logical" || exit 1

    actual=$(LOGICAL="$logical" "$CJSH_PATH" -c '
        PWD=$LOGICAL
        pwd -L
        pwd -P
        pwd --physical --logical --
        PWD=$LOGICAL/.
        pwd -L
        PWD=relative
        pwd -L
        unset PWD
        pwd -L
    ') || exit 1
    expected=$(printf '%s\n' "$logical" "$physical" "$logical" "$logical" "$logical" "$logical")
    [ "$actual" = "$expected" ]
)

if ensure_cjsh_available; then
    test_noninteractive_command_after_cwd_removal
    test_change_directory_and_pwd_after_cwd_removal
    test_pwd_in_deleted_dir
    if scenario_pwd_physical_deleted; then
        pass_test "pwd -P fails with stderr and no stdout in a deleted directory"
    else
        fail_test "pwd -P fails with stderr and no stdout in a deleted directory"
    fi
    if scenario_pwd_logical_deleted_by_dialect; then
        pass_test "pwd and pwd -L keep last path without --posix and fail with --posix"
    else
        fail_test "pwd and pwd -L keep last path without --posix and fail with --posix"
    fi
    if test_logical_pwd_fallback; then
        pass_test "pwd keeps the logical path when PWD changes"
    else
        fail_test "pwd keeps the logical path when PWD changes"
    fi
fi

echo ""
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
exit $TESTS_FAILED
