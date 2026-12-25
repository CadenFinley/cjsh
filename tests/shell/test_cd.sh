#!/usr/bin/env sh

# test_cd.sh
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
echo "Test: builtin cd..."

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

OUTPUT=$("$CJSH_PATH" -c "cd /tmp; pwd")
if [ "$OUTPUT" = "/tmp" ] || [ "$OUTPUT" = "/private/tmp" ]; then
  pass_test "cd to /tmp"
else
  fail_test "cd to /tmp - expected '/tmp', got '$OUTPUT'"
  exit 1
fi

OUTPUT=$("$CJSH_PATH" -c 'my_cd(){ cd /tmp; }; my_cd; pwd')
if [ "$OUTPUT" = "/tmp" ] || [ "$OUTPUT" = "/private/tmp" ]; then
  pass_test "cd inside function updates PWD"
else
  fail_test "cd inside function - expected '/tmp', got '$OUTPUT'"
  exit 1
fi

AUTO_CD_TMP="$(mktemp -d 2>/dev/null)"
if [ -n "$AUTO_CD_TMP" ] && [ -d "$AUTO_CD_TMP" ]; then
  AUTO_CD_BIN="$AUTO_CD_TMP/bin"
  mkdir -p "$AUTO_CD_BIN" "$AUTO_CD_TMP/autocdtest"
  cat <<'EOF' >"$AUTO_CD_BIN/autocdtest"
#!/usr/bin/env sh
echo "ran command"
EOF
  chmod +x "$AUTO_CD_BIN/autocdtest"

  OUTPUT=$(cd "$AUTO_CD_TMP" && PATH="$AUTO_CD_BIN:$PATH" "$CJSH_PATH" -c 'orig="$(pwd)"; autocdtest; pwd')
  LAST_LINE="$(printf "%s" "$OUTPUT" | tail -n 1)"
  EXPECTED_DIR="$(cd "$AUTO_CD_TMP" && pwd)"

  if printf "%s" "$OUTPUT" | grep -q "ran command" && [ "$LAST_LINE" = "$EXPECTED_DIR" ]; then
    pass_test "auto cd defers to executable when available"
  else
    fail_test "auto cd should not override existing command"
  fi

  mkdir "$AUTO_CD_TMP/pwd" "$AUTO_CD_TMP/aliasdir" "$AUTO_CD_TMP/funcdir"
  OUTPUT=$(cd "$AUTO_CD_TMP" && "$CJSH_PATH" --no-config -c '
    alias aliasdir="echo alias"
    funcdir() { echo function; }
    pwd
    aliasdir
    funcdir
    pwd')
  if [ "$?" -eq 0 ] && [ "$OUTPUT" = "$(printf '%s\nalias\nfunction\n%s' "$EXPECTED_DIR" "$EXPECTED_DIR")" ]; then
    pass_test "builtins, aliases, and functions take precedence over directories"
  else
    fail_test "auto cd changed command resolution (got '$OUTPUT')"
  fi

  rm -rf "$AUTO_CD_TMP"
else
  fail_test "auto cd precedence (mktemp unavailable)"
fi

# The logical directory comes from cd, not from the value of PWD (bash 5.3, dash).
LOGICAL_TMP="$(mktemp -d 2>/dev/null)"
if [ -n "$LOGICAL_TMP" ] && [ -d "$LOGICAL_TMP" ]; then
  mkdir "$LOGICAL_TMP/real"
  ln -s real "$LOGICAL_TMP/link"
  LOGICAL_ROOT="$(cd "$LOGICAL_TMP" && pwd -P)"
  OUTPUT=$("$CJSH_PATH" -c "cd \"$LOGICAL_ROOT/link\"; PWD=changed; pwd; unset PWD; pwd; pwd -P")
  EXPECTED="$LOGICAL_ROOT/link
$LOGICAL_ROOT/link
$LOGICAL_ROOT/real"
  if [ "$OUTPUT" = "$EXPECTED" ]; then
    pass_test "pwd keeps the logical directory when PWD changes"
  else
    fail_test "pwd keeps the logical directory when PWD changes (got '$OUTPUT')"
  fi

  OUTPUT=$(cd "$LOGICAL_ROOT/link" && PWD="$LOGICAL_ROOT/link" "$CJSH_PATH" -c 'unset PWD; pwd')
  if [ "$OUTPUT" = "$LOGICAL_ROOT/link" ]; then
    pass_test "pwd keeps the inherited logical directory after unset PWD"
  else
    fail_test "pwd keeps the inherited logical directory after unset PWD (got '$OUTPUT')"
  fi

  OUTPUT=$(env -u OLDPWD "$CJSH_PATH" -c "cd \"$LOGICAL_ROOT\"; cd real; env | grep '^OLDPWD='")
  if [ "$OUTPUT" = "OLDPWD=$LOGICAL_ROOT" ]; then
    pass_test "cd exports OLDPWD"
  else
    fail_test "cd exports OLDPWD (got '$OUTPUT')"
  fi
  rm -rf "$LOGICAL_TMP"
else
  fail_test "logical directory tests (mktemp unavailable)"
fi

echo ""
echo "CD Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
