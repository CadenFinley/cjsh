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
CASES_FILE="$WORK_DIR/cases.bin"
: >"$CASES_FILE"

# check DIALECT DESCRIPTION SCRIPT STATUS STDOUT [STDERR [FILES [C_STATUS]]]
# An empty STDERR requires empty stderr. '*' accepts any stderr. Otherwise stderr
# must contain STDERR.
# FILES, when given, is the sorted list of new files in the work directory.
check() {
    printf '%s\000%s\000%s\000%s\000%s\000%s\000%s\000%s\000' \
        "$1" "$2" "$3" "$4" "$5" "${6:-}" "${7:-}" "${8:-$4}" >>"$CASES_FILE"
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
    # 5.2: a single command after a compound command loses its trailing ';'.
    check "$dialect" 'command after a for loop' \
        'for i in 1; do :; done; touch target;' 0 '' '' 'target '
    check "$dialect" 'command after a while loop' \
        'while false; do :; done; touch target;' 0 '' '' 'target '
    check "$dialect" 'command after a loop in a function' \
        'f() { for i in 1; do :; done; touch target; }; f' 0 '' '' 'target '
    check "$dialect" 'command after a loop in a subshell' \
        '( for i in 1; do :; done; touch target; )' 0 '' '' 'target '
    check "$dialect" 'echo after a while loop in a function' \
        'f() { while false; do :; done; echo "end=1"; }; f' 0 'end=1'
    check "$dialect" 'getopts loop in a function' \
        'f() { while getopts ab: o; do echo "$o:$OPTARG"; done; echo "ind=$OPTIND"; }; f -a -b val rest' \
        0 'a:
b:val
ind=4'
    # A failed command in a one-line body or list does not stop the commands after it.
    check "$dialect" 'commands after fi run after a failure' \
        'if true; then :; fi; false; echo after' 0 after
    check "$dialect" 'a one-line if body runs after a failure' \
        'if true; then false; echo y; fi' 0 y
    check "$dialect" 'a one-line case body runs after a failure' \
        'case a in a) false; echo x;; esac' 0 x
    # 5.3: commands after esac run.
    check "$dialect" 'command after esac' \
        'case a in a) echo in-case;; esac; echo after-case' 0 'in-case
after-case'
    check "$dialect" 'command after esac in a function' \
        'f() { case a in a) echo in-case;; esac; echo after-case; }; f' 0 'in-case
after-case'
    check "$dialect" 'command after esac in a subshell' \
        '( case a in a) echo in-case;; esac; echo after; )' 0 'in-case
after'
    check "$dialect" 'command after esac on its own line' \
        'case a in
a) echo in-case;;
esac; echo after-case' 0 'in-case
after-case'
    check "$dialect" 'status of the case command before the next command' \
        'case a in a) false;; esac; echo "st=$?"' 0 'st=1'
    # 5.4: a pipe after done, fi, or esac connects the whole compound command.
    check "$dialect" 'for loop piped to a command' \
        'for i in 1 2; do echo $i; done | sed s/^/P:/' 0 'P:1
P:2'
    check "$dialect" 'loop output goes through the pipe in order' \
        'for i in 3 1 2; do echo $i; done | sort' 0 '1
2
3'
    check "$dialect" 'endless loop ends when the reader exits' \
        'while :; do echo y; done | head -1' 0 y
    check "$dialect" 'until loop piped to a command' \
        'n=0; until [ $n -ge 2 ]; do n=$((n+1)); echo $n; done | tr 12 ab' 0 'a
b'
    check "$dialect" 'if block piped to a command' \
        'if true; then echo a; fi | tr a b' 0 b
    check "$dialect" 'the pipe reader does not read the rest of the script' \
        'if true; then echo a; fi | cat
echo next' 0 'a
next'
    check "$dialect" 'multi-line loop piped to a command' \
        'for i in 1 2; do
