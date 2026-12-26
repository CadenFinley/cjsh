#!/usr/bin/env python3

# test_bash_mode.py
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

"""Differential checks against an explicit Bash 5.3 oracle."""

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shlex
import signal
import subprocess
import tempfile


@dataclass
class Case:
    name: str
    script: str
    diagnostic: str = ""


CASES = [
    Case("pipeline array", 'false | true; printf "<%s>\\n" "${PIPESTATUS[@]}"'),
    Case("pipeline index", 'false | true; printf "%s:%s\\n" "${PIPESTATUS[0]}" "${PIPESTATUS[1]}"'),
    Case("array fields", 'a=("two words" "" "*"); printf "<%s>\\n" "${a[@]}"'),
    Case("array literals", "a[0]='a$b'; a[1]='[1]=literal'; printf '<%s>\n' \"${a[@]}\""),
    Case("array concatenation", 'a=(one two); b=(three four); printf "<%s>\\n" "pre${a[@]}mid${b[@]}post"'),
    Case("empty array", 'a=(); set -- "${a[@]}"; printf "%s\\n" "$#"'),
    Case("sparse array keys", 'a[3]=three; a[8]=eight; printf "<%s>\\n" "${!a[@]}"'),
    Case("errexit substitution", 'set -e; value=$(false; printf survived); printf "%s\\n" "$value"'),
    Case("inherit errexit", 'shopt -s inherit_errexit; set -e; value=$(false; echo bad); echo bad'),
    Case("substitution isolates option", 'set -e; value=$(true); false; echo bad'),
    Case("noninteractive aliases", 'alias cjsh_bash_probe_echo=echo\ncjsh_bash_probe_echo hello', "command not found"),
    Case("explicit aliases", 'shopt -s expand_aliases\nalias cjsh_bash_probe_echo=echo\ncjsh_bash_probe_echo hello'),
    Case("regex captures", '[[ abc =~ (b) ]]; printf "<%s>\\n" "${BASH_REMATCH[@]}"'),
    Case("regex no match", '[[ abc =~ (b) ]]; [[ xyz =~ (b) ]]; printf "%s:%s\\n" "$?" "${#BASH_REMATCH[@]}"'),
    Case("regex optional capture", '[[ ac =~ a(b)?c ]]; printf "<%s>\\n" "${BASH_REMATCH[@]}"'),
    Case("regex ERE", "pattern='a|ab'; [[ ab =~ $pattern ]]; printf '<%s>\n' \"${BASH_REMATCH[@]}\""),
    Case("regex invalid", "pattern='['; [[ a =~ $pattern ]]; printf '%s\\n' \"$?\"", "invalid regular expression"),
    Case("shopt set and print", 'shopt -s globstar extglob; shopt -p globstar extglob'),
    Case("shopt unset status", 'shopt -u extglob; shopt -p extglob'),
    Case("shopt quiet", 'shopt -s extglob; shopt -q extglob globstar'),
    Case("shopt set namespace", 'shopt -so pipefail; shopt -qo pipefail; false | true; echo "$?"'),
    Case("shopt unknown", 'shopt -s unknown_cjsh_option', "invalid shell option name"),
    Case("shopt conflicting flags", 'shopt -su extglob', "cannot set and unset"),
    Case("shopt display", 'shopt extglob'),
    Case("autocd default", 'shopt -p autocd'),
    Case("autocd set and print", 'shopt -s autocd; shopt -p autocd; shopt -q autocd'),
    Case("autocd unset", 'shopt -s autocd; shopt -u autocd; shopt -q autocd'),
    Case("autocd stays noninteractive", 'shopt -s autocd; nested; printf "%s\\n" "$?"', "command not found"),
    Case("globstar", 'shopt -s globstar; printf "%s\\n" **/fixture.txt'),
    Case("extglob", 'shopt -s extglob\nprintf "%s\\n" @(one|two).txt'),
    Case("brace option", 'set +B; printf "%s\\n" {a,b}; set -B; printf "%s\\n" {a,b}'),
    Case("filesystem effects", 'printf before > artifact; printf after >> artifact; cat artifact'),
    Case("quoted paths", 'name="two words"; printf "<%s>\\n" "$name" "${name}"'),
    Case("parameter default", 'unset value; printf "<%s>\\n" "${value:-fallback}"; printf "%s\\n" "${value-unused}"'),
    Case("parameter assign default", 'unset value; printf "<%s:%s>\\n" "${value:=ready}" "$value"'),
    Case("parameter length and slice", 'value=plugin; printf "%s:%s\\n" "${#value}" "${value:1:3}"'),
    Case("parameter prefix removal", 'value=/opt/cjsh/plugins/demo.sh; printf "%s:%s\\n" "${value##*/}" "${value%/*}"'),
    Case("parameter substitution", 'value=plugin-path; printf "%s\\n" "${value//-/_}"'),
    Case("quoted positional args", 'set -- "two words" "" "*"; printf "<%s>\\n" "$#" "$1" "$2" "$3"'),
    Case("shift arguments", 'set -- alpha beta gamma; shift; printf "%s:%s:%s\\n" "$#" "$1" "$2"'),
    Case("function arguments", 'greet() { printf "<%s:%s>\\n" "$1" "$2"; }; greet "two words" ""'),
    Case("function return status", 'check() { return 7; }; check; printf "%s\\n" "$?"'),
    Case("local function variable", 'value=outer; change() { local value=inner; printf "%s\\n" "$value"; }; change; printf "%s\\n" "$value"'),
    Case("function command substitution", 'make_value() { printf "%s:%s" "$1" "$2"; }; value=$(make_value "two words" end); printf "<%s>\\n" "$value"'),
    Case("command substitution trim", 'value=$(printf "one\\ntwo\\n\\n"); printf "<%s>\\n" "$value"'),
    Case("nested command substitutions", 'value=$(printf "<%s>" "$(printf inner)"); printf "%s\\n" "$value"'),
    Case("substitution preserves quoted spaces", 'value=$(printf "%s" "two words"); set -- "$value"; printf "%s:%s\\n" "$#" "$1"'),
    Case("array append", 'items=(alpha); items+=("two words" ""); printf "%s:<%s>:<%s>\\n" "${#items[@]}" "${items[1]}" "${items[2]}"'),
    Case("array indexed assignment", 'items[2]=third; items[0]=first; printf "%s:%s:%s\\n" "${#items[@]}" "${items[0]}" "${items[2]}"'),
    Case("array quoted iteration", 'items=("two words" "" "*"); for item in "${items[@]}"; do printf "<%s>\\n" "$item"; done'),
    Case("array scalar expansion", 'items=(alpha beta); printf "<%s>\\n" "${items[*]}"'),
    Case("array unset element", 'items=(alpha beta); unset "items[0]"; printf "%s:%s\\n" "${#items[@]}" "${items[1]}"'),
    Case("conditional string tests", 'value=plugin; if [[ -n $value && $value == plug* ]]; then printf yes; else printf no; fi'),
    Case("conditional numeric tests", 'left=8; right=3; if (( left > right )); then printf yes; else printf no; fi'),
    Case("conditional file tests", '[[ -d nested && -f nested/fixture.txt ]]; printf "%s\\n" "$?"'),
    Case("conditional status chain", 'false || printf fallback; true && printf done'),
    Case("case pattern", 'name=plugin.sh; case $name in *.sh) printf shell;; *) printf other;; esac'),
    Case("while read lines", 'printf "alpha\\nbeta\\n" | while IFS= read -r line; do printf "<%s>\\n" "$line"; done'),
    Case("stderr redirection", 'printf out; printf err >&2', ""),
    Case("stderr file redirection", 'printf message 2> artifact; cat artifact'),
    Case("here string", 'read -r value <<< "two words"; printf "<%s>\\n" "$value"'),
    Case("pipeline status", 'false | true; printf "%s\\n" "$?"'),
    Case("pipefail status", 'set -o pipefail; false | true; printf "%s\\n" "$?"'),
    Case("and or status", 'false && printf bad; status=$?; true || printf bad; printf "%s\\n" "$status"'),
    Case("exit status", 'exit 23'),
    Case("prompt export", 'true | false; export rc=$? pipes=("${PIPESTATUS[@]}"); printf "%s:%s\\n" "$rc" "${pipes[*]}"'),
    Case("prompt snapshot", 'false | true; rc=$? pipes=("${PIPESTATUS[@]}"); printf "%s:%s\\n" "$rc" "${pipes[*]}"'),
    Case("pipeline in function", 'f() { rc=$? a=("${PIPESTATUS[@]}"); printf "%s:%s\\n" "$rc" "${a[*]}"; }; false | true | false; f'),
    Case("pipeline after assignment", 'false | true; x=1; echo "${PIPESTATUS[*]}"'),
    Case("pipeline after cd", 'false | true; cd .; echo "${PIPESTATUS[*]}"'),
    Case("pipeline after export", 'false | true; export p=3; echo "${PIPESTATUS[*]}"'),
    Case("pipeline after shopt", 'false | true; shopt -s extglob; echo "${PIPESTATUS[*]}"'),
    Case("pipeline after unset", 'false | true; unset var; echo "${PIPESTATUS[*]}"'),
    Case("pipeline after set", 'false | true; set -o pipefail; echo "${PIPESTATUS[*]}"'),
    Case("unset debug trap", 'trap -p DEBUG; trap -p RETURN; trap -p EXIT'),
    Case("debug trap capture", 'eval "saved=($(trap -p DEBUG))"; echo "${#saved[@]}"'),
    Case("prompt options", 'shopt -s promptvars checkwinsize; shopt -p promptvars checkwinsize'),
    Case("prompt options disabled", 'shopt -u promptvars checkwinsize; shopt -p promptvars checkwinsize'),
    Case("query posix", 'shopt -oq posix; echo "$?"'),
    Case("prompt decoding", r"""shopt -u promptvars; p='left\nright'; printf '<%s>\n' "${p@P}" """),
    Case("command is data", r"""shopt -u promptvars; p='$(echo bad >artifact)'; printf '%s' "${p@P}" """),
    Case("empty export array", 'export arr=(); echo "${#arr[@]}"'),
    Case("array argument boundaries", 'export arr=("two words" "" "*"); printf "<%s>\\n" "${arr[@]}"'),
    Case("array and scalar", 'arr=(a b) text="${arr[1]}"; printf "%s" "$text"'),
    Case("hook append", 'PROMPT_COMMAND=(first "two words"); PROMPT_COMMAND+=(last); printf "<%s>\\n" "${PROMPT_COMMAND[@]}"'),
    Case("preserve hook on reload", 'PROMPT_COMMAND=first; for i in 1 2; do [[ $PROMPT_COMMAND == *hook* ]] || PROMPT_COMMAND+=";hook"; done; echo "$PROMPT_COMMAND"'),
    Case("history disabled in scripts", '[[ -o history ]]; echo "$?"'),
    Case("condition option", 'set -o pipefail; [[ -o pipefail ]]; echo "$?"'),
    Case("function eval", 'eval -- "f() { printf ok; }"; f'),
    Case("init script source", 'echo "demo() { printf loaded; }" > init.sh; source ./init.sh; demo'),
    Case("quoted builtin", r"""f() { \builtin local -r ret="$?"; return "$ret"; }; false; f; echo "$?" """),
    Case("prompt arithmetic", 'start=12; end=24; duration=$((end - start)); args=(); args+=(--time="$duration"); printf "%s" "${args[@]}"'),
    Case("saved debug command", 'trap "true" DEBUG; trap -p DEBUG; trap - DEBUG; trap -p DEBUG'),
    Case("prompt function return", 'f() { return "${1:-0}"; }; f 17; echo "$?"'),
    Case("substitution status", 'x=$(exit 9); printf "%s:%s" "$?" "${PIPESTATUS[*]}"'),
    Case("array of jobs", 'f() { local jobs=(); jobs=($(jobs -p)); echo "${#jobs[@]}"; }; f'),
    Case("multiple array snapshots", 'a=(one two) b=("${a[@]}" three); printf "<%s>" "${b[@]}"'),
    Case("preserve local array", 'f() { local -a args=(--level="a b" --ok); args+=(--more); printf "<%s>" "${args[@]}"; }; f'),
    Case("positional tail", 'f() { printf "<%s>" "${@: -1}"; }; f a b "two words"'),
    Case("prompt directory", 'cd nested && cd .. && test -f nested/fixture.txt; printf "%s" "$?"'),
    Case("mixed assignment status", 'x=$(exit 7) a=(one two) y=after; echo "$?:$y:${a[*]}"'),
    Case("array substitution failure", 'a=("$(exit 6)") y=after; echo "$?:$y:${#a[@]}"'),
    Case("substitution last status", 'x=$(exit 7) a=("$(exit 0)") y=after; echo "$?:$y:${#a[@]}"'),
    Case("random range", 'for i in 1 2 3; do n=$RANDOM; [[ -n $n && $n -ge 0 && $n -le 32767 ]] || exit 1; done'),
    Case("patsub replacement default", 'x=abc; printf "%s:%s:%s\\n" "${x/b/[&]}" "${x/b/[\\&]}" "${x/b/["&"]}"'),
    Case("patsub replacement disabled", 'shopt -u patsub_replacement; x=abc; printf "%s\\n" "${x/b/[&]}"'),
    Case("nofork substitution side effect", 'n=0; out=${ n=42; printf "val=%s\\n" "$n"; }; printf "%s:%s\\n" "$out" "$n"'),
    Case("nofork reply substitution", r"""REPLY=outer; out=${| REPLY=$'a\nb\n'; }; printf "<%s><%s>\n" "$out" "$REPLY" """),
    Case("nofork substitution in double quotes", 'echo "x${ echo a; }y" ${ echo b; }c "${|REPLY=r; }"'),
    Case("nofork closing brace position", 'echo ${ echo }x; } "${ echo "}"; }" ${ echo a; }} "${ echo a\n}"'),
    Case("alias in a substitution of the same line",
         'shopt -s expand_aliases\nalias cjsh_bash_probe_echo=echo; x=$(cjsh_bash_probe_echo hi); echo "$x"'),
    Case("alias of a later line in a function substitution",
         'shopt -s expand_aliases\nf() { echo "$(cjsh_bash_probe_echo late)"; }\nalias cjsh_bash_probe_echo=echo\nf'),
    Case("locale quoting", 'who=world; printf "%s\\n" $"hello $who"'),
    Case("special builtin prefix assignment", 'x=old; x=1 :; printf "%s\\n" "$x"'),
    Case("append prefix assignment", 'unset a; a+=x printenv a; export b=1; b+=2 printenv b; c=p c+=q printenv c; f() { printf "%s\\n" "$d"; }; d=1; d+=2 f; d+=3 :; printf "%s:%s:%s\\n" "${a-unset}" "$b" "$d"'),
    Case("append prefix assignment attributes", 'declare -i n=5; n+=2 printenv n; declare -u u=AB; u+=cd printenv u; arr=(1 2); arr+=y printenv arr'),
    Case("compound prefix assignment", 'arr=(1 2); x="b  c"; arr+=(a "b  c" ~ $x) printenv arr; s=() printenv s; printf "%s\\n" "${arr[*]}"'),
    Case("subscript prefix assignment", 'arr=(1); arr[0]=x echo ran; printf "%s:%s\\n" "$?" "${arr[0]}"; arr[1]+=y :; echo "$?"', "not a valid identifier"),
    Case("bash dynamic vars", 'SECONDS=0; [[ -n $OSTYPE && -n $BASHPID && $UID -eq $EUID && ${#BASH_VERSINFO[@]} -ge 4 ]] && echo ok'),
    Case("funcname call stack", 'inner() { printf "%s:%s\\n" "${FUNCNAME[0]}" "${FUNCNAME[1]}"; }; outer() { inner; }; outer'),
    Case("let arithmetic builtin", 'let "a = 2 + 3" "b = a * 4"; printf "%s:%s:%s\\n" "$?" "$a" "$b"; let 0; echo "$?"'),
    Case("mapfile and readarray", 'mapfile -t lines <<< $\'one\\ntwo\\nthree\'; printf "%s:%s:%s\\n" "${#lines[@]}" "${lines[0]}" "${lines[2]}"'),
    Case("enable disable builtin", 'enable -n true; enable -a | grep -q "enable -n true" && echo disabled; enable true; true && echo enabled'),
    Case("declare integer and case attributes", 'declare -i n=2+3; n+=4; declare -l lo=MiXeD; declare -u up=MiXeD; printf "%s:%s:%s:%s\\n" "$n" "$lo" "$up" "${n@a}${lo@a}${up@a}"'),
    Case("declare unset and global", 'declare u; printf "%s|" "${u-UNSET}"; f() { declare -g g=new; }; f; printf "%s\\n" "$g"'),
    Case("local bare and attributes", 'f() { local a=1; local -i n=2+3; local -l s=Hi; local | sort; }; f'),
    Case("builtin empty and dashdash", 'builtin; echo "empty=$?"; builtin --; echo "dd=$?"; builtin -- echo ok'),
    Case("unset falls back to function", 'myfn() { echo hi; }; unset myfn; declare -F myfn 2>/dev/null; echo "rc=$?"'),
    Case("no help intercept in bash mode", 'echo --help; printf "%s\\n" --help; test --help; echo "rc=$?"'),
    Case("physical cd and pwd option", 'mkdir real_dir; ln -s real_dir link_dir; set -P; cd link_dir; [[ $PWD == */real_dir ]] && echo ok; pwd | grep -q "/real_dir$" && echo pwd_ok'),
    Case("debug trap functrace gating", 'c=0; trap "c=$((c+1))" DEBUG; f() { :; }; f; echo "$c"'),
    Case("debug trap with functrace", 'set -T; c=0; trap "c=$((c+1))" DEBUG; f() { :; }; f; [[ $c -ge 4 ]] && echo ok'),
    Case("extdebug skips command", 'shopt -s extdebug; trap "false" DEBUG; echo skipped; trap - DEBUG; echo ran'),
    Case("single arg trap reset and sig prefix", 'trap "echo hi" INT; trap -p INT; trap INT; trap -p INT'),
    Case("parameter transform operators", 's="a\\nb"; printf "<%s><%s><%s><%s>\\n" "${s@u}" "${s@U}" "${s@L}" "${s@E}"'),
    Case("parameter transform A and K", 'declare -i n=7; printf "%s\\n" "${n@A}"; a=(x "y z"); printf "<%s>\\n" "${a[@]@K}"'),
    Case("nocasematch patsub preserves case", 'shopt -s nocasematch; x=HeLLo; printf "%s\\n" "${x/ell/[&]}"'),
    Case("globignore and lastpipe", 'touch keep.tmp skip.tmp; GLOBIGNORE="skip.tmp"; printf "<%s>" *.tmp; echo; set +m; shopt -s lastpipe; printf "piped\\n" | read val; printf "%s\\n" "$val"'),
    Case("lastpipe restores stdin", "{ shopt -s lastpipe; echo x | { read v; sh -c 'n=0; for f in 3 4 5 6 7 8 9; do { true >&$f; } 2>/dev/null && n=$((n+1)); done; echo \"open=$n\"'; exec 4<nested/fixture.txt; }; read line; echo \"line=[$line]\"; } <<< from-stdin"),
    Case("lastpipe stage opens descriptor 10", 'shopt -s lastpipe; echo x | { read v; exec 10<nested/fixture.txt; }; read -u 10 line; echo "line=[$line]"'),
    Case("array negative out of bounds", 'a=(x y); printf "<%s>\\n" "${a[-5]}"; unset "a[-5]"; echo "rc=$?"', "bad array subscript"),
    Case("array subscript tilde expansion", 'a=([0]=~); declare -A m=([k]=~); [[ ${a[0]} == "$HOME" && ${m[k]} == "$HOME" ]] && echo ok'),
    Case("circular nameref assignment", 'declare -n a=b b=a; a=1; echo "rc=$?"', "circular name reference"),
    Case("dirs and pushd popd -n", 'mkdir -p d1 d2; pushd -n d1 >/dev/null; pushd -n d2 >/dev/null; dirs +1; dirs -0; popd -n >/dev/null; dirs +1'),
    Case("history file operations", 'HISTFILE="$PWD/hf"; history -s one; history -s two; history -s three; history -w; history -c; history -r; history -d 2; history; history -p x y'),
    Case("printf time format and missing operand", 'TZ=UTC printf "%(%Y-%m-%d %H:%M:%S)T\\n" 0; printf 2>/dev/null; echo "rc=$?"'),
    Case("read exact nchars no split", 'read -N 5 a b <<< "aa bb cc"; printf "<%s><%s>\\n" "$a" "$b"'),
    Case("hash extended flags", 'hash -p /bin/echo myecho; hash -t myecho; hash -l; hash -d myecho; hash -t myecho 2>/dev/null; echo "rc=$?"'),
    Case("kill uppercase L and type function", 'kill -L | grep -q "INT" && echo sig_ok; fn() { echo body_ok; }; type fn | grep -q "body_ok" && echo fn_ok'),
    Case("prompt dirtrim expansion", 'mkdir -p p1/p2/p3/p4; cd p1/p2/p3/p4; PROMPT_DIRTRIM=2; w="\\w"; printf "%s\\n" "${w@P}"'),
    Case("complete compgen and bind", 'complete -W "alpha beta" mycmd; complete -p mycmd; compgen -W "alpha beta" -- a; complete -r mycmd; bind -m emacs-standard -x \'"\\C-t": my_w\' 2>/dev/null; bind -X 2>/dev/null | grep -q "my_w" && echo bind_ok'),
    Case("compopt options and errors", 'compopt -o nospace 2>/dev/null; echo "out=$?"; compopt -o nospace missing 2>/dev/null; echo "miss=$?"; compopt -o bogus missing 2>/dev/null; echo "bad=$?"; complete -W "a b" mycmd; compopt -o nospace -o filenames mycmd; echo "set=$?"; complete -p mycmd; compopt +o nospace mycmd; compopt mycmd; complete -r mycmd'),
    Case("complete special targets and compgen -C", 'complete -D -W "d1" && complete -E -W "e1" && complete -I -W "i1"; complete -p -D; complete -p -E; complete -p -I; compopt -o nospace -D; complete -p -D; complete -r -D -E -I; compgen -C "printf \'%s\\n\' one two" pre 2>/dev/null; [[ -n $COMP_WORDBREAKS ]] && echo wb_ok'),
    Case("declare -p scalar formats", r"""a="two words"; b=$'t\tn\n'; c='d"q $x `y` \z'; e="'"; declare -i n=5; declare u; declare -lx lo=a; declare -rx ro=1; declare -p a b c e n u lo ro"""),
    Case("declare -p array formats", r"""a=(x "y z" ""); s[3]=x; s[7]=$'y\nz'; declare -A m=([k]=v); declare -A q=(["k e y"]="v a l"); declare -A e=(); declare -p a s m q e"""),
    Case("declare -p restores arrays", r"""a=(x "y z" ""); declare -A m=(["k e y"]='$v'); saved=$(declare -p a m); unset a m; eval "$saved"; printf '<%s>' "${a[@]}" "${m[k e y]}"; echo"""),
    Case("set lists reusable values", r"""v1=plain; v2="two words"; v3=; v4="it's"; v5=$'a\nb'; v6=(x "y z"); v7='~x'; v8='x~y'; v9="'"; declare -A v10=([k]=v); set | grep '^v[0-9]*='"""),
    Case("printf q formats", r"""printf '%q\n' 'a b' '$' '' x~y '~x' $'a\nb' "it's" '#c' 'a#c' a,b '{a}' 'a=~b' $'\001\177' "'"; printf -v out '%q' 'a b'; echo "$out"; :"""),
    Case("quote transforms", r"""x="it's"; y=$'a\tb'; z=; q="'"; a=(x 'y z' $'n\n'); declare -i n=5; declare -A m=([k]='v w'); echo "${x@Q} ${y@Q} ${z@Q} ${q@Q}"; echo "${a[@]@Q}"; echo "${a[@]@A}"; echo "${a[@]@K}"; echo "${m[@]@A}"; echo "${m[@]@K}|"; echo "${n@A} ${x@A}"; :"""),
    Case("xtrace covers every dispatch path", r"""f() { :; }; set -x; echo "a b" >/dev/null; ! true; f a "b c"; : $'t\n' x~y '#c' '' "it's" 'a=b c'; x='a b'; x+=c; { echo g; } >/dev/null; if true >/dev/null; then :; fi"""),
    Case("trap list order", r"""trap 'echo t' TERM 2 EXIT; trap '' USR2 USR1; trap; trap - EXIT; trap 07 2; echo "rc=$?"; trap"""),
    Case("type option matrix", r"""f() { :; }; shopt -s expand_aliases; alias ll='ls -l'; mkdir t; : > t/file; printf '#!/bin/sh\n' > t/ex; chmod +x t/ex; for o in -p -ap -P -aP -t -f -af; do for n in cd f ll ls nosuch if t/ex t/file; do printf '%s %s [%s] %s\n' "$o" "$n" "$(type $o $n 2>/dev/null | head -1)" "$(type $o $n >/dev/null 2>&1; echo $?)"; done; done; type t/ex; command -v t/ex t/file; echo "rc=$?"; command -V t/ex"""),
    Case("function overrides a regular builtin in type", r"""cd() { :; }; type -t cd; type cd | head -1"""),
    Case("lastpipe keeps every stage status", r"""shopt -s lastpipe; three() { return 3; }; i=0; while [ $i -lt 20 ]; do { sleep 0.02; exit 1; } | { sleep 0.01; exit 2; } | { sleep 0.01; three; }; echo "${PIPESTATUS[*]}"; i=$((i + 1)); done | sort -u"""),
    Case("directory stack matrix", r"""mkdir -p d/a d/b d/c; R=$PWD/d; HOME=$R/a; cd "$R"
show() { echo "rc=$? $(dirs | sed "s|$R|R|g") pwd=${PWD#"$R"}"; }
pushd a | sed "s|$R|R|g"; pushd a >/dev/null; show; pushd "$R/b" >/dev/null; show; pushd >/dev/null; show
pushd -n "$R/c" >/dev/null; show; dirs -v | sed "s|$R|R|g"; pushd +1 >/dev/null; show; pushd -1 >/dev/null; show
pushd +0 >/dev/null; show; pushd -n +1; show; popd -n >/dev/null; show; popd +1 >/dev/null; show; popd >/dev/null; show
popd 2>/dev/null; show; pushd 2>/dev/null; show; pushd -z 2>/dev/null; show; popd -z 2>/dev/null; show
pushd +9 2>/dev/null; show; popd +9 2>/dev/null; show; pushd /nonexistent/x 2>/dev/null; show; popd +x 2>/dev/null; show
pushd "$R/b" >/dev/null; pushd "$R/c" >/dev/null; pushd -0 >/dev/null; show; popd -0 >/dev/null; show; pushd -n -1; show
pushd -n; show; dirs -p | sed "s|$R|R|g"; dirs +1 | sed "s|$R|R|g"; dirs -1 | sed "s|$R|R|g"; dirs -c; show"""),
    Case("getopts index at the end of a new list", r"""set -- -h -c foo x; while getopts "hc:" o; do :; done; echo "O=$OPTIND"
set --; while getopts "hc:" o; do :; done; echo "O=$OPTIND"; OPTIND=5; set -- -f; while getopts "f" o; do echo f; done
echo "O=$OPTIND"; OPTIND=9; getopts "f" o -f -f; echo "g=$? O=$OPTIND"
set -- -a; while getopts "ab:" o; do echo .; done; set -- -c -d -e foo; while getopts "cde:" o; do echo -; done; echo "O=$OPTIND"
f() { while getopts "x" o; do printf 'f:%s ' "$o"; done; echo "f-end=$OPTIND"; }; OPTIND=1; set -- -x -x; getopts x o
echo "o=$o O=$OPTIND"; f -x; getopts x o; echo "rc=$? o=$o O=$OPTIND"; :"""),
    Case("declare print options with name operands", r"""g=global; f() { local g=local; declare -pr g; declare -pg g
declare -pg | grep '^declare -- g='; declare -F f; declare -F f nosuch; echo "rc=$?"; declare -pF f; }; f 2>/dev/null"""),
    Case("usage error statuses", r"""shift word 2>/dev/null; echo "shift=$?"; eval -z 2>/dev/null; echo "eval=$?"
wait word 2>/dev/null; echo "wait=$?"; read -n word x </dev/null 2>/dev/null; echo "read=$?"; builtin; echo "builtin=$?"; :"""),
    Case("xtrace levels for substitutions", r"""( set -x; cat <(echo ps) >/dev/null; x=`echo bq`; y=$(echo "$(echo nested)")
f() { echo "$(echo infunc)" >/dev/null; }; f; eval 'eval "echo deep"' >/dev/null ) 2> err; sed 's|cat /.*|cat PATH|' err | sort"""),
    Case("command -v prints a path as given", r""": > d; mkdir bin; cp /bin/ls bin/tool; command -v bin/tool ./bin/tool
command -V bin/tool; command -v bin/none; echo "rc=$?"; PATH=$PWD/bin:$PATH; command -v tool | sed 's|.*/bin|BIN|'"""),
    Case("redirection target globs", r"""echo old > two-bar; echo hi > two-*; echo "rc=$?"; cat two-bar; ls
echo q > "two-*"; echo "rc=$?"; ls; rm -f 'two-*'; echo n > zz-*; echo "rc=$?"; ls; rm -f zz*
g='two-*'; echo v > $g; echo "rc=$?"; cat two-bar; echo app >> two-bar*; cat two-bar; cat < two-bar*
touch two-baz; echo m > two-*; echo "rc=$?"; cat < two-*; echo "rc=$?"; cat < none*; echo "rc=$?"
set -f; echo d > zz-*; echo "rc=$?"; ls zz*; set +f; shopt -s nullglob; echo c > yy-*; echo "rc=$?"; ls""", "ambiguous redirect"),
    Case("redirection target words", r"""s='a b'; echo s > $s; echo "rc=$?"; ls; echo s > "$s"; echo "rc=$?"; ls; rm -f 'a b'
unset e; echo s > $e; echo "rc=$?"; echo s > "$e"; echo "rc=$?"; echo b > {x,y}; echo "rc=$?"; echo b > a{x}; ls
set -- p q; echo at > $@; echo "rc=$?"; set -- only; echo at > "$@"; echo "rc=$?"; ls
{ echo grp; } > $s; echo "rc=$?"; IFS=x; v=1x2; echo e > $v; echo "rc=$?"; unset IFS; declare -a arr=(m); echo ar > ${arr[@]}; cat m
cat <<< $s; cat <<< {a,b}; cat <<< only*; x=$(< on*); echo "rc=$? [$x]"; x=$(< $s); echo "rc=$? [$x]"; exec 3> $s; echo "rc=$?"; ls""", "ambiguous redirect"),
    Case("pwd keeps the logical directory", r"""mkdir real; ln -s real link; cd link; cd .; env | grep -c '^OLDPWD=.*/link$'
PWD=changed; echo "${PWD##*/}"; pwd | sed 's|.*/||'; unset PWD; pwd | sed 's|.*/||'; pwd -P | sed 's|.*/||'"""),
    Case("a command with a syntax error runs no part of itself", r"""eval 'echo first; echo second
echo third; while
echo fourth' 2>/dev/null; echo "rc=$?"; :"""),
    Case("bad substitution drops the line", 'echo ${a b}; echo same\necho "next $?"', "bad substitution"),
    Case("bad substitution in an assignment", 'x=${a&}; echo same\necho "next $? [$x]"', "bad substitution"),
    Case("indirect operators", 'x=value; r=x; printf "<%s>" "${!r^^}" "${!r:1:2}" "${!r#va}" "${!r/l/L}" "${!r@Q}" "${!r-d}" "${!r+s}"'),
    Case("indirect array elements", 'x=("a b" c); r="x[@]"; printf "<%s>" "${!r}" "${!r^}" "${!r:1}" "${!r/b/X}" "${!r@Q}"'),
    Case("indirect defaults", 'export e; r=missing; printf "<%s>" "${!r-none}" "${!r:-none}" "${!r+set}" "${!e-none}"'),
    Case("indirect associative key", """declare -A m=(["a b"]=1); k="a b"; r='m[$k]'; echo "${!r}"; r='m[a b]'; echo "${!r}" """),
    Case("indirect invalid name", 'r="a b"; echo "${!r}"; echo same\necho "next $?"', "invalid variable name"),
    Case("case toggles", 'x="aBc dEf"; printf "<%s>" "${x~}" "${x~~}" "${x~~[a-c]}"; a=(ab cd); printf "<%s>" "${a[@]~}"'),
    Case("joins without splitting", 'IFS=:; set -- a "b c"; x=(d e); v="$@"; w="$*"; y=${x[@]}; z="${x[*]}"; printf "<%s>" "$v" "$w" "$y" "$z" "${x[*]#d}"'),
    Case("subscript expressions", 'a=(x y z); i=1; e="i + 1"; echo "${a[e]} ${a[$i]} ${a[-1]} ${a[i-1]} ${#a[e]}"; a[i++]=q; echo "$i ${a[*]}"'),
    Case("subscripts from values", """a=(x y z); i=1; printf -v 'a[$i]' q; read 'a[i+1]' <<< r; unset 'a[0]'; declare -p a; [[ -v a[$i] ]]; echo "$?" """),
    Case("associative keys", r"""declare -A m; k='a]b'; m[$k]=1; m[ c d ]=2; m[~]=3; m["~"]=4; echo "${m["a]b"]}${m[ c d ]}${m[$HOME]}${m[\~]}${#m[@]}" """),
    Case("associative key is literal", """declare -A m; k='$HOME'; m[$k]=1; [[ -v m[$k] ]]; echo "$?"; echo "${!m[@]}"; unset 'm[$k]'; echo "${#m[@]}" """),
    Case("unset of elements", 'a=(1 2 3); unset "a[1]"; declare -p a; unset "a[@]"; declare -p a; x=5; unset "x[0]"; echo "${x-unset}"'),
    Case("division by zero drops the line", 'echo $((1/0)); echo same\necho "next $?"', "1/0"),
    Case("arithmetic error in a condition", 'if echo $((1/0)); then echo yes; else echo no; fi; echo same\necho "next $?"', "1/0"),
    Case("arithmetic error in a function", 'f() { echo $((1/0)); echo body; }; f; echo same\necho "next $?"', "1/0"),
    Case("arithmetic error under errexit", 'set -e; trap "echo trap" ERR; echo $((1/0)); echo same\necho "next $?"', "1/0"),
    Case("arithmetic commands report a status", '(( 1/0 )); echo "$?"; let "1 0"; echo "$?"; [[ "1 0" -eq 1 ]]; echo "$?"', "syntax error in expression"),
    Case("negative slice length", 'x=abc; echo "${x:0:-9}"; echo same\necho "next $?"', "-9: substring expression < 0"),
    Case("attributes in builtins", 'declare -i n; read n <<< 1+2; printf "%s " "$n"; printf -v n %s 3+4; printf "%s " "$n"; for n in 1+1 2+2; do printf "%s " "$n"; done; declare -u u; read u <<< abc; echo "$u"'),
    Case("readonly prefix", 'readonly r=a; r=b echo "ran $?"; echo "$? $r"; f() { echo "$r"; }; r=c f', "r: readonly variable"),
    Case("readonly array assignment", 'readonly a=(1); a=(2); echo same\necho "next $?"', "a: readonly variable"),
    Case("special parameter operators", 'printf "<%s>" "${!-none}" "${#?}" "${?:+set}" "${-:+set}"; set --; printf "<%s>" "${@-none}" "${*:-none}" "${@+set}"'),
    Case("mapfile value errors", 'mapfile -n x a < /dev/null; echo "$?"; mapfile -O -1 a < /dev/null; echo "$?"; mapfile "a b" < /dev/null; echo "$?"', "invalid line count"),
]


