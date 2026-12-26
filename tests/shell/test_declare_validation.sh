#!/usr/bin/env sh

# test_declare_validation.sh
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

echo "Test: declare/typeset validation and diagnostics..."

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

run_expect_fail() {
    desc=$1
    cmd=$2
    pattern=$3

    out=$("$CJSH_PATH" -c "$cmd" 2>&1)
    status=$?

    if [ "$status" -ne 0 ] && printf "%s" "$out" | grep -Fq -- "$pattern"; then
        pass_test "$desc"
    else
        clean_out=$(printf "%s" "$out" | tr '\n' ' ')
        fail_test "$desc (status=$status, out=$clean_out)"
    fi
}

run_expect_posix_fail() {
    desc=$1
    cmd=$2
    pattern=$3

    out=$("$CJSH_PATH" --posix -c "$cmd" 2>&1)
    status=$?

    if [ "$status" -ne 0 ] && printf "%s" "$out" | grep -Fq -- "$pattern"; then
        pass_test "$desc"
    else
        clean_out=$(printf "%s" "$out" | tr '\n' ' ')
        fail_test "$desc (status=$status, out=$clean_out)"
    fi
}

run_expect_output() {
    desc=$1
    cmd=$2
    expected=$3

    out=$("$CJSH_PATH" -c "$cmd" 2>/dev/null)
    status=$?

    if [ "$status" -eq 0 ] && [ "$out" = "$expected" ]; then
        pass_test "$desc"
    else
        fail_test "$desc (status=$status, out=$out, expected=$expected)"
    fi
}

run_expect_output_contains() {
    desc=$1
    cmd=$2
    pattern=$3

    out=$("$CJSH_PATH" -c "$cmd" 2>&1)
    status=$?

    if [ "$status" -eq 0 ] && printf "%s" "$out" | grep -Fq -- "$pattern"; then
        pass_test "$desc"
    else
        clean_out=$(printf "%s" "$out" | tr '\n' ' ')
        fail_test "$desc (status=$status, out=$clean_out)"
    fi
}

run_expect_fail "declare rejects unknown option" "declare -z var=1" "invalid option: -z"
run_expect_fail "typeset rejects unknown option" "typeset -z var=1" "invalid option: -z"
run_expect_fail "declare rejects +g" "declare +g var" "invalid option: +g"
run_expect_fail "declare rejects +p" "declare +p var" "invalid option: +p"
run_expect_fail "declare rejects +f" "declare +f fn" "invalid option: +f"
run_expect_fail "declare rejects +F" "declare +F fn" "invalid option: +F"
run_expect_fail "declare cannot unset readonly attribute" "readonly var=1; declare +r var" \
    "var: readonly variable"
run_expect_fail "declare cannot unset array attribute" "arr=(1); declare +a arr" \
    "cannot destroy array variables in this way"
run_expect_fail "declare cannot unset an associative array attribute" "declare -A arr; declare +A arr" \
    "cannot destroy array variables in this way"
run_expect_fail "declare rejects conflicting array attributes" "declare -aA arr" \
    "cannot combine indexed and associative array attributes"
run_expect_fail "declare rejects a nameref array" "declare -nA arr" \
    "cannot combine nameref and array attributes"
run_expect_output "declare -fx exports a function and returns 0" \
    'f() { echo hi; }; declare -fx f; printf "rc=%d|" "$?"; declare -Fx | grep -F "declare -fx f" | tr -d "\n"; printf "|"; declare -f +x f; printf "rc2=%d|" "$?"; declare -Fx | grep -F "declare -fx f" || printf "cleared"' \
    "rc=0|declare -fx f|rc2=0|cleared"
run_expect_output "declare -fx returns 1 for a missing function" \
    'declare -fx missing_exported_fn 2>/dev/null; printf "%d" "$?"' \
    "1"
BASH_CHILD_BIN=""
if [ -x /opt/homebrew/bin/bash ]; then
    BASH_CHILD_BIN=/opt/homebrew/bin/bash
elif command -v bash >/dev/null 2>&1; then
    BASH_CHILD_BIN=$(command -v bash)
fi
if [ -n "$BASH_CHILD_BIN" ]; then
    out=$("$CJSH_PATH" --no-config --dialect bash -c "
        f_brace() { echo hi; }
        f_sub() ( echo sub )
        f_hdoc() {
            cat <<'EOF'
hello
EOF
        }
        declare -fx f_brace f_sub f_hdoc
        '$BASH_CHILD_BIN' -c 'f_brace; f_sub; f_hdoc'
    " 2>&1)
    status=$?
    expected=$(printf 'hi\nsub\nhello')
    if [ "$status" -eq 0 ] && [ "$out" = "$expected" ]; then
        pass_test "declare -fx exports brace, subshell, and here-doc functions to child bash"
    else
        fail_test "declare -fx child bash execution (status=$status, out=$out)"
    fi
fi
run_expect_fail "declare function mode rejects -g combination" "declare -fg fn" "incompatible option combination for function mode"

run_expect_fail "declare rejects invalid assignment identifier" "declare 1bad=value" "invalid variable name"
run_expect_fail "declare rejects invalid bare identifier" "declare bad-name" "invalid variable name"
run_expect_output_contains "declare accepts an indexed target without assignment" \
    "declare arr[1]; declare -p arr" "declare -a arr"
run_expect_fail "declare -p rejects invalid identifier" "declare -p bad-name" "invalid variable name"
run_expect_fail "declare -p reports missing variable" "declare -p DOES_NOT_EXIST_123" "not found"

run_expect_fail "declare rejects malformed array literal" "declare -a arr=( one two" "unterminated array assignment"
run_expect_fail "declare rejects an operator in the text of an array" "declare -a 'arr=(a; b)'" \
    "arr: unexpected token"
run_expect_fail "declare does not run a command in the text of an array" \
    "declare -a 'arr=(\$(echo ran >&2))'" "an array value cannot run a command"
run_expect_fail "declare rejects invalid array literal index" "declare -a arr= ( [@]=1 )" "unexpected token '('"

run_expect_fail "declare -f reports missing function" "declare -f missing_function_123" "function not found"
out=$("$CJSH_PATH" -c "declare -F missing_function_123" 2>&1)
status=$?
if [ "$status" -eq 1 ] && [ -z "$out" ]; then
    pass_test "declare -F returns 1 silently for missing function"
else
    fail_test "declare -F reports missing function (status=$status, out=$out)"
fi

run_expect_posix_fail "declare blocked by POSIX validator" "declare posix_var=1" "POSIX011"
run_expect_posix_fail "typeset blocked by POSIX validator" "typeset posix_var=1" "POSIX011"
run_expect_posix_fail "declare blocked at runtime in compound command" "if true; then declare posix_rt=1; fi" "'declare' is disabled in POSIX mode"
run_expect_posix_fail "typeset blocked at runtime in compound command" "if true; then typeset posix_rt=1; fi" "'typeset' is disabled in POSIX mode"

run_expect_output "declare assigns scalar values" 'declare scalar_ok=ready; printf "%s" "$scalar_ok"' "ready"
run_expect_output "typeset aliases declare assignment" 'typeset alias_ok=works; printf "%s" "$alias_ok"' "works"
run_expect_output_contains "declare -f prints known functions" "f_decl_test() { :; }; declare -f f_decl_test" "f_decl_test () "
run_expect_output_contains "declare help lists its array attributes" "declare --help" "-A declare associative arrays"

echo ""
echo "Declare Validation Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
