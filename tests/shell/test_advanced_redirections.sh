#!/usr/bin/env sh

# test_advanced_redirections.sh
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

echo "Test: advanced redirection patterns..."
TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-adv-redir.XXXXXX")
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

OUT=$("$CJSH_PATH" -c "sh -c 'printf stdout; printf stderr >&2' &> '$TEST_TMPDIR/both_redirect'" 2>&1)
FILE_OUT=$(cat "$TEST_TMPDIR/both_redirect" 2>/dev/null)
rm -f "$TEST_TMPDIR/both_redirect"
if [ -z "$OUT" ] && [ "$FILE_OUT" = "stdoutstderr" ]; then
    pass_test "redirect both stdout and stderr with &>"
else
    fail_test "both redirect &> (stdout='$OUT', file='$FILE_OUT')"
fi

OUT=$("$CJSH_PATH" -c "sh -c 'printf stdout; printf stderr >&2' > '$TEST_TMPDIR/both_redirect2' 2>&1" 2>&1)
FILE_OUT=$(cat "$TEST_TMPDIR/both_redirect2" 2>/dev/null)
rm -f "$TEST_TMPDIR/both_redirect2"
if [ -z "$OUT" ] && [ "$FILE_OUT" = "stdoutstderr" ]; then
    pass_test "redirect both with >file 2>&1"
else
    fail_test "both redirect >file 2>&1 (stdout='$OUT', file='$FILE_OUT')"
fi

OUT=$("$CJSH_PATH" -c "sh -c 'printf stdout; printf stderr >&2' 2>&1 > '$TEST_TMPDIR/order_test1'" 2>&1)
if [ -f "$TEST_TMPDIR/order_test1" ]; then
    FILE_OUT=$(cat "$TEST_TMPDIR/order_test1")
    rm -f "$TEST_TMPDIR/order_test1"
    if [ "$OUT" = "stderr" ] && [ "$FILE_OUT" = "stdout" ]; then
        pass_test "redirection order 2>&1 >file"
    else
        fail_test "redirection order 2>&1 >file (stdout='$OUT', file='$FILE_OUT')"
    fi
else
    fail_test "redirection order test file not created"
fi

"$CJSH_PATH" -c "echo first > '$TEST_TMPDIR/clobber_test'; echo second >| '$TEST_TMPDIR/clobber_test'; cat '$TEST_TMPDIR/clobber_test'"
OUT=$("$CJSH_PATH" -c "cat '$TEST_TMPDIR/clobber_test'" 2>/dev/null)
rm -f "$TEST_TMPDIR/clobber_test"
if [ "$OUT" = "second" ]; then
    pass_test "force overwrite with >|"
else
    fail_test "force overwrite >| (got '$OUT', expected 'second')"
fi

cat > "$TEST_TMPDIR/fd_test.txt" << 'EOF'
line1
line2
line3
EOF

OUT=$("$CJSH_PATH" -c "exec 3< '$TEST_TMPDIR/fd_test.txt'; read line <&3; echo \$line; exec 3<&-")
rm -f "$TEST_TMPDIR/fd_test.txt"
if [ "$OUT" = "line1" ]; then
    pass_test "read from custom file descriptor"
else
    fail_test "custom fd read (got '$OUT')"
fi

"$CJSH_PATH" -c "exec 3> '$TEST_TMPDIR/fd_write_test'; echo hello >&3; exec 3>&-"
if [ -f "$TEST_TMPDIR/fd_write_test" ]; then
    OUT=$(cat "$TEST_TMPDIR/fd_write_test")
    rm -f "$TEST_TMPDIR/fd_write_test"
    if [ "$OUT" = "hello" ]; then
        pass_test "write to custom file descriptor"
    else
        fail_test "custom fd write (got '$OUT')"
    fi
else
    fail_test "custom fd write file not created"
fi

"$CJSH_PATH" -c "exec 3> '$TEST_TMPDIR/fd_close_test'; echo test >&3; exec 3>&-; echo fail >&3" 2>/dev/null
if [ $? -ne 0 ]; then
    rm -f "$TEST_TMPDIR/fd_close_test"
    pass_test "closing file descriptor"
