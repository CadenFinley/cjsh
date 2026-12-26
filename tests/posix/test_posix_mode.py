#!/usr/bin/env python3

# test_posix_mode.py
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

"""POSIX.1-2024 behavior and cjsh's additional strict-language restrictions.

Expected results are specified here, not copied from another shell. Run each
language fixture through both mode entry points and independent execution paths.
References: XCU 2.2, 2.6, 2.8, 2.9, 2.15, and the sh/set/dot utility pages:
https://pubs.opengroup.org/onlinepubs/9799919799/utilities/V3_chap02.html
"""

import argparse
from dataclasses import dataclass
import locale
import os
from pathlib import Path
import resource
import shlex
import signal
import subprocess
import tempfile


@dataclass
class Case:
    name: str
    script: str
    stdout: str = ""
    status: int | None = 0  # None requires a nonzero status and a diagnostic.
    diagnostic: str = ""
    locale: str | None = "C"


def utf8_locale():
    previous = locale.setlocale(locale.LC_CTYPE)
    try:
        for name in ("C.UTF-8", "en_US.UTF-8", "UTF-8"):
            try:
                locale.setlocale(locale.LC_CTYPE, name)
                return name
            except locale.Error:
                continue
    finally:
        locale.setlocale(locale.LC_CTYPE, previous)
    return None


UTF8_LOCALE = utf8_locale()


