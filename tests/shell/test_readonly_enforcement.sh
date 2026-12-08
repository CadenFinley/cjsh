#!/usr/bin/env sh

# test_readonly_enforcement.sh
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


echo "Test: readonly enforcement on every write path..."

TESTS_PASSED=0
TESTS_FAILED=0

check() {
    name=$1 expected=$2 script=$3
    actual=$("$CJSH_PATH" --no-config -c "$script" 2>/dev/null)
    if [ "$actual" = "$expected" ]; then
        echo "PASS: $name"
        TESTS_PASSED=$((TESTS_PASSED + 1))
    else
        echo "FAIL: $name (expected '$expected', got '$actual')"
        TESTS_FAILED=$((TESTS_FAILED + 1))
    fi
}

check "nameref write" "a" 'readonly RO=a; declare -n r=RO; r=bad; echo $RO'
check "nameref unset" "[a]" 'readonly RO=a; declare -n r=RO; unset r; echo "[$RO]"'
check "declare -a" "1 a" 'readonly RO=a; declare -a RO; echo $? $RO'
check "declare -A" "1 a" 'readonly RO=a; declare -A RO; echo $? $RO'
check "local -r stays local and cannot be redeclared" "1
g=3" 'f() { local -r x=1; local x=2; echo $x; }; f; x=3; echo g=$x'
check "for loop" "1 a" 'readonly RO=a; for RO in b; do echo body; done; echo $? $RO'
check "arithmetic" "1" 'readonly RO=1; ( ((RO=99)) ); echo $RO'
check "cd with readonly PWD" "1" 'readonly PWD; cd /; echo $?'
check "wait -p" "1 a" 'readonly RO=a; sleep 0 & wait -p RO $!; echo $? $RO'
check "coproc name" "a" 'readonly RO=a; coproc RO { true; }; echo $RO'
check "prefix on an external command" "1" 'readonly RO=a; RO=bad /usr/bin/env >/dev/null; echo $?'
check "prefix on a builtin" "1 a" 'readonly RO=a; RO=bad true; echo $? $RO'
check "prefix on a function" "1" 'readonly RO=a; f() { echo "f=$RO"; }; RO=bad f; echo $?'
check "prefix on a pipeline stage" "0" 'readonly RO=a; RO=bad /usr/bin/env | grep -c ^RO='

echo ""
echo "Readonly Enforcement Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
