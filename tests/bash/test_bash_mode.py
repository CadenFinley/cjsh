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