CORE = [
    Case('file size limit uses blocks of 512 bytes', "ulimit -f 2; ulimit -f; (trap '' XFSZ; dd if=/dev/zero of=big bs=1500 count=1 2>/dev/null); echo \"$?\"", '2\n1\n'),
    Case('ulimit -a takes no operand', 'ulimit -a 42 >/dev/null; echo "$?"', '2\n', diagnostic='too many arguments'),
    Case('double bracket from an expansion is not found', 'd=[[; $d a = a ]]; echo "$?"', '127\n', diagnostic='POSIX'),
    Case('an invalid set option is a usage error', 'set -o nosuch_option\necho not reached', '', status=2,
         diagnostic='not supported'),
    Case('a second exit operand is a usage error', 'exit 7 8\necho not reached', '', status=2,
         diagnostic='too many arguments'),
    Case('an assignment to a readonly variable ends the shell with status 2',
         'readonly abc=1\nabc=2\necho not reached', '', status=2, diagnostic='readonly variable'),
    Case('a readonly prefix assignment ends the shell with status 2',
         'readonly abc=1\nabc=2 echo one\necho not reached', '', status=2,
         diagnostic='readonly variable'),
    Case('read gives a status greater than 1 for an error',
         'readonly abc=1\nread abc </dev/null\necho "readonly=$?"\nread 1x </dev/null\necho "name=$?"\n'
         'read ok </dev/null\necho "end=$?"', 'readonly=2\nname=2\nend=1\n',
         diagnostic='readonly variable'),
    Case('hash prints the remembered path names',
         'mkdir -p bin\nprintf "#!/bin/sh\\n" > bin/mytool\nchmod +x bin/mytool\n'
         'PATH=$PWD/bin:$PATH\nmytool\nhash | grep -c -x "$PWD/bin/mytool"', '1\n'),
    Case('an invalid trap option ends the shell', 'trap -z\necho not reached',
         status=2, diagnostic='invalid option'),
    Case('a trap action without a condition does not end the shell',
         'trap nosuch\necho "status=$?"', 'status=2\n', diagnostic='missing signal operand'),
    Case('the command utility keeps the shell after a trap usage error',
         'command trap -z\necho "status=$?"', 'status=2\n', diagnostic='invalid option'),
    Case('a pattern removal applies to each positional parameter',
         'set -- 1a 2a 3a\nprintf "<%s>" ${@%a} "${@%a}" ${*#1} "${*%a}" ${@#?}\necho',
         '<1><2><3><1><2><3><a><2a><3a><1 2 3><a><a><a>\n'),
    Case('a doubled sign after a number is a binary sign and a unary sign',
         'x=7; y=-3\necho $(($x-$y)) $((1--1)) $((1++1)) $((7---3)) $((7 ++ 3))', '10 2 2 4 10\n'),
    Case('a quoted default of the positional parameters gives one field for each parameter',
         'set -- "a b" c\nprintf "<%s>" "${@:-D}" "${@-D}" "x${@:-D}y" "${@:-"$@"}"\necho',
         '<a b><c><a b><c><xa b><cy><a b><c>\n'),
    Case('a quoted error test of the positional parameters gives one field for each parameter',
         'set -- "a b" c\nprintf "<%s>" "${@:?m}" "${@?m}"\necho', '<a b><c><a b><c>\n'),
    Case('two empty positional parameters are not null',
         'set -- "" ""\nprintf "<%s>" "${@:-D}" "${@-D}" "${@:+A}"\necho', '<><><><><A>\n'),
    Case('an unquoted default of the positional parameters keeps each parameter without IFS',
         'set -- "a b" c\nIFS=\nprintf "<%s>" ${@:-D} ${*:-D} ${@-D}\necho',
         '<a b><c><a b><c><a b><c>\n'),
    Case('a quoted default of the star parameter stays one field',
         'set -- "a b" c\nprintf "<%s>" "${*:-D}" "${*-D}"\necho', '<a b c><a b c>\n'),
    Case('a default of fewer than two positional parameters',
         'printf "<%s>" "${@:-D}" "${@-D}"\nset -- ""\nprintf "<%s>" "${@:-D}" "${@-D}"\n'
         'set -- "a b"\nprintf "<%s>" "${@:-D}" "${@:+A}"\necho', '<D><><D><><a b><A>\n'),
    Case('an invalid trap condition does not end the shell',
         'trap : NOSUCH\necho "status=$?"', 'status=1\n', diagnostic='invalid signal'),
    Case('a command does its redirections before its prefix assignments',
         'rm -f f\na=$(cat f) 3>|$(echo f) true\necho "status=$?"\nrm -f f', 'status=0\n'),
    Case('a prefix assignment writes through the redirection of its command',
         'rm -f f\na=$(echo sub >&3) 3>f sh -c \'echo cmd >&3\'\ncat f\nrm -f f', 'sub\ncmd\n'),
    Case('a failed redirection stops a command before its prefix assignments',
         'rm -f f\na=$(echo sub >f) </no/such/file true\necho "status=$?"\ntest -e f || echo "no file"',
         'status=1\nno file\n', diagnostic='No such file'),
    Case('a function and a special builtin do their redirections before the prefix assignments',
         'f() { :; }\na=$(echo sub >&2) 2>/dev/null f\na=$(echo sub >&2) 2>/dev/null :\necho done',
         'done\n'),
    Case('a failed redirection of a special builtin ends the shell',
         'a=$(echo sub) </no/such/file :\necho not reached', status=1, diagnostic='No such file'),
    Case('a negated command reports its failed redirection',
         '! </no/such/file true\necho "status=$?"\n! a=$(echo x) </no/such/file true\necho "status=$?"',
         'status=0\nstatus=0\n', diagnostic='No such file'),
    Case('a readonly prefix assignment reports its error through the redirection of its command',
         'readonly r\n(r=1 2>f true)\necho "status=$?"\ntest -s f && echo text\n'
         '(r=$(echo sub) 2>f :)\necho "status=$?"\ntest -s f && echo text\nrm -f f',
         'status=2\ntext\nstatus=2\ntext\n'),
    Case('hash prints nothing for an empty table', 'hash -r\nhash\necho "status=$?"', 'status=0\n'),
    Case('type without a name gives status 0', 'type\necho "status=$?"', 'status=0\n'),
    Case('getopts reads the option before it rejects the name', 'set -- -c foo -h; getopts hc: opt-; echo "$?:$OPTARG:$OPTIND"', '2:foo:3\n', diagnostic='invalid identifier'),
    Case('bg leaves a running job alone', 'set -m; sleep 5 & bg; echo "$?"; kill "$!"', '[1] sleep 5\n0\n'),
    Case('no part of an incomplete command runs', 'echo one; while\necho two', '', status=2, diagnostic='syntax error'),
    Case('EXIT trap of a redirected background command', 'trap "echo f" EXIT >/dev/null & wait "$!"', 'f\n'),
    Case('a pattern matches in a directory without search permission', "mkdir -p d/n && : > d/n/f && chmod a-x d/n\necho d/n*/f*\nchmod u+x d/n", 'd/n/f\n'),
    Case('a quoted directory name precedes a bracket expression', "mkdir -p 'sp ace' && : > 'sp ace/xy'\necho 'sp ace'/[x]*", 'sp ace/xy\n'),
    Case('a match keeps the slashes of the pattern', "mkdir -p d/e\necho d//[e]* d/e*//", 'd//e d/e//\n'),
    Case('an alias does not replace a case pattern', "alias a='echo no'\ncase a in a) echo yes;; esac", 'yes\n'),
    Case('an alias does not replace a pattern after a parenthesis', "alias a='echo no'\ncase a in (b) ;; (x|a) echo yes;; esac", 'yes\n'),
    Case('a blank at the end of an alias checks one case pattern', "alias c='case a in ' a=b\nc a) echo first;; a) echo second;; esac", 'second\n'),
    Case('an alias gives the name of a for loop', "alias f=' for ' w=' in ' in=' x '\nf w in 1; do echo \"$x\"; done", '1\n'),
    Case('a reserved word is an alias outside its position', "alias forx='for x ' for='in 2'\nforx for a; do echo \"$x\"; done", '2\na\n'),
    Case('an alias gives do after the word list', "alias forx='for x in 1; ' for='\n do' dn='\n done'\nforx for echo \"$x\"; dn", '1\n'),
    Case('an alias gives in of a case command', "alias c='case a ' case='\n in a) :'\nc case X; echo A; esac", 'A\n'),
    Case('an alias follows the operand of a close redirection', "alias e=' >&- c >/dev/null ' c=' echo '\n</dev/null e not_printed\necho end", 'end\n'),
    Case('an alias gives the delimiter of a here-document', "alias c=' cat << ' e=' \\END '\nc e\nhere-document\nEND", 'here-document\n'),
    Case('a number before a redirection is not an alias', "alias 3=:\n3>/dev/null echo out", 'out\n'),
    Case('an alias gives the end of a case item', "alias s=';;'\ncase a in\n (b) s\n (a) echo A\nesac", 'A\n'),
    Case('a here-document from an alias keeps its lines', "alias l='echo no' c='cat <<END'\nc\nl\nEND", 'l\n'),
    Case('an alias value opens a quote', "alias q='echo \"' l='echo no'\nq a; l b\"", ' a; l b\n'),
    Case('a syntax error in eval ends the shell', "eval 'echo >'\necho not reached", '', status=2, diagnostic='syntax error'),
    Case('a syntax error in a dot script ends the shell', "echo 'echo >' > bad.sh\n. ./bad.sh\necho not reached", '', status=2, diagnostic='syntax error'),
    Case('the command prefix removes the exit of eval', "command eval 'if'\necho \"s=$?\"", 's=2\n', diagnostic='syntax error'),
    Case('the command prefix removes the exit of a nested eval', "command eval \"eval 'echo >'; echo \\\"in=\\$?\\\"\"\necho \"s=$?\"", 'in=2\ns=0\n', diagnostic='syntax error'),
    Case('a trap action waits for the foreground command', "trap 'echo \"trapped $?\"' USR1; sh -c \"kill -s USR1 $$; sleep 0.3; echo child; exit 3\"; echo \"after $?\"", 'child\ntrapped 3\nafter 3\n'),
    Case('a trap action sees the status of the command substitution', "trap 'echo \"trapped $?\"' USR1; x=$(kill -s USR1 $$; exit 2); echo \"after $?\"", 'trapped 2\nafter 2\n'),
    Case('wait returns before the trap action', "trap 'test \"$?\" -gt 128 && echo above' USR1; (sleep 0.3; kill -s USR1 $$) & wait; test \"$?\" -gt 128 && echo after", 'above\nafter\n'),
    Case('return in a trap action uses the status from before the action', "trap '(exit 1); return' USR1; f() { (kill -s USR1 $$; exit 2); echo not reached; }; f; echo \"status $?\"", 'status 2\n'),
    Case('EXIT trap of each subshell environment', "{ trap 'echo a' EXIT; } & wait $!; trap 'echo b' EXIT & wait $!; x=$(trap 'echo c' EXIT); echo \"$x\"; trap 'echo d' EXIT | cat; echo x | trap 'echo e' EXIT", 'a\nb\nc\nd\ne\n'),
    Case('EXIT trap of a subshell in an EXIT trap', "trap '(trap \"echo inner\" EXIT)' EXIT", 'inner\n'),
    Case('command words expand before assignments', 'a=$(echo A 3>|f1) 3>|f1 echo "$(test -f f1 || echo no file $a)"', 'no file\n'),
    Case('home with a trailing slash before a slash', 'HOME=/foo/bar/; echo ~ ~/~; HOME=//; echo ~ ~/foo; x=~/c; echo "$x"', '/foo/bar/ /foo/bar/~\n// //foo\n//c\n'),
    Case('wait for an unknown process is silent', 'wait 99999; echo $?', '127\n'),
    Case('escaped quote in a here-document backquote', 'cat <<END\n`printf "%s\\n" \\"1\\"`\nEND', '1\n'),
    Case('background command reads the null input before its redirections', 'echo foo > in; { cat <&0 & wait; } < in; echo done', 'done\n'),
    Case('signal status of a command substitution', "x=$(sh -c 'kill -s TERM $PPID'; echo no); echo \"$?:$x\"; x=$( (sh -c 'kill -s HUP $PPID'; echo no) ); echo \"$?:$x\"", '143:\n129:\n'),
    Case('SIGINT from a child ends the shell after the wait', "sh -c 'kill -s INT $PPID'; echo survived", status=-signal.SIGINT),
    Case("assignments", 'x=one; x=two; printf "%s\\n" "$x"', "two\n"),
    Case("temporary assignments", 'unset x; x=one true; echo "${x-unset}"', "unset\n"),
    Case("special assignments", 'unset x; x=one :; echo "$x"', "one\n"),
    Case("command assignments", 'unset x; x=one command :; echo "${x-unset}"', "unset\n"),
    Case("and or", 'false && echo bad; true || echo bad; false || echo yes', "yes\n"),
    Case("if elif", 'if false; then :; elif true; then echo yes; else :; fi', "yes\n"),
    Case("for positional", 'set -- "a b" c; for x; do printf "<%s>\\n" "$x"; done', "<a b>\n<c>\n"),
    Case("for empty", 'for x in; do echo bad; done'),
    Case("while", 'x=0; while [ "$x" -lt 2 ]; do echo "$x"; x=$((x+1)); done', "0\n1\n"),
    Case("until", 'x=0; until [ "$x" -eq 2 ]; do x=$((x+1)); done; echo "$x"', "2\n"),
    Case("break", 'for x in a b; do echo "$x"; break; done', "a\n"),
    Case("continue", 'for x in a b; do continue; echo bad; done; echo yes', "yes\n"),
    Case("case", 'case abc in z*) echo bad;; a*) echo yes;; esac', "yes\n"),
    Case("case tilde subject", 'HOME=/case-home; file=x; case ~/"$file" in /case-home/x) echo yes;; esac', "yes\n"),
    Case("case tilde pattern", 'HOME=/case-home; case /case-home/x in "~"/*) echo bad;; ~/*) echo yes;; esac', "yes\n"),
    Case("case tilde quotes HOME glob", 'HOME="/case*home"; case /caseXhome in ~) echo bad;; esac; case "$HOME" in ~) echo yes;; esac', "yes\n"),
    Case("case fallthrough 2024", 'case a in a) echo one ;& b) echo two ;; esac', "one\ntwo\n"),
    Case("function arguments", 'f() { printf "%s:%s\\n" "$#" "$1"; }; f "a b"', "1:a b\n"),
    Case("function return", 'f() { return 7; }; f; echo "$?"', "7\n"),
    Case("subshell environment", 'x=outer; (x=inner); echo "$x"', "outer\n"),
    Case("group environment", 'x=outer; { x=inner; }; echo "$x"', "inner\n"),
    Case("pipeline", 'printf "hi\\n" | cat', "hi\n"),
    Case("pipeline status", 'false | true; echo "$?"', "0\n"),
    Case("pipeline builtin exit", 'true | exit 7; echo "$?"', "7\n"),
    Case("pipeline function exit", 'f() { exit 7; }; true | f; echo "$?"', "7\n"),
    Case("pipefail builtin exit", 'set -o pipefail; exit 3 | exit 7 | true; echo "$?"', "7\n"),
    Case("pipeline negation", '! true; echo "$?"', "1\n"),
    Case("pipefail 2024", 'set -o pipefail; false | true; echo "$?"', "1\n"),
    Case("pipefail rightmost", 'set -o pipefail; (exit 3) | (exit 7) | true; echo "$?"', "7\n"),
    Case("pipefail negation", 'set -o pipefail; ! false | true; echo "$?"', "0\n"),
    Case("redirections", 'printf hi > output; cat < output; printf bye >> output; cat output', "hihibye"),
    Case("here document", 'cat <<EOF\n$x\nEOF', "\n"),
    Case("here document on each low descriptor",
         'exec 4<<EOF\nfour\nEOF\ncat <&4\n' + "".join(f"cat {n}<<EOF <&{n}\nv{n}\nEOF\n" for n in range(3, 10)),
         "four\n" + "".join(f"v{n}\n" for n in range(3, 10))),
    Case("quoted here document", "cat <<'EOF'\n$x [[ a+=b ${x//a/b}\nEOF", "$x [[ a+=b ${x//a/b}\n"),
    Case("exit trap", "trap 'echo done' 0; :", "done\n"),
    Case("wait", '(exit 7) & p=$!; wait "$p"; echo "$?"', "7\n"),
    Case("background pipeline", 'printf hi | cat > output & p=$!; wait "$p"; cat output', "hi"),
    Case("empty here document", 'cat <<EOF\nEOF\necho yes', "yes\n"),
    Case("blank here document lines", 'cat <<EOF\n\nx\n\nEOF', "\nx\n\n"),
    Case('assignment last substitution status', 'x=$(exit 3) y=$(exit 7); echo "$?"', '7\n'),
    Case('read write descriptor', 'exec 3<>fields-input; read -r x <&3; printf "%s\\n" "$x"; printf extra >&3; exec 3>&-', 'a:b:c\n'),
    Case('multiple heredocs', 'cat <<ONE <<TWO\nfirst\nONE\nsecond\nTWO', 'second\n'),
    Case('heredoc continued line', 'cat <<EOF\na\\\nb\nEOF', 'ab\n'),
    Case('noclobber devnull', 'set -C; echo yes >/dev/null; echo "$?"', '0\n'),
    Case('function set positional', 'set -- outside; f() { set -- inside; echo "$1"; }; f arg; echo "$1"', 'inside\noutside\n'),
    Case('function shift positional', 'set -- outside; f() { shift; echo "$#:$1"; }; f a b; echo "$#:$1"', '1:b\n1:outside\n'),
    Case('function body if', 'f() if true; then echo yes; fi; f', 'yes\n'),
    Case('alias trailing blank', "alias a='echo '\nalias b='yes'\na b", 'yes\n'),
    Case('alias chaining', "alias a='b'\nalias b='echo yes'\na", 'yes\n'),
    Case('alias operator replacement', "alias a='echo yes | cat'\na", 'yes\n'),
    Case('alias function definition captured', "alias hi='echo old'\nf() { hi; }\nalias hi='echo new'\nf", 'old\n'),
    Case('function keyword body multiline', 'f()\nif true; then\n echo yes\nfi\nf', 'yes\n'),
    Case('function body loop', 'f() for x in a b; do echo "$x"; done; f', 'a\nb\n'),
    Case('function body case', 'f() case x in x) echo yes;; esac; f', 'yes\n'),
    Case('function body while', 'f() while false; do :; done; f; echo "$?"', '0\n'),
    Case('function parameters restore', 'set -- outer; f() { set -- inside; shift; echo "$#"; }; f arg; echo "$1"', '0\nouter\n'),
    Case('alias recursive identity', "alias echo='echo prefix'\necho yes", 'prefix yes\n'),
    Case('alias mutual recursion', "alias a=b b='a x'\na", '', status=127, diagnostic='command not found'),
    Case('alias quoted word', "alias hi='echo bad'\nprintf '%s\\n' 'hi'", 'hi\n'),
    Case('alias arguments and parameters', "alias x=bad hi='echo wrong'\nx=good\necho if hi ${x}", 'if hi good\n'),
    Case('alias redirection prefix', "alias hi='echo yes'\n3>output hi", 'yes\n'),
    Case('alias frozen subshell function', "alias hi='echo old'\nf() (hi)\nalias hi='echo new'\nf", 'old\n'),
    Case('alias eval inside frozen function', "alias hi='echo old'\nf() { eval hi; }\nalias hi='echo new'\nf", 'new\n'),
    Case('heredoc multiple quoted order', "x=expanded\ncat <<FIRST <<'LAST'\n$x\nFIRST\n$x\nLAST\necho after", '$x\nafter\n'),
    Case('heredoc strip tabs', 'cat <<-EOF\n\tfirst\n\tEOF', 'first\n'),
    Case('heredoc partial delimiter quoting', "x=value\ncat <<E'OF'\n$x\nEOF", '$x\n'),
    Case('heredoc escaped delimiter', 'x=value\ncat <<\\EOF\n$x\nEOF', '$x\n'),
    Case('heredoc quoted continuation', "cat <<'EOF'\na\\\nb\nEOF", 'a\\\nb\n'),
    Case('read write preserves data', 'printf first > output; exec 3<>output; printf X >&3; exec 3>&-; cat output', 'Xirst'),
    Case('read write default descriptor', 'printf yes > output; read -r x <>output; echo "$x"', 'yes\n'),
    Case('noclobber symlink to device', 'ln -s /dev/null output; set -C; echo yes > output; echo done', 'done\n'),
    Case('noclobber force regular file', 'echo old > output; set -C; echo new >| output; cat output', 'new\n'),
    Case('redirection creation mode', 'umask 0; : > output; set -- $(ls -l output); case $1 in -rw-rw-rw-*) echo yes;; *) echo bad;; esac', 'yes\n'),
    Case('read write creation mode', 'umask 077; exec 3<>output; exec 3>&-; set -- $(ls -l output); case $1 in -rw-------*) echo yes;; *) echo bad;; esac', 'yes\n'),
    Case('exit trap overrides subshell status', '(trap \'exit 7\' 0; exit 3); echo "$?"', '7\n'),
    Case('function removes itself', 'f() { unset -f f; echo yes; }; f; command -v f >/dev/null; echo "$?"', 'yes\n1\n'),
]

