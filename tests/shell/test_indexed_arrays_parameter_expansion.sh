#!/usr/bin/env sh

# test_indexed_arrays_parameter_expansion.sh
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

if [ ! -x "$CJSH_PATH" ]; then
    echo "FAIL: cjsh binary not found at $CJSH_PATH"
    echo "Please build the project before running this test."
    exit 1
fi

TOTAL=0
PASSED=0
FAILED=0

pass() {
    PASSED=$((PASSED + 1))
    printf "PASS: %s\n" "$1"
}

fail() {
    FAILED=$((FAILED + 1))
    printf "FAIL: %s -- %s\n" "$1" "$2"
}

expect_output() {
    desc=$1
    script=$2
    expected=$3
    TOTAL=$((TOTAL + 1))
    output=$("$CJSH_PATH" -c "$script" 2>&1)
    if [ "$output" = "$expected" ]; then
        pass "$desc"
    else
        fail "$desc" "expected: [$expected], got: [$output]"
    fi
}

expect_output "Element default operators on unset index" \
    'unset arr; echo "${arr[0]:-d}|${arr[0]-d}"' \
    "d|d"

expect_output "Element default operators on empty value" \
    'arr[0]=""; echo "${arr[0]:-d}|${arr[0]-d}"' \
    "d|"

expect_output "Element default operators on non-empty value" \
    'arr[0]=x; echo "${arr[0]:-d}|${arr[0]-d}"' \
    "x|x"

expect_output "Array join default operators on unset array" \
    'unset arr; echo "${arr[@]:-d}|${arr[@]-d}|${arr[*]:-d}|${arr[*]-d}"' \
    "d|d|d|d"

expect_output "Array join default operators on empty element arrays" \
    'arr[2]=""; echo "${arr[@]:-d}|${arr[@]-d}|${arr[*]:-d}|${arr[*]-d}"' \
    "d||d|"

expect_output "Array join default operators on non-empty arrays" \
    'arr[2]=x; echo "${arr[@]:-d}|${arr[@]-d}|${arr[*]:-d}|${arr[*]-d}"' \
    "x|x|x|x"

expect_output "Array defaults retain quoted elements" \
    'a=("two words" ""); printf "<%s>" "${a[@]:-unused}"' \
    "<two words><>"

expect_output "Array default operands expand only when selected" \
    'a=(set); printf "%s" "${a[*]:-$(echo wrong >&2)}"; unset a; printf "|%s" "${a[*]:-$(echo right)}"' \
    "set|right"

expect_output "An empty IFS preserves empty unquoted array fields" \
    'IFS=; a=("" ""); set -- ${a[*]:-empty}; printf "%s" "$#"' \
    "0"

expect_output "A computed subscript selects one element before its default" \
    'a=(zero one); printf "%s" "${a[$(printf 1)]:-$(echo wrong >&2)}"' \
    "one"

expect_output "A continued subscript preserves the array default operand" \
    'a[2]=present; printf "<%s>|<%s>" "${a[\
2]:-fallback}" "${a[\
3]:-missing}"' \
    '<present>|<missing>'

expect_output "Quoting preserves one empty array alternate field" \
    'a=(populated)
set -- "${a[@]:+}"; printf "quoted:%s|<%s>\n" "$#" "$1"
set -- ${a[@]:+}; printf "unquoted:%s|<%s>\n" "$#" "$1"
a=(""); set -- "${a[@]:+unused}"; printf "null:%s|<%s>\n" "$#" "$1"' \
    'quoted:1|<>
unquoted:0|<>
null:1|<>'

expect_output "Element plus operators on unset index" \
    'unset arr; echo "x${arr[0]+Y}x|x${arr[0]:+Y}x"' \
    "xx|xx"

expect_output "Element plus operators on empty value" \
    'arr[0]=""; echo "x${arr[0]+Y}x|x${arr[0]:+Y}x"' \
    "xYx|xx"

expect_output "Element plus operators on non-empty value" \
    'arr[0]=x; echo "x${arr[0]+Y}x|x${arr[0]:+Y}x"' \
    "xYx|xYx"

expect_output "Array join plus operators on unset array" \
    'unset arr; echo "x${arr[@]+Y}x|x${arr[@]:+Y}x"' \
    "xx|xx"

expect_output "Array join plus operators on non-empty array" \
    'arr[2]=x; echo "x${arr[@]+Y}x|x${arr[@]:+Y}x"' \
    "xYx|xYx"

expect_output "Array join plus operators on empty element array" \
    'arr[2]=""; echo "x${arr[@]+Y}x|x${arr[@]:+Y}x"' \
    "xYx|xx"

expect_output "Element := assigns missing indexed value" \
    'unset arr; echo ${arr[1]:=hi}; echo "${arr[1]}|${#arr[@]}|${!arr[@]}"' \
    "hi
hi|1|1"

expect_output "Array count and key expansions support sparse arrays" \
    'arr=([1]=one [3]=three); echo "${#arr[@]}|${#arr[*]}|${!arr[@]}|${!arr[*]}"' \
    "2|2|1 3|1 3"

