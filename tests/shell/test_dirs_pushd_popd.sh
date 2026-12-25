#!/usr/bin/env sh

# test_dirs_pushd_popd.sh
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
CJSH_CMD="$CJSH_PATH --no-smart-cd"

echo "Test: dirs/pushd/popd..."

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

TMPROOT="$(mktemp -d 2>/dev/null)"
if [ -z "$TMPROOT" ] || [ ! -d "$TMPROOT" ]; then
  TMPROOT="$(mktemp -d -t cjsh_dirs 2>/dev/null)"
fi

if [ -z "$TMPROOT" ] || [ ! -d "$TMPROOT" ]; then
  fail_test "mktemp for directory stack tests"
  exit 1
fi

cleanup() {
  rm -rf "$TMPROOT"
}
trap cleanup EXIT

mkdir -p "$TMPROOT/one" "$TMPROOT/two" "$TMPROOT/space dir" "$TMPROOT/home"

ROOT_DIR="$(cd "$TMPROOT" && pwd -P)"
DIR_ONE="$(cd "$TMPROOT/one" && pwd -P)"
DIR_TWO="$(cd "$TMPROOT/two" && pwd -P)"
DIR_SPACE="$(cd "$TMPROOT/space dir" && pwd -P)"

# dirs prints the home directory as ~, and the test directory can be below the real home.
HOME="$ROOT_DIR/home"
export HOME

OUT=$($CJSH_CMD -c "cd; dirs; dirs -l")
if [ "$OUT" = "~
$HOME" ]; then
  pass_test "dirs shows the home directory as ~"
else
  fail_test "dirs shows the home directory as ~ (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; dirs")
if [ "$OUT" = "$ROOT_DIR" ]; then
  pass_test "dirs shows current directory"
else
  fail_test "dirs shows current directory (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; dirs")
if [ "$OUT" = "$DIR_ONE $ROOT_DIR" ]; then
  pass_test "pushd adds current directory to stack"
else
  fail_test "pushd adds current directory to stack (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; pushd \"$DIR_TWO\" >/dev/null; dirs")
if [ "$OUT" = "$DIR_TWO $DIR_ONE $ROOT_DIR" ]; then
  pass_test "pushd twice orders stack correctly"
else
  fail_test "pushd twice orders stack correctly (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; pushd >/dev/null; dirs")
if [ "$OUT" = "$ROOT_DIR $DIR_ONE" ]; then
  pass_test "pushd with no args swaps current and stack top"
else
  fail_test "pushd with no args swaps current and stack top (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; pushd \"$DIR_TWO\" >/dev/null; popd >/dev/null; dirs")
if [ "$OUT" = "$DIR_ONE $ROOT_DIR" ]; then
  pass_test "popd removes top of stack"
else
  fail_test "popd removes top of stack (got '$OUT')"
fi

$CJSH_CMD -c "cd \"$ROOT_DIR\"; popd" >/dev/null 2>&1
if [ $? -eq 1 ]; then
  pass_test "popd on empty stack returns error"
else
  fail_test "popd on empty stack should return error"
fi

$CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd" >/dev/null 2>&1
if [ $? -eq 1 ]; then
  pass_test "pushd with empty stack returns error"
else
  fail_test "pushd with empty stack should return error"
fi

$CJSH_CMD -c "dirs extra" >/dev/null 2>&1
if [ $? -eq 2 ]; then
  pass_test "dirs with too many args returns error"
else
  fail_test "dirs with too many args should return error"
fi

OUT=$($CJSH_CMD -c "dirs --help" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "Usage: dirs"; then
  pass_test "dirs --help returns usage"
else
  fail_test "dirs --help should return usage"
fi

OUT=$($CJSH_CMD -c "pushd --help" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "Usage: pushd"; then
  pass_test "pushd --help returns usage"
else
  fail_test "pushd --help should return usage"
fi

OUT=$($CJSH_CMD -c "popd --help" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "Usage: popd"; then
  pass_test "popd --help returns usage"
else
  fail_test "popd --help should return usage"
fi

$CJSH_CMD -c "pushd \"$DIR_ONE\" \"$DIR_TWO\"" >/dev/null 2>&1
if [ $? -eq 1 ]; then
  pass_test "pushd with too many args returns error"
else
  fail_test "pushd with too many args should return error"
fi

$CJSH_CMD -c "popd extra" >/dev/null 2>&1
if [ $? -eq 2 ]; then
  pass_test "popd with too many args returns error"
else
  fail_test "popd with too many args should return error"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_SPACE\" >/dev/null; dirs")
if [ "$OUT" = "$DIR_SPACE $ROOT_DIR" ]; then
  pass_test "pushd supports directories with spaces"
else
  fail_test "pushd should support directories with spaces (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; dirs --help >/dev/null; dirs")
if [ "$OUT" = "$DIR_ONE $ROOT_DIR" ]; then
  pass_test "dirs help does not mutate directory stack"
else
  fail_test "dirs help should not mutate stack (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; pushd \"$ROOT_DIR/nope\" >/dev/null 2>&1; dirs")
