#!/usr/bin/env sh

# test_expansion_errors_and_subscripts.sh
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

echo "Test: expansion errors, indirect expansion, and array subscripts..."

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

TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM
cd "$TMP_DIR" || exit 1

# run DESCRIPTION EXPECTED SCRIPT [OPTION ...]: compare stdout.
run() {
    desc=$1
    expected=$2
    script=$3
    shift 3
    actual=$(HOME="$TMP_DIR" CJSH_HISTORY_FILE="$TMP_DIR/history" LC_ALL=C \
        "$CJSH_PATH" --no-config "$@" -c "$script" 2>/dev/null)
    if [ "$actual" = "$expected" ]; then
        pass_test "$desc"
    else
        fail_test "$desc (expected '$expected', got '$actual')"
    fi
}

# both DESCRIPTION EXPECTED SCRIPT: the native and Bash dialects agree.
both() {
    run "$1" "$2" "$3"
    run "$1 (bash)" "$2" "$3" --dialect bash
}

# line_error DESCRIPTION SCRIPT: the command drops the rest of its line. The next line sees
# status 1.
line_error() {
    script="$2; echo same line
echo \"next \$?\""
    both "$1" "next 1" "$script"
}

# Invalid parameter grammar.
for expansion in '${a b}' '${%}' '${a&}' '${1a}' '${}' '${a[}' '${a[0]b}' '${#a b}' '${!a b}'; do
    line_error "bad substitution $expansion" "a=1; echo $expansion"
done
line_error "bad substitution in quotes" 'echo "x${a b}y"'
line_error "bad substitution in an assignment" 'x=${a b}'

# Indirect expansion.
both "indirect expansion" "value" 'x=value; ref=x; echo "${!ref}"'
both "indirect expansion with an operator" "VALUE alu lue" \
    'x=value; ref=x; echo "${!ref^^} ${!ref:1:3} ${!ref#va}"'
both "indirect array expansion keeps the elements" "<a b><c>" \
    'x=("a b" c); ref="x[@]"; printf "<%s>" "${!ref}"'
both "indirect expansion of an element" "c" 'x=("a b" c); ref="x[1]"; echo "${!ref}"'
both "indirect subscript with a variable" "c" 'x=("a b" c); i=1; ref="x[\$i]"; echo "${!ref}"'
both "indirect default value" "none" 'ref=missing; echo "${!ref-none}"'
both "an exported name without a value is declared" "none" 'export x; echo "${!x-none}"'
line_error "indirect expansion of an unset name" 'unset x; echo "${!x}"'
line_error "indirect expansion of an invalid name" 'ref="a b"; echo "${!ref}"'

# Case toggles.
both "case toggle" "VaLue VAlUE" 'x=vaLue; echo "${x~} ${x~~}"'

# Joins without field splitting.
both "arrays join with a space or IFS" "a b|a:b|a b|a:b" \
    'IFS=:; x=(a b); one="${x[@]}"; two="${x[*]}"; three=${x[@]}; four=${x[*]}
     printf "%s|%s|%s|%s" "$one" "$two" "$three" "$four"'
run "positional parameters join as in Bash" "a b|a:b" \
    'IFS=:; set -- a b; one="$@"; two="$*"; printf "%s|%s" "$one" "$two"' --dialect bash
both "an empty list uses the default" "none none none" \
    'set --; echo "${@:-none} ${*:-none} ${x[@]-none}"'

# Subscripts of indexed arrays.
both "a subscript evaluates one time" "b 1" 'x=(a b c); i=0; echo "${x[++i]} $i"'
both "a subscript is an expression" "c" 'x=(a b c); expr="1 + 1"; echo "${x[expr]}"'
both "an empty subscript from a variable is zero" "z" 'x=(a b); e=; x[$e]=z; echo "${x[0]}"'
both "a value supplies a subscript" "a q c" \
    'x=(a b c); i=1; printf -v '\''x[$i]'\'' q; echo "${x[*]}"'
both "unset of all elements keeps the array" "declare -a x=()" \
    'x=(a b); unset "x[@]"; declare -p x'
line_error "invalid subscript" 'x=(a b); echo "${x[1 0]}"'
line_error "invalid subscript of a target" 'x=(a b); x[1 0]=c'
line_error "negative subscript before the start" 'x=(a b); x[-9]=c'
line_error "length of an element before the start" 'x=(a b); echo "${#x[-9]}"'
line_error "assignment to all elements" 'x=(a b); x[@]=c'
line_error "invalid subscript of read" 'x=(a b); read "x[1/0]" <<< c'
line_error "invalid subscript in (( ))" 'x=(a b); (( x[1/0] ))'
both "a missing element passes set -u in arithmetic" "1" 'set -u; x=(a); echo $((x[5] + 1))'

