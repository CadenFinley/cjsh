#!/usr/bin/env sh

# test_reusable_output_formats.sh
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

echo "Test: reusable output formats of builtins and the trace..."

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

# check DESCRIPTION EXPECTED SCRIPT [OPTION ...]: compare stdout and stderr together.
check() {
    desc=$1
    expected=$2
    script=$3
    shift 3
    actual=$(HOME="$TMP_DIR" CJSH_HISTORY_FILE="$TMP_DIR/history" LC_ALL=C \
        "$CJSH_PATH" --no-config "$@" -c "$script" 2>&1)
    if [ "$actual" = "$expected" ]; then
        pass_test "$desc"
    else
        fail_test "$desc (expected '$expected', got '$actual')"
    fi
}

check "declare -p quotes a scalar in double quotes" 'declare -- x="two words"' \
    'x="two words"; declare -p x'
check "declare -p escapes the double-quote specials" 'declare -- x="d\"q \$x \`y\` \\z"' \
    'x='\''d"q $x `y` \z'\''; declare -p x'
check "declare -p uses ANSI-C quotes for control characters" "declare -- x=\$'a\\tb\\n'" \
    'x=$'\''a\tb\n'\''; declare -p x'
check "declare -p prints an unset variable without a value" 'declare -- x' \
    'declare x; declare -p x'
check "declare -p prints attributes in the bash order" 'declare -xl a="v"
declare -rx b="1"
declare -i n="5"' \
    'declare -lx a=v; declare -rx b=1; declare -i n=5; declare -p a b n'
check "declare -p prints an indexed array" 'declare -a a=([0]="x" [1]="y z" [2]="")' \
    'a=(x "y z" ""); declare -p a'
check "declare -p prints a sparse array" 'declare -a s=([3]="x" [7]="y")' \
    's[3]=x; s[7]=y; declare -p s'
check "declare -p prints an associative array" 'declare -A m=(["k e y"]="v a l" )' \
    'declare -A m=(["k e y"]="v a l"); declare -p m'
check "declare -p output restores the variables" '<x><y z><><$v>' \
    'a=(x "y z" ""); declare -A m=([k]='\''$v'\''); s=$(declare -p a m); unset a m; eval "$s"; printf "<%s>" "${a[@]}" "${m[k]}"'

check "set prints a plain value without quotes" "v1=plain
v2='two words'
v3=
v4='it'\\''s'
v5=\$'a\\nb'
v6=([0]=\"x\" [1]=\"y z\")
v7='~x'
v8=x~y" \
    'v1=plain; v2="two words"; v3=; v4="it'\''s"; v5=$'\''a\nb'\''; v6=(x "y z"); v7="~x"; v8="x~y"; set | grep "^v[0-9]="'
check "set keeps the quoted format in POSIX mode" "v1='plain'
v2='two words'
v3=''" \
    'v1=plain; v2="two words"; v3=; set | grep "^v[0-9]="' --posix

check "printf %q escapes with backslashes in the bash dialect" 'a\ b
\$
'\'''\''
x~y
\~x
$'\''a\nb'\''
it\'\''s
\#c
a\,b' \
    'printf "%q\n" "a b" "\$" "" "x~y" "~x" $'\''a\nb'\'' "it'\''s" "#c" "a,b"' --dialect bash
check "printf %q keeps single quotes in native mode" "'a b' plain" \
    'printf "%q %q" "a b" plain'

check "quote transforms use the bash formats" "'it'\\''s' \$'a\\tb' ''
declare -a a=([0]=\"x\" [1]=\"y z\")
0 \"x\" 1 \"y z\"
declare -i n='5'" \
    'x="it'\''s"; y=$'\''a\tb'\''; z=; a=(x "y z"); declare -i n=5; echo "${x@Q} ${y@Q} ${z@Q}"; echo "${a[@]@A}"; echo "${a[@]@K}"; echo "${n@A}"'

check "xtrace prints a command that has a redirection" "+ echo 'a b'" \
    'set -x; echo "a b" > /dev/null'
check "xtrace prints a negated command" '+ true' 'set -x; ! true'
check "xtrace prints a function call and its body" "+ f a 'b c'
+ :" \
    'f() { :; }; set -x; f a "b c"'
check "xtrace prints a group that has a redirection" '+ echo g' \
    'set -x; { echo g; } > /dev/null'
check "xtrace quotes like bash" "+ : \$'t\\n' x~y '#c' '' 'a=b c'" \
    'set -x; : $'\''t\n'\'' x~y "#c" "" "a=b c"'
# The stages and a background command write the trace from separate processes.
check "xtrace prints each pipeline stage" '+ cat
+ echo a' \
    '( set -x; echo a | cat > /dev/null ) 2> err; sort err'
check "xtrace prints a background command" '+ true
+ wait' \
    '( set -x; true & wait ) 2> err; sort err'
check "xtrace prints the path of a process substitution" '+ cat PATH
+ echo ps' \
    '( set -x; cat <(echo ps) > /dev/null ) 2> err; sed "s|cat /.*|cat PATH|" err | sort'
check "xtrace counts a process substitution as a level in the bash dialect" '+ cat PATH
++ echo ps' \
    '( set -x; cat <(echo ps) > /dev/null ) 2> err; sed "s|cat /.*|cat PATH|" err | sort' --dialect bash
for dialect in cjsh bash; do
    check "xtrace prints the head of a compound command in the $dialect dialect" \
        '+ for i in 1 "$x"
+ [[ ! -n 1 ]]
+ [[ -z 1 ]]
+ ((  n+=1  ))
+ for i in 1 "$x"
+ [[ ! -n '\'\'' ]]
+ case "$i" in
+ (( j=0 ))
+ (( j<1 ))
+ :
+ (( j++ ))
+ (( j<1 ))' \
        'set -x; for i in 1 "$x"; do [[ ! $i || -z $i ]] || (( n+=$i )); done
        case "$i" in *) ;; esac; for ((j=0; j<$n; j++)); do :; done' --dialect "$dialect"
    check "xtrace quotes the elements of an array declaration in the $dialect dialect" \
        "+ a+=('2' ['5']='x y')
+ declare a" \
        'x="x y"; set -x; declare a+=(2 [5]=$x)' --dialect "$dialect"
done
check "xtrace has no line for the head of a compound command in POSIX mode" '+ :
+ :' \
    'set -x; for i in 1; do :; done; case "$i" in *) :;; esac' --posix