expect_output "Scalar variables remain compatible with array forms" \
    'name=hello; echo "${name[0]}|${#name[0]}|${#name}|${#name[@]}|${!name[@]}"' \
    "hello|5|5|1|0"

expect_output "Pattern and case operators work on indexed elements" \
    'arr[1]=hello_world; echo "${arr[1]#he}|${arr[1]%_world}|${arr[1]/_/ }|${arr[1]^^}|${arr[1],,}"' \
    "llo_world|hello|hello world|HELLO_WORLD|hello_world"

expect_output "Substring operators work on indexed elements" \
    'arr[1]=x; echo "${#arr[1]}|${arr[1]:1}|${arr[1]:0:1}"' \
    "1||x"

expect_output "Sparse arrays preserve ordered keys during expansion" \
    'arr=(a b c); unset arr[1]; echo "${!arr[@]}|${arr[@]}"' \
    "0 2|a c"

expect_output "Scalar star variants mirror scalar array compatibility" \
    'name=hello; echo "${#name[*]}|${!name[*]}"' \
    "1|0"

expect_output "array substring operations retain separate elements" \
    'arr=("ab.txt" "two words.txt"); printf "<%s>" "${arr[@]%.txt}" "${arr[@]/txt/log}" "${arr[@]:1:1}"' \
    '<ab><two words><ab.log><two words.log><two words.txt>'

expect_output "array operations transform elements before joining in assignments" \
    'arr=("ab.txt" "two words.txt"); IFS=:; x="${arr[@]%.txt}"; printf "%s" "$x"' \
    'ab:two words'

expect_output "indexed slices start at the requested index" \
    'arr=([1]=one [5]=five [9]=nine); printf "<%s>" "${arr[@]:3:2}" "${arr[@]: -1}"' \
    '<five><nine><nine>'

expect_output "positional slices keep each parameter" \
    'set -- first "two words" third; printf "<%s>" "${@:2:2}"' \
    '<two words><third>'

expect_output "sparse slices start at the first index at or after the offset" \
    'a=([1]=one [5]=five [9]=nine); printf "<%s>" "${a[@]:0}" "|" "${a[@]:2}" "|" "${a[@]:5:1}" "|" "${a[@]:6:5}" "|" "${a[@]:10}"' \
    '<one><five><nine><|><five><nine><|><five><|><nine><|>'

expect_output "negative slice offsets count back from the highest index plus one" \
    'a=([1]=one [5]=five [9]=nine); printf "<%s>" "${a[@]: -1}" "|" "${a[@]: -5}" "|" "${a[@]: -9:2}" "|" "${a[@]: -10}" "|" "${a[@]: -11}"' \
    '<nine><|><five><nine><|><one><five><|><one><five><nine><|>'

expect_output "slices of an array with a very large index" \
    'a=([1000000000000]=big [3]=small); printf "<%s>" "${a[@]:4}" "|" "${a[@]: -1}" "|" "${a[@]: -2:1}" "|" "${a[@]:999999999999}"' \
    '<big><|><big><|><big><|><big>'

expect_output "zero lengths and offsets past the end give no elements" \
    'a=(x y z); printf "<%s>" "${a[@]:1:0}" "|" "${a[@]:3}" "|" "${a[@]:100:2}" "|" "${a[@]:1:100}"' \
    '<|><|><|><y><z>'

expect_output "a negative slice length is an error" \
    'a=(x y z); if out=$( { echo "${a[@]:1:-1}"; } 2>/dev/null); then echo "ok|$out"; else echo "error|$out"; fi' \
    'error|'

expect_output "positional slices include \$0 only at offset zero" \
    'set -- p1 "p 2" p3; printf "<%s>" "${@:0:0}" "|" "${@:1}" "|" "${@:2:1}" "|" "${@:3:5}" "|" "${@:4}" "|" "${@: -1}" "|" "${@: -3:2}" "|" "${*:2}"; [ "${@:0:1}" = "$0" ] && echo " zero"' \
    '<|><p1><p 2><p3><|><p 2><|><p3><|><|><p3><|><p1><p 2><|><p 2 p3> zero'

expect_output "positional slices after shift" \
    'set -- a b c d; shift; echo "${@:1:2}|${@:2}"' \
    'b c|c d'

expect_output "star slices join with the first IFS character" \
    'set -- p1 "p 2" p3; IFS=:; printf "<%s>" "${*:1:2}"; x="${@:2}"; printf "<%s>" "$x"; a=(a "b c" d); IFS=-; printf "<%s>" "${a[*]:1}" "|" ${a[@]:1} "|" "${a[@]:1}"' \
    '<p1:p 2><p 2:p3><b c-d><|><b c><d><|><b c><d>'

expect_output "unquoted slices split fields" \
    'a=(a "b c" d); printf "<%s>" ${a[@]:1} "|" ${a[*]:1}; a=(x "" z); printf "<%s>" "${a[@]:1}" "|" ${a[@]:1}; IFS=:; printf "<%s>" ${a[@]:1}' \
    '<b><c><d><|><b><c><d><><z><|><z><><z>'

