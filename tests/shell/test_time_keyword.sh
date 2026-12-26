#!/usr/bin/env sh

# test_time_keyword.sh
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

echo "Test: the time keyword, GLOBIGNORE, tilde prefixes, and NUL bytes in input..."

TESTS_PASSED=0
TESTS_FAILED=0

WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_time_keyword.XXXXXX") || exit 1
trap 'rm -rf "$WORK_DIR"' EXIT
cd "$WORK_DIR" || exit 1

# Run the script in each dialect of the list and compare its output and errors.
check() {
    name=$1 expected=$2 script=$3
    for dialect in ${4:-cjsh bash}; do
        actual=$(HOME=/H "$CJSH_PATH" --no-config --dialect "$dialect" -c "$script" 2>&1 </dev/null)
        if [ "$actual" = "$expected" ]; then
            echo "PASS: $dialect: $name"
            TESTS_PASSED=$((TESTS_PASSED + 1))
        else
            echo "FAIL: $dialect: $name: expected '$expected', got '$actual'"
            TESTS_FAILED=$((TESTS_FAILED + 1))
        fi
    done
}

check "time measures a group, a subshell, a loop, and a function" "a
T
s
T
1
T
f
T
3" 'TIMEFORMAT=T; time { echo a; }; time ( echo s ); time for i in 1; do echo $i; done
f() { echo f; return 3; }; time f; echo $?'
check "time measures a whole pipeline" "T
1
x
T" 'TIMEFORMAT=T; time true | false; echo $?; echo x | { time cat; }'
check "time and ! combine in each order" "T
0
T
0
T
1" 'TIMEFORMAT=T; time ! false; echo $?; ! time false; echo $?; ! ! time false; echo $?'
check "time without a command" "T
0
T
1" 'TIMEFORMAT=T; time; echo $?; ! time; echo $?'
check "time -- selects the POSIX format" "a
real N.NN
user N.NN
sys N.NN
real N.NN
user N.NN
sys N.NN" '{ TIMEFORMAT=T; time -- echo a; time --; } 2>&1 | sed "s/[0-9]/N/g"'
check "a repeated time reports once" "a
T
T
0" 'TIMEFORMAT=T; time time echo a; time ! time false; echo $?'
check "time measures builtins in the shell" "T
5
T
/" 'TIMEFORMAT=T; time x=5; echo $x; time cd /; pwd'
check "the report follows exit, return, and break" "1
T
T
5
x
T" 'TIMEFORMAT=T; for i in 1 2; do time { echo $i; break; }; done
f() { time return 5; }; f; echo $?; time { echo x; exit 3; }'
check "a redirection applies to the command only" "T
[T]" 'TIMEFORMAT=T; time { echo out; } >/dev/null 2>&1; x=$( { time echo q >/dev/null; } 2>&1 ); echo "[$x]"'
check "a background pipeline reports its time" "g
T
0" 'TIMEFORMAT=T; time { echo g; } & wait $!; echo $?'
check "TIMEFORMAT conversions" "%|0|0.00|0m0.0s|
real 0.00
user 0.00
sys 0.00
cjsh: line 3: TIMEFORMAT: \`x': invalid format character" 'TIMEFORMAT="%%|%0U|%2S|%1lU|"; time :; TIMEFORMAT=
time :; time -p :
TIMEFORMAT=%x; time :'
check "the CPU percentage" "N.N|N.N|N.N
cjsh: line 2: TIMEFORMAT: \`P': invalid format character" 'TIMEFORMAT="%P|%R|%3E"; { time :; } 2>&1 | sed "s/[0-9][0-9]*/N/g"
TIMEFORMAT=%3P; time :'
check "the default format" "
real	NmN.NNNs
user	NmN.NNNs
sys	NmN.NNNs" '{ time :; } 2>&1 | sed "s/[0-9]/N/g"'
check "a function definition keeps the keyword" "f () 
{ 
    time -p a | b;
    time ! { 
        c
    }
}" 'f() { time -p -- a | b; ! time { c; }; }; declare -f f'

check "! without a command" "1
0" '! ; echo $?; ! ! ; echo $?'

mkdir -p d/e
touch d/.h d/f d/e/g one.md one.txt
check "GLOBIGNORE removes matching paths and shows hidden files" "one.md d/.h d/e d/f
d/.h d/e
d one.md
on" 'GLOBIGNORE="*.txt"; echo *.* d/*; GLOBIGNORE="*/f:x"; echo d/*; GLOBIGNORE="[![:alnum:]]*:*.txt"; echo *
shopt -q dotglob && echo on'
check "a GLOBIGNORE star matches a slash only at the end" "d/*
d/.h d/e d/f
d/.h d/e d/f" 'GLOBIGNORE="*"; echo d/*; GLOBIGNORE="*f"; echo d/*; GLOBIGNORE="d?f"; echo d/*'
check "the removal of GLOBIGNORE turns dotglob off" "d/.h d/e d/f
d/e d/f
d/.h d/e d/f
d/e d/f" 'GLOBIGNORE=x; echo d/*; unset GLOBIGNORE; echo d/*
f() { local GLOBIGNORE=x; echo d/*; }; f; echo d/*'
if [ "$(GLOBIGNORE='*.md' "$CJSH_PATH" --no-config -c 'echo one.*; GLOBIGNORE=$GLOBIGNORE; echo one.*')" = \
    "one.md one.txt
one.txt" ]; then
    echo "PASS: GLOBIGNORE from the environment has no effect before an assignment"
    TESTS_PASSED=$((TESTS_PASSED + 1))
else
    echo "FAIL: GLOBIGNORE from the environment has no effect before an assignment"
    TESTS_FAILED=$((TESTS_FAILED + 1))
fi
check "globstar off reads ** as *" "d one.md one.txt
d/e/g" 'echo **; echo **/**/g'

check "a tilde prefix in the operand of a parameter in an assignment" "/H:/H/x
a:/H
~:~" 'unset u; x=${u-~:~/x}; echo $x; x=${u-a:~}; echo $x; x="${u-~:~}"; echo $x'
check "case expands a tilde prefix" "1
2
3" 'case /H in ~) echo 1;; esac; case ~/x in /H/*) echo 2;; esac; case "~" in ~) echo no;; \~) echo 3;; esac' \
    "cjsh bash posix"
check "a regular expression expands a tilde prefix as text" "0
0
1" 'HOME=a.c; [[ a.c =~ ~ ]]; echo $?; [[ a.c/x =~ ~/x ]]; echo $?; [[ abc =~ ~ ]]; echo $?'
check "Bash ends a tilde prefix at a colon" "/H:~ a=/H a=b:/H a=~ /H:~" \
    'echo ~:~ a=~ a=b:~ "a"=~ ${u-~:~}' bash
check "the native dialect keeps the POSIX tilde rule for words" "~:~ a=~ ~:~" \
    'echo ~:~ a=~ ${u-~:~}' cjsh

check "read and mapfile ignore NUL bytes" "2 2 2
1 a" 'printf ".\0.\n" | { read a; echo ${#a} | tr "\n" " "; }
printf ".\0." | { read -n 3 a; echo ${#a} | tr "\n" " "; }; printf ".\0.\n" >f; read -r a <f; echo ${#a}
printf "a\0b\n" | { mapfile -t m; echo "${#m[0]} ${m[0]}"; }'
check "read ignores NUL bytes in POSIX mode" "2" 'printf ".\0.\n" | { read a; echo ${#a}; }' posix

check "kill -l lists the signal table in Bash" " 1) SIGHUP	 2) SIGINT	 3) SIGQUIT	 4) SIGILL	 5) SIGTRAP
HUP
1" 'kill -l | head -n 1; kill -L 1; kill -L HUP' bash
check "kill -L lists the signal table" " 1) SIGHUP	 2) SIGINT	 3) SIGQUIT	 4) SIGILL	 5) SIGTRAP" \
    'kill -L | head -n 1' cjsh
check "the slice of an associative array counts from 1" "v
v" 'declare -A m=([k]=v); echo ${m[@]:0:1}; echo ${m[@]:1:1}; echo ${m[@]:2:1}'
check "local -p accepts only local names" "declare -- a=\"1\"
1" 'x=1; f() { local a=1; local -p a; local -p x 2>/dev/null; echo $?; }; f'
check "unset rejects an element of a declared scalar" "1" 'declare u; unset "u[1]" 2>/dev/null; echo $?' bash
check "a list shows the name that a reference holds" "r=x" 'x=1; declare -n r=x; set | grep "^r="' bash
check "the last pipeline stage sets the underscore parameter" "x
z" 'shopt -s lastpipe; echo a | read x; echo "$_"; echo q | true z; echo "$_"' bash

echo ""
echo "Time Keyword Tests Summary:"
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