else
    rm -f "$TEST_TMPDIR/fd_close_test"
    fail_test "closing file descriptor should error when writing to closed fd"
fi

"$CJSH_PATH" -c "exec 3>&1; echo to_fd3 >&3" > "$TEST_TMPDIR/dup_fd_test"
OUT=$(cat "$TEST_TMPDIR/dup_fd_test")
rm -f "$TEST_TMPDIR/dup_fd_test"
if [ "$OUT" = "to_fd3" ]; then
    pass_test "duplicating file descriptor"
else
    fail_test "fd duplication (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "cat <<< 'hello world'" 2>/dev/null)
if [ "$OUT" = "hello world" ]; then
    pass_test "here-string <<<"
else
    fail_test "here-string not supported (got '$OUT', expected 'hello world')"
fi

echo "first" > "$TEST_TMPDIR/append_test"
"$CJSH_PATH" -c "echo second >> '$TEST_TMPDIR/append_test'"
OUT=$(cat "$TEST_TMPDIR/append_test")
rm -f "$TEST_TMPDIR/append_test"
EXPECTED="first
second"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "append with >>"
else
    fail_test "append mode (got '$OUT')"
fi

"$CJSH_PATH" -c "sh -c 'printf stdout; printf stderr >&2' 2> '$TEST_TMPDIR/stderr_only' > '$TEST_TMPDIR/stdout_only'"
STDOUT=$(cat "$TEST_TMPDIR/stdout_only")
STDERR=$(cat "$TEST_TMPDIR/stderr_only")
rm -f "$TEST_TMPDIR/stderr_only" "$TEST_TMPDIR/stdout_only"
if [ "$STDOUT" = "stdout" ] && [ "$STDERR" = "stderr" ]; then
    pass_test "separate stdout and stderr redirection"
else
    fail_test "separate redirection (stdout='$STDOUT', stderr='$STDERR')"
fi

echo "input_data" > "$TEST_TMPDIR/input_test"
OUT=$("$CJSH_PATH" -c "cat < '$TEST_TMPDIR/input_test'")
rm -f "$TEST_TMPDIR/input_test"
if [ "$OUT" = "input_data" ]; then
    pass_test "input redirection with <"
else
    fail_test "input redirection (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo \$(echo inner > '$TEST_TMPDIR/inner_redir'; cat '$TEST_TMPDIR/inner_redir')")
rm -f "$TEST_TMPDIR/inner_redir"
if [ "$OUT" = "inner" ]; then
    pass_test "redirection within command substitution"
else
    fail_test "command substitution redirection (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo hidden > /dev/null; echo visible")
if [ "$OUT" = "visible" ]; then
    pass_test "/dev/null redirection"
else
    fail_test "/dev/null (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo visible; echo hidden >&2" 2>/dev/null)
if [ "$OUT" = "visible" ]; then
    pass_test "stderr to /dev/null"
else
    fail_test "stderr to /dev/null (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "if true; then echo yes; fi > '$TEST_TMPDIR/if_redir'; echo marker; cat '$TEST_TMPDIR/if_redir'" 2>&1)
rm -f "$TEST_TMPDIR/if_redir"
EXPECTED="marker
yes"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "redirection on if statement"
else
    fail_test "if redirection (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "for i in 1 2 3; do echo \$i; done > '$TEST_TMPDIR/loop_redir'; echo marker; cat '$TEST_TMPDIR/loop_redir'" 2>&1)
rm -f "$TEST_TMPDIR/loop_redir"
EXPECTED="marker
1
2
3"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "redirection on for loop"
else
    fail_test "loop redirection (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "i=1; while [ \$i -le 3 ]; do echo \$i; i=\$((i+1)); done > '$TEST_TMPDIR/while_redir'; echo marker; cat '$TEST_TMPDIR/while_redir'" 2>&1)
rm -f "$TEST_TMPDIR/while_redir"
EXPECTED="marker
1
2
3"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "redirection on while loop"
else
    fail_test "while redirection (got '$OUT')"