EXPANSION = [
    Case("tilde", 'printf "%s\\n" ~', "@HOME@\n"),
    Case("tilde suffix", 'printf "%s\\n" ~/file', "@HOME@/file\n"),
    Case("quoted tilde", 'printf "%s\\n" "~" \'~\'', "~\n~\n"),
    Case("tilde assignment", 'x=~; printf "%s\\n" "$x"', "@HOME@\n"),
    Case("tilde assignment colon", 'x=~/a:~/b; printf "%s\\n" "$x"', "@HOME@/a:@HOME@/b\n"),
    Case("tilde export", 'export x=~/a; printf "%s\\n" "$x"', "@HOME@/a\n"),
    Case("tilde quoted assignment", 'x="~"; echo "$x"', "~\n"),
    Case("tilde field preservation", 'HOME="/a b/*"; set -- ~; printf "%s:%s\\n" "$#" "$1"', "1:/a b/*\n"),
    Case("argument plus equal", "printf '%s\\n' a+=b", "a+=b\n"),
    Case("argument double bracket", "printf '%s\\n' a[[b", "a[[b\n"),
    Case("quoted extensions", "printf '%s\\n' '[[ ]]' 'x+=2' '${x//a/b}'", "[[ ]]\nx+=2\n${x//a/b}\n"),
    Case("arithmetic", 'x=1; printf "%s:%s\\n" "$((x+=2))" "$x"', "3:3\n"),
    Case("arithmetic precedence", 'echo "$((2+3*4))"', "14\n"),
    Case("default", 'unset x; echo "${x:-default}"', "default\n"),
    Case("default empty", 'x=; echo "${x-default}:${x:-default}"', ":default\n"),
    Case("assignment expansion", 'unset x; echo "${x:=value}:$x"', "value:value\n"),
    Case("alternate", 'x=one; echo "${x:+yes}:${missing+no}"', "yes:\n"),
    Case("parameter literal brace", 'unset x; echo "${x:-"}"}"', "}\n"),
    Case("length", 'x=abcdef; echo "${#x}"', "6\n"),
    Case("prefix suffix", 'x=abcabc; echo "${x#a*}:${x##a*}:${x%c*}:${x%%c*}"', "bcabc::abcab:ab\n"),
    Case("operand extension text", 'unset x; echo "${x:-a+=b}"', "a+=b\n"),
    Case("quoted at", 'set -- "a b" "" c; printf "<%s>\\n" "$@"', "<a b>\n<>\n<c>\n"),
    Case("quoted star", 'IFS=:; set -- a b; printf "%s\\n" "$*"', "a:b\n"),
    Case("splitting", 'x="a b"; set -- $x; echo "$#:$1:$2"', "2:a:b\n"),
    Case("command substitution", 'x=$(printf "a\\n\\n"); echo "$x"', "a\n"),
    Case("backquotes", 'echo "`printf hi`"', "hi\n"),
    Case("dollar single quotes", "printf '%s' $'a\\tb\\nc'", "a\tb\nc"),
    Case("dollar quote literals", "printf '%s' $'$x `echo bad` \\n'", "$x `echo bad` \n"),
    Case("dollar quote apostrophe", "printf '%s' $'it\\'s'", "it's"),
    Case("dollar quote joined", "printf '%s' pre$'a\\tb'post", "prea\tbpost"),
    Case("dollar quote assignment", "x=$'a\\tb'; printf '%s' \"$x\"", "a\tb"),
    Case("dollar quote octal hex", "printf '%s' $'\\101\\x42'", "AB"),
    Case("dollar quote double quoted literal", '''printf '%s' "$'a\\tb'"''', "$'a\\tb'"),
    Case("brace literal", "printf '%s\\n' {a,b} {1..3}", "{a,b}\n{1..3}\n"),
    Case("tilde not from parameter", 'x="~"; printf "%s\\n" $x', "~\n"),
    Case("tilde quoted suffix", 'printf "%s\\n" ~/"a b"', "@HOME@/a b\n"),
    Case("tilde variable suffix", 'x=tail; printf "%s\\n" ~/$x', "@HOME@/tail\n"),
    Case("tilde assignment variable suffix", 'x=tail; y=~/$x; echo "$y"', "@HOME@/tail\n"),
    Case("tilde reflects HOME changes", 'for HOME in /one /two; do echo ~; done', "/one\n/two\n"),
    Case("tilde allows suffix glob", 'touch "$HOME/a"; printf "%s\\n" ~/*', "@HOME@/a\n"),
    Case("assignment parameter special", 'x=$#; echo "$x"', "0\n"),
    Case("mixed quote expansion", "x=value; printf '%s\\n' 'literal '$x", "literal value\n"),
    Case("single quote dollar literal", "x=value; printf '%s\\n' 'a$x'\"$x\"", "a$xvalue\n"),
    Case('escaped dollar', "printf '<%s>\\n' \\$x", '<$x>\n'),
    Case('hash inside word', "printf '%s\\n' a#b '#c' # comment\nprintf done", 'a#b\n#c\ndone'),
    Case('escaped newline in double quotes', 'printf "%s\\n" "a\\\nb"', 'ab\n'),
    Case('IFS literal not split', 'IFS=:; set -- a:b; echo "$#:$1"', '1:a:b\n'),
    Case('parameter wildcard variable', 'x=abc; p="a*"; echo "${x#$p}"', 'bc\n'),
    Case('parameter quote variable pattern', 'x="a*bc"; p="a*"; echo "${x#"$p"}"', 'bc\n'),
    Case('substitution parentheses in case', 'echo "$(case x in x) echo yes;; esac)"', 'yes\n'),
    Case('range uses code points', 'case B in [a-z]) echo no;; *) echo yes;; esac; : > Bx; : > by; echo [a-b][x-y]', 'yes\nby\n', locale="en_US.UTF-8"),
    Case('unicode character length', 'x=é; echo "${#x}"', '1\n', locale=UTF8_LOCALE),
    Case('unicode pattern question', 'case é in ?) echo yes;; *) echo bad;; esac', 'yes\n', locale=UTF8_LOCALE),
    Case('unicode prefix removal', 'x=éabc; echo "${x#?}"', 'abc\n', locale=UTF8_LOCALE),
    Case('unicode suffix removal', 'x=aé😀; printf "%s\\n" "${x%?}" "${x%??}"', 'aé\na\n', locale=UTF8_LOCALE),
    Case('unicode shortest and longest prefix', 'x=éa😀a; printf "%s\\n" "${x#*a}" "${x##*a}"', '😀a\n\n', locale=UTF8_LOCALE),
    Case('unicode shortest and longest suffix', 'x=aéa😀; printf "%s\\n" "${x%a*}" "${x%%a*}"', 'aé\n\n', locale=UTF8_LOCALE),
    Case('unicode unmatched suffix', 'x=é😀; printf "%s\\n" "${x%*z}"', 'é😀\n', locale=UTF8_LOCALE),
    Case('IFS mixed literal and expansion', 'IFS=:; x=a:b; set -- p:q:$x:r; printf "<%s>\\n" "$@"', '<p:q:a>\n<b:r>\n'),
    Case('IFS mixed literal and command substitution', 'IFS=:; set -- p:q:$(printf a:b):r; printf "<%s>\\n" "$@"', '<p:q:a>\n<b:r>\n'),
    Case('IFS mixed literal and braced expansion', 'IFS=:; x=a:b; set -- p:q:${x}:r; printf "<%s>\\n" "$@"', '<p:q:a>\n<b:r>\n'),
    Case('unicode IFS delimiter', "IFS='ç'; x='çx'; set -- $x; printf '<%s>\\n' \"$@\"", '<>\n<x>\n', locale=UTF8_LOCALE),
    Case('unicode IFS byte is not a delimiter', "IFS='ç'; x='ãy'; set -- $x; printf '<%s>\\n' \"$@\"", '<ãy>\n', locale=UTF8_LOCALE),
    Case('unicode IFS mixed adjacent delimiters', "IFS='ç:'; x='aç::b'; set -- $x; printf '<%s>\\n' \"$@\"", '<a>\n<>\n<>\n<b>\n', locale=UTF8_LOCALE),
    Case('quoted star joins with unicode IFS', "IFS='ç'; set -- a b; printf '<%s>\\n' \"$*\"", '<açb>\n', locale=UTF8_LOCALE),
    Case('unquoted star splits on unicode IFS', "IFS='ç'; set -- ã b; printf '<%s>\\n' $*", '<ã>\n<b>\n', locale=UTF8_LOCALE),
    Case('IFS literal glob', 'touch aXb; IFS="*"; set -- a*b; echo "$1"', 'aXb\n'),
    Case('parameter expansion literal dollar', 'other=wrong; x=\'$other\'; printf \'%s\\n\' "${x}" ${x}', '$other\n$other\n'),
    Case('parameter expansion literal quotes', 'x=\'"a b"\'; printf \'<%s>\\n\' "${x}"', '<"a b">\n'),
    Case('parameter single quoted pattern', 'x=\'a*bc\'; p=wrong; echo "${x#\'a*\'}"', 'bc\n'),
    Case('case substitution optional parentheses', 'echo "$(case x in (x) echo yes;; esac)"', 'yes\n'),
    Case('case substitution nested case', 'echo "$(case x in x) case y in y) echo yes;; esac;; esac)"', 'yes\n'),
    Case('case substitution case argument', 'echo "$(printf case)"', 'case\n'),
    Case('substitution field metadata preserved', 'set -- $(printf "a b"); echo "$#:$1:$2"', '2:a:b\n'),
    Case('IFS literal pipeline', 'IFS=:; printf "%s\\n" a:b | cat', 'a:b\n'),
    Case('IFS literal redirection', 'IFS=:; printf "%s\\n" a:b > output; cat output', 'a:b\n'),
    Case('IFS mixed pipeline', 'IFS=:; x=a:b; printf "<%s>\\n" p:q:$x:r | cat', '<p:q:a>\n<b:r>\n'),
    Case('IFS arithmetic field splitting', 'IFS=3; set -- a$((3))b; echo "$#:$1:$2"', '2:a:b\n'),
    Case('IFS arithmetic with literal separators', 'IFS=3; set -- p3q$((3))z3a; printf "<%s>\\n" "$@"', '<p3q>\n<z3a>\n'),
    Case('IFS arithmetic assignment', 'IFS=3; x=$((3)); y=$((-3)); printf "<%s>\\n" "$x" "$y"', '<3>\n<-3>\n'),
    Case('parameter substitution pattern', 'x=abc; echo "${x#$(printf a)}"', 'bc\n'),
    Case('C space characters around an arithmetic value', "x=$(printf '\\r5\\v'); echo $((x + 1))", '6\n'),
    Case('C space characters around a test integer', '[ "$(printf "5\\r")" -eq 5 ]; echo "$?"', '0\n'),
    Case('code point above U+10FFFF', "printf 'a%s\\U00110000b\\n' $'\\U00110000'", 'ab\n'),
    Case('quoted default operand', 'unset x; printf "<%s>\\n" "${x:-"a b"}" ${x:-"a b"}', '<a b>\n<a b>\n'),
]

