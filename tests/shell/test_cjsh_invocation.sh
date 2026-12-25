#!/usr/bin/env sh
# test_cjsh_invocation.sh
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

echo "Test: cjsh invocation behavior..."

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

TMP_ROOT=$(mktemp -d 2>/dev/null)
if [ -z "$TMP_ROOT" ]; then
    echo "Unable to create temporary directory"
    exit 1
fi
trap 'rm -rf "$TMP_ROOT"' EXIT

zero_probe="$TMP_ROOT/zero_probe.sh"
cat <<'EOF' > "$zero_probe"
#!/usr/bin/env sh
script_dir=$(cd "$(dirname "$0")" && pwd)
printf "%s|%s\n" "$0" "$script_dir"
EOF
chmod +x "$zero_probe"

OUT=$("$CJSH_PATH" "$zero_probe")
CANON_TMP=$(cd "$TMP_ROOT" && pwd)
SCRIPT_ZERO=${OUT%%|*}
SCRIPT_DIR=${OUT#*|}
if [ "$SCRIPT_ZERO" = "$zero_probe" ] && [ "$SCRIPT_DIR" = "$CANON_TMP" ]; then
    pass_test "script invoked via cjsh preserves \$0 and dirname"
else
    if [ "$SCRIPT_ZERO" != "$zero_probe" ]; then
        fail_test "\$0 mismatch (expected '$zero_probe', got '$SCRIPT_ZERO')"
    else
        fail_test "dirname mismatch (expected '$CANON_TMP', got '$SCRIPT_DIR')"
    fi
fi

dirname_probe="$TMP_ROOT/dirname_probe.sh"
cat <<'EOF' > "$dirname_probe"
#!/usr/bin/env sh
TARGET="$1"
/usr/bin/dirname "$TARGET"
EOF
chmod +x "$dirname_probe"

TARGET_PATH="$TMP_ROOT/nested/example/script.sh"
mkdir -p "$(dirname "$TARGET_PATH")"
OUT=$("$CJSH_PATH" "$dirname_probe" "$TARGET_PATH")
EXPECTED=$(/usr/bin/dirname "$TARGET_PATH")
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "external command arguments include unexported shell variables"
else
    fail_test "external command arguments include unexported shell variables (got '$OUT')"
fi

args_probe="$TMP_ROOT/args_probe.sh"
cat <<'EOF' > "$args_probe"
#!/usr/bin/env sh
printf "%s|%s|%s|%s\n" "$0" "$#" "$1" "$2"
EOF
chmod +x "$args_probe"

OUT=$("$CJSH_PATH" "$args_probe" alpha beta)
if [ "$OUT" = "$args_probe|2|alpha|beta" ]; then
    pass_test "script invoked via cjsh preserves positional parameters"
else
    fail_test "script positional parameters mismatch (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'printf "%s|%s|%s|%s\n" "$0" "$#" "$1" "$2"' command-zero first second)
if [ "$OUT" = "command-zero|2|first|second" ]; then
    pass_test "-c preserves command name and positional parameters"
else
    fail_test "-c command name/argument handling mismatch (got '$OUT')"
fi

OUT=$(printf 'echo piped-interactive\n' | "$CJSH_PATH" -i 2>/dev/null)
STATUS=$?
if [ $STATUS -eq 0 ] && [ "$OUT" = "piped-interactive" ]; then
    pass_test "-i with piped stdin falls back to script execution"
else
    fail_test "-i with piped stdin fallback failed (status=$STATUS, out='$OUT')"
fi

noexec_marker="$TMP_ROOT/noexec_marker"
"$CJSH_PATH" --no-exec -c "touch \"$noexec_marker\"" >/dev/null 2>&1
if [ ! -e "$noexec_marker" ]; then
    pass_test "--no-exec skips command execution"
else
    fail_test "--no-exec should skip command execution"
fi

noexec_pipeline_marker="$TMP_ROOT/noexec_pipeline_marker"
"$CJSH_PATH" --no-exec -c "echo hi | /usr/bin/tee \"$noexec_pipeline_marker\" >/dev/null" \
    >/dev/null 2>&1
if [ ! -e "$noexec_pipeline_marker" ]; then
    pass_test "--no-exec skips pipeline execution"
else
    fail_test "--no-exec should skip pipeline execution"
fi

# A relative argv0 cannot name a file when the working directory is gone.
gone_dir="$TMP_ROOT/gone"
mkdir "$gone_dir"
OUT=$(cd "$gone_dir" && rmdir "$gone_dir" &&
    env -u SHELL bash -c 'exec -a ./cjsh "$0" --no-config -c "echo started"' "$CJSH_PATH" 2>&1)
STATUS=$?
if [ $STATUS -eq 0 ] && printf '%s\n' "$OUT" | grep -Fxq started; then
    pass_test "startup survives a removed working directory with a relative argv0"
else
    fail_test "startup in a removed directory failed (status=$STATUS, out='$OUT')"
fi

echo ""
echo "=== Test Summary ==="
TOTAL_TESTS=$((TESTS_PASSED + TESTS_FAILED))
if [ $TESTS_FAILED -eq 0 ]; then
    echo "All tests passed! ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 0
else
    echo "Some tests failed. ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 1
fi
