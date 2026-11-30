#!/usr/bin/env sh

# test_script_control_flow.sh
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

# Compound commands, pipelines, and the script error rules. Each case runs three
# ways: with -c, as a script file, and on standard input. The native dialect
# follows bash 5.3 and --posix follows dash.

CJSH_PATH=${CJSH:-${1:-./build/release/cjsh}}
case $CJSH_PATH in
    /*) ;;
    *) CJSH_PATH=$(pwd)/$CJSH_PATH ;;
esac
WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-script-flow.XXXXXX") || exit 1
trap 'rm -rf "$WORK_DIR"' EXIT HUP INT TERM
PASSED=0
FAILED=0

# check DIALECT DESCRIPTION SCRIPT STATUS STDOUT [STDERR [FILES]]
# An empty STDERR requires empty stderr. Otherwise stderr must contain it.
# FILES, when given, is the sorted list of new files in the work directory.
check() {
    dialect=$1 description=$2 script=$3 expected_status=$4 expected_output=$5
    expected_error=${6:-} expected_files=${7:-}
    for mode in c file stdin; do
        dir="$WORK_DIR/case"
        rm -rf "$dir"
        mkdir -p "$dir/.home"
        printf '%s\n' "$script" >"$WORK_DIR/script"
        set -- --no-source
        [ "$dialect" = posix ] && set -- "$@" --posix
        # a watchdog ends a case that hangs. perl exits with status 142 then.
        case $mode in
            c) output=$(cd "$dir" && HOME="$dir/.home" perl -e 'alarm 10; exec @ARGV' \
                   "$CJSH_PATH" "$@" -c "$script" 2>"$WORK_DIR/stderr" </dev/null) ;;
            file) output=$(cd "$dir" && HOME="$dir/.home" perl -e 'alarm 10; exec @ARGV' \
                   "$CJSH_PATH" "$@" "$WORK_DIR/script" 2>"$WORK_DIR/stderr" </dev/null) ;;
            stdin) output=$(cd "$dir" && HOME="$dir/.home" perl -e 'alarm 10; exec @ARGV' \
                   "$CJSH_PATH" "$@" 2>"$WORK_DIR/stderr" <"$WORK_DIR/script") ;;
        esac
        status=$?
        diagnostic=$(cat "$WORK_DIR/stderr")
        files=$(cd "$dir" && ls | tr '\n' ' ')
        ok=true
        [ "$status" -eq "$expected_status" ] || ok=false
        [ "$output" = "$expected_output" ] || ok=false
        if [ -z "$expected_error" ]; then
            [ -z "$diagnostic" ] || ok=false
        else
            case $diagnostic in
                *"$expected_error"*) ;;
                *) ok=false ;;
            esac
        fi
        if [ -n "$expected_files" ] && [ "$files" != "$expected_files" ]; then
            ok=false
        fi
        if $ok; then
            PASSED=$((PASSED + 1))
            printf 'PASS: %s %s: %s\n' "$dialect" "$mode" "$description"
        else
            FAILED=$((FAILED + 1))
            printf 'FAIL: %s %s: %s (status %s, expected %s)\n' "$dialect" "$mode" \
                "$description" "$status" "$expected_status"
            printf 'Expected stdout: <%s>\nActual stdout: <%s>\nStderr: <%s>\nFiles: <%s>\n' \
                "$expected_output" "$output" "$diagnostic" "$files"
        fi
    done
}

for dialect in native posix; do
    # 5.1: a word after a redirection is not a reserved word.
    for keyword in for while until if select; do
        for prefix in '>o' '<o' '>>o' '3>o'; do
            check "$dialect" "'$prefix $keyword' runs a command named $keyword" \
                ": >o; $prefix $keyword" 127 '' "$keyword: command not found"
        done
        check "$dialect" "'2>&1 $keyword' runs a command named $keyword" \
            "{ 2>&1 $keyword; } >o; s=\$?; grep -c '$keyword: command not found' o; exit \$s" 127 1
    done
    check "$dialect" 'a reserved word after a redirection makes do unexpected' \
        '>o for i in 1; do echo $i; done' 2 '' 'syntax error'
done

printf 'Passed: %s\nFailed: %s\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