echo $i
done | sed s/^/P:/
echo end' 0 'P:1
P:2
end'
    check "$dialect" 'pipeline after a loop runs in a subshell' \
        'x=0; for i in 1; do x=1; done | cat; echo "x=$x"' 0 'x=0'
    check "$dialect" 'case piped to a command' \
        'case x in x) echo a;; esac | tr a b' 0 b
    check "$dialect" 'command after a piped case' \
        'case a in a) echo yes;; esac | cat; echo after' 0 'yes
after'
    # 5.5: break and continue with a count that is not a number end the script.
    # bash exits with status 2. The Oils case loop#251 keeps status 1 in POSIX mode.
    if [ "$dialect" = native ]; then word_status=2; else word_status=1; fi
    check "$dialect" 'break with a word ends the script' \
        'x=oops; while true; do echo hi; break $x; sleep 0.1; done; echo after=$?' \
        "$word_status" hi 'oops: numeric argument required'
    check "$dialect" 'continue with a word ends the script' \
        'for i in 1 2; do echo $i; continue x; echo no; done; echo after=$?' \
        "$word_status" 1 'x: numeric argument required'
    if [ "$dialect" = native ]; then
        check "$dialect" 'break 0 leaves the loops with status 1' \
            'for i in 1 2; do echo $i; break 0; echo no; done; echo after=$?' \
            0 '1
after=1' 'loop count out of range'
    else
        check "$dialect" 'break 0 ends the script' \
            'for i in 1 2; do echo $i; break 0; echo no; done; echo after=$?' \
            2 1 'loop count out of range'
    fi
    # 5.6: set takes the name of o in a flag cluster from the next argument.
    check "$dialect" 'set -eo pipefail' \
        'set -eo pipefail; false | true; echo st=$?' 1 ''
    check "$dialect" 'set -euo pipefail' \
        'set -euo pipefail; echo ok' 0 ok
    check "$dialect" 'set -o NAME then positional parameters' \
        'set -o errexit a b c; echo "$@"' 0 'a b c'
    check "$dialect" 'an invalid flag changes no options' \
        'command set -euZ; [ $? -ne 0 ] && echo failed
case $- in *e*|*u*) echo changed ;; *) echo unchanged ;; esac' 0 'failed
unchanged' "'-Z' not supported"
    check "$dialect" 'an invalid option name changes no options' \
        'command set -e -o bogus; [ $? -ne 0 ] && echo failed
case $- in *e*) echo changed ;; *) echo unchanged ;; esac' 0 'failed
unchanged' "'bogus' not supported"
    # 5.7: a non-interactive shell stops a script after a fatal error (decision D1).
    check "$dialect" 'set -e stops the script' \
        'set -e
