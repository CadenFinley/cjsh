#!/usr/bin/env sh

# test_getopts_comprehensive.sh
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

echo "Test: getopts comprehensive..."
TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-getopts.XXXXXX")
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

cat > "$TEST_TMPDIR/test_getopts1.sh" << 'EOF'
#!/bin/sh
while getopts "a:b:c" opt; do
    case $opt in
        a) echo "opt_a=$OPTARG";;
        b) echo "opt_b=$OPTARG";;
        c) echo "opt_c";;
        ?) exit 1;;
    esac
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts1.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts1.sh" -a value1 -b value2 -c)
EXPECTED="opt_a=value1
opt_b=value2
opt_c"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "getopts basic parsing (output mismatch)"
else
    pass_test "getopts basic parsing"
fi
rm -f "$TEST_TMPDIR/test_getopts1.sh"

cat > "$TEST_TMPDIR/test_getopts2.sh" << 'EOF'
#!/bin/sh
count=0
while getopts "abc" opt; do
    count=$((count + 1))
done
echo "$count"
EOF
chmod +x "$TEST_TMPDIR/test_getopts2.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts2.sh")
if [ "$OUT" != "0" ]; then
    fail_test "getopts with no arguments (got '$OUT', expected '0')"
else
    pass_test "getopts with no arguments"
fi
rm -f "$TEST_TMPDIR/test_getopts2.sh"

cat > "$TEST_TMPDIR/test_getopts3.sh" << 'EOF'
#!/bin/sh
while getopts "abc" opt; do
    echo "opt=$opt"
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts3.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts3.sh" -abc)
EXPECTED="opt=a
opt=b
opt=c"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "getopts combined short options (output mismatch)"
else
    pass_test "getopts combined short options"
fi
rm -f "$TEST_TMPDIR/test_getopts3.sh"

cat > "$TEST_TMPDIR/test_getopts4.sh" << 'EOF'
#!/bin/sh
while getopts "a" opt; do
    :
done
echo "$OPTIND"
EOF
chmod +x "$TEST_TMPDIR/test_getopts4.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts4.sh" -a -a)
if [ "$OUT" != "3" ]; then
    fail_test "getopts OPTIND tracking (got '$OUT', expected '3')"
else
    pass_test "getopts OPTIND tracking"
fi
rm -f "$TEST_TMPDIR/test_getopts4.sh"

cat > "$TEST_TMPDIR/test_getopts5.sh" << 'EOF'
#!/bin/sh
while getopts "a:" opt; do
    case $opt in
        a) echo "opt_a=$OPTARG";;
        \?) echo "error"; exit 1;;
    esac
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts5.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts5.sh" -a 2>&1)
if echo "$OUT" | grep -q "error"; then
    pass_test "getopts missing required argument"
else
    fail_test "getopts missing required argument (expected error)"
fi
rm -f "$TEST_TMPDIR/test_getopts5.sh"

cat > "$TEST_TMPDIR/test_getopts6.sh" << 'EOF'
#!/bin/sh
while getopts "a" opt; do
    echo "opt=$opt"
done
shift $((OPTIND-1))
echo "remaining=$*"
EOF
chmod +x "$TEST_TMPDIR/test_getopts6.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts6.sh" -a file1 file2)
EXPECTED="opt=a
remaining=file1 file2"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "getopts with non-option arguments (output mismatch)"
else
    pass_test "getopts with non-option arguments"
fi
rm -f "$TEST_TMPDIR/test_getopts6.sh"

cat > "$TEST_TMPDIR/test_getopts7.sh" << 'EOF'
#!/bin/sh
while getopts ":a:b" opt; do
    case $opt in
        a) echo "opt_a=$OPTARG";;
        b) echo "opt_b";;
        :) echo "missing_arg=$OPTARG";;
        \?) echo "invalid=$OPTARG";;
    esac
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts7.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts7.sh" -a)
if echo "$OUT" | grep -q "missing_arg"; then
    pass_test "getopts silent error mode"
