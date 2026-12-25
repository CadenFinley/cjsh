#!/usr/bin/env sh

# test_subshells_grouping.sh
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

echo "Test: subshells and command grouping..."
TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-subshells.XXXXXX")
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

OUT=$("$CJSH_PATH" -c "(echo hello)")
if [ "$OUT" = "hello" ]; then
    pass_test "basic subshell execution"
else
    fail_test "basic subshell (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "(
    trap '' USR1
    trap 'echo exit \$?' EXIT
    /bin/sh -c 'kill -USR1 \$\$; exit 7'
)")
STATUS=$?
if [ "$STATUS" -eq 7 ] && [ "$OUT" = "exit 7" ]; then
    pass_test "external command retains signal ignores and subshell exit status"
else
    fail_test "subshell exit trap saw '$OUT' with status $STATUS"
fi

OUT=$("$CJSH_PATH" -c "VAR=outer; (VAR=inner; echo \$VAR); echo \$VAR")
EXPECTED="inner
outer"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "subshell variable isolation"
else
    fail_test "subshell variable isolation (got '$OUT')"
fi

"$CJSH_PATH" -c "(exit 42); echo \$?" > "$TEST_TMPDIR/subshell_exit"
OUT=$(cat "$TEST_TMPDIR/subshell_exit")
rm -f "$TEST_TMPDIR/subshell_exit"
if [ "$OUT" = "42" ]; then
    pass_test "subshell exit status propagates"
else
    fail_test "subshell exit status (got '$OUT', expected 42)"
fi

OUT=$("$CJSH_PATH" -c "VAR=a; (VAR=b; (VAR=c; echo \$VAR); echo \$VAR); echo \$VAR")
EXPECTED="c
b
a"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "nested subshells"
else
    fail_test "nested subshells (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "pwd > '$TEST_TMPDIR/pwd1'; (cd /tmp); pwd > '$TEST_TMPDIR/pwd2'; diff '$TEST_TMPDIR/pwd1' '$TEST_TMPDIR/pwd2'")
STATUS=$?
rm -f "$TEST_TMPDIR/pwd1" "$TEST_TMPDIR/pwd2"
if [ $STATUS -eq 0 ]; then
    pass_test "subshell cd doesn't affect parent"
else
    fail_test "subshell cd isolation failed"
fi

OUT=$("$CJSH_PATH" -c "{ echo hello; echo world; }")
EXPECTED="hello
world"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "command grouping with braces"
else
    fail_test "brace grouping (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "{ false || true; }")
STATUS=$?
if [ "$STATUS" -eq 0 ] && [ -z "$OUT" ]; then
    pass_test "brace group containing logical OR"
else
    fail_test "brace group logical OR (status $STATUS, got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "false || { true && echo ok; }")
if [ "$OUT" = "ok" ]; then
    pass_test "logical OR followed by brace group containing logical AND"
else
    fail_test "logical OR brace group (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "if false || { true && true; }; then echo ok; fi")
if [ "$OUT" = "ok" ]; then
    pass_test "if condition containing a logical brace group"
else
    fail_test "if logical brace group (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'f() {
    if false || { true && true; }; then
        echo ok
    fi
}
f')
if [ "$OUT" = "ok" ]; then
    pass_test "function if condition containing a logical brace group"
else
    fail_test "function logical brace group (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'value=left; echo ${value} && echo ok')
EXPECTED="left
ok"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "parameter expansion braces are not command groups"
else
    fail_test "parameter expansion brace boundary (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {left,right} && echo ok")
EXPECTED="left right
ok"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "brace expansion is not a command group"
else
    fail_test "brace expansion boundary (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo before { after && echo ok")
EXPECTED="before { after
ok"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "standalone brace argument is not a command group"
else
    fail_test "standalone brace argument boundary (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "VAR=outer; { VAR=inner; echo \$VAR; }; echo \$VAR")
EXPECTED="inner
inner"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "braces preserve shell state (variable changes persist)"
else
    fail_test "brace state preservation (got '$OUT')"
fi

cat > "$TEST_TMPDIR/test_grouping.sh" << 'EOF'
#!/bin/sh
VAR=original
(VAR=subshell)
echo "after subshell: $VAR"
{ VAR=braces; }
echo "after braces: $VAR"
EOF
chmod +x "$TEST_TMPDIR/test_grouping.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_grouping.sh")
EXPECTED="after subshell: original
after braces: braces"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "braces vs subshell variable behavior"
else
    fail_test "braces vs subshell (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_grouping.sh"

OUT=$("$CJSH_PATH" -c "(echo one; echo two; echo three) | grep two")
if [ "$OUT" = "two" ]; then
    pass_test "subshell with pipeline"
else
    fail_test "subshell pipeline (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "{ echo line1; echo line2; } > '$TEST_TMPDIR/brace_redir'; cat '$TEST_TMPDIR/brace_redir'")
rm -f "$TEST_TMPDIR/brace_redir"
EXPECTED="line1
line2"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "brace group with redirection"
else
    fail_test "brace redirection (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "(echo sub1; echo sub2) > '$TEST_TMPDIR/sub_redir'; cat '$TEST_TMPDIR/sub_redir'")
rm -f "$TEST_TMPDIR/sub_redir"
EXPECTED="sub1
sub2"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "subshell with redirection"
else
    fail_test "subshell redirection (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "export TESTVAR=value; (echo \$TESTVAR)")
if [ "$OUT" = "value" ]; then
    pass_test "subshell inherits environment"
