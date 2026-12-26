#!/usr/bin/env sh

# test_select_ps3_ps4.sh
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

echo "Test: select PS3 and xtrace PS4 behavior..."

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

output=$("$CJSH_PATH" -c 'set -x; echo hello' 2>&1)
if echo "$output" | grep -q '^+ echo hello$'; then
    pass_test "PS4 default is used by xtrace"
else
    fail_test "PS4 default should prefix xtrace with '+ ', got: '$output'"
fi

output=$("$CJSH_PATH" -c 'PS4="TRACE> "; set -x; echo hello' 2>&1)
if echo "$output" | grep -q '^TRACE> echo hello$'; then
    pass_test "custom PS4 is used by xtrace"
else
    fail_test "custom PS4 should prefix xtrace, got: '$output'"
fi

output=$("$CJSH_PATH" -c 'PS4="\u> "; set -x; echo hello' 2>&1)
if echo "$output" | grep -q '> echo hello$' &&
   ! echo "$output" | grep -q '\\u> echo hello'; then
    pass_test "PS4 expands prompt escapes"
else
    fail_test "PS4 should expand prompt escapes, got: '$output'"
fi

account=$(id -un 2>/dev/null) || account=
output=$("$CJSH_PATH" --no-config -c 'unset USER; PS4="\s/\u> "; set -x; echo hello' /test/bin/prompt-name 2>&1)
if printf '%s\n' "$output" | grep -Fxq "prompt-name/$account> echo hello"; then
    pass_test "PS4 uses the shell basename and the effective account"
else
    fail_test "unexpected shell name or account in PS4 output '$output'"
fi

output=$("$CJSH_PATH" -c 'TRACE_PREFIX=TRACE; PS4="${TRACE_PREFIX}> "; set -x; echo hello' 2>&1)
if echo "$output" | grep -q '^TRACE> echo hello$'; then
    pass_test "PS4 expands shell variables at trace time"
else
    fail_test "PS4 should expand shell variables at trace time, got: '$output'"
fi

# A directory name in PS4 is literal text. Before the fix, `\W` inserted the
# name before variable expansion, so a directory named `$NAME` showed NAME's value.
PS4_DIR=$(mktemp -d)
PS4_DIR=$(cd "$PS4_DIR" && pwd -P)
mkdir -p "$PS4_DIR/repository/.git" "$PS4_DIR/repository/checkout" "$PS4_DIR/git-data"
printf 'ref: refs/heads/parent\n' > "$PS4_DIR/repository/.git/HEAD"
gitfile="$PS4_DIR/repository/checkout/.git"
check_git_trace() {
    output=$(cd "$PS4_DIR/repository/checkout" &&
        PATH="$PS4_DIR/git-data" PS4='<\g> ' "$CJSH_PATH" --no-config -c 'set -x; :' 2>&1)
    if [ "$?" -eq 0 ] && [ "$output" = "<$1> :" ]; then
        pass_test "$2"
    else
        fail_test "$2 (got '$output')"
    fi
}
printf 'gitdir: %s\n' "$PS4_DIR/git-data" > "$gitfile"
printf 'ref: refs/heads/topic\n' > "$PS4_DIR/git-data/HEAD"
check_git_trace 'git:(topic) ' 'PS4 reads an absolute worktree reference'
printf 'ref: refs/heads/feature/demo\n' > "$PS4_DIR/git-data/HEAD"
check_git_trace 'git:(feature/demo) ' 'PS4 keeps a slash in a branch name'
printf 'ref: refs/heads/user/fix/x\n' > "$PS4_DIR/git-data/HEAD"
check_git_trace 'git:(user/fix/x) ' 'PS4 keeps two slashes in a branch name'
printf 'gitdir: ../../git-data\n' > "$gitfile"
printf 'fedcba9876543210\n' > "$PS4_DIR/git-data/HEAD"
check_git_trace 'git:(fedcba9) ' 'PS4 abbreviates a detached HEAD through a relative worktree reference'
printf 'ref: HEAD\n' > "$PS4_DIR/git-data/HEAD"
check_git_trace 'git:(HEAD) ' 'PS4 preserves a reference without a directory prefix'
printf '\n' > "$PS4_DIR/git-data/HEAD"
check_git_trace '' 'PS4 omits the Git segment for an empty HEAD'
rm "$PS4_DIR/git-data/HEAD"
check_git_trace '' 'PS4 omits the Git segment for a missing HEAD'
for malformed in 'gitdir:   ' 'unrecognized'; do
    printf '%s\n' "$malformed" > "$gitfile"
    check_git_trace 'git:(parent) ' 'PS4 searches the parent for a repository after an invalid worktree reference'