ERRORS = [Case(name, code + '; echo survived', status=None) for name, code in [
    ("nounset", 'set -u; echo "$missing"'),
    ("carriage return in arithmetic", 'eval "$(printf "echo \\$((1 +\\r2))")"'),
    ("nounset braced", 'set -u; echo "${missing}"'),
    ("nounset one letter braced", 'set -u; echo "${x}"'),
    ("nounset length", 'set -u; echo "${#missing}"'),
    ("nounset positional", 'set -u; echo "$1"'),
    ("nounset redirected", 'set -u; echo "$missing" > output'),
    ("readonly redirected", 'readonly x=one; x=two > output'),
    ("required expansion", 'unset x; echo "${x?required}"'),
    ("readonly assignment", 'readonly x=one; x=two'),
    ("readonly temporary assignment", 'readonly x=one; x=two echo bad'),
    ("readonly parameter assignment", 'readonly x; echo "${x:=value}"'),
    ("readonly arithmetic assignment", 'readonly x=1; echo "$((x=2))"'),
    ("special option", 'set -o no_such_option'),
    ("special export", 'export 1bad=value'),
    ("special readonly", 'readonly 1bad=value'),
    ("special unset", 'unset -Q x'),
    ("special break error", 'for x in a; do break bad; done'),
    ("special return error", 'f() { return bad; }; f'),
    ("missing dot", '. ./does-not-exist'),
    ("special redirection", 'export x=one > missing-directory/file'),
    ("colon redirection", ': > missing-directory/file'),
    ("eval syntax", "eval 'if'"),
    ("failed exec", 'exec ./does-not-exist'),
]] + [
    Case("command suppresses special error", 'command set -o no_such_option; echo survived', "survived\n", diagnostic="option"),
    Case("command export error", 'command export 1bad=value; echo survived', "survived\n", diagnostic="identifier"),
    Case("command dot error", 'command . ./does-not-exist; echo survived', "survived\n", diagnostic="file"),
    Case("a pipeline stage without words", 'e=; $e | cat; echo $?; echo a | $e; echo $?; echo a | $(exit 5); echo $?; '
         'x=1 $e | cat; echo $?; ! $e | $e; echo $?', "0\n0\n5\n0\n1\n"),
    Case("a pipeline stage with only a redirection", 'e=; printf hi | > f; echo $?; $e > g | cat; cat f g; echo $?',
         "0\n0\n"),
    Case("a background command without words", 'e=; $e & wait $!; echo $?; $(exit 4) & wait $!; echo $?', "0\n4\n"),
    Case("dot on a directory continues", '. ./bin; echo "s=$?"', "s=1\n", diagnostic="is a directory"),
    Case("dot on a directory in a function and a condition",
         'f() { . "$PWD/bin/"; echo "f=$?"; }; f; if . ./bin; then echo yes; else echo "no=$?"; fi; '
         '. ./local-fixture',
         "f=1\nno=1\nfrom-local\n", diagnostic="is a directory"),
    Case("dot on a directory gives the exit status", '. ./bin', status=1, diagnostic="is a directory"),
    Case("dot on a directory with errexit", 'set -e; . ./bin; echo bad', status=1,
         diagnostic="is a directory"),
    Case("dot does not read a directory from PATH", 'PATH="$PWD:/usr/bin:/bin"; . bin; echo bad',
         status=None),
    Case("command break error", 'command break bad; echo "s=$?"', "s=1\n", diagnostic="numeric argument"),
    Case("command continue error", 'command continue 0; echo "s=$?"', "s=2\n", diagnostic="out of range"),
    Case("command break error keeps the loop",
         'for i in 1 2; do command break 0; echo "in=$?"; done; echo "s=$?"', "in=2\nin=2\ns=0\n",
         diagnostic="out of range"),
    Case("command continue error keeps the loop",
         'for i in 1 2; do command continue bad; echo "in=$?"; done; echo "s=$?"',
         "in=1\nin=1\ns=0\n", diagnostic="numeric argument"),
    Case("command break error in eval", 'eval "command break bad"; echo "s=$?"', "s=1\n",
         diagnostic="numeric argument"),
    Case("command -p break error", 'command -p break bad; echo "s=$?"', "s=1\n",
         diagnostic="numeric argument"),
    Case("command break leaves a loop", 'for i in 1 2; do command break; echo bad; done; echo "s=$?"',
         "s=0\n"),
    Case("eval ordinary nonzero", "eval 'false'; echo survived", "survived\n"),
    Case("nounset empty at", 'set -u; set --; printf "%s\\n" "$@"', "\n"),
    Case("nounset default allowed", 'set -u; echo "${missing-default}"', "default\n"),
    Case("nounset braced special", 'set -u; echo "${#}:${?}"; case ${-} in *u*) echo yes;; esac', "0:0\nyes\n"),
    Case("ordinary error continues", 'false; echo survived', "survived\n"),
    Case("ordinary redirection continues", 'echo bad > missing-directory/file; echo survived', "survived\n", diagnostic="file"),
    Case("fatal subshell isolated", '(set -u; echo "$missing"; echo bad); echo outer', "outer\n", diagnostic="parameter"),
    Case("conditional does not suppress nounset", 'if echo "$missing"; then :; fi; echo survived', "\nsurvived\n"),
    Case("fatal under conditional", 'set -u; if echo "$missing"; then :; fi; echo survived', status=None),
    Case("fatal under or", 'set -u; echo "$missing" || echo survived', status=None),
    Case("errexit", 'set -e; false; echo survived', status=1),
    Case("errexit conditional", 'set -e; if false; then :; fi; echo survived', "survived\n"),
    Case("errexit or", 'set -e; false || echo survived', "survived\n"),
    Case("errexit substitution", 'set -e; x=$(false; echo bad); echo survived', status=1),
    Case('errexit function condition', 'set -e; f() { false; echo survived; }; if f; then echo yes; fi', 'survived\nyes\n'),
    Case('errexit negation exception', 'set -e; ! true; echo yes', 'yes\n'),
    Case('errexit function and or', 'set -e; f() { false; echo survived; }; f || echo bad; echo yes', 'survived\nyes\n'),
    Case('errexit while condition function', 'set -e; f() { false; echo survived; return 1; }; while f; do :; done; echo yes', 'survived\nyes\n'),
    Case('errexit function negation', 'set -e; f() { false; echo survived; }; ! f; echo yes', 'survived\nyes\n'),
    Case('errexit ordinary function', 'set -e; f() { false; echo bad; }; f; echo bad', '', status=1),
]

