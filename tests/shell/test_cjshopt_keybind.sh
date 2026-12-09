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

expect_error() {
    expected=$1
    OUT=$("$CJSH_PATH" --no-config -c "$2" 2>&1)
    STATUS=$?
    if [ "$STATUS" -ne 1 ] || ! printf '%s\n' "$OUT" | grep -q "$expected"; then
        echo "FAIL: $2 (status=$STATUS, output=$OUT)"
        exit 1
    fi
}

expect_error 'Unknown action' 'cjshopt keybind set missing-action ctrl-q'
expect_error 'Invalid key specification' 'cjshopt keybind set cursor-left invalid-key'
expect_error 'reset does not accept additional arguments' 'cjshopt keybind reset extra'
expect_error "Unknown subcommand 'bogus'" 'cjshopt keybind bogus'

echo "PASS: cjshopt keybind list, set, add, reset, and errors"
