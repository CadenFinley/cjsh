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

echo "Testing type builtin..."
"$CJSH_PATH" -c "type echo" >/tmp/type_test.out 2>&1
if [ $? -eq 0 ] && grep -q "echo" /tmp/type_test.out; then
    pass_test "type builtin command"
else
    fail_test "type builtin command"
fi

echo "Testing getopts builtin..."
cat > /tmp/getopts_test.sh << 'EOF'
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

echo "input" | "$CJSH_PATH" -c "read -p 'Enter: ' var; echo \$var" >/tmp/read_prompt_test.out 2>&1
if [ $? -eq 0 ]; then
    pass_test "read builtin with prompt"
else
    fail_test "read builtin with prompt"
fi

rm -f /tmp/readonly_test.out /tmp/umask_test.out /tmp/umask_set_test.out /tmp/times_test.out
rm -f /tmp/type_test.out /tmp/type_external_test.out /tmp/hash_test.out /tmp/hash_clear_test.out
rm -f /tmp/getopts_test.sh /tmp/getopts_result.out /tmp/test_builtin.out /tmp/bracket_test.out
rm -f /tmp/string_test.out /tmp/read_test.out /tmp/read_prompt_test.out /tmp/version_test.out
rm -f /tmp/help_test.out /tmp/help_echo_test.out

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
