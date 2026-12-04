#!/usr/bin/env sh

# test_quoting_expansions.sh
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
echo "Test: quoting and expansions..."
VAR_OUTPUT=$("$CJSH_PATH" -c "var=world; printf \"hello \$var\"")
if [ "$VAR_OUTPUT" != "hello world" ]; then
  echo "FAIL: variable expansion"
  exit 1
else
  echo "PASS: variable expansion"
fi
SINGLE_OUTPUT=$("$CJSH_PATH" -c "var=world; printf 'hello \$var'")
if [ "$SINGLE_OUTPUT" != "hello \$var" ]; then
  echo "FAIL: single quotes"
  exit 1
else
  echo "PASS: single quotes"
fi
CMD_OUTPUT=$("$CJSH_PATH" -c "printf \$(printf hello)")
if [ "$CMD_OUTPUT" != "hello" ]; then
  echo "FAIL: command substitution"
  exit 1
else
  echo "PASS: command substitution"
fi
ARITH_OUTPUT=$("$CJSH_PATH" -c "printf \$((1+2))")
if [ "$ARITH_OUTPUT" != "3" ]; then
  echo "FAIL: arithmetic expansion"
  exit 1
else
  echo "PASS: arithmetic expansion"
fi

MULTILINE_SCRIPT=$(printf '%s\n%s' 'echo "Say \"hello\" now"' 'echo done')
MULTILINE_OUTPUT=$("$CJSH_PATH" -c "$MULTILINE_SCRIPT")
EXPECTED_MULTILINE_OUTPUT=$(printf 'Say "hello" now\ndone')
if [ "$MULTILINE_OUTPUT" != "$EXPECTED_MULTILINE_OUTPUT" ]; then
  echo "FAIL: escaped quotes across lines"
  exit 1
else
  echo "PASS: escaped quotes across lines"
fi

NESTED_SUBST_OUTPUT=$("$CJSH_PATH" -c 'value="$(command printf "%s" "$(command printf "%s" "deep")")"; printf "%s" "$value"')
if [ "$NESTED_SUBST_OUTPUT" != "deep" ]; then
  echo "FAIL: nested command substitutions in double quotes"
  exit 1
else
  echo "PASS: nested command substitutions in double quotes"
fi

PWD_VALUE=$(pwd)
NESTED_ARGS_OUTPUT=$("$CJSH_PATH" -c 'f() { out="$(command printf "%s|%s" "$(pwd)" "$@")"; printf "%s" "$out"; }; f "arg with space"')
EXPECTED_NESTED_ARGS_OUTPUT=$(printf '%s|%s' "$PWD_VALUE" 'arg with space')
if [ "$NESTED_ARGS_OUTPUT" != "$EXPECTED_NESTED_ARGS_OUTPUT" ]; then
  echo "FAIL: nested substitution with quoted positional args"
  exit 1
else
  echo "PASS: nested substitution with quoted positional args"
fi

TMP_SCRIPT=$(mktemp)
trap 'rm -f "$TMP_SCRIPT"' EXIT HUP INT TERM
printf '%s\n' 'z() { __CJSH_ZOXIDE_RESULT="$(command printf "%s|%s" "$(pwd)" "$@")"; printf "%s" "$__CJSH_ZOXIDE_RESULT"; }' 'z "ok arg"' >"$TMP_SCRIPT"
SOURCE_OUTPUT=$("$CJSH_PATH" -c ". \"$TMP_SCRIPT\"")
EXPECTED_SOURCE_OUTPUT=$(printf '%s|%s' "$PWD_VALUE" 'ok arg')
if [ "$SOURCE_OUTPUT" != "$EXPECTED_SOURCE_OUTPUT" ]; then
  echo "FAIL: sourced file with zoxide-style assignment"
  exit 1
else
  echo "PASS: sourced file with zoxide-style assignment"
fi

# An escaped ~ is literal, also in an assignment, and ~/ keeps its slash.
for DIALECT in "" --posix; do
  TILDE_OUTPUT=$(HOME=/tilde-home "$CJSH_PATH" $DIALECT -c 'printf "<%s>" \~tt ~/a ~/; x=\~y; printf "<%s>" "$x"')
  if [ "$TILDE_OUTPUT" != "<~tt></tilde-home/a></tilde-home/><~y>" ]; then
    echo "FAIL: tilde forms ${DIALECT:-native} (got '$TILDE_OUTPUT')"
    exit 1
  else
    echo "PASS: tilde forms ${DIALECT:-native}"
  fi
done

echo "PASS"
exit 0