fi

"$CJSH_PATH" -c "echo test > '$TEST_TMPDIR/multi1' > '$TEST_TMPDIR/multi2'"
if [ -f "$TEST_TMPDIR/multi2" ]; then
    OUT=$(cat "$TEST_TMPDIR/multi2")
    rm -f "$TEST_TMPDIR/multi1" "$TEST_TMPDIR/multi2"
    if [ "$OUT" = "test" ]; then
        pass_test "multiple output redirections (last wins)"
    else
        fail_test "multiple redirections (got '$OUT')"
    fi
else
    rm -f "$TEST_TMPDIR/multi1" "$TEST_TMPDIR/multi2"
    fail_test "multiple redirections file not created"
fi

TILDE_HOME="$TEST_TMPDIR/cjsh_tilde_redir_home"
rm -rf "$TILDE_HOME"
mkdir -p "$TILDE_HOME"
OUT=$(HOME="$TILDE_HOME" "$CJSH_PATH" -c "echo test > ~/test_tilde_redir_cjsh; cat ~/test_tilde_redir_cjsh; rm -f ~/test_tilde_redir_cjsh" 2>&1)
rm -rf "$TILDE_HOME"
if [ "$OUT" = "test" ]; then
    pass_test "redirection with tilde expansion"
else
    fail_test "tilde expansion in redirection (got '$OUT')"
fi

"$CJSH_PATH" -c "FILE='$TEST_TMPDIR/var_redir'; echo test > \"\$FILE\"" < /dev/null > "$TEST_TMPDIR/var_expand_out" 2>&1
if [ -f "$TEST_TMPDIR/var_redir" ]; then
    OUT=$(cat "$TEST_TMPDIR/var_redir")
    rm -f "$TEST_TMPDIR/var_expand_out" "$TEST_TMPDIR/var_redir"
    if [ "$OUT" = "test" ]; then
        pass_test "redirection with variable expansion"
    else
        fail_test "variable expansion in redirection (got '$OUT', expected 'test')"
    fi
else
    rm -f "$TEST_TMPDIR/var_expand_out" "$TEST_TMPDIR/var_redir"
    fail_test "variable expansion in redirection (file not created)"
fi

FD_SCOPE_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-fd-scope.XXXXXX")

OUT=$("$CJSH_PATH" -c "echo append >> '$FD_SCOPE_DIR'" 2>&1)
STATUS=$?
case "$OUT" in
    *"$FD_SCOPE_DIR: Is a directory"*) REDIRECT_DIAGNOSTIC=1 ;;
    *) REDIRECT_DIAGNOSTIC=0 ;;
esac
if [ "$STATUS" -ne 0 ] && [ "$REDIRECT_DIAGNOSTIC" -eq 1 ]; then
    pass_test "append redirection rejects a directory"
else
    fail_test "append redirection failure (status=$STATUS, output='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo both &> '$FD_SCOPE_DIR'" 2>&1)
STATUS=$?
case "$OUT" in
    *"$FD_SCOPE_DIR: Is a directory"*) REDIRECT_DIAGNOSTIC=1 ;;
    *) REDIRECT_DIAGNOSTIC=0 ;;
esac
if [ "$STATUS" -ne 0 ] && [ "$REDIRECT_DIAGNOSTIC" -eq 1 ]; then
    pass_test "combined redirection rejects a directory"
else
    fail_test "combined redirection failure (status=$STATUS, output='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "exec 9>&-; : 9>'$FD_SCOPE_DIR/temporary'; if echo leaked >&9; then echo leaked; else echo closed; fi" 2>/dev/null)
if [ "$OUT" = "closed" ]; then
    pass_test "temporary custom descriptor is closed after a builtin"
else
    fail_test "temporary custom descriptor leaked (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "exec 9>'$FD_SCOPE_DIR/restored'; : 9>&-; echo restored >&9; exec 9>&-; cat '$FD_SCOPE_DIR/restored'" 2>&1)
if [ "$OUT" = "restored" ]; then
    pass_test "temporary close restores an existing custom descriptor"