# Keys of associative arrays.
both "keys keep spaces and quotes" "1 2 3 4" \
    'declare -A m; k="a b"; m[$k]=1; k=\"; m[$k]=2; k="]"; m[$k]=3; m[ c ]=4
     echo "${m[a b]} ${m[\"]} ${m["]"]} ${m[ c ]}"'
both "keys expand a tilde prefix" "home literal home/x" \
    'declare -A m; m[~]=home; m["~"]=literal; m[~/x]=home/x
     echo "${m[$HOME]} ${m[\~]} ${m[$HOME/x]}"'
both "keys in a literal expand a tilde prefix" "1" 'declare -A m=([~]=1); echo "${m[$HOME]}"'
both "@ is a key" '1 declare -A m=(["@"]="1" )' 'declare -A m; m[@]=1; k=@; echo "${m[$k]} $(declare -p m)"'
both "a key is not expanded again" "0" 'declare -A m; k='\''$HOME'\''; m[$k]=1; [[ -v m[$k] ]]; echo $?'
both "a key can hold one quote" "0" 'declare -A m; k=\"; m[$k]=1; test -v "m[$k]"; echo $?'
line_error "empty key" 'declare -A m; e=; m[$e]=1'

# A value cannot run a command.
for use in 'echo "$((ref))"' 'echo "${!ref}"' 'printf -v "$ref" 1' 'read "$ref" <<< 1' \
    'unset -v "$ref"' 'test -v "$ref"' '[[ -v "$ref" ]]'; do
    both "no command from a value in $use" "clean" \
        "x=(1 2); ref='x[\$(touch ran)0]'
$use
if test -e ran; then rm ran; echo ran; else echo clean; fi"
done

# Arithmetic errors.
line_error "division by zero" 'echo $((1/0))'
line_error "division by zero in an if condition" 'if echo $((1/0)); then echo a; else echo b; fi'
line_error "division by zero in a loop" 'for i in 1 2; do echo $((1/0)); echo body; done'
line_error "division by zero in a while condition" 'while echo $((1/0)); do echo body; done'
line_error "division by zero in a function" 'f() { echo $((1/0)); echo body; }; f'
line_error "division by zero in a case word" 'case $((1/0)) in *) echo body ;; esac'
line_error "division by zero in a substring" 'x=abc; echo "${x:1/0}"'
line_error "invalid integer value" 'declare -i n; n="1 0"'
line_error "negative substring length" 'x=abc; echo "${x:0:-9}"'
line_error "negative slice length" 'x=(a b); echo "${x[@]:0:-1}"'
both "an error in (( )) is a status" "1 1" '(( 1/0 )); a=$?; let "1/0"; echo "$a $?"'
both "an error in [[ ]] is false" "1" '[[ "1 0" -eq 1 ]]; echo $?'
run "Bash ignores errexit and the ERR trap after an arithmetic error" "next 1" \
    'set -e; trap "echo trap" ERR; echo $((1/0)); echo same line
echo "next $?"' --dialect bash
run "a bad substitution honors errexit" "" 'set -e; echo ${a b}
echo next' --dialect bash
run "native errexit stops after an arithmetic error" "trap" \
    'set -e; trap "echo trap" ERR; echo $((1/0))
echo next'

# Attributes apply to each assignment.
both "read, printf, and for apply the integer attribute" "3 7 2 4 4" \
    'declare -i n; read n <<< 1+2; a=$n; printf -v n %s 3+4; echo -n "$a $n "
     for n in 1+1 2+2; do echo -n "$n "; done; echo $n'
both "read and for apply the case attributes" "ABC xy" \
    'declare -u u; declare -l l; read u <<< abc; for l in XY; do :; done; echo "$u $l"'
both "a local integer applies to read" "3" 'f() { local -i n; read n <<< 1+2; echo $n; }; f'
line_error "read of an invalid integer value" 'declare -i n; read n <<< "1 0"'

# Statuses of builtins.
both "mapfile rejects a value with status 1" " 1 1 1 1" \
    'for option in "-O -1" "-n x" "-u x" "-c x"; do
         mapfile $option a < /dev/null
         status="$status $?"
     done
     echo "$status"'
both "return rejects a value with status 2" "2" 'f() { return abc; }; f; echo $?'

# A readonly name in a prefix.
run "Bash runs the command without the readonly assignment" "ran 0 a" \
    'readonly r=a; r=b echo ran $? $r' --dialect bash
run "native mode stops the command" "1 a" 'readonly r=a; r=b echo ran; echo $? $r'
run "a readonly array drops the line" "next 1" 'readonly r=(a); r=(b); echo same line
echo "next $?"' --dialect bash

echo ""
echo "Expansion Error and Subscript Tests Summary:"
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
