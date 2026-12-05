#!/bin/sh

# test_multiline_command_substitution.sh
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

# A $( ... ) that spans lines runs as one command, in a script file and on standard input.
CJSH=${1:-./build/release/cjsh}
test_mode=${2:-}
passed=0
failed=0
skipped=0
work=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-multiline-cmdsub.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
export HOME="$work" CJSH_HISTORY_FILE="$work/history"
check() {
    baseline=$1 name=$2 expected=$3 script=$4
    shift 4
    printf '%s\n' "$script" > "$work/script.sh"
    if [ "$test_mode" = --shadow ]; then
        result=$("$CJSH" "$@" < "$work/script.sh") || exit 1
        printf '%s\t%s\n' "$name" "$result"
        return
    fi
    # --parse checks that "cjsh -n" accepts the script and prints nothing. Without
    # its last line, the script has an open $( and "cjsh -n" must reject it.
    if [ "$test_mode" = --parse ]; then
        sed '$d' "$work/script.sh" > "$work/open.sh"
        for mode in file stdin; do
            for input in script open; do
                if [ "$mode" = file ]; then
                    actual=$("$CJSH" --no-config -n "$@" "$work/$input.sh" 2>&1)
                else
                    actual=$("$CJSH" --no-config -n "$@" < "$work/$input.sh" 2>&1)
                fi
                status=$?
                if [ "$input" = script ] && [ "$status" -eq 0 ] && [ -z "$actual" ]; then
                    passed=$((passed + 1))
                elif [ "$input" = open ] && [ "$status" -eq 2 ]; then
                    passed=$((passed + 1))
                else
                    printf 'FAIL: %s (%s, %s, status %s)\n%s\n' \
                        "$name" "$mode" "$input" "$status" "$actual"
                    failed=$((failed + 1))
                fi
            done
        done
        return
    fi
    for mode in file stdin; do
        if [ "$mode" = file ]; then
            actual=$("$CJSH" --no-config --no-system-paths "$@" "$work/script.sh" 2>&1)
        else
            actual=$("$CJSH" --no-config --no-system-paths "$@" < "$work/script.sh" 2>&1)
        fi
        status=$?
        if [ "$status" -eq 0 ] && [ "$actual" = "$expected" ]; then
            passed=$((passed + 1))
        elif [ "$test_mode" = --ratchet ] && [ "$baseline" = fail ] && [ "$status" -eq 0 ]; then
            printf 'KNOWN_FAIL: %s (%s)\n' "$name" "$mode"
            skipped=$((skipped + 1))
        else
            printf 'FAIL: %s (%s, status %s)\nexpected: <%s>\nactual: <%s>\n' \
                "$name" "$mode" "$status" "$expected" "$actual"
            failed=$((failed + 1))
        fi
    done
}
for dialect in "" --posix; do
    label=${dialect:-native}
    check pass "$label: two lines" 'x=[a b]' 'x=$(
echo a
echo b
); echo "x=[$(echo $x)]"' $dialect
    check pass "$label: status of the last command" 's=7' 'x=$(
sh -c "exit 7"
); echo "s=$?"' $dialect
    check pass "$label: here-document inside" 'x=[hi]' 'x=$(
cat <<\END
hi
END
); echo "x=[$x]"' $dialect
    check pass "$label: inside double quotes" 'x=[a]' 'x="$(
echo a
)"; echo "x=[$x]"' $dialect
    check pass "$label: nested" 'x=[a]' 'x=$(echo $(
echo a
)); echo "x=[$x]"' $dialect
    check pass "$label: parenthesis in a quoted string" 'x=[)]' 'x=$(
echo ")"
); echo "x=[$x]"' $dialect
    check pass "$label: case pattern" 'x=[yes]' 'x=$(
case a in a) echo yes;; esac
); echo "x=[$x]"' $dialect
done
[ "$test_mode" = --shadow ] && exit 0
printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=%s\n' "$passed" "$failed" "$skipped"
[ "$failed" -eq 0 ]