else
    fail_test "custom descriptor was not restored after close (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "exec 9>'$FD_SCOPE_DIR/outer'; f() { echo inner >&9; }; f 9>'$FD_SCOPE_DIR/inner'; echo outer >&9; exec 9>&-; cat '$FD_SCOPE_DIR/inner' '$FD_SCOPE_DIR/outer'" 2>&1)
if [ "$OUT" = "$(printf 'inner\nouter')" ]; then
    pass_test "function redirection restores the outer custom descriptor"
else
    fail_test "function custom descriptor scope (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "exec 9>'$FD_SCOPE_DIR/rollback'; : 9>&- 8<'$FD_SCOPE_DIR/missing'; echo restored >&9; exec 9>&-; cat '$FD_SCOPE_DIR/rollback'" 2>/dev/null)
if [ "$OUT" = "restored" ]; then
    pass_test "failed redirection restores earlier descriptor changes"
else
    fail_test "failed redirection left descriptor changes behind (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'exec 10>&-; echo redirected 10>&1; echo still-stdout' 2>&1)
if [ "$OUT" = "$(printf 'redirected\nstill-stdout')" ]; then
    pass_test "custom descriptor does not overwrite a standard-stream backup"
else
    fail_test "custom descriptor collided with a backup (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'exec 10>&-; if echo hidden >&10; then echo leaked; else echo closed; fi' 2>/dev/null)
if [ "$OUT" = "closed" ]; then
    pass_test "descriptor backups do not become redirection sources"
else
    fail_test "closed duplication source matched a backup (got '$OUT')"
fi

printf 'one\ntwo\n' >"$FD_SCOPE_DIR/list"
for LOOP_KIND in while until; do
    LOOP_CONDITION='IFS= read -r item <&9'
    if [ "$LOOP_KIND" = until ]; then
        LOOP_CONDITION="! $LOOP_CONDITION"
    fi
    OUT=$("$CJSH_PATH" -c "exec 9>&-; $LOOP_KIND $LOOP_CONDITION; do echo \"\$item\"; done 9<'$FD_SCOPE_DIR/list'; if echo leaked >&9; then echo leaked; else echo closed; fi" 2>/dev/null)
    if [ "$OUT" = "$(printf 'one\ntwo\nclosed')" ]; then
        pass_test "$LOOP_KIND keeps its descriptor open only for the loop"
    else
        fail_test "$LOOP_KIND custom descriptor scope (got '$OUT')"
    fi
done

# IO numbers are recognized only when unquoted and adjacent to the operator.
for ARGUMENT in '5 ' '"5"' "'5'" '\5' "5''" '$value' '$(printf 5)'; do
    OUT=$("$CJSH_PATH" -c "value=5; echo $ARGUMENT>'$FD_SCOPE_DIR/numeric-argument'" 2>&1)
    STATUS=$?
    FILE_OUT=$(cat "$FD_SCOPE_DIR/numeric-argument" 2>/dev/null)
    if [ "$STATUS" -eq 0 ] && [ -z "$OUT" ] && [ "$FILE_OUT" = "5" ]; then
        pass_test "numeric argument $ARGUMENT survives stdout redirection"
    else
        fail_test "numeric argument $ARGUMENT (status=$STATUS, stdout='$OUT', file='$FILE_OUT')"
    fi
done

OUT=$("$CJSH_PATH" -c "echo 2 >>'$FD_SCOPE_DIR/numeric-append'; echo 3 >>'$FD_SCOPE_DIR/numeric-append'" 2>&1)
STATUS=$?
FILE_OUT=$(cat "$FD_SCOPE_DIR/numeric-append" 2>/dev/null)
if [ "$STATUS" -eq 0 ] && [ -z "$OUT" ] && [ "$FILE_OUT" = "$(printf '2\n3')" ]; then
    pass_test "numeric arguments survive append redirection"
else
    fail_test "numeric append arguments (status=$STATUS, stdout='$OUT', file='$FILE_OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo 5 <'$FD_SCOPE_DIR/list'; echo 10 >&1; echo 2 >&1" 2>&1)