if [ "$OUT" = "$DIR_ONE $ROOT_DIR" ]; then
  pass_test "failed pushd does not alter stack"
else
  fail_test "failed pushd should not alter stack (got '$OUT')"
fi

mkdir -p "$TMPROOT/popd-target" "$TMPROOT/popd-holder"
POPD_TARGET="$(cd "$TMPROOT/popd-target" && pwd -P)"
POPD_HOLDER="$(cd "$TMPROOT/popd-holder" && pwd -P)"

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$POPD_TARGET\" >/dev/null; pushd \"$POPD_HOLDER\" >/dev/null; rm -rf \"$POPD_TARGET\"; popd >/dev/null 2>&1; echo \"status:\$?\"; dirs")
EXPECTED="status:1
$POPD_HOLDER $POPD_TARGET $ROOT_DIR"
if [ "$OUT" = "$EXPECTED" ]; then
  pass_test "failed popd keeps stack unchanged"
else
  fail_test "failed popd should keep stack unchanged (got '$OUT')"
fi

mkdir -p "$TMPROOT/swap-target" "$TMPROOT/swap-holder"
SWAP_TARGET="$(cd "$TMPROOT/swap-target" && pwd -P)"
SWAP_HOLDER="$(cd "$TMPROOT/swap-holder" && pwd -P)"

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$SWAP_TARGET\" >/dev/null; pushd \"$SWAP_HOLDER\" >/dev/null; rm -rf \"$SWAP_TARGET\"; pushd >/dev/null 2>&1; echo \"status:\$?\"; dirs")
EXPECTED="status:1
$SWAP_HOLDER $SWAP_TARGET $ROOT_DIR"
if [ "$OUT" = "$EXPECTED" ]; then
  pass_test "failed pushd swap keeps stack unchanged"
else
  fail_test "failed pushd swap should keep stack unchanged (got '$OUT')"
fi

# pushd and popd print the stack after each change, as Bash and zsh do.
OUT=$(HOME="$DIR_ONE" $CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd one; pushd \"$DIR_TWO\"; pushd; pushd -n \"$DIR_SPACE\"; popd -n; popd; popd" 2>&1)
EXPECTED="~ $ROOT_DIR
$DIR_TWO ~ $ROOT_DIR
~ $DIR_TWO $ROOT_DIR
~ $DIR_SPACE $DIR_TWO $ROOT_DIR
~ $DIR_TWO $ROOT_DIR
$DIR_TWO $ROOT_DIR
$ROOT_DIR"
if [ "$OUT" = "$EXPECTED" ]; then
  pass_test "pushd and popd print the stack"
else
  fail_test "pushd and popd print the stack (got '$OUT')"
fi

# +N counts from the left and -N from the right. Both start at zero.
OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; pushd \"$DIR_TWO\" >/dev/null; pushd +1; pwd; pushd -0; pwd; pushd +0; pushd -n +1; echo \"status:\$?\"; dirs; pwd" 2>&1)
EXPECTED="$DIR_ONE $ROOT_DIR $DIR_TWO
$DIR_ONE
$DIR_TWO $DIR_ONE $ROOT_DIR
$DIR_TWO
$DIR_TWO $DIR_ONE $ROOT_DIR
status:0
$DIR_TWO $ROOT_DIR $DIR_TWO
$DIR_TWO"
if [ "$OUT" = "$EXPECTED" ]; then
  pass_test "pushd +N and -N turn the stack"
else
  fail_test "pushd +N and -N turn the stack (got '$OUT')"
fi

OUT=$($CJSH_CMD -c "cd \"$ROOT_DIR\"; pushd \"$DIR_ONE\" >/dev/null; pushd \"$DIR_TWO\" >/dev/null; popd -0; popd +1; popd +0 2>/dev/null; echo \"status:\$?\"; pushd +3 2>/dev/null; echo \"status:\$?\"; pushd -z 2>/dev/null; echo \"status:\$?\"; popd -z 2>/dev/null; echo \"status:\$?\"; pushd -n; echo \"status:\$?\"" 2>&1)
EXPECTED="$DIR_TWO $DIR_ONE
$DIR_TWO
status:1
status:1
status:2
status:2
status:0"
if [ "$OUT" = "$EXPECTED" ]; then
  pass_test "popd +N and -N remove one entry and report index errors"
else
  fail_test "popd +N and -N remove one entry and report index errors (got '$OUT')"
fi

echo ""
echo "Directory Stack Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
  echo "PASS"
  exit 0
else
  echo "FAIL"
  exit 1
fi
