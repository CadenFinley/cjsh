#!/usr/bin/env sh

# test_local_scoping.sh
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

echo "Test: local variable scoping..."
TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-local.XXXXXX")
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

cat > "$TEST_TMPDIR/test_local1.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR=inside
    echo "$VAR"
}
VAR=outside
test_func
echo "$VAR"
EOF
chmod +x "$TEST_TMPDIR/test_local1.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local1.sh")
EXPECTED="inside
outside"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local variable doesn't affect global scope"
else
    fail_test "local variable scoping (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local1.sh"

cat > "$TEST_TMPDIR/test_local2.sh" << 'EOF'
#!/bin/sh
GLOBAL=global_value
test_func() {
    local GLOBAL=local_value
    echo "$GLOBAL"
}
test_func
echo "$GLOBAL"
EOF
chmod +x "$TEST_TMPDIR/test_local2.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local2.sh")
EXPECTED="local_value
global_value"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local variable shadows global"
else
    fail_test "local variable shadowing (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local2.sh"

cat > "$TEST_TMPDIR/test_local3.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR1=one VAR2=two VAR3=three
    echo "$VAR1 $VAR2 $VAR3"
}
test_func
EOF
chmod +x "$TEST_TMPDIR/test_local3.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local3.sh")
if [ "$OUT" = "one two three" ]; then
    pass_test "multiple local variables in one declaration"
else
    fail_test "multiple local variables (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local3.sh"

cat > "$TEST_TMPDIR/test_local4.sh" << 'EOF'
#!/bin/sh
OUTER=outer_value
test_func() {
    local OUTER
    OUTER=inner_value
    echo "$OUTER"
}
test_func
echo "$OUTER"
EOF
chmod +x "$TEST_TMPDIR/test_local4.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local4.sh")
EXPECTED="inner_value
outer_value"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local variable declaration without assignment"
else
    fail_test "local without assignment (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local4.sh"

cat > "$TEST_TMPDIR/test_local5.sh" << 'EOF'
#!/bin/sh
outer_func() {
    local VAR=outer
    inner_func() {
        local VAR=inner
        echo "inner: $VAR"
    }
    inner_func
    echo "outer: $VAR"
}
VAR=global
outer_func
echo "global: $VAR"
EOF
chmod +x "$TEST_TMPDIR/test_local5.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local5.sh")
EXPECTED="inner: inner
outer: outer
global: global"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local variables in nested functions"
else
    fail_test "nested function locals (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local5.sh"

cat > "$TEST_TMPDIR/test_local6.sh" << 'EOF'
#!/bin/sh
test_func() {
    local COUNT=0
    COUNT=$((COUNT + 1))
    echo "$COUNT"
}
test_func
test_func
EOF
chmod +x "$TEST_TMPDIR/test_local6.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local6.sh")
EXPECTED="1
1"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local variable resets between function calls"
else
    fail_test "local variable persistence (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local6.sh"

OUT=$("$CJSH_PATH" -c "local VAR=value" 2>&1)
if [ $? -ne 0 ]; then
    pass_test "local outside function fails appropriately"
else
    fail_test "local should fail outside function"
fi

cat > "$TEST_TMPDIR/test_local7.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR=local_val
    export VAR
    sh -c 'echo "$VAR"'
}
test_func
EOF
chmod +x "$TEST_TMPDIR/test_local7.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local7.sh" 2>&1)
if [ "$OUT" = "local_val" ]; then
    pass_test "local variable can be exported to subshells"
else
    fail_test "local with export (got '$OUT', expected 'local_val')"
fi
rm -f "$TEST_TMPDIR/test_local7.sh"

cat > "$TEST_TMPDIR/test_local7b.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR=local_val
    export VAR
}
VAR=global_val
test_func
echo "$VAR"
EOF
chmod +x "$TEST_TMPDIR/test_local7b.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local7b.sh" 2>&1)
if [ "$OUT" = "global_val" ]; then
    pass_test "exported local doesn't persist after function"
else
    fail_test "exported local persistence (got '$OUT', expected 'global_val')"
fi
rm -f "$TEST_TMPDIR/test_local7b.sh"

cat > "$TEST_TMPDIR/test_local8.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR='hello world $TEST'
    echo "$VAR"
}
test_func
EOF
chmod +x "$TEST_TMPDIR/test_local8.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local8.sh")
if [ "$OUT" = 'hello world $TEST' ]; then
    pass_test "local variable with special characters"
else
    fail_test "local with special chars (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local8.sh"