RESTRICTIONS = [Case(name, code, status=None, diagnostic="POSIX") for name, code in [
    ("double bracket", '[[ 1 == 1 ]]'),
    ("function keyword", 'function f { :; }; f'),
    ("array literal", 'a=(one two)'),
    ("array element", 'a[0]=one'),
    ("array reference", 'a=one; echo "${a[0]}"'),
    ("array length", 'a=one; echo "${#a[0]}"'),
    ("append assignment", 'x=one; x+=two'),
    ("c style loop", 'for ((i=0;i<1;i++)); do :; done'),
    ("arithmetic command", '((1))'),
    ("select", 'select x in a b; do break; done'),
    ("substring", 'x=abc; echo "${x:1:2}"'),
    ("replacement", 'x=abc; echo "${x/a/z}"'),
    ("replace all", 'x=abc; echo "${x//a/z}"'),
    ("indirect", 'x=y; y=one; echo "${!x}"'),
    ("uppercase", 'x=abc; echo "${x^^}"'),
    ("lowercase", 'x=ABC; echo "${x,,}"'),
    ("here string", 'cat <<< hi'),
    ("process substitution", 'cat <(echo hi)'),
    ("pipe stderr", 'echo hi |& cat'),
    ("auto background", 'true &^'),
    ("case retest", 'case a in a) : ;;& a) : ;; esac'),
    ("source", 'source ./fixture'),
    ("local option", 'f() { local -r x=one; }; f'),
    ("declare", 'declare x=one'),
    ("typeset", 'typeset x=one'),
    ("builtin", 'builtin echo hi'),
    ("pushd", 'pushd .'),
    ("cjshopt", 'cjshopt'),
    ("globstar option", 'shopt -s globstar'),
    ("severity option", 'set -o errexit_severity warning'),
    ("severity long option", 'set --errexit-severity=warning'),
    ("read option", 'read -n 1 x < input'),
    ("test operator", '[ a == a ]'),
    ("array parameter redirected", 'echo "${x[0]}" > output'),
    ("parameter extension redirected", 'x=abc; echo "${x:1}" > output'),
    ("quoted double bracket command", "'[[' 1 == 1 ']]'"),
]]

