#!/usr/bin/env sh

# test_exec_without_shebang.sh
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

# A command file without a "#!" line must run as a shell script. libc execvp does this on
# glibc and macOS, but musl returns ENOEXEC. cjsh must not depend on the libc fallback, which
# also runs a binary file as a script on Linux.

if [ -n "$CJSH" ]; then
    CJSH_PATH="$CJSH"
else
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

echo "Test: command file without a shebang line..."

TMP_DIR="$(mktemp -d)"
cleanup() {
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT INT TERM

BIN_DIR="$TMP_DIR/bin"
mkdir -p "$BIN_DIR"
SCRIPT="$BIN_DIR/noshebang_cmd"
cat <<'SCRIPT_EOF' > "$SCRIPT"
printf 'args=%s first=%s\n' "$#" "$1"
exit "${EXIT_WITH:-0}"
SCRIPT_EOF
chmod +x "$SCRIPT"
printf '\0\1\2' >"$BIN_DIR/binary_cmd"
printf '#!\n\0\1\n' >"$BIN_DIR/binary_after_marker"
printf 'echo text\nexit\n\0\1' >"$BIN_DIR/late_nul"
chmod +x "$BIN_DIR/binary_cmd" "$BIN_DIR/binary_after_marker" "$BIN_DIR/late_nul"

check() {
    description=$1
    expected=$2
    actual=$3
    if [ "$actual" != "$expected" ]; then
        echo "FAIL: $description (expected '$expected', got '$actual')"
        exit 1
    fi
    echo "PASS: $description"
}

for OPTIONS in "" "--posix"; do
    # shellcheck disable=SC2086
    "$CJSH_PATH" --no-config $OPTIONS -c '/bin/sh -c '"'"'kill -TERM "$$"; exit 7'"'"'' >/dev/null 2>&1
    check "external command uses the default signal action $OPTIONS" "143" "$?"

    # shellcheck disable=SC2086
    "$CJSH_PATH" --no-config $OPTIONS -c 'trap "" TERM; /bin/sh -c '"'"'kill -TERM "$$"; exit 7'"'"'' >/dev/null 2>&1
    check "external command inherits ignored signals $OPTIONS" "7" "$?"

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $OPTIONS -c "\"$SCRIPT\" a b" 2>&1)
    check "path with arguments $OPTIONS" "args=2 first=a" "$OUT"

    # shellcheck disable=SC2086
    OUT=$(PATH="$BIN_DIR:$PATH" "$CJSH_PATH" --no-config $OPTIONS -c "noshebang_cmd a b c" 2>&1)
    check "PATH lookup $OPTIONS" "args=3 first=a" "$OUT"

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $OPTIONS -c "exec \"$SCRIPT\" a" 2>&1)
    check "exec builtin $OPTIONS" "args=1 first=a" "$OUT"

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $OPTIONS -c \
        "exec /bin/echo '1>' '$TMP_DIR/literal-exec-fd' '2>&-' '99999999999999999999a'" 2>&1)
    check "exec status with literal arguments $OPTIONS" "0" "$?"
    check "exec preserves literal arguments $OPTIONS" \
        "1> $TMP_DIR/literal-exec-fd 2>&- 99999999999999999999a" "$OUT"
    if [ -e "$TMP_DIR/literal-exec-fd" ]; then
        echo "FAIL: exec treated a quoted argument as a redirection"
        exit 1
    fi

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $OPTIONS -c "\"$SCRIPT\" a | cat" 2>&1)
    check "pipeline $OPTIONS" "args=1 first=a" "$OUT"

    # shellcheck disable=SC2086
    EXIT_WITH=7 "$CJSH_PATH" --no-config $OPTIONS -c "\"$SCRIPT\"" >/dev/null 2>&1
    check "exit status $OPTIONS" "7" "$?"

    for COMMAND in "'$BIN_DIR/binary_cmd'" "'$BIN_DIR/binary_after_marker'" "binary_cmd" \
        "command binary_cmd" "exec binary_cmd" "exec '$BIN_DIR/binary_cmd'" "x=\$(binary_cmd)"; do
        # shellcheck disable=SC2086
        PATH="$BIN_DIR:$PATH" "$CJSH_PATH" --no-config $OPTIONS -c "$COMMAND" >/dev/null 2>&1
        check "binary file does not run: $COMMAND $OPTIONS" "126" "$?"
    done

    # shellcheck disable=SC2086
    OUT=$("$CJSH_PATH" --no-config $OPTIONS -c "'$BIN_DIR/late_nul'" 2>&1)
    check "NUL byte after the first line $OPTIONS" "text" "$OUT"
done
