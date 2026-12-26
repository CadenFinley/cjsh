#!/usr/bin/env python3

# test_shell_dialect.py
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

"""Shell dialect selection, option behavior, and script dispatch."""

import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile


def run(shell, prefix, script, source="command", extra=(), argv0=None):
    with tempfile.TemporaryDirectory(prefix="cjsh-dialect-test-") as tmp:
        root = Path(tmp)
        (root / "nested").mkdir()
        env = {"HOME": tmp, "PATH": "/usr/bin:/bin", "LC_ALL": "C", "TERM": "dumb"}
        if "--no-config" not in prefix:
            (root / ".cjshenv").write_text("echo native-startup\n")
            for name in (".bashrc", ".bash_profile", "bash_env"):
                (root / name).write_text("echo bash-startup\n")
            env["BASH_ENV"] = str(root / "bash_env")
        argv = [argv0 or shell, *prefix, *extra]
        data = None
        if source == "command":
            argv += ["-c", script]
        elif source == "stdin":
            data = script
        else:
            name = "script.cjsh" if source.startswith("cjsh") else "script"
            (root / name).write_text(script)
            if source == "file":
                argv += [name]
            elif source == "source":
                argv += ["-c", ". ./script; cjshopt dialect status"]
            else:
                argv += ["-c", "./script.cjsh" + ("; :" if source == "cjsh_compound" else "")]
        # The dialect cases supply the script and flags for the selected binary.
        # nosemgrep: dangerous-subprocess-use-tainted-env-args
        proc = subprocess.Popen(argv, executable=shell, cwd=tmp, env=env, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, start_new_session=True)
        try:
            stdout, stderr = proc.communicate(data, timeout=8)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.communicate()
            raise AssertionError(f"timeout: {argv}")
        return proc.returncode, stdout, stderr