BUILTINS = [
    Case("echo escapes in a pipeline", "echo 'a\\tb' -n '\\101' | cat; echo -n 'x\\ty' | cat; echo; echo -e 1 | cat",
         "a\tb -n A\nx\ty\n-e 1\n"),
    Case("echo ends its output in a pipeline", "echo 'a\\cb' c | cat; echo", "a\n"),
    Case("dot PATH", 'PATH="$PWD/bin:/usr/bin:/bin"; . fixture', "from-path\n"),
    Case("dot current directory excluded", 'PATH=/usr/bin:/bin; . local-fixture; echo bad', status=None),
    Case("dot explicit relative", '. ./local-fixture', "from-local\n"),
    Case("dot empty PATH component", 'PATH=:/usr/bin:/bin; . local-fixture', "from-local\n"),
    Case("dot return", '. ./return-fixture; echo "$?"', "7\n"),
    Case("type", 'type printf >/dev/null; echo "$?"', "0\n"),
    Case("command v", 'command -v printf', "printf\n"),
    Case("special builtin precedence",
         'eval() { echo function; }; command -V eval; eval "echo direct"; '
         'eval "echo redirected" </dev/null; eval "echo pipeline" | cat',
         "eval is a special shell builtin\ndirect\nredirected\npipeline\n"),
    Case("function before regular builtin", 'true() { echo function; }; true', "function\n"),
    Case("option restoration", 'set -fu; saved=$(set +o); set +fu; eval "$saved"; case $- in *f*u*|*u*f*) echo restored;; esac', "restored\n"),
    Case("hashall option", 'set -h; case $- in *h*) echo yes;; esac', "yes\n"),
    Case("notify option", 'set -b; case $- in *b*) echo yes;; esac', "yes\n"),
    Case("ignoreeof option", 'set -o ignoreeof; set +o ignoreeof'),
    Case("nolog option", 'set -o nolog; set +o nolog'),
    Case("read raw", 'read -r x < input; printf "%s\\n" "$x"', "a\\b c\n"),
    Case("test equality", '[ a = a ]; echo "$?"', "0\n"),
    Case("read fields", 'read -r x y < input; printf "%s:%s\\n" "$x" "$y"', "a\\b:c\n"),
    Case("export unset value", 'unset x; export x; echo "${x-unset}"', "unset\n"),
    Case("readonly", 'readonly x=one; echo "$x"', "one\n"),
    Case("unset", 'x=one; unset x; echo "${x-unset}"', "unset\n"),
    Case("ampersand before an output redirection",
         'echo old > output; echo hi &> output; wait; cat output; echo end', "hi\nend\n"),
    Case("ampersand before an append redirection",
         'echo old > output; echo hi &>> output; wait; cat output', "hi\nold\n"),
    Case("ampersand before a redirection gives the status of the redirection",
         'false &> output; echo "$?"; wait "$!"; echo "$?"', "0\n1\n"),
    Case("ampersand before a redirection in a skipped branch",
         'if false; then echo a &> output; fi; echo reached', "reached\n"),
    Case("ampersand before a redirection in a multiline command",
         'if true; then\n  echo a &> output\n  wait\nfi\ncat output; echo end', "a\nend\n"),
    Case("ampersand before a redirection of a different command",
         'echo a &> output echo b; wait; cat output', "a\nb\n"),
    Case("ampersand before a duplicated descriptor", 'echo a &>&2; wait', "a\n"),
    Case("ampersand before a redirection in a substitution",
         'x=$(echo a &> output; wait); y=`echo b &> output; wait`; echo "$x$y"', "ab\n"),
    Case("local value", "v='a b'; x=outer; f() { local x=$v y=2; echo \"$x:$y\"; }; f; "
         'echo "$x:${y-unset}"', "a b:2\nouter:unset\n"),
    Case("local name is unset", 'x=outer; f() { local x; echo "${x-unset}"; x=in; echo "$x"; }; f; echo "$x"',
         "unset\nin\nouter\n"),
    Case("local is visible in a called function", 'g() { echo "$x"; x=g; }; x=outer; '
         'f() { local x=f; g; echo "$x"; }; f; echo "$x"', "f\ng\nouter\n"),
    Case("local keeps a getopts index", 'f() { local OPTIND=1 o; while getopts ab: o; do echo "$o"; done; '
         'shift $((OPTIND - 1)); echo "$*"; }; f -a -b c d; f -a x', "a\nb\nd\na\nx\n"),
    Case("local keeps the export attribute", "export x=1; f() { local x=2; sh -c 'echo $x'; }; f; "
         "sh -c 'echo $x'", "2\n1\n"),
    Case("local outside a function", 'local x=1; echo "$?:${x-unset}"', "1:unset\n",
         diagnostic="not available outside of functions"),
    Case("local outside a function with errexit", 'set -e; local x=1; echo bad', status=1,
         diagnostic="not available outside of functions"),
    Case("local accepts only names", 'f() { local x+=1 a[0]=2 y=3; echo "$?:${x-unset}:$y"; }; f',
         "1:unset:3\n", diagnostic="invalid variable name"),
    Case("local option in a skipped branch", 'f() { if false; then local -r x; fi; local x=1; echo "$x"; }; f',
         "1\n"),
    Case("local is a builtin", 'type local >/dev/null && command -v local', "local\n"),
    Case("readonly local ends with its function",
         'f() { local r=1; readonly r; echo "$r"; }; f; f; r=2; echo "$r"', "1\n1\n2\n"),
    Case("readonly assigns a local variable",
         'r=0; f() { local r; readonly r=1; echo "$r"; (r=3; echo bad); }; f; echo "$r"', "1\n0\n",
         diagnostic="readonly"),
    Case("readonly marks the local variable of a caller",
         'g() { readonly r=7; }; f() { local r=1; g; echo "$r"; (r=2; echo bad); }; f; r=3; echo "$r"',
         "7\n3\n", diagnostic="readonly"),
    Case("shift", 'set -- a b c; shift 2; echo "$#:$1"', "1:c\n"),
    Case("tilde home root avoids double slash", 'HOME=/; printf "%s:%s\\n" ~ ~/sub', "/:/sub\n"),
    Case("tilde home empty expands empty", 'HOME=""; printf "<%s>\\n" ~', "<>\n"),
    Case("allexport exports new assignments", 'set -a; ALLEXP_PROBE=val; sh -c \'printf "%s\\n" "${ALLEXP_PROBE-unset}"\'', "val\n"),
    Case("for empty list runs zero times", 'out=none; for x in; do out=bad; done; printf "%s\\n" "$out"', "none\n"),
    Case("select usable as function in posix", 'select() { printf "fn:%s\\n" "$1"; }; select ok', "fn:ok\n"),
    Case("path reassignment resets hash", 'mkdir -p p1 p2; printf "#!/bin/sh\\necho first\\n" >p1/myprobe; printf "#!/bin/sh\\necho second\\n" >p2/myprobe; chmod +x p1/myprobe p2/myprobe; PATH="$PWD/p1:$PATH"; myprobe; PATH="$PWD/p2:$PATH"; myprobe', "first\nsecond\n"),
    Case("posix same line alias deferred", 'alias greet="echo hi"; greet\ngreet', "hi\n", diagnostic="not found"),
    Case("exit inside exit trap overrides status", 'trap "echo bye; exit 7" EXIT; exit 3', "bye\n", status=7),
    Case("subshell trap query prints inherited", 'trap "echo outer" INT; (trap)', "trap -- 'echo outer' INT\n"),
    Case("getopts", 'set -- -a value; getopts a: x; echo "$x:$OPTARG:$OPTIND"', "a:value:3\n"),
    Case("getopts end", 'set -- -a value; getopts a: x; getopts a: x; echo "$?:$x:$OPTIND:${OPTARG-unset}"', "1:?:3:unset\n"),
    Case("getopts separator", 'getopts a x -- tail; echo "$?:$x:$OPTIND"', "1:?:2\n"),
    Case("getopts operand", 'getopts a x tail; echo "$?:$x:$OPTIND"', "1:?:1\n"),
    Case("unexported variable", "unset x; x=value; sh -c 'echo ${x-unset}'", "unset\n"),
    Case("export preserves attribute", "unset x; export x; x=value; sh -c 'echo $x'", "value\n"),
    Case("export output quoting", "x=\"a'b c\"; export x; saved=$(export -p | sed -n '/^export x=/p'); unset x; eval \"$saved\"; echo \"$x\"", "a'b c\n"),
    Case("export output unset", "unset x; export x; export -p | sed -n '/^export x$/p'", "export x\n"),
    Case("readonly output quoting", "readonly x=\"a'b c\"; readonly -p", "readonly x='a'\\''b c'\n"),
    Case("unset removes export attribute", "export x=one; unset x; x=two; sh -c 'echo ${x-unset}'", "unset\n"),
    Case("set includes local variables", "x='a b'; set | sed -n '/^x=/p'", "x='a b'\n"),
    Case("set severity text operand", 'set errexit_severity; echo "$1"', "errexit_severity\n"),
    Case("hashall disabled", 'set +h; case $- in *h*) echo bad;; *) echo yes;; esac', "yes\n"),
    Case("native flags absent", 'case $- in *B*) echo bad;; *) echo yes;; esac', "yes\n"),
    Case('unset function', 'f() { :; }; unset -f f; command -v f >/dev/null; echo "$?"', '1\n'),
    Case('read final variable retains delimiters', 'IFS=: read -r a b < fields-input; printf "%s|%s\\n" "$a" "$b"', 'a|b:c\n'),
    Case('read final variable retains spaces', 'read -r a b < spaces; printf "%s|%s\\n" "$a" "$b"', 'a|b  c\n'),
    Case('read escaped separator', 'read a b < escaped; printf "%s|%s\\n" "$a" "$b"', 'a b|c\n'),
    Case('read continued line', 'read a < continued; printf "%s\\n" "$a"', 'abcd\n'),
    Case('read one variable delimiter', 'IFS=: read -r a < fields-input; printf "%s\\n" "$a"', 'a:b:c\n'),
    Case('trap reinput quoting', 'trap "printf \'%s\\\\n\' done" USR1; saved=$(trap); trap - USR1; eval "$saved"; kill -s USR1 $$; echo after', 'done\nafter\n'),
    Case('trap explicit end of options', "trap -- 'echo done' 0; :", 'done\n'),
    Case('trap selected condition output', "trap 'echo done' TERM; trap -p TERM > saved; test -s saved; echo yes", 'yes\n'),
    Case('trap numeric reset', "trap 'echo bad' TERM; trap 15; echo yes", 'yes\n'),
    Case('trap signal exit status', "trap 'exit 7' 0; exit 3", '', status=7),
    Case('read EOF assigns partial line', 'printf partial > output; x=old; read -r x < output; echo "$?:$x"', '1:partial\n'),
    Case('read escaped delimiter',
         r"""printf '%s' 'a\:b:c:' | { read -d : a && read -d : b && echo "$a|$b"; }""", 'a:b|c\n'),
    Case('read NUL delimiter',
         r"""printf 'a\nb\000tail\n' | { IFS= read -rd '' a && read -r b && printf '<%s><%s>\n' "$a" "$b"; }""",
         '<a\nb><tail>\n'),
    Case('read EOF clears variables', 'x=old; read -r x </dev/null; echo "$?:$x"', '1:\n'),
    Case('read empty fields', 'printf ":a::b:\\n" > output; IFS=: read -r a b c < output; printf "<%s>|<%s>|<%s>\\n" "$a" "$b" "$c"', '<>|<a>|<:b:>\n'),
    Case('trap default state restore', 'trap -p TERM > saved; trap "echo bad" TERM; . ./saved; trap -p TERM', 'trap -- - TERM\n'),
    Case('trap ordinary failure preserves exit', 'trap false 0; exit 3', '', status=3),
    Case('trap bare exit preserves status', 'trap exit 0; exit 3', '', status=3),
]


