#!/usr/bin/env sh

# test_cd_edges.sh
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
echo "Test: cd edge cases..."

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

"$CJSH_PATH" -c "cd /definitely/not/a/real/path"
CD_STATUS=$?
if [ "$CD_STATUS" -eq 1 ]; then
  pass_test "cd to non-existent path returns status 1"
else
  fail_test "cd to non-existent path expected status 1, got $CD_STATUS"
fi

HOME_OUT=$("$CJSH_PATH" -c "cd; pwd")
HOME_OS=${HOME#/private}
HOME_OUT_OS=${HOME_OUT#/private}
if [ "$HOME_OUT_OS" != "$HOME_OS" ]; then
  fail_test "cd to HOME expected '$HOME', got '$HOME_OUT'"
  exit 1
else
  pass_test "cd to HOME directory"
fi

for mode in '' --posix; do
  if HOME=/tmp "$CJSH_PATH" $mode --no-config -c 'unset HOME; HOME=/; cd && [ "$PWD" = / ]'; then
    pass_test "cd uses the current unexported HOME (${mode:-native})"
  else
    fail_test "cd did not use the new HOME (${mode:-native})"
  fi

  if OUTPUT=$("$CJSH_PATH" $mode --no-config -c 'cd / && OLDPWD=/dev && cd - && [ "$PWD" = /dev ]') &&
      [ "$OUTPUT" = /dev ]; then
    pass_test "cd - uses the current OLDPWD (${mode:-native})"
  else
    fail_test "cd - did not select /dev (${mode:-native})"
  fi

  if "$CJSH_PATH" $mode --no-config -c '
    cd / || exit 1
    previous=$OLDPWD
    cd ""
    [ "$?" -eq 1 ] && [ "$PWD" = / ] && [ "$OLDPWD" = "$previous" ]
  ' 2>/dev/null; then
    pass_test "cd rejects an empty directory operand (${mode:-native})"
  else
    fail_test "cd mishandled an empty directory operand (${mode:-native})"
  fi

  if "$CJSH_PATH" $mode --no-config -c '
    cd -eP -- / && [ "$PWD" = / ] || exit 1
    cd -Pe /dev/null
    [ "$?" -gt 1 ] && [ "$PWD" = / ] || exit 1
    cd -PeL /dev/null
    [ "$?" -eq 1 ]
  ' 2>/dev/null; then
    pass_test "cd -e follows the final directory mode (${mode:-native})"
  else
    fail_test "cd -e returned the wrong status (${mode:-native})"
  fi

  removed=$(mktemp -d) || exit 1
  if "$CJSH_PATH" $mode --no-config -c '
    cd -P -- "$1" && rmdir "$1" || exit 1
    cd -P -e .
    [ "$?" -eq 1 ] && cd -P . && cd -Pe / && [ "$PWD" = / ]
  ' cjsh "$removed" 2>/dev/null; then
    pass_test "cd -Pe reports an unavailable physical pathname (${mode:-native})"
  else
    fail_test "cd -Pe mishandled a removed working directory (${mode:-native})"
  fi
  rmdir "$removed" 2>/dev/null || :
done

if HOME=/tmp "$CJSH_PATH" --posix --no-config -c 'cd / && HOME= && cd && [ "$PWD" = / ]'; then
  pass_test "POSIX cd stays in the current directory when HOME is empty"
else
  fail_test "POSIX cd with empty HOME"
fi

if OUTPUT=$(CDPATH=/usr HOME=/tmp "$CJSH_PATH" --posix --no-config -c 'cd / && HOME=bin && cd && pwd') &&
    [ "$OUTPUT" = "$(printf '/usr/bin\n/usr/bin')" ]; then
  pass_test "POSIX cd searches CDPATH for a relative HOME"
else
  fail_test "POSIX cd with relative HOME returned '$OUTPUT'"
fi

ERR=$("$CJSH_PATH" --no-config -c 'unset HOME; cd' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$ERR" | grep -Fq 'HOME environment variable is not set'; then
  pass_test "cd fails cleanly when HOME is unset"
else
  fail_test "cd with unset HOME reported '$ERR'"
fi

ERR=$("$CJSH_PATH" --no-config -c 'cd -Lx /' 2>&1)
if [ "$?" -ne 0 ] && printf '%s\n' "$ERR" | grep -Fq 'invalid option'; then
  pass_test "cd rejects an invalid flag inside a combined option"
else
  fail_test "cd -Lx reported '$ERR'"
fi

ERR=$("$CJSH_PATH" --no-config -c 'cd -- -/sub' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$ERR" | grep -Fq 'No previous directory'; then
  pass_test "cd rejects -/sub without a previous directory"
else
  fail_test "cd -- -/sub reported '$ERR'"
fi

rel_root=$(mktemp -d) || exit 1
mkdir "$rel_root/sub"
if OUTPUT=$("$CJSH_PATH" --no-config -c 'cd "$1" && OLDPWD=sub cd - && pwd' cjsh "$rel_root") &&
    [ "${OUTPUT##*/}" = "sub" ]; then
  pass_test "cd - accepts a relative OLDPWD"
else
  fail_test "cd - with relative OLDPWD returned '$OUTPUT'"
fi
rm -rf "$rel_root"

for mode in "" --posix "--dialect bash"; do
  if OUTPUT=$("$CJSH_PATH" $mode --no-config -c '
      cd //; pwd; cd usr; pwd; cd ..; pwd; cd //usr//bin; pwd; echo "$PWD"; cd ///usr; pwd') &&
      [ "$OUTPUT" = "$(printf '//\n//usr\n//\n//usr/bin\n//usr/bin\n/usr')" ]; then
    pass_test "cd keeps exactly two leading slashes (${mode:-native})"
  else
    fail_test "cd with two leading slashes returned '$OUTPUT' (${mode:-native})"
  fi
done

tilde_root=$(mktemp -d) || exit 1
mkdir -p "$tilde_root/~/sub" "$tilde_root/-/sub" "$tilde_root/path/~"
for mode in "" --posix "--dialect bash"; do
  if OUTPUT=$(HOME=/nonexistent "$CJSH_PATH" $mode --no-config -c '
      cd "$1" && cd "~" && echo "${PWD#"$1"/}" &&
      cd "$1" && cd "~/sub" && echo "${PWD#"$1"/}" &&
      cd "$1" && t="~" && cd $t && echo "${PWD#"$1"/}" &&
      cd "$1" && CDPATH=path && cd "~" >/dev/null && echo "${PWD#"$1"/}"' cjsh "$tilde_root") &&
      [ "$OUTPUT" = "$(printf '~\n~/sub\n~\npath/~')" ]; then
    pass_test "cd enters a directory named with a tilde (${mode:-native})"
  else
    fail_test "cd with a quoted tilde returned '$OUTPUT' (${mode:-native})"
  fi
done
for mode in --posix "--dialect bash"; do
  if OUTPUT=$("$CJSH_PATH" $mode --no-config -c '
      cd "$1" && cd -- -/sub && echo "${PWD#"$1"/}"' cjsh "$tilde_root") &&
      [ "$OUTPUT" = "-/sub" ]; then
    pass_test "cd -- -/sub names a directory ($mode)"
  else
    fail_test "cd -- -/sub returned '$OUTPUT' ($mode)"
  fi
done
rm -rf "$tilde_root"
# cd reports the system error for a path it cannot inspect or enter, as bash does.
deny_root=$(mktemp -d) || exit 1
mkdir "$deny_root/locked"
long_name=$(printf 'a%.0s' $(seq 300))
# musl and glibc use different words for this error.
long_reason=$(cat "$long_name" 2>&1)
long_reason=${long_reason##*: }
if [ "$(id -u)" -eq 0 ]; then
  echo "SKIP: permission checks do not apply to root"
else
  chmod 000 "$deny_root/locked"
  for mode in '' --posix; do
    for row in "search|locked/x|Permission denied" "enter|locked|Permission denied" \
        "long|$long_name|$long_reason"; do
      label=${row%%|*}
      rest=${row#*|}
      target=${rest%%|*}
      reason=${rest#*|}
      ERR=$(cd "$deny_root" && "$CJSH_PATH" $mode --no-config -c 'cd "$1"; echo "status=$?"' \
        cjsh "$target" 2>&1)
      if printf '%s\n' "$ERR" | grep -Fq "cd: $target: $reason" &&
          printf '%s\n' "$ERR" | grep -Fxq 'status=1' &&
          ! printf '%s\n' "$ERR" | grep -Fq 'runtime error'; then
        pass_test "cd reports '$reason' for the $label case (${mode:-native})"
      else
        fail_test "cd $label case (${mode:-native}) reported '$ERR'"
      fi
    done
  done
  chmod 700 "$deny_root/locked"
fi
rm -rf "$deny_root"

echo ""
echo "CD Edge Cases Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