else
    fail_test "subshell environment (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "RESULT=\$(( echo nested; )); echo \$RESULT")
if [ "$OUT" = "nested" ]; then
    pass_test "subshell in command substitution"
else
    fail_test "subshell command substitution (got '$OUT')"
fi

"$CJSH_PATH" -c "{ false; }; echo \$?" > "$TEST_TMPDIR/brace_status"
OUT=$(cat "$TEST_TMPDIR/brace_status")
rm -f "$TEST_TMPDIR/brace_status"
if [ "$OUT" = "1" ]; then
    pass_test "brace group return status"
else
    fail_test "brace return status (got '$OUT', expected 1)"
fi

OUT=$("$CJSH_PATH" -c "(echo a; echo b; echo c)")
EXPECTED="a
b
c"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "multiple commands in subshell with semicolons"
else
    fail_test "subshell semicolons (got '$OUT')"
fi

"$CJSH_PATH" -c "(sleep 0.1 &); wait" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass_test "subshell with background process"
else
    fail_test "subshell background process"
fi

OUT=$("$CJSH_PATH" -c "()")
if [ -z "$OUT" ]; then
    pass_test "empty subshell"
else
    fail_test "empty subshell should produce no output (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "{ :; }")
if [ $? -eq 0 ]; then
    pass_test "empty brace group"
else
    fail_test "empty brace group failed"
fi

OUT=$("$CJSH_PATH" -c "(for i in 1 2 3; do echo \$i; done)")
EXPECTED="1
2
3"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "subshell with loop"
else
    fail_test "subshell loop (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "{ if true; then echo yes; else echo no; fi; }")
if [ "$OUT" = "yes" ]; then
    pass_test "brace group with conditional"
else
    fail_test "brace conditional (got '$OUT')"
fi

cat > "$TEST_TMPDIR/test_umask_subshell.sh" << 'EOF'
#!/bin/sh
umask 0022
BEFORE=$(umask)
(umask 0077)
AFTER=$(umask)
if [ "$BEFORE" = "$AFTER" ]; then
    echo "isolated"
else
    echo "not isolated"
fi
EOF
chmod +x "$TEST_TMPDIR/test_umask_subshell.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_umask_subshell.sh")
if [ "$OUT" = "isolated" ]; then
    pass_test "subshell umask isolation"
else
    fail_test "subshell umask not isolated"
fi
rm -f "$TEST_TMPDIR/test_umask_subshell.sh"

cat > "$TEST_TMPDIR/test_cd_braces.sh" << 'EOF'
#!/bin/sh
cd /tmp
BEFORE=$(pwd)
{ cd /; }
AFTER=$(pwd)
if [ "$BEFORE" != "$AFTER" ]; then
    echo "changed"
else
    echo "unchanged"
fi
EOF
chmod +x "$TEST_TMPDIR/test_cd_braces.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_cd_braces.sh")
if [ "$OUT" = "changed" ]; then
    pass_test "brace group cd affects parent"
else
    fail_test "brace cd should affect parent"
fi
rm -f "$TEST_TMPDIR/test_cd_braces.sh"

# A subshell that ends with an external command becomes that command.
TAIL_TMPDIR=$(mktemp -d)
for mode in '' --posix; do
    OUT=$("$CJSH_PATH" $mode -c "
        p=\$\$
        a=\$( (cd /tmp && /bin/sh -c 'echo \$PPID') )
        (cd /tmp && /bin/sh -c 'echo \$PPID' >'$TAIL_TMPDIR/ppid.txt')
        b=\$(/bin/cat '$TAIL_TMPDIR/ppid.txt')
        c=\$( (if true; then /bin/sh -c 'echo \$PPID'; fi) )
        d=\$( ({ /bin/sh -c 'echo \$PPID'; }) )
        [ \"\$b\" = \"\$p\" ] && [ -n \"\$a\" ] && [ -n \"\$c\" ] && [ -n \"\$d\" ] && echo ok
    ")
    if [ "$OUT" = "ok" ]; then
        pass_test "subshell tail-call exec replaces subshell process (${mode:-native})"
    else
        fail_test "subshell tail-call exec failed (${mode:-native}, got '$OUT')"
    fi
done
rm -rf "$TAIL_TMPDIR"

OUT=$("$CJSH_PATH" -c "(trap 'echo exit_ran' EXIT; /bin/sh -c :)")
if [ "$OUT" = "exit_ran" ]; then
    pass_test "subshell EXIT trap disables tail-call exec and runs"
else
    fail_test "subshell EXIT trap got '$OUT'"
fi

OUT=$("$CJSH_PATH" --posix -c "(trap 'echo posix_exit_ran' EXIT; /bin/sh -c :)")
if [ "$OUT" = "posix_exit_ran" ]; then
    pass_test "POSIX subshell EXIT trap disables tail-call exec and runs"
else
    fail_test "POSIX subshell EXIT trap got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c "(set -E; trap 'echo err_ran' ERR; /bin/sh -c 'exit 1')")
if [ "$OUT" = "err_ran" ]; then
    pass_test "subshell ERR trap disables tail-call exec and runs"
else
    fail_test "subshell ERR trap got '$OUT'"
fi

OUT=$("$CJSH_PATH" -c "(cjshexit() { echo hook_ran; }; /bin/sh -c :)")
if [ "$OUT" = "hook_ran" ]; then
    pass_test "subshell cjshexit hook disables tail-call exec and runs"
else
    fail_test "subshell cjshexit hook got '$OUT'"
fi

echo ""
echo "Subshells and Command Grouping Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