check "xtrace prints a redirected command in POSIX mode" "+ echo 'a b'" \
    'set -x; echo "a b" > /dev/null' --posix
check "xtrace keeps one prefix in eval in native mode" '+ eval '\''echo e'\''
+ echo e
e' \
    'set -x; eval "echo e"'
check "xtrace repeats the prefix in eval in the bash dialect" '+ eval '\''echo e'\''
++ echo e
e' \
    'set -x; eval "echo e"' --dialect bash
check "xtrace repeats the prefix in a command substitution in the bash dialect" '++ echo s
+ x=s' \
    'set -x; x=$(echo s)' --dialect bash

# HUP, INT, ALRM, and TERM have the numbers 1, 2, 14, and 15 on each platform.
check "trap lists EXIT first and then the signals by number" "trap -- 'echo t' EXIT
trap -- '' HUP
trap -- 'echo t' INT
trap -- '' ALRM
trap -- 'echo t' TERM" \
    'trap "echo t" TERM 2 EXIT; trap "" ALRM HUP; trap; trap - EXIT'
check "trap accepts a number with a leading zero" 'ok' \
    'trap "echo no" EXIT; trap 00 EXIT; trap 07 2; echo ok'

check "type names a special builtin in POSIX mode" 'eval is a special shell builtin
cd is a shell builtin' \
    'type eval cd' --posix
check "command -V names a special builtin in POSIX mode" 'eval is a special shell builtin
cd is a shell builtin' \
    'command -V eval cd' --posix
check "command -V does not name a special builtin in the native dialect" 'eval is a shell builtin' \
    'command -V eval'
for dialect in '' '--posix' '--dialect bash'; do
    # shellcheck disable=SC2086
    check "xtrace writes one line for a command that command runs ($dialect)" '+ command echo hi
hi
+ command -p true
+ command command echo two
two' \
        'set -x; command echo hi; command -p true; command command echo two' $dialect
done
check "type finds a function before a regular builtin" 'function' \
    'cd() { :; }; type -t cd'
check "type -p prints nothing for a builtin" 'rc=0' 'type -p cd; echo "rc=$?"'
for dialect in '' '--posix' '--dialect bash'; do
    # shellcheck disable=SC2086
    check "type without a name gives status 0 ($dialect)" 'rc=0 rc=0' \
        'type; printf "rc=%s " "$?"; type -t; echo "rc=$?"' $dialect
done
check "type -p prints nothing for a missing name" 'rc=1' 'type -p cjsh_no_such_cmd; echo "rc=$?"'
check "type -f still reports an alias" "ll is aliased to \`ls -l'" \
    'alias ll="ls -l"; type -f ll'
mkdir -p t && printf '#!/bin/sh\n' > t/ex && chmod +x t/ex
check "type prints a path with a slash as given" 't/ex is t/ex
t/ex' \
    'type t/ex; type -p t/ex'
# POSIX requires an absolute path from command -v. Bash prints the name as given.
check "command -v prints an absolute path" "$(pwd -P)/t/ex" 'command -v t/ex'
check "command -v prints a path as given in the bash dialect" 't/ex' \
    'command -v t/ex' --dialect bash

echo ""
echo "Reusable Output Format Tests Summary:"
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
