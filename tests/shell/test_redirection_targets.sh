#!/usr/bin/env sh

# test_redirection_targets.sh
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

echo "Test: expansion of redirection targets..."

TESTS_PASSED=0
TESTS_FAILED=0

TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM

# check DESCRIPTION EXPECTED SCRIPT [OPTION ...]: run the script in an empty directory.
# Compare the standard output, then the messages about redirects.
check() {
    desc=$1
    expected=$2
    script=$3
    shift 3
    rm -rf "$TMP_DIR/work"
    mkdir "$TMP_DIR/work"
    actual=$(cd "$TMP_DIR/work" && HOME="$TMP_DIR" CJSH_HISTORY_FILE="$TMP_DIR/history" \
        "$CJSH_PATH" --no-config "$@" -c "$script" 2>"$TMP_DIR/errors")
    actual="$actual$(sed -n 's/^.*error: \(.*: ambiguous redirect\)$/|\1/p' "$TMP_DIR/errors" | tr -d '\n')"
    if [ "$actual" = "$expected" ]; then
        echo "PASS: $desc"
        TESTS_PASSED=$((TESTS_PASSED + 1))
    else
        echo "FAIL: $desc (expected '$expected', got '$actual')"
        TESTS_FAILED=$((TESTS_FAILED + 1))
    fi
}

for dialect in cjsh bash; do
    check "$dialect: a glob selects the one file that matches" '0 new two-bar' \
        'echo old > two-bar; echo new > two-*; echo "$? $(cat two-bar) $(ls)"' --dialect $dialect
    check "$dialect: a glob from a variable selects the file" '0 new two-bar' \
        'echo old > two-bar; g="two-*"; echo new > $g; echo "$? $(cat two-bar) $(ls)"' \
        --dialect $dialect
    check "$dialect: a quoted glob is a file name" '0 two-*
two-bar' 'echo old > two-bar; echo new > "two-*"; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: a glob without a match is a file name" '0 none-*' \
        'echo new > none-*; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: a value with two words is an error" '1 |$s: ambiguous redirect' \
        's="a b"; echo new > $s; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: a quoted value with a blank is one file name" '0 a b' \
        's="a b"; echo new > "$s"; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: an empty value is an error" '1 |$e: ambiguous redirect' \
        'e=; echo new > $e; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: a brace expansion to two names is an error" '1 |{x,y}: ambiguous redirect' \
        'echo new > {x,y}; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: an input target expands a glob" 'text
0' \
        'echo text > in-file; cat < in-*; echo $?' --dialect $dialect
    check "$dialect: a file substitution expands a glob" 'text' \
        'echo text > in-file; echo "$(< in-*)"' --dialect $dialect
    check "$dialect: an append target expands a glob" 'one two' \
        'echo one > log-1; echo two >> log-*; echo $(cat log-1)' --dialect $dialect
    check "$dialect: noglob keeps the pattern as a name" '0 two-* two-bar' \
        ': > two-bar; set -f; echo new > two-*; set +f; echo "$? $(ls | paste -sd " " -)"' --dialect $dialect
    check "$dialect: nullglob removes the target" '1 |zz-*: ambiguous redirect' \
        'shopt -s nullglob; echo new > zz-*; echo "$? $(ls)"' --dialect $dialect
    check "$dialect: a here-string does not split or expand a glob" 'a  b two-*' \
        ': > two-bar; s="a  b"; cat <<< $s | tr "\n" " "; cat <<< two-*' --dialect $dialect
    check "$dialect: >& and 1>& write both outputs to a file" 'a|b|a|b' \
        'f() { echo a; echo b >&2; }; f >& one; f 1>& two; echo $(cat one two) | tr " " "|"' \
        --dialect $dialect
    check "$dialect: a word after 2>& or <& must be a descriptor" \
        '1 1|name: ambiguous redirect|name: ambiguous redirect' \
        'echo new 2>& name; printf "$? "; cat <& name; echo $?' --dialect $dialect
    check "$dialect: a compound command stops at an ambiguous target" '1|$s: ambiguous redirect' \
        's="a b"; { echo body; } > $s; echo $?' --dialect $dialect
done

# With two matches, Bash reports an error. Native mode keeps the pattern as the name.
# POSIX allows an interactive shell to expand the pattern only when the result is one word.
check "bash: a glob with two matches is an error" '1 two-a two-b|two-*: ambiguous redirect' \
    ': > two-a; : > two-b; echo new > two-*; echo "$? $(ls | paste -sd " " -)"' --dialect bash
check "cjsh: a glob with two matches is a file name" '0 two-* two-a two-b' \
    ': > two-a; : > two-b; echo new > two-*; echo "$? $(ls | paste -sd " " -)"' --dialect cjsh

# Only Bash expands a glob after >&.
check "cjsh: >& keeps a glob as a file name" '1*|10' \
    ': > 10; exec 10>&1; echo text >& 1*; ls | paste -sd "|" -' --dialect cjsh
check "bash: >& expands a glob to a descriptor" 'text
10' \
    ': > 10; exec 10>&1; echo text >& 1*; ls | paste -sd "|" -' --dialect bash

# POSIX does not split the target, and a script does not expand a glob in it.
check "posix: a value with a blank is one file name" '0 a b' \
    's="a b"; echo new > $s; echo "$? $(ls)"' --posix
check "posix: a glob is a file name" '0 two-* two-bar' \
    ': > two-bar; echo new > two-*; echo "$? $(ls | paste -sd " " -)"' --posix

# Bash and dash accept a descriptor onto itself, also when it is closed.
for dialect in cjsh bash posix; do
    check "$dialect: a closed descriptor onto itself is no error" 'builtin 0 external 0' \
        'exec 3>&-; : 3>&3; a=$?; ls 3>&3 >/dev/null; echo "builtin $a external $?"' \
        --dialect $dialect
    check "$dialect: a closed descriptor onto another is an error" '1' \
        'exec 3>&- 4>&-; ls 3>&4 >/dev/null 2>&1; echo $?' --dialect $dialect
    # The negation hides the status, so the shell must print the error where it occurs.
    check "$dialect: a negated command reports its failed redirection" '1 1 0' \
        'f() { :; }
         a=$({ ! </no/such/file true; } 2>&1 | grep -c "No such file")
         b=$({ ! </no/such/file f; } 2>&1 | grep -c "No such file")
         ! </no/such/file true 2>/dev/null; echo "$a $b $?"' --dialect $dialect
    # Bash and dash print the error to the error stream that the earlier redirections set.
    check "$dialect: an earlier redirection applies to the error of a later one" '0 1 0 1' \
        'f() { :; }
         a=$({ true 2>/dev/null </no/such/file; } 2>&1 | grep -c "No such file")
         b=$({ true </no/such/file 2>/dev/null; } 2>&1 | grep -c "No such file")
         c=$({ f 2>/dev/null </no/such/file; { :; } 2>/dev/null </no/such/file; } 2>&1 |
             grep -c "No such file")
         d=$(true 2>&1 </no/such/file | grep -c "No such file")
         echo "$a $b $c $d"' --dialect $dialect
done

echo ""
echo "Redirection Target Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=0"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
