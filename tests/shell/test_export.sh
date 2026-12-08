#!/usr/bin/env sh

# test_export.sh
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
echo "Test: builtin export..."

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

OUTPUT=$("$CJSH_PATH" -c "export FOO=bar; printf \"\$FOO\"")
if [ "$OUTPUT" = "bar" ]; then
  pass_test "export builtin"
else
  fail_test "export builtin - expected 'bar', got '$OUTPUT'"
  exit 1
fi

OUTPUT=$("$CJSH_PATH" -c "LATE=ready; export LATE; /bin/sh -c 'echo \$LATE'")
if [ "$OUTPUT" = "ready" ]; then
  pass_test "export existing variable to child"
else
  fail_test "export existing variable to child (got '$OUTPUT')"
fi

OUTPUT=$("$CJSH_PATH" -c "export ERASE=gone; unset ERASE; /bin/sh -c 'echo \${ERASE:-unset}'")
if [ "$OUTPUT" = "unset" ]; then
  pass_test "unset removes exported variable"
else
  fail_test "unset removes exported variable (got '$OUTPUT')"
fi

"$CJSH_PATH" -c "export \$0=blah && echo RUN" >/tmp/export_readonly_test.out 2>&1
EXPORT_STATUS=$?
if [ $EXPORT_STATUS -ne 0 ] && ! grep -q "RUN" /tmp/export_readonly_test.out && \
   grep -q "readonly variable" /tmp/export_readonly_test.out; then
  pass_test "export rejects special parameter assignment"
else
  fail_test "export rejects special parameter assignment"
fi

"$CJSH_PATH" -c "export \$0" >/tmp/export_readonly_noassign.out 2>&1
EXPORT_STATUS=$?
if [ $EXPORT_STATUS -ne 0 ] && grep -q "readonly variable" /tmp/export_readonly_noassign.out; then
  pass_test "export rejects special parameter name"
else
  fail_test "export rejects special parameter name"
fi

for mode in --dialect=cjsh --posix; do
    OUTPUT=$("$CJSH_PATH" --no-config "$mode" -s <<'EOF'
SECRET=value
export LITERAL='$SECRET'
export QUOTES='"literal"'
/bin/sh -c 'printf "%s:%s" "$LITERAL" "$QUOTES"'
EOF
    )
    STATUS=$?
    if [ "$STATUS" -eq 0 ] && [ "$OUTPUT" = '$SECRET:"literal"' ]; then
        pass_test "export preserves literal value bytes ($mode)"
    else
        fail_test "export changes literal value bytes ($mode, status=$STATUS, out='$OUTPUT')"
    fi
done

OUTPUT=$("$CJSH_PATH" -s <<'EOF'
eval && unset && eval -- "readonly RO=value" && export RO && /bin/sh -c 'printf "%s" "$RO"'
EOF
)
if [ "$?" -eq 0 ] && [ "$OUTPUT" = value ]; then
    pass_test "eval and unset accept no operands and export accepts a readonly name"
else
    fail_test "eval, unset, or readonly export failed"
fi

for mode in --dialect=cjsh --posix; do
    OUTPUT=$("$CJSH_PATH" --no-config "$mode" -s <<'EOF'
unset CJSH_DEFERRED CJSH_CANCELLED CJSH_AUTO
export CJSH_DEFERRED CJSH_CANCELLED
/bin/sh -c 'printf "%s:" "${CJSH_DEFERRED-unset}"'
unset CJSH_CANCELLED
CJSH_CANCELLED=hidden
CJSH_DEFERRED=assigned
set -a
CJSH_AUTO=automatic
set +a
CJSH_AUTO=retained
/bin/sh -c 'printf "%s:%s:%s" "$CJSH_DEFERRED" "$CJSH_AUTO" "${CJSH_CANCELLED-unset}"'
EOF
    )
    if [ "$?" -eq 0 ] && [ "$OUTPUT" = "unset:assigned:retained:unset" ]; then
        pass_test "export and allexport preserve assignment attributes ($mode)"
    else
        fail_test "export or allexport lost an assignment attribute ($mode, got '$OUTPUT')"
    fi
done

echo ""
echo "Export Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