cat > "$TEST_TMPDIR/test_local9.sh" << 'EOF'
#!/bin/sh
factorial() {
    local n=$1
    if [ "$n" -le 1 ]; then
        echo 1
    else
        local prev=$(factorial $((n - 1)))
        echo $((n * prev))
    fi
}
factorial 5
EOF
chmod +x "$TEST_TMPDIR/test_local9.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local9.sh")
if [ "$OUT" = "120" ]; then
    pass_test "local variables in recursive function"
else
    fail_test "recursive function locals (got '$OUT', expected 120)"
fi
rm -f "$TEST_TMPDIR/test_local9.sh"

# An empty name must not stop the loop over operands.
OUT=$(perl -e 'alarm 5; exec @ARGV' "$CJSH_PATH" -c 'f() { local "" "=foo" ok=1; echo "rc=$? ok=$ok"; }; f' 2>/dev/null)
if [ "$OUT" = "rc=1 ok=1" ]; then
    pass_test "local rejects empty names and continues"
else
    fail_test "local with an empty name (got '$OUT')"
fi

cat > "$TEST_TMPDIR/test_local10.sh" << 'EOF'
#!/bin/sh
readonly GLOBAL=readonly_val
test_func() {
    local GLOBAL=local_val
    echo "$GLOBAL"
}
test_func 2>/dev/null
echo "$GLOBAL"
EOF
chmod +x "$TEST_TMPDIR/test_local10.sh"

# bash and dash refuse to shadow a readonly variable with local.
OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local10.sh" 2>/dev/null)
EXPECTED="readonly_val
readonly_val"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local cannot shadow readonly variable"
else
    fail_test "local readonly shadowing (got '$OUT', expected '$EXPECTED')"
fi
rm -f "$TEST_TMPDIR/test_local10.sh"

cat > "$TEST_TMPDIR/test_local11.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR=value
    echo "before: $VAR"
    unset VAR
    echo "after: $VAR"
}
test_func
EOF
chmod +x "$TEST_TMPDIR/test_local11.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local11.sh")
EXPECTED="before: value
after: "
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "local variable can be unset"
else
    fail_test "local unset (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local11.sh"

cat > "$TEST_TMPDIR/test_local12.sh" << 'EOF'
#!/bin/sh
test_func() {
    local VAR=
    echo "empty: '$VAR'"
}
test_func
EOF
chmod +x "$TEST_TMPDIR/test_local12.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_local12.sh")
if [ "$OUT" = "empty: ''" ]; then
    pass_test "local variable with empty value"
else
    fail_test "local empty value (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_local12.sh"