else
    fail_test "getopts silent error mode (implementation dependent)"
fi
rm -f "$TEST_TMPDIR/test_getopts7.sh"

cat > "$TEST_TMPDIR/test_getopts8.sh" << 'EOF'
#!/bin/sh
parse_opts() {
    while getopts "x:y" opt; do
        case $opt in
            x) echo "x=$OPTARG";;
            y) echo "y";;
        esac
    done
}
parse_opts -x value -y
EOF
chmod +x "$TEST_TMPDIR/test_getopts8.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts8.sh")
EXPECTED="x=value
y"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "getopts in function (output mismatch)"
else
    pass_test "getopts in function"
fi
rm -f "$TEST_TMPDIR/test_getopts8.sh"

cat > "$TEST_TMPDIR/test_getopts9.sh" << 'EOF'
#!/bin/sh
while getopts "a:" opt; do
    case $opt in
        a) echo "opt_a='$OPTARG'";;
    esac
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts9.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts9.sh" -a "hello world")
if [ "$OUT" = "opt_a='hello world'" ]; then
    pass_test "getopts option argument with spaces"
else
    fail_test "getopts option argument with spaces (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_getopts9.sh"

cat > "$TEST_TMPDIR/test_getopts10.sh" << 'EOF'
#!/bin/sh
parse1() {
    OPTIND=1
    while getopts "a" opt; do
        echo "parse1: $opt"
    done
}
parse2() {
    OPTIND=1
    while getopts "b" opt; do
        echo "parse2: $opt"
    done
}
parse1 -a
parse2 -b
EOF
chmod +x "$TEST_TMPDIR/test_getopts10.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts10.sh")
EXPECTED="parse1: a
parse2: b"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "getopts reset between calls (output mismatch)"
else
    pass_test "getopts reset between calls"
fi
rm -f "$TEST_TMPDIR/test_getopts10.sh"

cat > "$TEST_TMPDIR/test_getopts11.sh" << 'EOF'
#!/bin/sh
while getopts "o:" opt; do
    case $opt in
        o) echo "option=$OPTARG";;
    esac
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts11.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts11.sh" -o key=value)
if [ "$OUT" = "option=key=value" ]; then
    pass_test "getopts argument with equals sign"
else
    fail_test "getopts argument with equals sign (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_getopts11.sh"

cat > "$TEST_TMPDIR/test_getopts12.sh" << 'EOF'
#!/bin/sh
while getopts "1:2" opt; do
    case $opt in
        1) echo "one=$OPTARG";;
        2) echo "two";;
    esac
done
EOF
chmod +x "$TEST_TMPDIR/test_getopts12.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_getopts12.sh" -1 arg -2)
EXPECTED="one=arg
two"
if [ "$OUT" != "$EXPECTED" ]; then
    fail_test "getopts numeric options (not all shells support this)"
else
    pass_test "getopts numeric options"
fi
rm -f "$TEST_TMPDIR/test_getopts12.sh"

OUT=$("$CJSH_PATH" -c 'GETOPTS_POS=-1; getopts a opt -a && echo "$opt"')
if [ "$OUT" = a ]; then
    pass_test "getopts resets a negative option position"
else
    fail_test "getopts with a negative option position (got '$OUT')"
fi