# Regression cases from the POSIX.1-2024 audit. Each runs through all entry paths.


class Runner:
    def __init__(self, binary, directory):
        self.binary = str(Path(binary).resolve())
        self.root = Path(directory)
        self.sh = self.root / "sh"
        self.sh.symlink_to(self.binary)
        self.total = self.failed = self.skipped = 0

    def check(self, name, entry, case, route="command", flags=(), stdin="", config=False):
        self.total += 1
        if case.locale is None:
            self.skipped += 1
            return
        work = self.root / str(self.total)
        work.mkdir()
        home = work / "home"
        home.mkdir()
        (work / "bin").mkdir()
        (work / "bin" / "fixture").write_text('echo from-path\n')
        (work / "local-fixture").write_text('echo from-local\n')
        (work / "return-fixture").write_text('return 7\n')
        (work / "input").write_text('a\\b c\n')
        (work / "fields-input").write_text("a:b:c\n")
        (work / "spaces").write_text("a b  c\n")
        (work / "escaped").write_text("a\\ b c\n")
        (work / "continued").write_text("ab\\\ncd\n")
        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": str(home),
               "LC_ALL": case.locale, "TERM": "dumb", "XDG_CACHE_HOME": str(work / "cache"),
               "XDG_CONFIG_HOME": str(work / "config")}
        argv = [self.binary, "--posix"] if entry == "flag" else [str(self.sh)]
        argv += ["--no-sh-warning"]
        if not config:
            argv += ["--no-config"]
        argv += list(flags)
        if route == "command":
            argv += ["-c", case.script]
        elif route == "file":
            script = work / "script"
            script.write_text(case.script + "\n")
            argv += [str(script)]
        elif route == "stdin":
            stdin = case.script + "\n"
        elif route == "eval":
            argv += ["-c", "eval " + shlex.quote(case.script)]
        elif route == "dot":
            (work / "script").write_text(case.script + "\n")
            argv += ["-c", ". ./script"]
        elif route == "argv":
            pass
        else:
            raise ValueError(route)
        expected = case.stdout.replace("@HOME@", str(home))
        try:
            # Each case supplies a fixture script to the selected test binary.
            # nosemgrep: dangerous-subprocess-use-tainted-env-args
            process = subprocess.Popen(argv, cwd=work, env=env, stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       text=True, errors="backslashreplace", start_new_session=True)
            try:
                out, err = process.communicate(stdin, timeout=8)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate()
                raise
            status_ok = (process.returncode != 0 and bool(err)) if case.status is None else process.returncode == case.status
            diagnostic_ok = case.diagnostic in err if case.diagnostic else (bool(err) if case.status is None else not err)
            if out != expected or not status_ok or not diagnostic_ok:
                raise AssertionError(f"status={process.returncode}, stdout={out!r}, stderr={err!r}; expected status={case.status}, stdout={expected!r}, diagnostic={case.diagnostic!r}")
        except (AssertionError, subprocess.TimeoutExpired) as error:
            self.failed += 1
            print(f"FAIL {entry}/{route}/{name}: {error}", flush=True)

    def check_pipeline_cost(self):
        """An echo stage needs no process in the POSIX or the cjsh dialect. Compare the CPU time."""
        self.total += 1
        script = "i=0; while [ $i -lt 60 ]; do echo x | cat >/dev/null; i=$((i+1)); done"
        env = {"PATH": "/usr/bin:/bin", "HOME": str(self.root), "LC_ALL": "C", "TERM": "dumb"}

        def cpu(flags):
            before = resource.getrusage(resource.RUSAGE_CHILDREN)
            subprocess.run([self.binary, "--no-config", "--no-sh-warning", *flags, "-c", script],
                           env=env, stdin=subprocess.DEVNULL, check=True, timeout=60)
            after = resource.getrusage(resource.RUSAGE_CHILDREN)
            return after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime

        posix = native = float("inf")
        for _ in range(12):
            posix = min(posix, cpu(["--posix"]))
            native = min(native, cpu([]))
            if posix < native * 1.25:
                return
        self.failed += 1
        print(f"FAIL pipeline cost: POSIX mode takes {posix / native:.2f} times the CPU time", flush=True)