if [ "$?" -eq 0 ] && [ "$OUT" = "$(printf '5\n10\n2')" ]; then
    pass_test "numeric arguments survive input and duplication redirections"
else
    fail_test "numeric input and duplication arguments (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo 5>'$FD_SCOPE_DIR/attached-fd'; echo 1 2 >'$FD_SCOPE_DIR/mixed-fd' 2>&1" 2>&1)
STATUS=$?
FILE_OUT=$(cat "$FD_SCOPE_DIR/mixed-fd" 2>/dev/null)
if [ "$STATUS" -eq 0 ] && [ -z "$OUT" ] && [ -f "$FD_SCOPE_DIR/attached-fd" ] &&
   [ "$(wc -c <"$FD_SCOPE_DIR/attached-fd")" -eq 0 ] && [ "$FILE_OUT" = "1 2" ]; then
    pass_test "attached descriptors and numeric arguments retain distinct meanings"
else
    fail_test "attached and spaced descriptors (status=$STATUS, stdout='$OUT', file='$FILE_OUT')"
fi

OUT=$("$CJSH_PATH" -c 'sum(){ out=0; argc=$#; for n in "$@"; do out=$((out+n)); done; echo "$out"; }; sum 1 2 3 4 5 >"$1"; echo "sum=$out,args=$argc"' cjsh "$FD_SCOPE_DIR/function-sum" 2>&1)
STATUS=$?
FILE_OUT=$(cat "$FD_SCOPE_DIR/function-sum" 2>/dev/null)
if [ "$STATUS" -eq 0 ] && [ "$OUT" = "sum=15,args=5" ] && [ "$FILE_OUT" = "15" ]; then
    pass_test "function receives all five arguments and redirects the complete sum"
else
    fail_test "function argument redirection (status=$STATUS, stdout='$OUT', file='$FILE_OUT')"
fi

# Match the timed workload and also check the final sum and argument list.
OUT=$("$CJSH_PATH" -c 'sum(){ out=0; argc=$#; for n in "$@"; do out=$((out+n)); done; echo "$out"; }; i=1; while [ $i -le 400 ]; do sum 1 2 3 4 5 >/dev/null; i=$((i+1)); done; [ "$out" -eq 15 ] && [ "$argc" -eq 5 ]' 2>&1)
if [ "$?" -eq 0 ] && [ -z "$OUT" ]; then
    pass_test "function benchmark computes 15 without leaking redirected output"
else
    fail_test "function benchmark argument/redirection regression"
fi

# Builtins such as type and umask buffer their output. Each fork, spawn, or exec
# must write that output first, and only once.
check_buffered_output() {
    OUT=$("$CJSH_PATH" -c "type cd; $2" 2>&1 | cat)
    EXPECTED=$(printf '%s\n' "cd is a shell builtin" "$3")
    if [ "$OUT" = "$EXPECTED" ]; then
        pass_test "buffered builtin output before $1"
    else
        fail_test "buffered builtin output before $1 (got '$OUT')"
    fi
}
check_buffered_output "a subshell" '( : ); echo end' "end"
check_buffered_output "a pipeline" 'echo x | cat' "x"
check_buffered_output "an external command" '/bin/echo ext' "ext"
check_buffered_output "a background job" ': & wait; echo end' "end"
check_buffered_output "exec" 'exec /bin/echo ext' "ext"
check_buffered_output "a process substitution" 'cat <(echo p)' "p"
check_buffered_output "a command substitution" 'x=$(/bin/echo s); echo "$x"' "s"
"$CJSH_PATH" -c 'umask 022; umask; ( : ); type cd; ( : ); echo done' >"$FD_SCOPE_DIR/buffered" 2>&1
OUT=$(cat "$FD_SCOPE_DIR/buffered")
if [ "$OUT" = "$(printf '0022\ncd is a shell builtin\ndone')" ]; then
    pass_test "buffered builtin output reaches a file once"
else
    fail_test "buffered builtin output in a file (got '$OUT')"
fi

rm -rf "$FD_SCOPE_DIR"

echo ""
echo "Advanced Redirection Patterns Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