def main():
    cjsh = str(Path(sys.argv[1]).resolve())
    dialects = {"cjsh": "cjsh", "posix": "posix", "sh": "posix", "bash": "bash"}
    failures = total = 0

    def check(name, actual, expected):
        nonlocal failures, total
        total += 1
        if actual != expected:
            failures += 1
            print(f"FAIL {name}: {actual!r}; expected {expected!r}")

    def native(name, script, stdout, status=0, flags=()):
        result = run(cjsh, ["--no-config", *flags], script)
        check(name, result[:2], (status, stdout))

    native("default dialect", "cjshopt dialect status", "cjsh\n")
    native("last dialect wins", "cjshopt dialect status", "cjsh\n", flags=("--posix", "--dialect=cjsh"))
    native("runtime switches", "cjshopt dialect posix; cjshopt dialect status; cjshopt dialect cjsh; cjshopt dialect status", "posix\ncjsh\n")
    native("invalid dialect preserves selection", "cjshopt dialect typo 2>/dev/null; cjshopt dialect status", "cjsh\n")
    native("native pipeline representation", 'false | true; printf "<%s>\\n" "${PIPESTATUS[@]}"', "<1 0>\n")
    native("quoted native array elements remain separate", 'a=(a b); printf "<%s>\\n" "${a[@]}"', "<a>\n<b>\n")
    native("native errexit preserved", 'set -e; x=$(false; echo bad); echo bad', "", 1)
    native("native aliases preserved", 'alias cjsh_probe_echo=echo\ncjsh_probe_echo yes', "yes\n")
    native("native regex stores the whole match", '[[ abc =~ b ]]; printf "%s\\n" "${BASH_REMATCH[0]-unset}"', "b\n")
    native("subshell dialect isolated", '(cjshopt dialect posix; cjshopt dialect status); cjshopt dialect status', "posix\ncjsh\n")
    native("substitution dialect isolated", 'x=$(cjshopt dialect posix; cjshopt dialect status); echo "$x"; cjshopt dialect status', "posix\ncjsh\n")
    native("posix restores extglob", 'shopt -s extglob; cjshopt dialect posix; cjshopt dialect cjsh; shopt -q extglob', "")
    native("posix startup restores environment", 'cjshopt dialect cjsh; echo "${POSIXLY_CORRECT-unset}"', "unset\n", flags=("--posix",))
    native("posix runtime restores variable", 'POSIXLY_CORRECT=original; cjshopt dialect posix; echo "$POSIXLY_CORRECT"; cjshopt dialect cjsh; echo "$POSIXLY_CORRECT"', "1\noriginal\n")
    native("child inherits restored POSIXLY_CORRECT",
           "export POSIXLY_CORRECT=original; cjshopt dialect posix; printenv POSIXLY_CORRECT; "
           "cjshopt dialect cjsh; printenv POSIXLY_CORRECT", "1\noriginal\n")
    native("posix rejects shopt listing flag", ':', "", 2, flags=("--posix", "-O"))
    native("explicit shopt persists", 'shopt -s expand_aliases; cjshopt dialect posix; cjshopt dialect cjsh; shopt -q expand_aliases', "")
    native("native autocd default", 'shopt -q autocd', "")
    native("autocd defaults follow dialect", 'shopt -q autocd; echo "$?"; cjshopt dialect posix; shopt -q autocd; echo "$?"; cjshopt dialect cjsh; shopt -q autocd', "0\n127\n")
    native("explicit autocd survives dialect changes", 'shopt -u autocd; cjshopt dialect posix; cjshopt dialect cjsh; shopt -q autocd', "", 1)
    native("posix suppresses explicit autocd", 'shopt -s autocd; cjshopt dialect posix; nested; printf "%s\\n" "$?"; cjshopt dialect cjsh; shopt -q autocd', "127\n")
    native("startup enables autocd", 'shopt -p autocd', "shopt -s autocd\n", flags=("-O", "autocd"))
    native("startup disables native autocd", 'shopt -p autocd', "shopt -u autocd\n", 1, flags=("+O", "autocd"))
    native("native interactive autocd", 'nested; printf "%s\\n" "${PWD##*/}"', "nested\n", flags=("-i",))
    native("native autocd can be disabled", 'shopt -u autocd; nested; printf "%s\\n" "$?"', "127\n", flags=("-i",))
    native("moved globstar interface", 'set -o globstar', "", 1)
    native("moved huponexit interface", 'set -o huponexit', "", 1)
    for dialect in dialects:
        flags = ("--dialect", dialect)
        native(dialect + " -e", 'false; echo bad', "", 1, (*flags, "-e"))
        native(dialect + " -C", 'echo one > artifact; echo two > artifact; cat artifact', "one\n", flags=(*flags, "-C"))
        native(dialect + " -v", 'echo yes', "yes\n", flags=(*flags, "-v"))
        native(dialect + " -h", 'echo yes', "yes\n", flags=(*flags, "-h"))
        native(dialect + " +i cancels -i", 'case $- in *i*) exit 1;; esac', "", flags=(*flags, "-i", "+i"))
    native("invocation shopt", 'shopt -q globstar', "", flags=("-O", "globstar"))
    native("command payload is data", 'printf "%s\\n" --bash', "--bash\n")
    for dialect in dialects:
        result = run(cjsh, ["--no-config", "--dialect", dialect],
                     'read -r value\ninput line\nprintf "%s\\n" "$value"\n', "stdin", ("-s",))
        check(dialect + " stdin shares read input", result[:2], (0, "input line\n"))

    native("posix dialect flag", "cjshopt dialect status", "posix\n", flags=("--dialect", "posix"))
    bash = ("--dialect", "bash")
    native("Bash dialect flag", "cjshopt dialect status", "bash\n", flags=bash)
    native("Bash dialect assignment", "cjshopt dialect status", "bash\n", flags=("--dialect=bash",))
    native("runtime Bash dialect", "cjshopt dialect bash; cjshopt dialect status", "bash\n")
    native("invalid dialect preserves Bash", "cjshopt dialect typo 2>/dev/null; cjshopt dialect status", "bash\n", flags=bash)
    native("native rejects inherit_errexit", "shopt -s inherit_errexit", "", 1)
    for option in ("checkwinsize", "promptvars"):
        native(f"native rejects {option}", f"shopt -s {option}", "", 1)
        native(f"native startup rejects {option}", ":", "", 2, ("-O", option))
        native(f"Bash enables {option}", f"shopt -q {option}", "", flags=bash)
        native(f"Bash disables {option} at startup", f"shopt -q {option}", "", 1, (*bash, "+O", option))
        native(f"preserve {option} across switches",
               f"shopt -u {option}; cjshopt dialect cjsh; cjshopt dialect bash; shopt -q {option}",
               "", 1, bash)
    native("native trap listing", "trap -p DEBUG", "trap -- - DEBUG\n")
    native("Bash unset traps", "trap -p DEBUG RETURN EXIT", "", flags=bash)
    native("Bash scalar and array snapshot", 'false | true; rc=$? pipes=("${PIPESTATUS[@]}"); '
           'echo "$rc:${pipes[*]}"', "0:1 0\n", flags=bash)
    native("Bash exported pipeline snapshot", 'true | false; export rc=$? pipes=("${PIPESTATUS[@]}"); '
           'echo "$rc:${pipes[*]}"', "1:0 1\n", flags=bash)
    native("Bash prompt status after builtin", 'false | true; cd .; echo "${PIPESTATUS[*]}"', "0\n", flags=bash)
    native("Bash prompt status after assignment", 'true | false; a=1; echo "${PIPESTATUS[*]}"', "0\n", flags=bash)
    native("Bash prompt escapes", r"""shopt -u promptvars; p='a\nb'; echo "${p@P}" """, "a\nb\n", flags=bash)
    native("Bash option condition", "[[ -o history ]] && exit 1; set -o pipefail; [[ -o pipefail ]]", "", flags=bash)
    native("Bash random values", 'n=$RANDOM; [[ -n $n && $n -ge 0 && $n -le 32767 ]]', "", flags=bash)
    native("native RANDOM stays unset", 'echo "${RANDOM-unset}"', "unset\n")

    native("Bash wins after POSIX", "cjshopt dialect status", "bash\n", flags=("--posix", *bash))
    native("POSIX wins after Bash", "cjshopt dialect status", "posix\n", flags=(*bash, "--posix"))
    for args, message in (
        (("-Z",), "invalid option: -Z"),
        (("-c",), "option requires an argument: -c"),
        (("--dialect", "nope"), "invalid dialect: nope"),
    ):
        for name, flags in (("cjsh", ("--posix",)), ("sh", ())):
            result = run(cjsh, [*flags, *args], "", "stdin", argv0=name)
            check(f"{name} {args} POSIX diagnostic", result,
                  (2, "", f"cjsh: startup: invalid argument: {message}\n"))
    for flags in ((), ("--posix", "--dialect=cjsh")):
        status, out, err = run(cjsh, [*flags, "-Z"], "", "stdin")
        check(f"{flags} native diagnostic", (status, out, "Usage: cjsh" in err), (1, "", True))

    for name in ("sh", "bash"):
        result = run(cjsh, ["--no-config"], "cjshopt dialect status", argv0=name)
        check("invocation " + name, result[:2], (0, dialects[name] + "\n"))
        result = run(cjsh, ["--no-config", "--dialect=cjsh"], "cjshopt dialect status", argv0=name)
        check("override " + name, result[:2], (0, "cjsh\n"))

    result = run(cjsh, [*bash, "--login"], "cjshopt dialect sh; cjshopt dialect bash; cjshopt dialect status")
    check("only native startup, once", result[:2], (0, "native-startup\nbash\n"))
    native("Bash identity", 'echo "${BASH-unset} ${BASH_VERSION-unset} ${BASH_VERSINFO[0]-unset}"',
           "unset unset 5\n", flags=bash)
    native("Bash defaults", "shopt -p autocd extglob expand_aliases huponexit inherit_errexit",
           "shopt -u autocd\nshopt -u extglob\nshopt -u expand_aliases\nshopt -u huponexit\nshopt -u inherit_errexit\n", 1, bash)
    native("Bash cd and dispatch", "cjshopt smart-cd status; cjshopt script-extension-interpreter status",
           "Smart cd is currently disabled.\nScript extension interpreter is currently disabled.\n", flags=bash)
    native("Bash subshell", "(cjshopt dialect status; cjshopt dialect sh; cjshopt dialect status); cjshopt dialect status",
           "bash\nposix\nbash\n", flags=bash)
    native("Bash substitution", 'v=$(cjshopt dialect status; cjshopt dialect cjsh; cjshopt dialect status); echo "$v"; cjshopt dialect status',
           "bash\ncjsh\nbash\n", flags=bash)
    native("pipeline switches", 'false | true; printf "<%s>\\n" "${PIPESTATUS[@]}"\n'
           'cjshopt dialect bash; false | true; printf "<%s>\\n" "${PIPESTATUS[@]}"\n'
           'cjshopt dialect sh; cjshopt dialect cjsh; false | true; printf "<%s>\\n" "${PIPESTATUS[@]}"',
           "<1 0>\n<1>\n<0>\n<1 0>\n")
    native("explicit options survive", "set -o pipefail; shopt -s autocd extglob expand_aliases huponexit; "
           "cjshopt dialect sh; cjshopt dialect bash; shopt -q autocd extglob expand_aliases huponexit && shopt -qo pipefail", "")
    native("explicit Bash options survive", "shopt -s inherit_errexit extglob; shopt -u expand_aliases; "
           "cjshopt dialect cjsh; cjshopt dialect posix; cjshopt dialect bash; "
           "shopt -q inherit_errexit extglob && ! shopt -q expand_aliases", "", flags=bash)
    native("deferred Bash shopt", "shopt -q inherit_errexit", "", flags=("-O", "inherit_errexit", *bash))
    native("final native rejects Bash shopt", ":", "", 2, (*bash, "-O", "inherit_errexit", "--dialect=cjsh"))
    severity = "set -o errexit_severity critical; set -e; cjshopt dialect bash; "
    native("Bash ignores native severity", severity + "false; echo bad", "", 1)
    native("native severity survives", severity + "cjshopt dialect cjsh; false; echo kept", "kept\n")
    native("Bash retains explicit dispatch", "cjshopt script-extension-interpreter status",
           "Script extension interpreter is currently enabled.\n",
           flags=("--posix", "--script-extension-interpreter", *bash))
    native("Bash restores the POSIX environment", 'export POSIXLY_CORRECT=original; cjshopt dialect sh; '
           'printenv POSIXLY_CORRECT; cjshopt dialect bash; printenv POSIXLY_CORRECT', "1\noriginal\n")
    native("Bash accepts set -o posix", "set -o posix; set +o posix; [[ a == a ]] && echo kept", "kept\n",
           flags=bash)
    for option in ("set -o invalid", "set -z", "shopt -z",
                   "set -o errexit_severity critical", "set --errexit-severity=critical"):
        native("Bash rejects " + option, option, "", 2, bash)
    for op in ("&^", "&^!"):
        native("native accepts " + op, "true " + op, "")
        native("Bash rejects " + op, "true " + op, "", 2, bash)
        native("Bash syntax check rejects " + op, "true " + op, "", 2, (*bash, "-n"))
        native("next command rejects " + op, "cjshopt dialect bash\ntrue " + op, "", 2)
        native("next command accepts " + op, "cjshopt dialect cjsh\ntrue " + op, "", flags=bash)
        native("quoted " + op, "echo '" + op + "'", op + "\n", flags=bash)

    for target, canonical in dialects.items():
        probe = 'cjshopt dialect status; echo "${POSIXLY_CORRECT-unset}"'
        if canonical != "posix":
            probe += "; cjshopt smart-cd status; shopt -p autocd extglob expand_aliases huponexit; :"
        direct = run(cjsh, ["--no-config", "--dialect", target], probe)
        check(target + " direct status", direct[1].splitlines()[:2],
              [canonical, "1" if canonical == "posix" else "unset"])
        for start in dialects:
            switched = run(cjsh, ["--no-config", "--dialect", start], "cjshopt dialect " + target + "\n" + probe)
            check(start + " to " + target, switched, direct)
    for dialect in dialects:
        for shebang in ("#!/bin/bash", "#!/usr/bin/env bash", "#!/usr/bin/env -S bash -e"):
            sources = ("file", "source", "cjsh", "cjsh_compound") if dialect == "cjsh" else ("file", "source")
            for source in sources:
                result = run(cjsh, ["--no-config", "--dialect", dialect],
                             shebang + "\ncjshopt dialect status\n", source)
                expected = (dialects[dialect] + "\n") * (2 if source == "source" else 1)
                check(dialect + " " + shebang + " " + source, result[:2], (0, expected))

    # Compatibility audit regression checks across dialects (Waves 1-5).
    native("posix rejects --posix -E", ":", "", 2, ("--posix", "-E"))
    native("posix rejects --posix -o errtrace", ":", "", 2, ("--posix", "-o", "errtrace"))
    native("runtime switch to posix disables errtrace and ERR trap",
           "set -E; trap 'echo ERR_LEAK' ERR; cjshopt dialect posix\n"
           "false; echo after", "after\n")
    native("runtime switch to posix disables DEBUG and RETURN traps",
           "trap 'echo DBG_LEAK' DEBUG; trap 'echo RET_LEAK' RETURN; "
           "cjshopt dialect posix >/dev/null\n"
           "f() { :; }; echo START; f; echo ok",
           "DBG_LEAK\nDBG_LEAK\nSTART\nok\n")
    native("runtime switch to posix keeps secure mode invariant",
           "cjshopt dialect posix\ncjshopt dialect cjsh\n"
           'printf "%s\\n" "${CJSH_HISTORY_FILE-unset}"', "unset\n",
           flags=("--secure",))
    native("EXIT_CODE writable and export -p round-trips",
           'EXIT_CODE=7; eval "$(export -p)"; printf "%s\\n" "$EXIT_CODE"', "7\n",
           flags=("--posix",))
    native("posix builtins do not hijack --help",
           'false --help; echo "f=$?"; echo --help; : --help', "f=1\n--help\n",
           flags=("--posix",))
    native("help topic prints builtin usage",
           "help shopt | head -n 1", "Usage: shopt [-pqsu] [-o] [OPTNAME ...]\n")
    native("help lists commands that treat --help as data",
           'help -- : true false echo test "[[" | grep "^Usage:"',
           "Usage: :\nUsage: true\nUsage: false\nUsage: echo [-neE] [STRING ...]\n"
           "Usage: test EXPRESSION\nUsage: [[ EXPRESSION ]]\n")
    native("help describes its own arguments", "help --help | head -n 1", "Usage: help [BUILTIN ...]\n")
    native("subshell resets traps while preserving trap inspection",
           'trap "echo H" USR1; t=$(trap); case "$t" in *USR1*) echo seen;; esac; '
           '(trap "echo SUB" USR1; sh -c \'kill -USR1 $PPID\')', "seen\nSUB\n",
           flags=("--posix",))
    native("empty command preserves command substitution exit status",
           '$(exit 7); echo $?; a=$(exit 9) >/dev/null; echo $?', "7\n9\n",
           flags=("--posix",))
    native("prefix assignments chain left to right",
           'A=old; A=foo B=$A sh -c \'printf "%s:%s\\n" "$A" "$B"\'; printf "%s\\n" "$A"',
           "foo:foo\nold\n", flags=("--posix",))
    native("local without value stays unset and shadows outer",
           'x=outer; f() { local x; printf "%s|" "${x-UNSET}"; x=inner; printf "%s|" "$x"; }; '
           'f; printf "%s\\n" "$x"', "UNSET|inner|outer\n", flags=bash)
    native("declare -a preserves existing array and converts scalar",
           'a=(x y); declare -a a; s=hello; declare -a s; '
           'printf "%s:%s:%s\\n" "${a[0]}" "${a[1]}" "${s[0]}"', "x:y:hello\n", flags=bash)
    native("local arrays keep element zero and reject changes of type",
           'f(){ local x=foo y=bar; declare -a x; declare -A y; declare -a x; declare -A y; '
           'declare -A x; echo $?; declare -a y; echo $?; echo "${x[0]}:${y[0]}"; }; f',
           "1\n1\nfoo:bar\n", flags=bash)
    native("a local nameref retains its target name after declare +n",
           'f(){ local v=one; local -n n=v; echo "${n@a}"; declare +n n; echo "$n"; }; f',
           "\nv\n", flags=bash)
    native("readonly accepts scalar and compound array values",
           'readonly -a x=one; readonly -A y="[k]=two"; readonly -A m=([k]=three); '
           'readonly -a a=(four five); echo "${x[0]}:${y[k]}:${m[k]}:${a[1]}"; declare -p y',
           'one::three:five\ndeclare -Ar y=([0]="[k]=two" )\n', flags=bash)
    native("a readonly array rejects another array value",
           'readonly -a a=(four five)\nreadonly -a a=(other)\necho $?\nexport a=(other)\necho $?\n'
           'echo "${a[0]}"', "1\n1\nfour\n", flags=bash)
    native("readonly without a value keeps the array type",
           'declare -A m; readonly -a m; declare -p m; declare -a a; readonly -A a; declare -p a',
           "declare -Ar m\ndeclare -ar a\n", flags=bash)
    native("export -n appends to a local without exporting it",
           'f(){ local V=old; export V=local; printenv V; export -n V+=new; '
           'echo "$V"; printenv V || echo absent; }; f', "local\nlocalnew\nabsent\n", flags=bash)
    native("BASH_REMATCH and read -a store bracket values literally",
           '[[ "[0]=x" =~ ^(\\[0\\]=x)$ ]]; printf "%s|" "${BASH_REMATCH[1]}"; '
           'read -a r <<< "[0]=y"; printf "%s\\n" "${r[0]}"', "[0]=x|[0]=y\n", flags=bash)
    native("DEBUG and RETURN traps preserve status and PIPESTATUS",
           "d=0; r=0; trap 'd=$((d+1)); true' DEBUG; "
           "f() { trap 'r=$((r+1)); true' RETURN; (exit 3); }; "
           'f; s=$?; printf "%s:%s\\n" "$s" "$((d>0 && r>0))"',
           "3:1\n", flags=bash)
    native("indirect prefix expansion and nameref array expansion",
           'PRE_A=1; PRE_B=2; a=(one two); declare -n ra="a[@]"; '
           'printf "<%s>" "${!PRE_@}" "$ra"; echo', "<PRE_A><PRE_B><one><two>\n", flags=bash)
    native("array transforms and anchored empty pattern replacement",
           'a=(x y); printf "<%s>" "${a[@]/#/p_}" "${a[@]/%/_s}" "${a[@]^}"; echo',
           "<p_x><p_y><x_s><y_s><X><Y>\n", flags=bash)
    native("input redirection command substitution",
           'f=$(mktemp); printf "hi\\n" >"$f"; printf "<%s>\\n" "$(< "$f")"; rm -f "$f"',
           "<hi>\n", flags=bash)
    native("export -n and += and readonly array/unset",
           'export V=a; export V+=b; printenv V; export -n V; '
           'printenv V || echo unexported; readonly RO_UNSET; '
           'printf "%s\\n" "${RO_UNSET-unset}"',
           "ab\nunexported\nunset\n", flags=bash)
    native("shopt glob and match options",
           'd=$(mktemp -d); cd "$d"; : > .h; : > Alpha; '
           'shopt -s nullglob dotglob nocaseglob nocasematch; '
           'set -- *.none; printf "%s|" "$#"; '
           'printf "%s|" alpha*; '
           '[[ ABC == +(a|b|c) ]] && echo ok; rm -rf "$d"',
           "0|Alpha|ok\n", flags=bash)
    native("array LHS subscript spaces nested brackets and single-eval compound arith",
           'a[1 + 1]=X; i=(0); a[i[0]]=Y; a[x=3]=Z; arr=(10 20); k=0; '
           'c=$(( arr[k++] += 5 )); '
           'printf "%s:%s:%s:%s:%s:%s:%s\\n" "${a[2]}" "${a[0]}" "${a[3]}" "$x" "$c" "$k" "${arr[0]}"',
           "X:Y:Z:3:15:1:15\n", flags=bash)
    native("brace expansion with quotes and before tilde",
           'HOME=/fakehome; printf "<%s>" {a,b}_"c" {\'x\',\'y\'} ~{/a,/b}; echo',
           "<a_c><b_c><x><y></fakehome/a></fakehome/b>\n", flags=bash)
    native("named FD redirection open write read close and failure rollback",
           'f=$(mktemp); exec {fd}>"$f"; echo ok >&$fd; exec {fd}>&-; '
           'exec {rfd}<"$f"; read line <&$rfd; exec {rfd}<&-; '
           'unset badfd; exec {badfd}>/nonexistent_cjsh_dir/f 2>/dev/null; '
           'printf "%s:%s:%s\\n" "$line" "$?" "${badfd-UNSET}"; rm -f "$f"',
           "ok:1:UNSET\n", flags=bash)
    native("command -p with readonly PATH and set +h",
           'PATH=/nonexistent; readonly PATH; command -p ls /dev/null >/dev/null && echo ok',
           "ok\n", flags=("--posix",))
    native("LC_ALL=C counts bytes in parameter length",
           'LC_ALL=C; s=$(printf "\\303\\251"); printf "%s\\n" "${#s}"',
           "2\n", flags=("--posix",))
    native("set +o prints reusable options and set -o vi/emacs toggles",
           'set -o vi; set -o emacs; set +o | grep -q "^set -o emacs$" && echo ok',
           "ok\n", flags=("--posix",))
    native("unset HOME is not synthesized into environment",
           'env -u HOME "$0" --no-config --posix -c \'printf "%s\\n" "${HOME-UNSET}"\'',
           "UNSET\n", flags=("--posix",))
    native("bash mode dash-c sets c flag in dollar-minus",
           'case $- in *c*) echo has_c;; esac',
           "has_c\n", flags=bash)
    native("bash mode readonly assignment aborts semicolon list but not next line",
           'readonly R=1; R=2; echo bad\necho next',
           "next\n", flags=bash)
    native("bash mode failglob aborts semicolon list",
           'shopt -s failglob; echo *.cjsh_no_such_match 2>/dev/null; echo bad',
           "", status=1, flags=bash)
    native("bash mode caller builtin reports stack frame",
           'inner() { caller 0; }; outer() { inner; }; outer | grep -q "outer" && echo ok',
           "ok\n", flags=bash)

    print(f"CJSH_TEST_COUNTS passed={total - failures} failed={failures} skipped=0")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