false
echo NO' 1 ''
    check "$dialect" 'set -e stops the script after a one-line if' \
        'set -e; if true; then false; echo NO; fi; echo NO' 1 ''
    check "$dialect" 'set -e stops the script inside a loop' \
        'set -e; for i in 1 2; do false; echo NO; done; echo NO' 1 ''
    if [ "$dialect" = native ]; then
        unset_status=1 unset_c_status=127
    else
        unset_status=2 unset_c_status=2
    fi
    check "$dialect" 'set -u stops the script' \
        'set -u; echo before; echo $x; echo after' "$unset_status" before 'x: parameter not set' '' \
        "$unset_c_status"
    check "$dialect" 'set -u stops the script for a braced parameter' \
        'set -u; echo before; echo ${x}; echo after' "$unset_status" before 'x: parameter not set' '' \
        "$unset_c_status"
    for expansion in '${x#y}' '${x##y}' '${x%y}' '${x%%y}' '$((x))' '$((x += 1))'; do
        check "$dialect" "set -u rejects an unset variable in $expansion" \
            "unset x; set -u; echo \"$expansion\"; echo after" "$unset_status" '' \
            'x: parameter not set' '' "$unset_c_status"
    done
    check "$dialect" 'set -u accepts empty values in patterns and arithmetic' \
        'set -u; x=; echo "<${x#y}><${x%%y}>:$((x))"' 0 '<><>:0'
    check "$dialect" 'set -u permits arithmetic assignment and ignores unused operands' \
        'unset x; set -u; echo "$((1 || x)):$((x = 3)):$x"' 0 '1:3:3'
    check "$dialect" 'plain arithmetic assignment skips the previous expression' \
        'x="y++"; y=0; echo "$((x = 4)):$y"' 0 '4:0'
    check "$dialect" 'set -u accepts empty and special parameters' \
        'set -u; x=; : "${x}" "${@}" "${*}" "${-}"; echo reached' 0 reached
    check "$dialect" 'set -u stops the script from a function' \
        'set -u; f() { echo in; echo $x; echo f-after; }; f; echo after' "$unset_status" in \
        'x: parameter not set' '' "$unset_c_status"
    check "$dialect" 'set -u ends only a command substitution' \
        'set -u; x=$(echo $y; echo sub-after); echo "after [$x]"' 0 'after []' \
        'y: parameter not set'
    check "$dialect" '${name?word} stops the script' \
        'echo before; echo ${x?boom}; echo after' "$unset_status" before 'boom' '' "$unset_c_status"
    check "$dialect" '${name?word} preserves a numeric suffix in the error message' \
        'unset x; echo "${x?boom:137}"; echo after' "$unset_status" '' 'x: boom:137' '' \
        "$unset_c_status"
    check "$dialect" '${name:?word} stops the script for an empty value' \
        'x=; echo before; echo ${x:?boom}; echo after' "$unset_status" before 'boom' '' \
        "$unset_c_status"
    check "$dialect" 'set -u stops only a subshell' \
        'set -u; (echo $y); echo "sub=$?"' 0 "sub=$unset_status" 'y: parameter not set'
    check "$dialect" 'set -u reports the substitution status' \
        'set -u; x=$(echo $y); echo "sub=$?"' 0 "sub=$unset_status" 'y: parameter not set'
    check "$dialect" '${name?word} stops only a subshell' \
        '(echo ${y?boom}); echo "sub=$?"' 0 "sub=$unset_status" 'boom'
    check "$dialect" '${name?word} reports the substitution status' \
        'x=$(echo ${y?boom}); echo "sub=$?"' 0 "sub=$unset_status" 'boom'
    check "$dialect" 'errexit ignores a failed && list in a one-line if body' \
        'set -e; if true; then false && true; fi; echo reached' 0 reached
    check "$dialect" 'errexit ignores a failed && list in a brace group' \
        'set -e; { false && true; }; echo reached' 0 reached
    check "$dialect" 'errexit ignores a negated command in a brace group' \
        'set -e; { ! true; }; echo reached' 0 reached
    check "$dialect" 'errexit ignores a failed && list in nested brace groups' \
        'set -e; { { false && true; }; }; echo reached' 0 reached
    check "$dialect" 'errexit stops after a failed final command in a brace group' \
        'set -e; { true && false; }; echo NO' 1 ''
    check "$dialect" 'errexit stops after a failed command in a brace group' \
        'set -e; { false; }; echo NO' 1 ''
    check "$dialect" 'errexit stops after a failed function in a brace group' \
        'f() { false; }; set -e; { f; }; echo NO' 1 ''
    check "$dialect" 'errexit stops after a failed OR list in a brace group' \
        'set -e; { false || false; }; echo NO' 1 ''
    check "$dialect" 'errexit ignores a negated pipeline' \
        'set -e; ! false | false | true; ! true | true | false; echo reached' 0 reached
    check "$dialect" 'a syntax error stops the script' \
        'echo hi; while
echo status=$?' 2 hi 'syntax error'
    # 5.8: exit leaves a script that has a background job.
    check "$dialect" 'exit with a background job' \
        'sleep 1 &
exit 3
echo NOT-REACHED' 3 '' '*'
    check "$dialect" 'exit in a background subshell' \
        'for i in 1 2 3 4; do (exit $((i+10))) & wait $!; echo $?; done' 0 '11
