#!/usr/bin/env sh

# test_control_structures.sh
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
echo "Test: control structures..."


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

assert_error_contains() {
  description="$1"
  command_text="$2"
  expected_substring="$3"

  OUTPUT=$("$CJSH_PATH" -c "$command_text" 2>&1)
  STATUS=$?

  if [ $STATUS -eq 0 ]; then
    fail_test "$description (unexpected success)"
    echo "$OUTPUT"
    exit 1
  fi

  if ! printf "%s" "$OUTPUT" | grep -q "$expected_substring"; then
    fail_test "$description (missing message)"
    echo "$OUTPUT"
    exit 1
  fi

  pass_test "$description"
}

assert_stdin_error_contains() {
  description="$1"
  script_text="$2"
  expected_substring="$3"

  OUTPUT=$(printf "%s\n" "$script_text" | "$CJSH_PATH" 2>&1)
  STATUS=$?

  if [ $STATUS -eq 0 ]; then
    fail_test "$description (unexpected success)"
    echo "$OUTPUT"
    exit 1
  fi

  if ! printf "%s" "$OUTPUT" | grep -q "$expected_substring"; then
    fail_test "$description (missing message)"
    echo "$OUTPUT"
    exit 1
  fi

  pass_test "$description"
}

IF_OUTPUT=$("$CJSH_PATH" -c "if [ 1 -eq 1 ]; then printf ok; else printf fail; fi")
if [ "$IF_OUTPUT" != "ok" ]; then
  fail_test "if statement"
  exit 1
else
  pass_test "if statement"
fi

FOR_OUTPUT=$("$CJSH_PATH" -c "count=0; for i in 1 2 3; do count=\$((count+i)); done; printf \$count")
if [ "$FOR_OUTPUT" != "6" ]; then
  fail_test "for loop"
  exit 1
else
  pass_test "for loop"
fi

WHILE_OUTPUT=$("$CJSH_PATH" -c "count=0; i=1; while [ \$i -le 3 ]; do count=\$((count+i)); i=\$((i+1)); done; printf \$count")
if [ "$WHILE_OUTPUT" != "6" ]; then
  fail_test "while loop"
  exit 1
else
  pass_test "while loop"
fi

if WHILE_OUTPUT=$("$CJSH_PATH" --no-config -c '
    i=0
    while i=$((i+1)); if [ "$i" -eq 1 ]; then continue; fi; [ "$i" -le 2 ]; do
        echo "$i"
    done
') && [ "$WHILE_OUTPUT" = "2" ]; then
    pass_test "continue in a while condition skips that iteration"
else
    fail_test "continue in a while condition produced '$WHILE_OUTPUT'"
fi

assert_error_contains "for rejects assignment to a readonly loop variable" \
    'readonly value; for value in item; do echo unexpected; done' "value: readonly variable"

assert_error_contains "inline for missing do" "for i in 1 2 3 do echo \$i" "missing 'do' keyword"
MULTILINE_FOR_MISSING_DO='for i in 1 2 3
echo $i
done'
assert_stdin_error_contains "multiline for missing do" "$MULTILINE_FOR_MISSING_DO" "missing 'do' keyword"
assert_error_contains "multiline for missing done" "for i in 1 2 3; do echo \$i" "missing closing 'done'"
assert_error_contains "for keyword items still require a do delimiter" "for i in do done" "missing 'do' keyword"
assert_error_contains "for missing do keyword" "for i in 1 2 3 echo \$i" "missing 'do' keyword"
assert_error_contains "for missing do after semicolon" "for i in {1..3};" "missing 'do' keyword"
assert_error_contains "while missing done" "while true; do echo ok" "missing 'done'"
assert_error_contains "while missing condition" "while do echo ok; done" "loop missing condition expression"
assert_error_contains "while missing do keyword" "while true echo ok" "missing 'do' keyword"
MULTILINE_WHILE_MISSING_DO='while true
echo ok
done'
assert_stdin_error_contains "multiline while missing do" "$MULTILINE_WHILE_MISSING_DO" "missing 'do' keyword"
assert_error_contains "while missing semicolon do" "while true; echo ok" "missing 'do' keyword"
assert_error_contains "until missing done" "until false; do echo ok" "missing 'done'"
assert_error_contains "until missing condition" "until do echo ok; done" "loop missing condition expression"
assert_error_contains "until missing do keyword" "until false echo ok" "missing 'do' keyword"
MULTILINE_UNTIL_MISSING_DO='until false
echo ok
done'
assert_stdin_error_contains "multiline until missing do" "$MULTILINE_UNTIL_MISSING_DO" "missing 'do' keyword"
assert_error_contains "if missing fi" "if true; then echo ok" "expected 'fi'"
assert_error_contains "if missing then" "if true echo ok" "expected 'then'"
assert_error_contains "if missing condition" "if then" "missing condition"
MULTILINE_IF_MISSING_THEN='if true
echo ok
fi'
assert_stdin_error_contains "multiline if missing then" "$MULTILINE_IF_MISSING_THEN" "expected 'then'"
assert_error_contains "case missing esac" "case foo in foo) echo ok ;;" "missing 'esac'"
assert_error_contains "case missing in keyword" "case foo foo) echo ok ;; esac" "missing 'in' keyword"
MULTILINE_CASE_MISSING_IN='case foo
foo) echo ok ;;
esac'
assert_stdin_error_contains "multiline case missing in" "$MULTILINE_CASE_MISSING_IN" "missing 'in' keyword"

echo ""
echo "Control Structures Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
