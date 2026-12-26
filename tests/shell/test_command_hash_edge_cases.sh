#!/usr/bin/env sh

# test_command_hash_edge_cases.sh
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

echo "Test: command/hash uncovered edge cases..."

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

OUT=$("$CJSH_PATH" -c 'hash -z' 2>&1)
STATUS=$?
if [ "$STATUS" -eq 2 ] && echo "$OUT" | grep -q 'invalid option'; then
    pass_test "hash rejects unknown options"
else
    fail_test "hash unknown option (status=$STATUS, out='$OUT')"
fi

TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM

cat > "$TMP_DIR/mycmd" <<'EOF'
#!/bin/sh
printf 'external\n'
EOF
chmod +x "$TMP_DIR/mycmd"

cat > "$TMP_DIR/-dashcmd" <<'EOF'
#!/bin/sh
printf 'dashcmd\n'
EOF
chmod +x "$TMP_DIR/-dashcmd"

OUT=$("$CJSH_PATH" -c "command" 2>&1)
STATUS=$?
if [ "$STATUS" -eq 0 ] && [ -z "$OUT" ]; then
    pass_test "command succeeds without operands"
else
    fail_test "command without operands (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "command -z echo" 2>&1)
STATUS=$?
if [ $STATUS -eq 2 ] && echo "$OUT" | grep -q "invalid option"; then
    pass_test "command rejects invalid options"
else
    fail_test "command invalid option handling (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "command -v echo" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && [ "$OUT" = "echo" ]; then
    pass_test "command -v reports builtin name"
else
    fail_test "command -v builtin output (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "command -V echo" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && echo "$OUT" | grep -q "echo is a shell builtin"; then
    pass_test "command -V reports builtin details"
else
    fail_test "command -V builtin details (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "command -v definitely_missing_command_for_test" 2>&1)
STATUS=$?
if [ $STATUS -eq 1 ] && [ -z "$OUT" ]; then
    pass_test "command -v missing command is silent"
else
    fail_test "command -v missing command behavior (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "command -V definitely_missing_command_for_test" 2>&1)
STATUS=$?
if [ $STATUS -eq 1 ] && echo "$OUT" | grep -q "not found"; then
    pass_test "command -V missing command reports error"
else
    fail_test "command -V missing command behavior (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "PATH=\"$TMP_DIR:\$PATH\"; mycmd() { echo function; }; mycmd; command mycmd")
EXPECTED="function
external"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "command bypasses shell functions"
else
    fail_test "command function bypass (out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "onlyfunc() { echo function; }; command onlyfunc" 2>&1)
STATUS=$?
if [ $STATUS -ne 0 ] && ! echo "$OUT" | grep -q "^function$"; then
    pass_test "command does not execute function-only names"
else
    fail_test "command should not invoke function-only names (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "PATH='/definitely/not/real'; command -p sh -c 'printf alive'; printf '|%s' \"\$PATH\"")
STATUS=$?
if [ $STATUS -eq 0 ] && [ "$OUT" = "alive|/definitely/not/real" ]; then
    pass_test "command -p uses default PATH and restores PATH"
else
    fail_test "command -p PATH restoration (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "PATH='/definitely/not/real'; command -p -v sh" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && { [ "$OUT" = "/bin/sh" ] || [ "$OUT" = "/usr/bin/sh" ]; }; then
    pass_test "command -p -v resolves with default PATH"
else
    fail_test "command -p -v resolution (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "PATH='/definitely/not/real'; readonly PATH; command -p sh -c 'printf alive'; command -p -v sh" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && { [ "$OUT" = "alive/bin/sh" ] || [ "$OUT" = "alive/usr/bin/sh" ]; }; then
    pass_test "command -p searches the default path when PATH is readonly"
else
    fail_test "command -p with readonly PATH (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "PATH='/definitely/not/real:/usr/bin:/bin'; export PATH; command -p sh -c 'printf %s \"\$PATH\"'" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && [ "$OUT" = "/definitely/not/real:/usr/bin:/bin" ]; then
    pass_test "command -p leaves PATH of the command unchanged"
else
    fail_test "command -p changed PATH of the command (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "PATH=\"$TMP_DIR:\$PATH\"; command -p -- -dashcmd; printf '%s|' \$?; command -p -v -- -dashcmd; printf '%s' \$?" 2>/dev/null)
if [ "$OUT" = "127|1" ]; then
    pass_test "command -p does not search PATH"
else
    fail_test "command -p found a command outside the default path (out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "hash -r; sh -c :; command -p sh -c :; hash" 2>&1)
case "$OUT" in
    *sh*) pass_test "command -p keeps the hash table" ;;
    *) fail_test "command -p cleared the hash table (out='$OUT')" ;;