12
13
14' '*'
    # 5.10: the ERR trap (decision D7). POSIX mode rejects it, as dash does.
    if [ "$dialect" = native ]; then
        check native 'set -u accepts missing array joins' \
            'set -u; a=(); : "${a[@]}" "${missing[@]}"; echo reached' 0 reached
        err_check() {
            check native "ERR trap: $1" "trap 'echo ERR:\$?' ERR; $1" 0 "$2"
        }
        err_check 'false; echo after' 'ERR:1
after'
        err_check 'if true; then false; fi; echo after' 'ERR:1
after'
        err_check 'f() { false; echo in-f; }; f; echo after' 'in-f
after'
        err_check 'set -E; f() { false; echo in-f; }; f; echo after' 'ERR:1
in-f
after'
        err_check 'set -E; (false; echo in-sub); echo after' 'ERR:1
in-sub
after'
        err_check 'x=$(false); echo after' 'ERR:1
after'
        err_check 'set -E; x=$(false; echo in-sub); echo "after $x"' 'after ERR:1
in-sub'
        err_check '{ false; }; echo after' 'ERR:1
after'
        err_check 'for i in 1; do { false; }; done; echo after' 'ERR:1
after'
        err_check '{ false; } || echo recovered; echo after' 'recovered
after'
        err_check 'set -E; x=$(false); echo "x=$x"; echo after' 'ERR:1
x=ERR:1
after'
        err_check 'false | true; echo after' after
        err_check 'true | false; echo after' 'ERR:1
after'
        err_check '! true; echo after' after
        err_check 'false && true; echo after' after
        err_check 'true && false; echo after' 'ERR:1
after'
        err_check 'false || false; echo after' 'ERR:1
after'
        err_check 'if false; then :; fi; echo after' after
        err_check 'while false; do :; done; echo after' after
        err_check 'until true; do :; done; echo after' after
        err_check 'for i in 1 2; do false; done; echo after' 'ERR:1
ERR:1
after'
        err_check 'case a in a) false;; esac; echo after' 'ERR:1
after'
        err_check 'case a in a) false;; esac || echo recovered; echo after' 'recovered
after'
        err_check 'f() { return 3; }; f; echo after' 'ERR:3
after'
        err_check 'trap - ERR; false; echo after' after
        check native 'ERR trap runs before errexit' \
            "trap 'echo ERR:\$?' ERR; set -e; false; echo after" 1 'ERR:1'
        check native 'set -Eeuo pipefail turns on errtrace' \
            'set -Eeuo pipefail; echo ok; case $- in *E*) echo errtrace ;; esac' 0 'ok
errtrace'
    else
        check posix 'ERR trap is rejected' \
            "trap 'echo ERRTRAP' ERR; echo st=\$?; false; echo after" 0 'st=1
after' 'ERR: bad trap'
        check posix 'set -E is rejected and changes no options' \
            'command set -Eeuo pipefail; [ $? -ne 0 ] && echo failed
case $- in *e*|*u*) echo changed ;; *) echo unchanged ;; esac' 0 'failed
unchanged' "'-E' not supported"
    fi
    # 5.9: status 130 from a command is an ordinary status.
    check "$dialect" 'exit 130 from a child' \
        'sh -c "exit 130"; echo after $?' 0 'after 130'
    check "$dialect" 'a child that SIGINT killed' \
        "sh -c 'kill -INT \$\$'; echo after \$?" 0 'after 130'
    check "$dialect" 'status 130 in a loop' \
        'for i in 1 2; do sh -c "exit 130"; echo in-$i; done; echo after' 0 'in-1
in-2
after'
    check "$dialect" 'status 130 in a function' \
        'f() { sh -c "exit 130"; echo in $?; }; f; echo after' 0 'in 130
after'
    check "$dialect" 'SIGINT to the shell still stops the script' \
        'f() { kill -INT $$; echo in-f; }; f; echo after' 130 ''
done

python3 - "$CJSH_PATH" "$WORK_DIR" "$CASES_FILE" <<'PY'
import concurrent.futures
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys

