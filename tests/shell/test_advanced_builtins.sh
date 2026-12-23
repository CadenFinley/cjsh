#!/usr/bin/env sh

# test_advanced_builtins.sh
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

echo "Test: advanced builtin commands..."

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

TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_advanced_builtins.XXXXXX") || exit 1
trap 'rm -rf "$TEST_TMPDIR"' EXIT HUP INT TERM

echo "Testing type builtin..."
"$CJSH_PATH" -c "type echo" >"$TEST_TMPDIR/type_test.out" 2>&1
if [ $? -eq 0 ] && grep -q "echo" "$TEST_TMPDIR/type_test.out"; then
    pass_test "type builtin command"
else
    fail_test "type builtin command"
fi

echo "Testing getopts builtin..."
cat > "$TEST_TMPDIR/getopts_test.sh" << 'EOF'
#!/bin/sh
while getopts "ab:c" opt; do
    case $opt in
        a) echo "option a" ;;
        b) echo "option b: $OPTARG" ;;
        c) echo "option c" ;;
        \?) echo "invalid option" >&2 ;;
    esac
done
EOF

echo "input" | "$CJSH_PATH" -c "read -p 'Enter: ' var; echo \$var" >"$TEST_TMPDIR/read_prompt_test.out" 2>&1
if [ $? -eq 0 ]; then
    pass_test "read builtin with prompt"
else
    fail_test "read builtin with prompt"
fi

echo ""
echo "Advanced Builtin Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
