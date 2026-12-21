#!/usr/bin/env sh

# test_cjshopt_keybind.sh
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
elif [ -n "$1" ]; then
    CJSH_PATH="$1"
else
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

TEST_HOME=$(mktemp -d) || exit 1
trap 'rm -rf "$TEST_HOME"' EXIT
export HOME="$TEST_HOME"
export CJSH_ENV=

"$CJSH_PATH" --no-config -c '
    cjshopt keybind list > "$HOME/before" &&
    cjshopt keybind set cursor-left ctrl-h &&
    cjshopt keybind list > "$HOME/set" &&
    cjshopt keybind add delete-word-end ctrl-q &&
    cjshopt keybind list > "$HOME/add" &&
    cjshopt keybind set cursor-left ctrl+q 2> "$HOME/conflict" &&
    cjshopt keybind list > "$HOME/conflict-list" &&
    cjshopt keybind reset &&
    cjshopt keybind list > "$HOME/reset"
' >/dev/null || exit 1

bindings() {
    awk '$1 == "cursor-left" || $1 == "delete-word-end" {print $1, $NF}' "$TEST_HOME/$1"
}

if [ "$(bindings set)" != "cursor-left ctrl+h
delete-word-end (none)" ]; then
    echo "FAIL: keybind set did not replace cursor-left"
    exit 1
fi
if [ "$(bindings add)" != "cursor-left ctrl+h
delete-word-end ctrl+q" ]; then
    echo "FAIL: keybind add did not preserve both bindings"
    exit 1
fi
if [ "$(bindings reset)" != "$(bindings before)" ]; then
    echo "FAIL: keybind reset did not restore the default bindings"
    exit 1
fi

if ! grep -Fq "keybind: invalid argument: Key 'ctrl+q' was already bound to 'delete-word-end' and will be overridden." "$TEST_HOME/conflict" ||
   ! grep -Fqx "Use 'cjshopt keybind list' to inspect current bindings." "$TEST_HOME/conflict"; then
    echo "FAIL: keybind did not report the exact conflicting binding"
    cat "$TEST_HOME/conflict"
    exit 1
fi
if [ "$(bindings conflict-list)" != "cursor-left ctrl+q
delete-word-end (none)" ]; then
    echo "FAIL: conflicting key binding did not replace the prior action"
    bindings conflict-list
    exit 1
fi

expect_error() {
    expected=$1
    OUT=$("$CJSH_PATH" --no-config -c "$2" 2>&1)
    STATUS=$?
    if [ "$STATUS" -ne 1 ] || ! printf '%s\n' "$OUT" | grep -Fq -- "$expected"; then
        echo "FAIL: $2 (status=$STATUS, output=$OUT)"
        exit 1
    fi
}

expect_line() {
    if ! grep -Fxq -- "$2" "$TEST_HOME/$1"; then
        printf "FAIL: Missing '%s' in %s\n" "$2" "$1"
        cat "$TEST_HOME/$1"
        exit 1
    fi
}

"$CJSH_PATH" --no-config -c '
    cjshopt keybind --help > "$HOME/help" &&
    cjshopt keybind profile set vim &&
    cjshopt keybind profile list > "$HOME/vim" &&
    cjshopt keybind profile set vi &&
    cjshopt keybind profile list > "$HOME/vi" &&
    cjshopt keybind profile set emacs &&
    cjshopt keybind profile list > "$HOME/emacs" &&
    cjshopt keybind set cursor-left "F12 | F11 | F12" > "$HOME/set-list" &&
    cjshopt keybind clear F12 F10 > "$HOME/clear-keys" &&
    cjshopt keybind clear-action cursor-left > "$HOME/clear-action" &&
    cjshopt keybind list > "$HOME/after-clear" &&
    cjshopt keybind clear-action cursor-left > "$HOME/clear-empty"
' >/dev/null || exit 1

grep -Eq '^Available actions: .*cursor-left' "$TEST_HOME/help" || exit 1
grep -Eq '^  \* vim( |$)' "$TEST_HOME/vim" || exit 1
grep -Eq '^  \* vi( |$)' "$TEST_HOME/vi" || exit 1
grep -Eq '^  \* emacs( |$)' "$TEST_HOME/emacs" || exit 1
expect_line set-list 'Set cursor-left -> F12, F11'
expect_line clear-keys 'Cleared key binding(s) for: F12'
expect_line clear-keys 'No custom binding found for: F10'
expect_line clear-action 'Cleared custom bindings for cursor-left: f11'
expect_line clear-empty 'No custom bindings were set for cursor-left.'
if [ "$(bindings after-clear)" != "$(bindings before)" ]; then
    echo "FAIL: Clearing custom cursor-left bindings did not restore its defaults"
    exit 1
fi

"$CJSH_PATH" --no-config -c '
    cjshopt keybind ext --help > "$HOME/ext-help" &&
    cjshopt keybind ext set F12 --title="First title" echo first &&
    cjshopt keybind ext set F11 echo second &&
    cjshopt keybind ext set palette:find --title "Find files" echo found &&
    cjshopt keybind ext set palette:scan echo scanned &&
    cjshopt keybind ext list > "$HOME/ext-list" &&
    cjshopt keybind ext clear F12 palette:find F10 palette:gone > "$HOME/ext-clear" &&
    cjshopt keybind ext list > "$HOME/ext-after-clear" &&
    cjshopt keybind ext reset &&
    cjshopt keybind ext list > "$HOME/ext-after-reset"
' >/dev/null || exit 1

ext_rows() {
    awk '$1 == "f11" || $1 == "f12" || $1 == "find" || $1 == "scan" { $1 = $1; print }' "$TEST_HOME/$1"
}

expect_line ext-help 'Usage: keybind ext <subcommand> [...]'
expect_line ext-clear 'Cleared custom command binding(s) for: F12, palette:find'
expect_line ext-clear 'No custom command binding found for: F10, palette:gone'
expect_line ext-after-reset 'No custom command bindings are currently defined.'
if [ "$(ext_rows ext-list)" != 'f11 echo second echo second
f12 First title echo first
find Find files echo found
scan scan echo scanned' ] ||
    [ "$(ext_rows ext-after-clear)" != 'f11 echo second echo second
scan scan echo scanned' ]; then
    echo "FAIL: Listing custom commands did not reflect their titles and cleared entries"
    exit 1
fi

expect_error 'Unknown action' 'cjshopt keybind set missing-action ctrl-q'
expect_error 'Invalid key specification' 'cjshopt keybind set cursor-left ctrl-q invalid-key'
expect_error 'Invalid key specification' 'cjshopt keybind set cursor-left invalid-key'
expect_error 'profile set requires a profile name' 'cjshopt keybind profile set vim extra'
expect_error 'reset does not accept additional arguments' 'cjshopt keybind reset extra'
expect_error "Unknown subcommand 'bogus'" 'cjshopt keybind bogus'
while IFS='|' read -r args diagnostic; do
    expect_error "$diagnostic" "cjshopt keybind $args"
done <<'EOF'
|Missing subcommand argument
list extra|list does not accept additional arguments
set cursor-left|set requires an action and at least one key specification
add cursor-left ""|Provide at least one key specification
clear|clear requires at least one key specification
clear-action|clear-action requires an action name
profile|profile requires a subcommand
profile list extra|profile list does not accept additional arguments
profile set|profile set requires a profile name
profile set bogus|Available profiles: emacs, vim, vi
profile bogus|Unknown profile subcommand 'bogus'
ext|Missing subcommand
ext bogus|Unknown subcommand 'bogus'
ext set F11|set requires a key specification and a command
ext set F11 --title title|--title requires a title and a command
ext set F11 --title= echo|--title option cannot be empty
ext set F11 --title=title|set requires a command
ext set palette: echo|Invalid palette identifier 'palette:'
ext set invalid-key echo|Invalid key specification 'invalid-key'
ext clear|clear requires at least one key specification or palette id
ext clear invalid-key|Invalid key specification 'invalid-key'
ext clear palette:|Invalid palette identifier 'palette:'
EOF

echo "PASS: Key binding profiles, editor actions, custom commands, and errors"