cjsh_path = sys.argv[1]
work_dir = Path(sys.argv[2])
raw_fields = Path(sys.argv[3]).read_bytes().split(b"\x00")
if raw_fields and raw_fields[-1] == b"":
    raw_fields.pop()
if len(raw_fields) % 8 != 0:
    raise SystemExit(f"Malformed case manifest: {len(raw_fields)} fields")

fields = [item.decode("utf-8", errors="surrogateescape") for item in raw_fields]
tasks = []
for case_index in range(0, len(fields), 8):
    dialect, desc, script, exp_status, exp_out, exp_err, exp_files, exp_c_status = (
        fields[case_index : case_index + 8]
    )
    for mode in ("c", "file", "stdin"):
        tasks.append(
            (
                len(tasks),
                dialect,
                mode,
                desc,
                script,
                int(exp_c_status if mode == "c" else exp_status),
                exp_out,
                exp_err,
                exp_files,
            )
        )


def run_task(task):
    (
        idx,
        dialect,
        mode,
        desc,
        script,
        mode_status,
        expected_output,
        expected_error,
        expected_files,
    ) = task
    case_root = work_dir / f"case_{idx}"
    case_dir = case_root / "cwd"
    home_dir = case_dir / ".home"
    home_dir.mkdir(parents=True)
    script_file = case_root / "script"
    script_file.write_text(script + "\n", encoding="utf-8", errors="surrogateescape")
    stdout_file = case_root / "stdout"
    stderr_file = case_root / "stderr"

    argv = [cjsh_path, "--no-source"]
    if dialect == "posix":
        argv.append("--posix")
    if mode == "c":
        argv.extend(["-c", script])
    elif mode == "file":
        argv.append(str(script_file))

    env = os.environ.copy()
    env["HOME"] = str(home_dir)

    stdin_handle = (
        script_file.open("rb") if mode == "stdin" else None
    )
    try:
        with stdout_file.open("wb") as out_f, stderr_file.open("wb") as err_f:
            process = subprocess.Popen(
                argv,
                cwd=case_dir,
                env=env,
                stdin=stdin_handle if stdin_handle is not None else subprocess.DEVNULL,
                stdout=out_f,
                stderr=err_f,
                start_new_session=True,
            )
            try:
                rc = process.wait(timeout=10)
                status = 128 - rc if rc < 0 else rc
            except subprocess.TimeoutExpired:
                status = 142
            finally:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except OSError:
                    pass
                if process.poll() is None:
                    process.wait()
    finally:
        if stdin_handle is not None:
            stdin_handle.close()

    output = stdout_file.read_text(encoding="utf-8", errors="surrogateescape").rstrip("\n")
    diagnostic = stderr_file.read_text(encoding="utf-8", errors="surrogateescape").rstrip("\n")
    files = "".join(
        f"{name} " for name in sorted(os.listdir(case_dir)) if not name.startswith(".")
    )
    shutil.rmtree(case_root, ignore_errors=True)

    ok = status == mode_status and output == expected_output
    if expected_error == "*":
        pass
    elif expected_error == "":
        if diagnostic != "":
            ok = False
    elif expected_error not in diagnostic:
        ok = False
    if expected_files and files != expected_files:
        ok = False

    if ok:
        return True, f"PASS: {dialect} {mode}: {desc}"
    return (
        False,
        f"FAIL: {dialect} {mode}: {desc} (status {status}, expected {mode_status})\n"
        f"Expected stdout: <{expected_output}>\n"
        f"Actual stdout: <{output}>\n"
        f"Stderr: <{diagnostic}>\n"
        f"Files: <{files}>",
    )


max_workers = min(4, os.cpu_count() or 2)
passed = 0
failed = 0
with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as pool:
    for ok, message in pool.map(run_task, tasks):
        print(message)
        if ok:
            passed += 1
        else:
            failed += 1

print(f"Passed: {passed}")
print(f"Failed: {failed}")
raise SystemExit(0 if failed == 0 else 1)
PY
