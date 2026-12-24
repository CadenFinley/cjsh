#!/usr/bin/env sh

# test_pipeline.sh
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

if [ -n "$CJSH" ]; then CJSH_PATH="$CJSH"; else CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"; fi
echo "Test: pipelines..."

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

OUTPUT=$("$CJSH_PATH" -c "printf 'hello' | sed s/hello/world/ | wc -c")
OUTPUT=$(echo "$OUTPUT" | tr -d '[:space:]')
if [ "$OUTPUT" = "5" ]; then
  pass_test "basic pipeline"
else
  fail_test "basic pipeline - expected '5', got '$OUTPUT'"
  exit 1
fi

for mode in '' --posix; do
    if OUTPUT=$(printf parent | "$CJSH_PATH" $mode -c '
        printf pipe | printf "<%s>" "$(cat)" </dev/null | printf "[%s]" "$(cat)"
        printf "/%s" "$(cat)"
        command exec 0<&-
        printf closed | printf "/%s" "$(cat)"
    ') && [ "$OUTPUT" = '[<pipe>]/parent/closed' ]; then
        pass_test "pipeline substitutions read each stage input (${mode:-native})"
    else
        fail_test "pipeline substitutions expected '[<pipe>]/parent/closed', got '$OUTPUT' (${mode:-native})"
    fi
done

if OUTPUT=$("$CJSH_PATH" -c '
    ulimit -n 16 || exit 1
    true | true | true | true | true | true | true | true | true && exit 1
    printf recovered | cat
' 2>/dev/null) && [ "$OUTPUT" = recovered ]; then
    pass_test "pipeline releases descriptors after pipe creation fails"
else
    fail_test "short pipeline failed after the shell reached its descriptor limit"
fi

"$CJSH_PATH" -c "! true" >/dev/null 2>&1
EXIT_CODE=$?
if [ "$EXIT_CODE" -eq 1 ]; then
    pass_test "! true yields exit 1"
else
    fail_test "! true should exit 1 but exited $EXIT_CODE"
fi

"$CJSH_PATH" -c "! false" >/dev/null 2>&1
EXIT_CODE=$?
if [ "$EXIT_CODE" -eq 0 ]; then
    pass_test "! false yields exit 0"
else
    fail_test "! false should exit 0 but exited $EXIT_CODE"
fi

"$CJSH_PATH" -c "! true | false" >/dev/null 2>&1
EXIT_CODE=$?
if [ "$EXIT_CODE" -eq 0 ]; then
    pass_test "! true | false yields exit 0"
else
    fail_test "! true | false should exit 0 but exited $EXIT_CODE"
fi

"$CJSH_PATH" -c "! false | true" >/dev/null 2>&1
EXIT_CODE=$?
if [ "$EXIT_CODE" -eq 1 ]; then
    pass_test "! false | true yields exit 1"
else
    fail_test "! false | true should exit 1 but exited $EXIT_CODE"
fi

NEGATED_OUTPUT=$("$CJSH_PATH" -c "! : >/dev/null" 2>&1)
EXIT_CODE=$?
if [ "$EXIT_CODE" -eq 1 ] && [ -z "$NEGATED_OUTPUT" ]; then
    pass_test "! : >/dev/null does not print runtime noise"
else
    fail_test "! : >/dev/null should be silent with exit 1 (exit=$EXIT_CODE, output='$NEGATED_OUTPUT')"
fi

NEGATED_OUTPUT=$("$CJSH_PATH" -c "! command -v command >/dev/null 2>&1" 2>&1)
EXIT_CODE=$?
if [ "$EXIT_CODE" -eq 1 ] && [ -z "$NEGATED_OUTPUT" ]; then
    pass_test "! command -v command >/dev/null 2>&1 does not print runtime noise"
else
    fail_test "! command -v command >/dev/null 2>&1 should be silent with exit 1 (exit=$EXIT_CODE, output='$NEGATED_OUTPUT')"
fi

PIPE_TMPDIR=$(mktemp -d)
trap 'rm -rf "$PIPE_TMPDIR"' EXIT

OUT=$("$CJSH_PATH" -c "
    f='$PIPE_TMPDIR/out.txt'
    /bin/echo first >\"\$f\"
    /bin/echo second >>\"\$f\"
    /bin/cat <\"\$f\"
")
EXPECTED_TWO="first
second"
if [ "$OUT" = "$EXPECTED_TWO" ]; then
    pass_test "redirected external commands via posix_spawn handle >, >>, and <"
else
    fail_test "redirected external commands expected two lines, got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c "
    f='$PIPE_TMPDIR/noclob.txt'
    /bin/echo keep >\"\$f\"
    set -C
    /bin/echo nope >\"\$f\" 2>/dev/null
    s1=\$?
    /bin/echo forced >|\"\$f\"
    s2=\$?
    printf '%s|%s|%s\n' \"\$s1\" \"\$s2\" \"\$(/bin/cat \"\$f\")\"
")
if [ "$OUT" = "1|0|forced" ]; then
    pass_test "redirected external commands honor noclobber and >| override"
else
    fail_test "redirected external commands noclobber check got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c "/bin/cat <'$PIPE_TMPDIR/does_not_exist' 2>/dev/null; echo \$?")
if [ "$OUT" = "1" ]; then
    pass_test "redirected external command error falls back cleanly with status 1"
else
    fail_test "redirected external command error expected status 1, got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c "
    val=world
    out='$PIPE_TMPDIR/pipe_out.txt'
    /bin/echo hello | /bin/sh -c 'read line; printf \"%s %s\\n\" \"\$line\" \"\$1\"' _ \"\$val\" >\"\$out\"
    /bin/cat \"\$out\"
")
if [ "$OUT" = "hello world" ]; then
    pass_test "downstream redirected and variable-bearing pipeline stage executes accurately"
else
    fail_test "downstream redirected pipeline stage got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c '
    echo -n hello | /bin/cat
    echo ""
    echo hi | /bin/sh -c "exit 1"
    printf "%s\n" "$PIPESTATUS"
    echo() { printf "fn:%s\n" "$1"; }
    echo over | /bin/cat
')
EXPECTED_INLINE="hello
0 1
fn:over"
if [ "$OUT" = "$EXPECTED_INLINE" ]; then
    pass_test "inline stage-0 echo handles -n, PIPESTATUS, and function overrides"
else
    fail_test "inline stage-0 echo pipeline got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c '
    set -u
    echo ok | /bin/echo "$UNSET_STAGE_VAR" 2>/dev/null
    echo "survived"
')
if [ "$OUT" = "survived" ]; then
    pass_test "set -u error in downstream pipeline stage does not abort parent"
else
    fail_test "set -u in downstream pipeline stage got '$OUT'"
fi

echo ""
echo "Pipeline Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
