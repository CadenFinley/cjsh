#!/usr/bin/env sh

# test_redirections.sh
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
echo "Test: redirections..."

TMPDIR=$(mktemp -d)
trap 'rm -rf "$TMPDIR"' EXIT INT TERM
FILE="$TMPDIR/out.txt"
ERRFILE="$TMPDIR/err.txt"

"$CJSH_PATH" -c "echo one > '$FILE'; echo two >> '$FILE'" 2>/dev/null
if [ ! -s "$FILE" ]; then
  echo "FAIL: output file not created"
  exit 1
fi
OUT=$(tr -d '\r' < "$FILE")
OUT_STRIPPED=$(printf %s "$OUT" | sed -e 's/\n$//')
EXPECTED="one
two"
if [ "$OUT_STRIPPED" != "$EXPECTED" ]; then
  echo "FAIL: > and >> redirection (got: $(printf %s "$OUT" | tr '\n' '|'))"
  exit 1
else
  echo "PASS: > and >> redirection"
fi

"$CJSH_PATH" -c "sh -c 'echo OOPS 1>&2' 2> '$ERRFILE'"
ERR=$(tr -d '\r\n' < "$ERRFILE")
if [ "$ERR" != "OOPS" ]; then
  echo "FAIL: 2> redirection (got '$ERR')"
  exit 1
else
  echo "PASS: 2> redirection"
fi

MERGED=$("$CJSH_PATH" -c "sh -c 'echo OUT; echo ERR 1>&2' 2>&1 | sort" 2>/dev/null)
MERGED_TRIM=$(printf %s "$MERGED" | tr -d '\r')
EXPECTED_1="ERR
OUT"
EXPECTED_2="ERR
OUT
"
if [ "$MERGED_TRIM" != "$EXPECTED_1" ] && [ "$MERGED_TRIM" != "$EXPECTED_2" ]; then
  echo "FAIL: 2>&1 into pipeline (got: $(printf %s "$MERGED_TRIM" | tr '\n' '|'))"
  exit 1
else
  echo "PASS: 2>&1 into pipeline"
fi

HERE_OUTPUT=$("$CJSH_PATH" --no-config -s <<'EOF'
SECRET=value
literal='$SECRET'
cat <<< '$SECRET'
cat <<< "$literal"
EOF
)
STATUS=$?
HERE_EXPECTED='$SECRET
$SECRET'
if [ "$STATUS" -ne 0 ] || [ "$HERE_OUTPUT" != "$HERE_EXPECTED" ]; then
    echo "FAIL: here-string changed literal value bytes (status=$STATUS, got='$HERE_OUTPUT')"
    exit 1
fi
echo "PASS: here-string preserves literal value bytes"

EMPTY_COMMAND_FILE="$TMPDIR/empty-command.txt"
"$CJSH_PATH" --no-config -c "x=''; \$x > '$EMPTY_COMMAND_FILE'"
STATUS=$?
if [ "$STATUS" -ne 0 ] || [ ! -f "$EMPTY_COMMAND_FILE" ]; then
    echo "FAIL: redirection on an empty expanded command (status=$STATUS)"
    exit 1
fi
echo "PASS: redirection on an empty expanded command"

echo "PASS"
exit 0
