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

# A backslash at the end of the input is text, as in Bash and dash. A file name can match it.
BACKSLASH_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_backslash.XXXXXX")
printf 'echo file\\' > "$BACKSLASH_DIR/final.sh"
printf 'echo cont\\\n' > "$BACKSLASH_DIR/continued.sh"
BACKSLASH_EXPECTED=$(printf 'a\\\ne\\\nfile\\\ncont\nin\\\np\\')
for DIALECT in "" --posix "--dialect bash"; do
  # shellcheck disable=SC2086
  BACKSLASH_OUTPUT=$(cd "$BACKSLASH_DIR" && {
    "$CJSH_PATH" --no-config $DIALECT -c 'echo a\'
    "$CJSH_PATH" --no-config $DIALECT -c "eval 'echo e\\'"
    "$CJSH_PATH" --no-config $DIALECT final.sh
    "$CJSH_PATH" --no-config $DIALECT continued.sh
    printf 'echo in\\' | "$CJSH_PATH" --no-config $DIALECT
    "$CJSH_PATH" --no-config $DIALECT -c ': > "p\\"; echo *\'
  } 2>&1)
  if [ "$BACKSLASH_OUTPUT" != "$BACKSLASH_EXPECTED" ]; then
    echo "FAIL: backslash at the end of the input ${DIALECT:-native} (got '$BACKSLASH_OUTPUT')"
    rm -rf "$BACKSLASH_DIR"
    exit 1
  else
    echo "PASS: backslash at the end of the input ${DIALECT:-native}"
  fi
done
rm -rf "$BACKSLASH_DIR"

for DIALECT in "" --posix "--dialect bash"; do
  TILDE_OUTPUT=$(HOME=/h "$CJSH_PATH" --no-config $DIALECT -c '
e=; c=x:
a=${e}~; b=x:${e}~; d=$c~; f=$(true)~; g=""~; h=${e}:~; i=~$e:~
j=x:\
~
echo "$a $b $d $f $g $h $i $j"')
  if [ "$TILDE_OUTPUT" != "~ x:~ x:~ ~ ~ :/h ~:/h x:/h" ]; then
    echo "FAIL: tilde after an expansion in an assignment ${DIALECT:-native} (got '$TILDE_OUTPUT')"
    exit 1
  else
    echo "PASS: tilde after an expansion in an assignment ${DIALECT:-native}"
  fi
done

# A line continuation can stand in the characters that open a substitution. Two commands on
# two lines make the shell read the body from its text in POSIX mode and the bash dialect.
for DIALECT in "" --posix "--dialect bash"; do
  OPENER_OUTPUT=$("$CJSH_PATH" --no-config $DIALECT -c 'echo $\
(echo 1
echo 2) $\
\
(\
echo 3)' 2>&1)
  if [ "$OPENER_OUTPUT" != "1 2 3" ]; then
    echo "FAIL: line continuation in the opener of a substitution ${DIALECT:-native} (got '$OPENER_OUTPUT')"
    exit 1
  else
    echo "PASS: line continuation in the opener of a substitution ${DIALECT:-native}"
  fi
done

echo "PASS"
exit 0