def run(shell, prefix, script, source):
    with tempfile.TemporaryDirectory(prefix="cjsh-bash-test-") as tmp:
        root = Path(tmp)
        (root / "nested").mkdir()
        (root / "nested/fixture.txt").write_text("fixture\n")
        for name in ("one.txt", "two.txt", "other.log"):
            (root / name).touch()
        env = {"HOME": tmp, "PATH": "/usr/bin:/bin", "LC_ALL": "C", "TERM": "dumb"}
        argv = [shell, *prefix]
        data = None
        if source == "command":
            argv += ["-c", script]
        elif source == "stdin":
            data = script
        elif source == "eval":
            argv += ["-c", "eval " + shlex.quote(script)]
        else:
            (root / "script").write_text(script)
            argv += ["script"] if source == "file" else ["-c", '. ./script']
        # Each case supplies the script and flags for the selected shell.
        # nosemgrep: dangerous-subprocess-use-tainted-env-args
        proc = subprocess.Popen(argv, cwd=tmp, env=env, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, start_new_session=True)
        try:
            stdout, stderr = proc.communicate(data, timeout=8)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.communicate()
            raise AssertionError(f"timeout: {argv}")
        artifact = (root / "artifact").read_bytes() if (root / "artifact").exists() else None
        return proc.returncode, stdout, stderr, artifact


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("cjsh")
    args = parser.parse_args()
    bash = os.environ.get("CJSH_BASH_REFERENCE")
    if not bash:
        print("SKIP: set CJSH_BASH_REFERENCE to a Bash 5.3 executable")
        return 77
    try:
        with tempfile.TemporaryDirectory(prefix="cjsh-bash-version-") as home:
            env = {"HOME": home, "PATH": "/usr/bin:/bin", "LC_ALL": "C"}
            version = subprocess.run([bash, "--noprofile", "--norc", "-c", 'printf "%s" "$BASH_VERSION"'],
                                     capture_output=True, text=True, check=True, env=env, timeout=8).stdout
    except (OSError, subprocess.SubprocessError):
        print("SKIP: CJSH_BASH_REFERENCE must name a runnable GNU Bash 5.3 executable")
        return 77
    if not re.match(r"5\.3(?:\.|\()", version):
        print(f"SKIP: reference is Bash {version}, expected GNU Bash 5.3")
        return 77
    cjsh = str(Path(args.cjsh).resolve())
    failures = 0
    total = 0

    def check(name, actual, expected):
        nonlocal failures, total
        total += 1
        if actual != expected:
            failures += 1
            print(f"FAIL {name}: {actual!r}; expected {expected!r}")

    print(f"Reference: {bash} ({version})")
    for case in CASES:
        for source in ("command", "file", "stdin", "eval", "source"):
            reference = run(bash, ["--noprofile", "--norc"], case.script, source)
            actual = run(cjsh, ["--no-config", "--dialect", "bash"], case.script, source)
            if case.diagnostic:
                check(case.name + "/" + source,
                      (actual[0], actual[1], case.diagnostic in actual[2], actual[3]),
                      (reference[0], reference[1], case.diagnostic in reference[2], reference[3]))
            else:
                check(case.name + "/" + source, actual, reference)
    print(f"CJSH_TEST_COUNTS passed={total - failures} failed={failures} skipped=0")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