expect_output "slices of empty, unset, and scalar names" \
    'a=(); unset u; s=scalar; printf "<%s>" "${a[@]:0}" "|" "${a[@]: -1}" "|" "${a[*]:0:1}" "|" "${u[@]:0}" "|" "${u[@]: -1}" "|" "${s[@]:0}"' \
    '<|><|><><|><|><|><scalar>'

expect_output "set -u allows slices of unset arrays" \
    'set -u; unset u; a=(1 2 3); printf "<%s>" "${u[@]:0:1}" "|" "${a[@]:1:1}"; echo " $?"' \
    '<|><2> 0'

# Like Bash, offset 1 selects the first element of an associative array, as offset 0 does.
expect_output "associative slices use the sorted key order" \
    'declare -A m=([z]=3 [x]=1 [y]=2); printf "<%s>" "${m[@]:0:1}" "|" "${m[@]:1}" "|" "${m[@]:2}" "|" "${m[@]:5}"' \
    '<1><|><1><2><3><|><2><3><|>'

expect_output "slices through a nameref and of local arrays" \
    'a=(10 20 30 40); declare -n r=a; printf "<%s>" "${r[@]:1:2}" "|" "${r[@]: -1}"; f() { local -a a=(L0 L1 L2 L3); printf "<%s>" "${a[@]:2}" "|" "${a[@]: -3:1}"; }; f; printf "<%s>" "${a[@]:3}"' \
    '<20><30><|><40><L2><L3><|><L1><40>'

expect_output "slices with arithmetic offsets and lengths" \
    'a=(1 2 3 4 5); i=1; n=2; echo "${a[@]:i:n}|${a[@]:i+1}|${a[@]:$((i * 2))}|${a[@]:${#a[@]}-1}"' \
    '2 3|3 4 5|3 4 5|5'

expect_output "slices of an array that the shell computes ignore an assigned value" \
    'f() { g; }; g() { printf "<%s>" "${FUNCNAME[@]:0:1}" "|" "${FUNCNAME[@]:1:1}"; }; FUNCNAME=(x y); f' \
    '<g><|><f>'

# An assignment or a command in the offset or length takes the path that copies the values.
expect_output "slices whose offset or length assigns or runs a command" \
    'a=(1 2 3 4); i=1; x=0; n=2; echo "${a[@]:i++:1}|$i|${a[@]:(x=2):1}|$x|${a[@]:$(echo 1):2}|${a[@]:0:n--}|$n|${a[@]: -$(echo 2)}|${a[@]:i==2}"; set -- a b c; i=1; echo "${@:i++:2}|$i|${*:$(echo 2)}"' \
    '2|2|3|2|2 3|1 2|1|3 4|2 3 4
a b|2|b c'

expect_output "negative index counts from the last occupied index" \
    'arr=([1]=one [5]=five); printf "%s:" "${arr[-1]}"; arr[-1]=last; printf "%s" "${arr[5]}"' \
    'five:last'

utf8_locale=$(locale -a | awk 'tolower($0) ~ /^(en_us|c)\.utf-?8$/ { print; exit }')
LC_ALL="${utf8_locale:-C.UTF-8}" expect_output "substring counts characters and supports a negative length" \
    'x=αβγδε; n=1; printf "%s|%s" "${x:n:2}" "${x:1:-1}"' \
    'βγ|βγδ'

# A subscript is an arithmetic expression. A variable in it is evaluated as $(( )) does.
expect_output "an octal subscript variable selects an octal index" \
    'i=010; a[i]=x; echo ${!a[@]}; b=(0 1 2 3 4 5 6 7 8 9); echo "${b[i]}"' \
    "8
8"

expect_output "a subscript variable that holds an expression is evaluated" \
    'x=1+2; a=(a b c d); echo "${a[x]}"; a[x]=Z; echo "${a[@]}"; y=2*1+1; unset "a[y]"; echo "${a[@]}"; k=0x1; echo "${a[k]}"' \
    "d
a b c Z
a b c
b"

expect_output "set -u checks names in a subscript" \
    '(set -u; a=(1); : "${a[zz]}"; echo after) 2>/dev/null || echo read; (set -u; a[zz]=1; echo after) 2>/dev/null || echo write; (set -u; a=(1); unset "a[zz]"; echo after) 2>/dev/null || echo unset' \
    "read
write
unset"

expect_output "an arithmetic error in a subscript is reported" \
    'a=(a b); echo "${a[1/0]}"' \
    "cjsh: line 1: runtime error: Division by zero"

TOTAL=$((TOTAL + 1))
output=$("$CJSH_PATH" --dialect=bash -c 'a=(a b); echo "${a[1/0]}"; echo after' 2>/dev/null)
status=$?
if [ -z "$output" ] && [ "$status" -eq 1 ]; then
    pass "an arithmetic error in a subscript stops a bash dialect script"
else
    fail "an arithmetic error in a subscript stops a bash dialect script" \
        "status $status, output: [$output]"
fi

printf "\nIndexed parameter expansion summary: %d passed, %d failed, %d total\n" \
    "$PASSED" "$FAILED" "$TOTAL"

if [ "$FAILED" -eq 0 ]; then
    exit 0
else
    exit 1
fi