done
mkdir -p "$PS4_DIR/.hidden/child"
output=$(cd "$PS4_DIR/.hidden/child" &&
    HOME="$PS4_DIR" PS4='<\p|\l> ' "$CJSH_PATH" --no-config -c 'set -x; :' </dev/null 2>&1)
if [ "$output" = '<~/.h/child|> :' ]; then
    pass_test 'PS4 abbreviates hidden directories and omits the terminal name for a file'
else
    fail_test "Unexpected abbreviated path or terminal name in '$output'"
fi
mkdir "$PS4_DIR/\$PS4_MARK"
output=$(cd "$PS4_DIR/\$PS4_MARK" &&
    PS4_MARK=EXPANDED "$CJSH_PATH" -c 'PS4="${PS4_MARK} \W> "; set -x; : hello' 2>&1)
if [ "$output" = 'EXPANDED $PS4_MARK> : hello' ]; then
    pass_test "PS4 shows a directory name as literal text"
else
    fail_test "PS4 should show the directory name '\$PS4_MARK' as text, got: '$output'"
fi

# An expansion in PS4 can contain a directory escape.
# Pass PS4 through the environment: an assignment in the script would expand it first.
output=$(cd "$PS4_DIR/\$PS4_MARK" &&
    PS4='+[${UNSET_MARK:-\W}] ' "$CJSH_PATH" -c 'set -x; : hello' 2>&1)
if [ "$output" = '+[$PS4_MARK] : hello' ]; then
    pass_test "PS4 expands a parameter default that contains a directory escape"
else
    fail_test "PS4 should expand \${UNSET_MARK:-\\W}, got: '$output'"
fi
# Arithmetic in a directory name must not run. It could assign a variable.
mkdir "$PS4_DIR/\$((PS4_SET=7))"
output=$(cd "$PS4_DIR/\$((PS4_SET=7))" &&
    PS4='+\W ' "$CJSH_PATH" -c 'set -x; :; set +x; echo "value=${PS4_SET:-unset}"' 2>/dev/null)
if [ "$output" = 'value=unset' ]; then
    pass_test "PS4 does not evaluate arithmetic in a directory name"
else
    fail_test "PS4 should not evaluate \$((PS4_SET=7)) in a directory name, got: '$output'"
fi

# PS4's private markers must not collide with literal control bytes in its text.
PS4_MARK=$(printf '\035')
PS4_MARKER_END=$(printf '\036')
PS4_MARKER_TOKEN="${PS4_MARK}~0${PS4_MARKER_END}"
PS4_GLOB_DIR='safe*dir'
mkdir "$PS4_DIR/$PS4_GLOB_DIR"
mkdir "$PS4_DIR/8+8" "$PS4_DIR/15"
PS4_PARENT=$(cd "$PS4_DIR" && pwd -P)/

run_trace() {
    trace_dialect=$1
    trace_ps4=$2
    trace_marker=${3-}
    set --
    if [ "$trace_dialect" = posix ]; then
        set -- --posix
    fi
    cd "$PS4_DIR/$PS4_GLOB_DIR" &&
        TRACE_MARKER="$trace_marker" PS4="$trace_ps4" "$CJSH_PATH" "$@" -c 'set -x; : hello' 2>&1
}

for dialect in native posix; do
    output=$(run_trace "$dialect" "L${PS4_MARK}0\\W> ")
    expected="L${PS4_MARK}0${PS4_GLOB_DIR}> : hello"
    if [ "$output" = "$expected" ]; then
        pass_test "PS4 preserves a literal control byte before a prompt escape ($dialect)"
    else
        fail_test "PS4 should preserve the control byte and expand the path ($dialect), got: '$output'"
    fi

    output=$(run_trace "$dialect" '+${PWD%\W}> ')
    expected="+${PS4_PARENT}> : hello"
    if [ "$output" = "$expected" ]; then
        pass_test "PS4 prompt text participates in suffix removal ($dialect)"
    else
        fail_test "PS4 should remove the literal glob directory name ($dialect), got: '$output'"
    fi

    output=$(run_trace "$dialect" "B\\\\\\W> ")
    expected="B\\${PS4_GLOB_DIR}> : hello"
    if [ "$output" = "$expected" ]; then
        pass_test "PS4 keeps a literal backslash separate from a prompt escape ($dialect)"
    else
        fail_test "PS4 should show a backslash before the directory name ($dialect), got: '$output'"
    fi

    output=$(run_trace "$dialect" '${TRACE_MARKER}\W> ' "$PS4_MARKER_TOKEN")
    expected="${PS4_MARKER_TOKEN}${PS4_GLOB_DIR}> : hello"
    if [ "$output" = "$expected" ]; then
        pass_test "PS4 keeps marker bytes in a variable literal ($dialect)"
    else
        fail_test "PS4 should keep marker bytes from a variable literal ($dialect), got: '$output'"
    fi

    output=$(run_trace "$dialect" "${PS4_MARKER_TOKEN}\\W> ")
    if [ "$output" = "$expected" ]; then
        pass_test "PS4 keeps literal text matching its marker ($dialect)"
    else
        fail_test "PS4 should keep literal text matching its marker ($dialect), got: '$output'"
    fi