# A readonly OPTIND keeps its value with an error. A readonly NAME gives status 2 (bash 5.3).
OUT=$("$CJSH_PATH" -c 'OPTIND=1; readonly OPTIND; getopts a opt -a; echo "g=$? O=$OPTIND opt=$opt"' 2>&1)
OUT2=$("$CJSH_PATH" -c 'readonly opt; getopts a opt -a; echo "g=$?"' 2>&1)
OUT3=$("$CJSH_PATH" -c 'OPTARG=keep; readonly OPTARG; getopts a opt -a; echo "g=$? A=$OPTARG opt=$opt O=$OPTIND"' 2>&1)
OUT4=$("$CJSH_PATH" -c 'OPTARG=keep; readonly OPTARG; getopts a: opt -a value; echo "g=$? A=$OPTARG opt=$opt O=$OPTIND"' 2>&1)
OUT5=$("$CJSH_PATH" -c 'OPTIND=1; readonly OPTIND; getopts a OPTIND -a; echo "g=$? O=$OPTIND"' 2>&1)
if [ "$OUT" = "cjsh: line 1: getopts: invalid argument: OPTIND: readonly variable
g=0 O=1 opt=a" ] && [ "$OUT2" = "cjsh: line 1: getopts: invalid argument: opt: readonly variable
g=2" ] && [ "$OUT3" = "cjsh: line 1: getopts: invalid argument: OPTARG: readonly variable
g=2 A=keep opt=a O=2" ] && [ "$OUT4" = "cjsh: line 1: getopts: invalid argument: OPTARG: readonly variable
g=2 A=keep opt=a O=3" ] && [ "$OUT5" = "cjsh: line 1: getopts: invalid argument: OPTIND: readonly variable
cjsh: line 1: getopts: invalid argument: OPTIND: readonly variable
g=2 O=1" ]; then
    pass_test "getopts with readonly variables"
else
    fail_test "getopts with readonly variables (got: $OUT / $OUT2 / $OUT3 / $OUT4 / $OUT5)"
fi

# An OPTIND after the last argument moves back to the end of the new list (bash 5.3, dash).
OUT=$("$CJSH_PATH" -c 'set -- -h -c foo x; while getopts "hc:" o; do :; done; echo "O=$OPTIND"
set --; while getopts "hc:" o; do :; done; echo "O=$OPTIND"
OPTIND=5; set -- -f; while getopts "f" o; do echo f; done; echo "O=$OPTIND"
OPTIND=9; getopts "f" o -f -f; echo "g=$? O=$OPTIND"' 2>&1)
EXPECTED="O=4
O=1
O=2
g=1 O=3"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "getopts moves a late OPTIND to the end of the list"
else
    fail_test "getopts moves a late OPTIND to the end of the list (got '$OUT')"
fi

# Assigning OPTIND=1 resets mid-word option parsing; local OPTIND preserves outer state.
OUT=$("$CJSH_PATH" --no-config --dialect bash -c '
    set -- -abc
    getopts abc o
    printf "%s:" "$o"
    OPTIND=1
    getopts abc o
    printf "%s:" "$o"
    OPTIND=0
    getopts abc o
    printf "%s:" "$o"
    unset OPTIND
    getopts abc o
    printf "%s\n" "$o"
    f() {
        local OPTIND=1 o
        getopts xyz o
        printf "f=%s:" "$o"
    }
    set -- -abc
    OPTIND=1
    getopts abc o
    printf "o1=%s:" "$o"
    f -xyz
    getopts abc o
    printf "o2=%s\n" "$o"
' 2>&1)
EXPECTED="a:a:a:a
o1=a:f=x:o2=b"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "OPTIND=1 and local OPTIND reset and preserve mid-group getopts position"
else
    fail_test "OPTIND mid-group reset (got '$OUT', expected '$EXPECTED')"
fi

for mode in "" "--dialect bash"; do
    OUT=$("$CJSH_PATH" --no-config $mode -c '
        g() { local OPTIND; getopts xyz o; echo "$o"; }
        set -- -abc
        getopts abc q
        g -xy
        getopts abc q
        echo "$q"
    ' 2>&1)
    EXPECTED="x
b"
    if [ "$OUT" = "$EXPECTED" ]; then
        pass_test "unassigned local OPTIND restarts getopts and restores caller (${mode:-native})"
    else
        fail_test "unassigned local OPTIND (${mode:-native}) got '$OUT'"
    fi
done

echo ""
echo "Getopts Comprehensive Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