esac

OUT=$("$CJSH_PATH" -c "PATH=\"$TMP_DIR:\$PATH\"; command -- -dashcmd" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && [ "$OUT" = "dashcmd" ]; then
    pass_test "command -- handles dash-prefixed executable names"
else
    fail_test "command -- dash-prefixed names (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "hash /bin/sh" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && [ -z "$OUT" ]; then
    pass_test "hash accepts a name with '/' and stores nothing"
else
    fail_test "hash slash-name rejection (status=$STATUS, out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "hash -r; hash sh missing_hash_command_for_test; status=\$?; hash; echo status:\$status" 2>&1)
if echo "$OUT" | grep -q "status:1" &&
   { echo "$OUT" | grep -q "/bin/sh" || echo "$OUT" | grep -q "/usr/bin/sh"; }; then
    pass_test "hash reports mixed success/failure correctly"
else
    fail_test "hash mixed outcomes (out='$OUT')"
fi

OUT=$("$CJSH_PATH" -c "hash sh; hash -r; hash" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && echo "$OUT" | grep -q "hash table empty"; then
    pass_test "hash -r clears cache entries"
else
    fail_test "hash -r cache clearing (status=$STATUS, out='$OUT')"
fi

# Bash runs a remembered path until checkhash is on. The native dialect always searches again.
STALE_SCRIPT='PATH="$1/one:$1/two:$PATH"; mkdir -p "$1/one" "$1/two"
printf "echo two\n" > "$1/two/stalecmd"; chmod +x "$1/two/stalecmd"; stalecmd
printf "echo one\n" > "$1/one/stalecmd"; chmod +x "$1/one/stalecmd"; rm "$1/two/stalecmd"
stalecmd 2>/dev/null; echo "status=$?"
shopt -s checkhash 2>/dev/null; stalecmd; echo "status=$?"'
OUT=$("$CJSH_PATH" --no-config --dialect bash -c "$STALE_SCRIPT" cjsh "$TMP_DIR/stale_bash" 2>&1)
if [ "$OUT" = "two
status=127
one
status=0" ]; then
    pass_test "bash dialect runs a stale hash entry until checkhash"
else
    fail_test "bash dialect stale hash entry (got '$OUT')"
fi
OUT=$("$CJSH_PATH" --no-config -c "$STALE_SCRIPT" cjsh "$TMP_DIR/stale_native" 2>&1)
if [ "$OUT" = "two
one
status=0
one
status=0" ]; then
    pass_test "native dialect searches again for a stale hash entry"
else
    fail_test "native dialect stale hash entry (got '$OUT')"
fi

# A failed PATH search must keep the status and message of execvp. The shell skips
# execvp only when no PATH entry holds the name.
mkdir "$TMP_DIR/lookup" "$TMP_DIR/lookup/cwd"
printf 'x\n' > "$TMP_DIR/lookup/noexec"
cat > "$TMP_DIR/lookup/cwd/cwdcmd" <<'EOF'
#!/bin/sh
printf 'cwd\n'
EOF
chmod +x "$TMP_DIR/lookup/cwd/cwdcmd"

OUT=$(PATH="$TMP_DIR/lookup:$TMP_DIR/mycmd:/usr/bin:/bin" "$CJSH_PATH" --no-config \
    -c 'cjsh_no_such_cmd' 2>&1)
STATUS=$?
if [ "$STATUS" -eq 127 ] && echo "$OUT" | grep -q 'cjsh_no_such_cmd: command not found'; then
    pass_test "missing command reports command not found with status 127"
else
    fail_test "missing command (status=$STATUS, out='$OUT')"
fi

OUT=$(PATH="$TMP_DIR/lookup:/usr/bin:/bin" "$CJSH_PATH" --no-config -c 'noexec' 2>&1)
STATUS=$?
if [ "$STATUS" -eq 126 ] && echo "$OUT" | grep -q 'noexec: permission denied'; then
    pass_test "nonexecutable PATH file reports permission denied with status 126"
else
    fail_test "nonexecutable PATH file (status=$STATUS, out='$OUT')"
fi

OUT=$(cd "$TMP_DIR/lookup/cwd" && PATH="/usr/bin::/bin" "$CJSH_PATH" --no-config -c 'cwdcmd' 2>&1)
STATUS=$?
if [ "$STATUS" -eq 0 ] && [ "$OUT" = "cwd" ]; then
    pass_test "empty PATH entry finds a command in the current directory"
else
    fail_test "empty PATH entry lookup (status=$STATUS, out='$OUT')"
fi

echo ""
echo "Command/Hash Edge Case Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