def invocation(runner):
    cases = [
        ("errexit", ("-e", "-c", "false; echo bad"), "", Case("", "", status=1)),
        ("nounset", ("-u", "-c", 'echo "$missing"; echo bad'), "", Case("", "", status=None)),
        ("noglob", ("-f", "-c", "echo *"), "", Case("", "", "*\n")),
        ("allexport", ("-a", "-c", "x=value; sh -c 'echo $x'"), "", Case("", "", "value\n")),
        ("noclobber", ("-C", "-c", 'echo yes > output; echo bad > output; cat output'), "", Case("", "", "yes\n", diagnostic="output")),
        ("noexec", ("-n", "-c", "echo bad"), "", Case("", "")),
        ("syntax only combined redirection", ("-n", "-c", "if false; then echo a &> output; fi"), "",
         Case("", "", status=2, diagnostic="'&>' is not available in POSIX mode")),
        ("syntax only combined append", ("-n", "-c", "echo a &>> output"), "",
         Case("", "", status=2, diagnostic="'&>>' is not available in POSIX mode")),
        ("syntax only local", ("-n", "-c", "f() { local x y=1; local; }"), "", Case("", "")),
        ("long noexec after short disable", ("+n", "--no-exec", "-c", "echo bad"), "", Case("", "")),
        ("short disable after long noexec", ("--no-exec", "+n", "-c", "echo yes"), "", Case("", "", "yes\n")),
        ("long noexec after named disable", ("+o", "noexec", "--no-exec", "-c", "echo bad"), "", Case("", "")),
        ("named disable after long noexec", ("--no-exec", "+o", "noexec", "-c", "echo yes"), "", Case("", "", "yes\n")),
        ("verbose", ("-v", "-c", "echo body"), "", Case("", "", "body\n", diagnostic="echo body")),
        ("xtrace", ("-x", "-c", "echo body"), "", Case("", "", "body\n", diagnostic="echo body")),
        ("named option", ("-o", "errexit", "-c", "false; echo bad"), "", Case("", "", status=1)),
        ("plus options", ("-e", "+e", "-c", "false; echo yes"), "", Case("", "", "yes\n")),
        ("bundle", ("-ef", "-c", "echo *"), "", Case("", "", "*\n")),
        ("command inside bundle", ("-ceu", "false; echo bad"), "", Case("", "", status=1)),
        ("command identity", ("-c", 'echo "$0:$1:$#"', "name", "arg"), "", Case("", "", "name:arg:1\n")),
        ("command identity starts with flag", ("-c", 'echo "$0:$1:$#"', "-x", "arg"), "", Case("", "", "-x:arg:1\n")),
        ("long command identity", ("--command", 'echo "$0:$1:$#"', "-x", "arg"), "", Case("", "", "-x:arg:1\n")),
        ("stdin arguments", ("-s", "--", "arg"), 'echo "$1:$#"\n', Case("", "", "arg:1\n")),
        ("stdin read shares input", ("-s",), 'read -r x\ndata line\necho "$x"\n', Case("", "", "data line\n")),
        ("stdin errexit", ("-es",), 'false\necho bad\n', Case("", "", status=1)),
        ("stdin conditional errexit", ("-es",), 'false && echo bad\necho yes\n', Case("", "", "yes\n")),
        ("stdin blank preserves status", ("-s",), 'false\n\n# comment\n', Case("", "", status=1)),
        ("stdin continuation", ("-s",), 'printf "%s\\n" \\\nhello\n', Case("", "", "hello\n")),
        ("stdin flag-looking argument", ("-s", "--", "-e"), 'echo "$1:$#"\n', Case("", "", "-e:1\n")),
        ("unknown option", ("-Q",), "", Case("", "", status=None)),
        ("missing command", ("-c",), "", Case("", "", status=None)),
        ("empty command", ("-c", ""), "", Case("", "")),
        ("named noexec", ("-o", "noexec", "-c", "echo bad"), "", Case("", "")),
        ("noexec avoids expansion", ("-un", "-c", 'echo "$missing"'), "", Case("", "")),
        ("interactive special error", ("-i", "-c", "set -o no_such_option; echo survived"), "", Case("", "", "survived\n", diagnostic="option")),
    ]
    for entry in ("flag", "sh"):
        for name, flags, stdin, case in cases:
            runner.check(name, entry, case, "argv", flags, stdin)
        for case in RESTRICTIONS:
            if case.name in {"double bracket", "function keyword", "array literal", "c style loop", "arithmetic command", "select", "array reference", "substring", "replacement", "local option"}:
                runner.check("syntax only " + case.name, entry, case, "argv", ("-n", "-c", case.script))
    runner.check_pipeline_cost()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary")
    parser.add_argument("category", choices=("core", "expansion", "errors", "restrictions", "builtins", "invocation", "all"), default="all", nargs="?")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="cjsh-posix-") as directory:
        runner = Runner(args.binary, directory)
        categories = {"core": CORE, "expansion": EXPANSION, "errors": ERRORS,
                      "restrictions": RESTRICTIONS, "builtins": BUILTINS}
        for category, cases in categories.items():
            if args.category not in (category, "all"):
                continue
            for entry in ("flag", "sh"):
                for route in ("command", "file", "stdin", "eval", "dot"):
                    for case in cases:
                        runner.check(case.name, entry, case, route)
        if args.category in ("invocation", "all"):
            invocation(runner)
        print(f"Total tests: {runner.total}\nPassed: {runner.total-runner.failed-runner.skipped}\nFailed: {runner.failed}\nSkipped: {runner.skipped}")
        if runner.failed:
            print(f"{runner.failed}/{runner.total} POSIX tests failed")
        else:
            print(f"All {runner.total} POSIX tests passed")
        return bool(runner.failed)


if __name__ == "__main__":
    raise SystemExit(main())
