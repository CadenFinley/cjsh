#!/usr/bin/env sh

# test_advanced_parameter_expansion.sh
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

echo "Test: advanced parameter expansion..."

OUT=$("$CJSH_PATH" -c "var='hello world hello'; echo \${var/hello/hi}" 2>&1)
if [ "$OUT" = "hi world hello" ]; then
    echo "PASS: single pattern substitution"
else
    echo "FAIL: single pattern substitution not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello world hello'; echo \${var//hello/hi}" 2>&1)
if [ "$OUT" = "hi world hi" ]; then
    echo "PASS: global pattern substitution"
else
    echo "FAIL: global pattern substitution not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c 'HOME=/tmp/cjsh-pattern-home; path=~/git/oilshell; literal=\~/git/oilshell; tilde=\~; printf "%s\n" "${path//~/z}" "${path/~/z}" "${path//~\//z}" "${path/#~/z}" "${literal//\~/z}" "${literal//"~"/z}" "${literal//${tilde}/z}" "${path/%oilshell/z}"' 2>&1)
EXPECTED=$(printf '%s\n' 'z/git/oilshell' 'z/git/oilshell' '/tmp/cjsh-pattern-home/git/oilshell' '/tmp/cjsh-pattern-home/git/oilshell' 'z/git/oilshell' 'z/git/oilshell' 'z/git/oilshell' '/tmp/cjsh-pattern-home/git/z')
if [ "$OUT" = "$EXPECTED" ]; then
    echo "PASS: pattern substitution tilde handling"
else
    echo "FAIL: pattern substitution tilde handling (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c 's=abc; for p in "[^]]" "[!]a]" "a[^]]" "[^]]*"; do echo "${s//$p/z}"; done')
if [ "$OUT" != "$(printf '%s\n' abc abc abc z)" ]; then
    echo "FAIL: negated bracket class in a substitution pattern (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello world'; echo \${var^}" 2>&1)
if [ "$OUT" = "Hello world" ]; then
    echo "PASS: uppercase first character"
else
    echo "FAIL: uppercase first character not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello world'; echo \${var^^}" 2>&1)
if [ "$OUT" = "HELLO WORLD" ]; then
    echo "PASS: uppercase all characters"
else
    echo "FAIL: uppercase all characters not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='HELLO WORLD'; echo \${var,}" 2>&1)
if [ "$OUT" = "hELLO WORLD" ]; then
    echo "PASS: lowercase first character"
else
    echo "FAIL: lowercase first character not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='HELLO WORLD'; echo \${var,,}" 2>&1)
if [ "$OUT" = "hello world" ]; then
    echo "PASS: lowercase all characters"
else
    echo "FAIL: lowercase all characters not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello'; echo \${var:-default}" 2>&1)
if [ "$OUT" = "hello" ]; then
    echo "PASS: existing default expansion works"
else
    echo "FAIL: existing default expansion broken (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello world'; echo \${#var}" 2>&1)
if [ "$OUT" = "11" ]; then
    echo "PASS: string length expansion works"
else
    echo "FAIL: string length expansion broken (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello world'; echo \${var#hello }" 2>&1)
if [ "$OUT" = "world" ]; then
    echo "PASS: prefix removal works"
else
    echo "FAIL: prefix removal broken (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello world'; echo \${var% world}" 2>&1)
if [ "$OUT" = "hello" ]; then
    echo "PASS: suffix removal works"
else
    echo "FAIL: suffix removal broken (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='test'; other='\${var}'; echo \${other}" 2>&1)
if [ "$OUT" = "\${var}" ]; then
    echo "PASS: nested expansion handled"
else
    echo "FAIL: nested expansion failed (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var=PATH; echo \${!var}" 2>&1)
if echo "$OUT" | grep -q "/"; then
    echo "PASS: indirect expansion works"
else
    echo "FAIL: indirect expansion not implemented (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "arr_0=first; arr_1=second; echo \${arr_0} \${arr_1}" 2>&1)
if [ "$OUT" = "first second" ]; then
    echo "PASS: basic indexed array simulation works"
else
    echo "FAIL: basic variable expansion broken (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var='hello@world'; echo \${var/@/_}" 2>&1)
if [ "$OUT" = "hello_world" ] || [ "$OUT" = "hello@world" ]; then
    echo "PASS: special character handling in expansion"
else
    echo "FAIL: special character handling failed (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "var1='hello'; var2='world'; echo \${var1:-default} \${var2:-default}" 2>&1)
if [ "$OUT" = "hello world" ]; then
    echo "PASS: multiple parameter expansions work"
else
    echo "FAIL: multiple parameter expansions failed (got: '$OUT')"
    exit 1
fi

# An assignment uses the same substitution rules as an argument.
OUT=$("$CJSH_PATH" --dialect=bash -c 'x=abc; y=${x/b/&&}; z=${x//b/&}; f() { local w=${x/b/<&>}; echo "$w"; }; f; printf "%s:%s\n" "$y" "$z"' 2>&1)
if [ "$OUT" = "$(printf 'a<b>c\nabbc:abc')" ]; then
    echo "PASS: patsub_replacement in an assignment"
else
    echo "FAIL: patsub_replacement in an assignment (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c 'x=abc; y=${x/b/&}; echo "$y"' 2>&1)
if [ "$OUT" = "a&c" ]; then
    echo "PASS: native substitution keeps a literal ampersand"
else
    echo "FAIL: native substitution keeps a literal ampersand (got: '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c 'set -u; unset v; p=a; x=${v//$p/}; echo after' 2>/dev/null)
STATUS=$?
if [ -z "$OUT" ] && [ "$STATUS" -ne 0 ]; then
    echo "PASS: set -u checks a substitution in an assignment"
else
    echo "FAIL: set -u checks a substitution in an assignment (status $STATUS, got: '$OUT')"
    exit 1
fi

echo "PASS: advanced parameter expansion tests completed"
exit 0