done

output=$(cd "$PS4_DIR/8+8" 2>/dev/null && PS4='${PWD//+/\W}> ' "$CJSH_PATH" -c 'set -x; : hello' 2>&1)
case "$output" in
    *"/88+88> : hello")
        pass_test "native PS4 replacement expands a directory escape"
        ;;
    *)
        fail_test "native PS4 replacement should expand the directory escape, got: '$output'"
        ;;
esac
# A path component can end in a literal backslash.
# Keep HOME outside PS4_DIR so \w stays an absolute path when TMPDIR lies under HOME.
backslash_path="$PS4_DIR/"'a\/b'
mkdir -p "$backslash_path"
output=$(cd "$backslash_path" && HOME="$PS4_DIR/unused-home" TRACE_OTHER="$PS4_DIR/a/b" PS4='${PWD/\w/X} ${TRACE_OTHER/\w/X}> ' "$CJSH_PATH" -c 'set -x; : hello' 2>&1)
if [ "$output" = "X $PS4_DIR/a/b> : hello" ]; then
    pass_test "native PS4 matches the exact path across a backslash and a slash"
else
    fail_test "PS4 should distinguish both paths, got '$output'"
fi
for basename in '8+8' 15; do
    output=$(cd "$PS4_DIR/$basename" && PS4='$((1+\W))> ' "$CJSH_PATH" -c 'set -x; : hello' 2>&1)
    expected=1
    [ "$basename" = 15 ] && expected=16
    if [ "$output" = "$expected> : hello" ]; then
        pass_test "PS4 arithmetic accepts a whole integer from a directory escape ($basename)"
    else
        fail_test "PS4 arithmetic produced '$output' for the directory '$basename'"
    fi
done
rm -rf "$PS4_DIR"

TRACE_DIR=$(mktemp -d)
# Each trace line must reach stderr in one write. Before the fix, PS4, the text,
# and the newline were separate writes, so concurrent tracers split lines.
"$CJSH_PATH" --no-config -c '
set -x
for w in a b c d; do
    ( n=0; while [ $n -lt 500 ]; do : $w$w$w$w; n=$((n+1)); done ) &
done
wait
' 2>"$TRACE_DIR/concurrent"
bad_lines=$(grep -c -v -E "^\+ (: (aaaa|bbbb|cccc|dddd)|n=[0-9]+|'\[' [0-9]+ -lt 500 '\]'|for w in a b c d|wait)$" \
    "$TRACE_DIR/concurrent")
total_lines=$(wc -l <"$TRACE_DIR/concurrent" | tr -d ' ')
if [ "$bad_lines" = 0 ] && [ "$total_lines" = 6013 ]; then
    pass_test "concurrent xtrace writers keep each trace line whole"
else
    fail_test "concurrent xtrace wrote $bad_lines split lines of $total_lines (expected 0 of 6013)"
fi

# Trace lines follow exec 2>file and keep PS4 expansion and assignment quoting.
"$CJSH_PATH" --no-config -c '
PS4="+\${TRACE_TAG}> "; TRACE_TAG=t
x=a
set -x
exec 2>"$1"
x=$x"b c"
x+=d
arr=(p "q r")
arr+=(s)
: "$x"
( : sub )
' trace "$TRACE_DIR/exec" 2>/dev/null
expected=$(printf '%s\n' "+t> x='ab c'" "+t> x+=d" "+t> arr=(p 'q r')" "+t> arr+=(s)" \
    "+t> : 'ab cd'" "+t> : sub")
output=$(cat "$TRACE_DIR/exec")
if [ "$output" = "$expected" ]; then
    pass_test "xtrace writes to the file from exec 2>file"
else
    fail_test "xtrace after exec 2>file wrote '$output', expected '$expected'"
fi
rm -rf "$TRACE_DIR"

output=$(printf '3\n' | "$CJSH_PATH" -c 'PS3="pick> "; select choice in alpha beta; do printf "choice=<%s> reply=%s\n" "$choice" "$REPLY"; break; done' 2>&1)
if echo "$output" | grep -q 'pick> choice=<> reply=3'; then
    pass_test "select uses custom PS3 and empty value for invalid selection"
else
    fail_test "select should use custom PS3 and empty invalid selection, got: '$output'"
fi

if [ $TESTS_FAILED -eq 0 ]; then
    echo "All select/PS3/PS4 tests passed!"
    exit 0
else
    echo "$TESTS_FAILED select/PS3/PS4 tests failed"
    exit 1
fi