OUT=$("$CJSH_PATH" --no-config -c '
    readonly ro_arr=keep
    f() {
        local ro_arr= "(" a b ")" ok=1
        echo "rc=$? ok=$ok ro=$ro_arr"
    }
    f
' 2>/dev/null)
if [ "$OUT" = "rc=1 ok=1 ro=keep" ]; then
    pass_test "local skips readonly array assignment and continues"
else
    fail_test "local readonly array assignment (got '$OUT')"
fi

ERR=$("$CJSH_PATH" --no-config -c 'f() { local 1bad= "(" a b ")"; }; f' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$ERR" | grep -Fq 'invalid variable name: 1bad'; then
    pass_test "local rejects invalid array variable name"
else
    fail_test "local invalid array variable name (got '$ERR')"
fi

ERR=$("$CJSH_PATH" --no-config -c 'f() { local -a "arr=(a; b)"; }; f' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$ERR" | grep -Fq 'arr: unexpected token'; then
    pass_test "local rejects an operator in the text of an array"
else
    fail_test "local unclosed array assignment (got '$ERR')"
fi

ERR=$("$CJSH_PATH" --no-config -c 'f() { local arr=([@]=val); }; f' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$ERR" | grep -Fq 'cannot assign to non-numeric index'; then
    pass_test "local rejects invalid array element assignment"
else
    fail_test "local invalid array element assignment (got '$ERR')"
fi

# A local that shadows an exported variable is exported, as in bash and dash.
OUT=$("$CJSH_PATH" --no-config -c 'export Y=1; f() { local Y=2; printenv Y; }; f; printenv Y
g() { local Y; printenv Y; Y=3; printenv Y; }; g; printenv Y' 2>&1)
if [ "$OUT" = "$(printf '2\n1\n1\n3\n1')" ]; then
    pass_test "a local that shadows an exported variable goes to child processes"
else
    fail_test "local shadowing an exported variable (got '$OUT')"
fi

# As in bash, a local array hides the exported variable, also from a called function.
OUT=$("$CJSH_PATH" --no-config -c 'export P=1; child() { sh -c "echo \${P-unset}"; }
a() { local -a P=(q); child; }; a; child
b() { local -A P=([k]=q); child; }; b; child
c() { local -a P; child; P[2]=q; child; }; c; child
d() { local P=x; child; P=(q); child; }; d; child
e() { local P=(q); g; child; }; g() { local P=z; child; }; e; child' 2>&1 | tr '\n' ' ')
if [ "$OUT" = "unset 1 unset 1 1 unset 1 x unset 1 z unset 1 " ]; then
    pass_test "a local array hides an exported variable from child processes"
else
    fail_test "local array shadowing an exported variable (got '$OUT')"
fi

# As in bash, a local that loses the export attribute does not get it back.
OUT=$("$CJSH_PATH" --no-config -c 'export P=1; child() { sh -c "echo \${P-unset}"; }
a() { local P=2; unset P; P=3; child; }; a
b() { local P=2; export -n P; child; P=3; child; }; b
c() { local P=2; declare +x P; P=3; child; export P; child; }; c; child' 2>&1 | tr '\n' ' ')
if [ "$OUT" = "1 1 1 1 3 1 " ]; then
    pass_test "unset, export -n, and declare +x stop the export of a local"
else
    fail_test "unexported local (got '$OUT')"
fi

# As in bash, declare -g +x changes the hidden global, and a reference exports its target name.
OUT=$("$CJSH_PATH" --dialect=bash --no-config -c 'export P=1 Q=1; child() { sh -c "echo \${P-unset}\${Q-unset}"; }
a() { local P=2; declare -g +x P; child; }; a; child
b() { local -n Q=R; child; unset -n Q; child; }; b; child
c() { local Q=2; export -n Q; declare -p Q; }; c' 2>&1 | tr '\n' ' ')
if [ "$OUT" = '21 unset1 unsetR unset1 unset1 declare -- Q="2" ' ]; then
    pass_test "declare -g +x, a reference, and declare -p use the export of each scope"
else
    fail_test "export attribute of each scope (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'f() { local -a P+=(x); echo "${#P[@]}:${P[0]}"; }; f' 2>&1)
if [ "$OUT" = "1:x" ]; then
    pass_test "an append creates a local array without an empty element"
else
    fail_test "append to a new local array (got '$OUT')"
fi

OUT=$("$CJSH_PATH" --no-config -c 'uname >/dev/null
f() { local PATH=/nonexistent; uname >/dev/null 2>&1 && echo found || echo notfound; }; f
g() { local PATH; PATH=/nonexistent; uname >/dev/null 2>&1 && echo found || echo notfound; }; g
uname >/dev/null && echo restored' 2>&1)
if [ "$OUT" = "$(printf 'notfound\nnotfound\nrestored')" ]; then
    pass_test "a local PATH changes command lookup"
else
    fail_test "local PATH command lookup (got '$OUT')"
fi

# Bash 5.3 gives the same output for each of these cases.
check_readonly_local() {
    OUT=$("$CJSH_PATH" --no-config -c "$2" 2>/dev/null)
    if [ "$OUT" = "$3" ]; then
        pass_test "$1"
    else
        fail_test "$1 (expected '$3', got '$OUT')"
    fi
}

check_readonly_local "readonly on a local variable ends with its function" \
    'f() { local r=1; readonly r; echo "$r"; }; f; f; r=2; echo "$r"' "$(printf '1\n1\n2')"
check_readonly_local "readonly NAME=VALUE assigns a local variable" \
    'r=0; f() { local r; readonly r=1; echo "$r"; }; f; f; echo "$r"' "$(printf '1\n1\n0')"
check_readonly_local "readonly marks the local variable of a caller" \
    'g() { readonly r=7; }; f() { local r=1; g; echo "$r"; (r=2); echo "$r"; }; f; r=3; echo "$r"' \
    "$(printf '7\n7\n3')"
check_readonly_local "readonly marks a local array" \
    'f() { local -a r=(1 2); readonly r; echo "${r[@]}"; }; f; f; r=3; echo "$r"' \
    "$(printf '1 2\n1 2\n3')"
check_readonly_local "a repeated readonly keeps the scope of a local variable" \
    'f() { local r=1; readonly r; readonly r; }; f; r=2; echo "$r"' "2"
check_readonly_local "readonly in a function without a local variable stays global" \
    'f() { readonly r=1; }; f; (r=2); echo "$r"' "1"
check_readonly_local "readonly follows a nameref" \
    'declare -n ref=x; readonly ref=1; (x=2; echo "$x"); echo "$x"' "$(printf '1\n1')"

echo ""
echo "Local Variable Scoping Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
