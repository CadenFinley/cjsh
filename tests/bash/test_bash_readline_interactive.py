#!/usr/bin/env python3

# test_bash_readline_interactive.py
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

"""Exercise Bash Readline bindings and programmable completion in a live PTY."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "core"))
from pty_support import normalize_terminal_output
from test_agent_mode_interactive import COMMAND_OUTPUT_END, PROMPT_INPUT_START, Session


# Each key follows C-x.
READLINE_KEYS = {
    "a": "beginning-of-line",
    "b": "backward-char",
    "c": "clear-screen",
    "d": "delete-char",
    "e": "end-of-line",
    "f": "forward-char",
    "g": "abort",
    "h": "backward-delete-char",
    "i": "complete",
    "j": "accept-line",
    "k": "kill-line",
    "l": "redraw-current-line",
    "n": "next-history",
    "o": "forward-word",
    "p": "previous-history",
    "q": "self-insert",
    "r": "reverse-search-history",
    "t": "transpose-chars",
    "u": "unix-line-discard",
    "v": "backward-kill-line",
    "w": "unix-word-rubout",
    "x": "shell-expand-line",
    "y": "yank-last-arg",
    "z": "undo",
    "A": "beginning-of-history",
    "B": "backward-word",
    "D": "kill-word",
    "E": "end-of-history",
    "K": "backward-kill-word",
    "V": "vi-movement-mode",
    "X": "no-such-function",
}


def run_interactive_suite(binary: str, home: Path) -> tuple[int, int]:
    (home / "subd").mkdir()
    (home / "subd" / "file").write_text("ok\n")
    cgen = home / "cgen.sh"
    cgen.write_text("#!/bin/sh\nprintf 'cgen_%s_%s_%s\\n' \"$1\" \"$2\" \"$3\"\n")
    cgen.chmod(0o755)

    host_file = home / "hosts"
    host_file.write_text("10.0.0.1 onlyhost.example # comment\n")

    rc_lines = [
        "PS1='RLMARK> '",
        f"HOSTFILE='{host_file}'",
        "w_insert() {",
        '  READLINE_LINE="echo ${READLINE_LINE:0:READLINE_POINT}INSERTED${READLINE_LINE:READLINE_POINT}_M${READLINE_MARK}"',
        "  READLINE_POINT=0x7fffffff",
        "}",
        "w_mid() {",
        '  READLINE_LINE="echo A_B"',
        "  READLINE_POINT=7",
        "}",
        "w_chord() {",
        '  READLINE_LINE="echo CHORD_OK"',
        "  READLINE_POINT=13",
        "}",
        "w_vi_cmd() {",
        '  READLINE_LINE="echo VI_NORMAL_OK"',
        "  READLINE_POINT=17",
        "}",
        "bind -m emacs -x '\"\\C-t\": w_insert'",
        "bind -m emacs -x '\"\\C-g\": w_mid'",
        "bind -m emacs -x '\"\\C-x\\C-t\": w_chord'",
        "bind -m emacs '\"\\eg\": \"echo MACRO_OK\\C-m\"'",
        "bind -m emacs '\"\\C-z\": vi-editing-mode'",
        "bind -m vi-command '\"\\C-z\": emacs-editing-mode'",
        "bind -m vi-insert '\"\\C-z\": emacs-editing-mode'",
        "bind -m vi-command -x '\"\\C-t\": w_vi_cmd'",
        "mywcmd() { printf 'W:%s\\n' \"$*\"; }",
        "complete -W 'alpha apricot banana' mywcmd",
        "myfcmd() { printf 'F:%s|META:%s\\n' \"$*\" \"$LAST_COMP_META\"; }",
        "_myf_complete() {",
        '  LAST_COMP_META="${COMP_CWORD}:${COMP_TYPE}:${COMP_KEY}:${COMP_WORDS[1]}:${COMP_WORDS[2]}:${COMP_WORDS[3]}"',
        "  compopt -o nospace",
        "  COMPREPLY=(matched_val)",
        "}",
        "complete -F _myf_complete myfcmd",
        "myccmd() { printf 'C:%s\\n' \"$*\"; }",
        f"complete -C '{cgen}' myccmd",
        "mydcmd() { printf 'D:%s\\n' \"$*\"; }",
        "complete -o filenames -W 'subd' mydcmd",
        "myretry() { printf 'R:%s\\n' \"$*\"; }",
        "_retry_loader() { complete -W 'reloaded_ok' myretry; return 124; }",
        "complete -F _retry_loader myretry",
        "initcmd_ok() { printf 'INIT_OK\\n'; }",
        "complete -I -W 'initcmd_ok'",
        "emptycmd_ok() { printf 'EMPTY_OK\\n'; }",
        "complete -E -W 'emptycmd_ok'",
        "mydironly() { printf 'DIR:%s\\n' \"$*\"; }",
        "complete -o dirnames -W 'nomatch' mydironly",
        "bind -m emacs '\"\\eh\": beginning-of-line'",
        *(
            f"bind '\"\\C-x{key}\": {function}'"
            for key, function in READLINE_KEYS.items()
        ),
        "bind '\"\\C-xM\": \"\\C-xM\"'",
        "bind '\"\\C-xN\": \"\"'",
        "bind -x '\"\\C-x1\": CJSH_LINE=\"echo native\" CJSH_POINT=6'",
        "bind -x '\"\\C-x2\": READLINE_POINT=junk'",
        "bind -x '\"\\C-x3\": READLINE_POINT=5'",
        "bind -x '\"\\C-x4\": bind -r \"\\C-x4\"; READLINE_LINE=\"echo rebound_$((1+1))\"'",
        "words() { printf 'N:%s\\n' \"$#:$*\"; }",
        "_words() { COMPREPLY=(\"n$COMP_CWORD/${#COMP_WORDS[@]}/$COMP_POINT/$2/$3\"); compopt; }",
        "complete -o noquote -F _words words",
        "sorted() { printf 'S:%s\\n' \"$*\"; }",
        "complete -o default -W 'nomatch' sorted",
        "_bad() { return 124; }",
        "complete -F _bad looping",
        "looping() { printf 'L:%s\\n' \"$*\"; }",
        "complete -W '${unset_name?no value}' broken",
        "broken() { printf 'B:%s\\n' \"$*\"; }",
        "complete -D -W 'fallback_word'",
        "anycmd() { printf 'A:%s\\n' \"$*\"; }",
        "x='a   b'",
        "alias ll='echo LL'",
        "dump_line() {",
        '  printf \'%s\' "$?" >"$HOME/status"',
        '  printf \'%s|%s\' "$READLINE_POINT" "$READLINE_LINE" >"$HOME/expanded"',
        "  READLINE_LINE='echo DUMPED'",
        "  READLINE_POINT=11",
        "}",
        "bind -m emacs -x '\"\\C-x\\C-d\": dump_line'",
        "bind -m emacs '\"\\ee\": shell-expand-line'",
        "set_line() {",
        '  READLINE_LINE=$(cat "$HOME/line"; printf x)',
        "  READLINE_LINE=${READLINE_LINE%x}",
        "  READLINE_POINT=${#READLINE_LINE}",
        "}",
        "bind -m emacs -x '\"\\C-x\\C-l\": set_line'",
    ]
    (home / ".cjshrc").write_text("\n".join(rc_lines) + "\n")

    env = {
        "PATH": os.environ["PATH"],
        "LC_ALL": "C",
    }
    with patch.dict(os.environ, env, clear=True):
        session = Session(
            binary,
            str(home),
            cwd=str(home),
            prompt_vars=True,
            shell_args=("--dialect", "bash"),
        )

    passed = 0
    skipped = 0
    try:
        session.wait_for(PROMPT_INPUT_START, timeout=10)

        def check_segment(start: int, expected: bytes, label: str) -> None:
            nonlocal passed
            text = normalize_terminal_output(bytes(session.output[start:]))
            if expected not in text:
                raise AssertionError(
                    f"{label}: expected {expected!r} in {text[-1400:]!r}"
                )
            passed += 1

        def send_keys_and_wait(keys: bytes, expected: bytes, label: str) -> None:
            start = len(session.output)
            session.write(keys)
            session.wait_for_next_prompt(start)
            check_segment(start, expected, label)

        # 1. bind -x mutating READLINE_LINE, READLINE_POINT (hex clamp), READLINE_MARK.
        send_keys_and_wait(b"ab\x1b[D\x14\r", b"aINSERTEDb_M0", "bind -x insert and mark")

        # 2. bind -x positioning cursor mid-buffer via READLINE_POINT.
        send_keys_and_wait(b"\x07X\r", b"A_XB", "bind -x mid-line cursor point")

        # 3. Multi-key chord bind -x ("\C-x\C-t").
        send_keys_and_wait(b"\x18\x14\r", b"CHORD_OK", "bind -x multi-key chord")

        # 4. Macro replay via ic_push_raw_input ("\eg" -> "echo MACRO_OK\C-m").
        send_keys_and_wait(b"\x1bg", b"MACRO_OK", "bind macro replay")

        # 5. Vi mode switch via Readline function, Vi Normal mode bind -m vi-command, and return to Emacs.
        start = len(session.output)
        session.write(b"\x1a\x1b")
        session.wait_for_normalized(b"[NORMAL]", start=start)
        session.write(b"\x14\r")
        session.wait_for_next_prompt(start)
        check_segment(start, b"VI_NORMAL_OK", "bind vi-command keymap")

        start = len(session.output)
        session.write(b"\x1b")
        session.wait_for_normalized(b"[NORMAL]", start=start)
        session.write(b"\x1a\x14\r")
        session.wait_for_next_prompt(start)
        check_segment(start, b"INSERTED_M0", "bind return to emacs keymap")

        # 6. bind -r removes binding and restores unmapped key.
        start = len(session.output)
        session.run_command(b'bind -m emacs -r \'"\\C-g"\'; bind -X | grep -q "w_mid" || echo REMOVED_OK')
        check_segment(start, b"REMOVED_OK", "bind -r unbind")

        # 7. Readline variable live sync with set -o vi / emacs.
        start = len(session.output)
        session.run_command(
            b"bind 'set editing-mode vi'; set -o | grep -q '^vi[[:space:]]*on' && "
            b"bind 'set editing-mode emacs'; bind -v | grep -q 'set editing-mode emacs' && echo VAR_SYNC_OK"
        )
        check_segment(start, b"VAR_SYNC_OK", "bind variable live sync")

        # 8. Programmable completion -W.
        send_keys_and_wait(b"mywcmd b\t\r", b"W:banana", "complete -W")

        # 9. Programmable completion -F with COMP_WORDBREAKS, COMP_TYPE, COMP_KEY, and in-flight compopt -o nospace.
        send_keys_and_wait(
            b"myfcmd --opt=ma\tTAIL\r",
            b"F:--opt=matched_valTAIL|META:3:9:9:--opt:=:ma",
            "complete -F compopt and wordbreaks",
        )

        # 10. Programmable completion -C (receiving cmd, cur, prev arguments).
        send_keys_and_wait(b"myccmd pre\t\r", b"C:cgen_myccmd_pre_myccmd", "complete -C")

        # 11. Programmable completion -o filenames appends trailing '/' on directories without space.
        send_keys_and_wait(b"mydcmd su\tfile\r", b"D:subd/file", "complete -o filenames")

        # The option hostcomplete completes a host name after @.
        send_keys_and_wait(b"echo H:me@only\t\r", b"H:me@onlyhost.example", "hostcomplete")
        session.run_command(b"shopt -u hostcomplete")
        send_keys_and_wait(b"echo H:me@only\t:\r", b"H:me@only:", "hostcomplete off")

        # 12. Dynamic completion retry on exit status 124.
        send_keys_and_wait(b"myretry rel\t\r", b"R:reloaded_ok", "complete status 124 retry")

        # 13. Initial command completion (-I) and empty-line completion (-E).
        send_keys_and_wait(b"initc\t\r", b"INIT_OK", "complete -I")
        send_keys_and_wait(b"\t\r", b"EMPTY_OK", "complete -E")

        # 14. Readline function binding (\eh -> beginning-of-line) and -o dirnames fallback.
        send_keys_and_wait(b"tail\x1bhecho \r", b"tail", "bind beginning-of-line function")
        send_keys_and_wait(b"mydironly su\t\r", b"DIR:subd/", "complete -o dirnames fallback")

        # 15. Every Readline function edits the line as Readline describes it.
        x = b"\x18"
        for keys, expected, label in (
            (b"cho one" + x + b"ae" + x + b"e two\r", b"one two", "line ends"),
            (b"echo ac" + x + b"bb\r", b"abc", "backward-char"),
            (b"echo abXc" + x + b"b" + x + b"b" + x + b"d\r", b"abc", "delete-char"),
            (b"echo ac" + x + b"b" + x + b"b" + x + b"fb\r", b"abc", "forward-char"),
            (b"echo keep" + x + b"g_it\r", b"keep_it", "abort"),
            (b"echo abcX" + x + b"h" + x + b"j", b"abc", "delete backward and accept-line"),
            (b"echo abcXY" + x + b"b" + x + b"b" + x + b"k\r", b"abc", "kill-line"),
            (b"echo drawn" + x + b"l" + x + b"c\r", b"drawn", "redraw and clear"),
            (b"echo one two" + x + b"B1" + x + b"o3\r", b"one1 3two", "word moves"),
            (b"echo last_arg\r", b"last_arg", "history entry"),
            (x + b"p" + x + b"p" + x + b"n_2\r", b"last_arg_2", "history moves"),
            (b"echo Z" + x + b"y\r", b"Zlast_arg_2", "yank-last-arg"),
            (b"echo ab" + x + b"b" + x + b"t\r", b"ba", "transpose-chars"),
            (b"junk" + x + b"uecho clean\r", b"clean", "unix-line-discard"),
            (b"junk" + x + b"vecho clean2\r", b"clean2", "backward-kill-line"),
            (b"echo a b/c" + x + b"wd\r", b"a d", "unix-word-rubout"),
            (b"echo a bcd" + x + b"Ke\r", b"ae", "backward-kill-word"),
            (b"echo one two" + x + b"B" + x + b"Dx\r", b"onex", "kill-word"),
            (b"echo undone" + x + b"u" + x + b"z\r", b"undone", "undo"),
            (b"echo $((40+2))_$PS4" + x + b"x\r", b"42_+", "shell-expand-line"),
            (b"echo $((40+2)) > ran; touch ran | tee ran & touch ran" + x + b"x\x15"
             b"wait; ls ran || echo NOT\"\"_RUN\r", b"NOT_RUN", "expansion runs no command"),
            (b"echo ${unset_name?no value}" + x + b"x\x15echo sti\"\"ll\r", b"still",
             "expansion with an error"),
            (x + b"4\r", b"rebound_2", "a command that removes its own binding"),
            (x + b"x" + b"echo empty\r", b"empty", "expand an empty line"),
            (b"cho mid" + x + b"Ae" + x + b"E_end\r", b"mid_end", "input ends"),
            (x + b"rlast_arg_2\r\r", b"last_arg_2", "history search"),
            (b"echo loop" + x + b"M" + b"\r", b"loop", "macro that repeats itself"),
            (b"echo none" + x + b"N\r", b"none", "empty macro"),
            (b"ab" + x + b"1X\r", b"nXative", "CJSH_LINE and CJSH_POINT"),
            (b"echo point" + x + b"2_end\r", b"point_end", "invalid READLINE_POINT"),
            (b"echo point" + x + b"3a_\r", b"a_point", "READLINE_POINT without a new line"),
            (b"echo vi" + x + b"V", None, "vi-movement-mode"),
        ):
            if expected is None:
                start = len(session.output)
                session.write(keys)
                session.wait_for_normalized(b"[NORMAL]", start=start)
                session.write(b"A_ok\r")
                session.wait_for_next_prompt(start)
                check_segment(start, b"vi_ok", label)
                session.run_command(b"set -o emacs")
            else:
                send_keys_and_wait(keys, expected, label)

        # 16. Completion word splitting, options, and failures.
        for keys, expected, label in (
            (b"words a\\ b \"c d\" 'e f' \t\r", b"n4/5/23//e f", "quoted words"),
            (b"words x=\t\r", b"n3/4/8//=", "cursor after a word break"),
            (b"words ab cd\x1b[D\x1b[D\x1b[D\t\r", b"n1/3/8/ab/words", "cursor in a word"),
            (b"true; A=1 words ab\t\r", b"n1/2/8/ab/words", "command after a separator"),
            (b"echo $(words ab\t)\r", b"n1/2/8/ab/words", "command in a substitution"),
            (b"words ab | cat" + b"\x1b[D" * 6 + b"\t\r", b"n1/2/8/ab/words", "command before a pipe"),
            (b"sorted sub\t\r", b"S:subd", "default files"),
            (b"looping a\tb\r", b"L:ab", "completion that always retries"),
            (b"broken a\tb\r", b"B:ab", "completion with an expansion error"),
            (b"anycmd fall\t\r", b"A:fallback_word", "default specification"),
            (b"shopt -u progcomp\r", b"", "progcomp off"),
            (b"anycmd fall\t\r", b"A:fall", "no programmable completion"),
            (b"shopt -s progcomp\r", b"", "progcomp on"),
        ):
            send_keys_and_wait(keys, expected, label)

        # 17. The history builtin uses the entries of the editor and keeps the saved file.
        for keys, expected, label in (
            (b"echo hist_a\r", b"hist_a", "history entry"),
            (b"history 1 | sed 's/hist/HIST/'\r", b"echo HIST_a", "history lists typed lines"),
            (b"history -w; history | sed -n 's/echo hist_a/KE&/p'\r", b"KEecho hist_a",
             "history -w keeps the entries"),
            (b"history -w saved; sed -n 's/^echo hist_a/SA&/p' saved\r", b"SAecho hist_a",
             "history -w FILE"),
            (b"echo 'echo from_file' > extra; history -r extra; history | sed -n 's/from_f/FROM_F/p'\r",
             b"FROM_File", "history -r FILE"),
            (b"history -a added; sed -n 's/^echo hist_a/AD&/p' added\r", b"ADecho hist_a", "history -a FILE"),
            (b"history -s gone1; history -s gone2; history -d -2--1;"
             b" history | grep -c '  gone' | sed 's/^/left/'\r", b"left0", "history -d with a range"),
            (b"read -e -i text v; echo st$?\r", b"st1", "read with initial text"),
        ):
            send_keys_and_wait(keys, expected, label)

        # 18. shell-expand-line expands the line as one word, as bash does. It expands
        # aliases and does not run the commands or redirections of the line.
        def check_expand_line(keys: bytes, expected: str, label: str) -> None:
            nonlocal passed
            send_keys_and_wait(keys + b"\x1be\x18\x04\r", b"DUMPED", label)
            dumped = (home / "expanded").read_text()
            if dumped != expected or (home / "CANARY").exists():
                raise AssertionError(f"{label}: expected {expected!r}, got {dumped!r}")
            passed += 1

        line = "echo a b a   b ~ hi g*; : > CANARY && echo LL | cat # a b"
        check_expand_line(
            b'echo $x "$x" ~ $(echo hi) g*; : > CANARY && ll | cat # $x',
            f"{len(line)}|{line}",
            "shell-expand-line at the end of the line",
        )
        check_expand_line(
            b"echo $x tail\x01" + b"\x06" * 6, "6|echo a b tail", "shell-expand-line cursor"
        )
        check_expand_line(b"echo $x tail\x01" + b"\x06" * 5, "6|echo a b tail", "shell-expand-line word")

        # 19. As in bash, an expansion error discards the line, sets $? to 1, and goes to
        # stderr. $? is the status of the last command substitution. An unclosed quote loses
        # its last character. set_line puts the line in the buffer without brace insertion.
        session.run_command(b'exec 7>&2 2>"$HOME/err"')

        def check_expand_text(line: str, expected: str, status: str | None, error: str, label: str) -> None:
            nonlocal passed
            (home / "line").write_text(line)
            (home / "err").write_text("")
            start = len(session.output)
            send_keys_and_wait(b"\x18\x0c\x1be\x18\x04\r", b"DUMPED", label)
            dumped = (home / "expanded").read_text()
            got_status = (home / "status").read_text()
            errors = (home / "err").read_text()
            screen = normalize_terminal_output(bytes(session.output[start:]))
            if (
                dumped != expected
                or (status is not None and got_status != status)
                or (error and error not in errors)
                or (not error and errors)
                or (error and error.encode() in screen)
            ):
                raise AssertionError(
                    f"{label}: expected {expected!r} status {status!r} error {error!r}, "
                    f"got {dumped!r} status {got_status!r} error {errors!r}"
                )
            passed += 1

        check_expand_text("echo $((1/0)) x", "0|", "1", "Division by zero", "shell-expand-line arithmetic error")
        check_expand_text("echo ${zz?msg} x", "0|", "1", "zz: msg", "shell-expand-line ${name?word} error")
        session.run_command(b"set -u")
        check_expand_text("echo $zz x", "0|", "1", "zz: parameter not set", "shell-expand-line set -u error")
        session.run_command(b"set +u")
        check_expand_text(
            "echo ${x", "0|", "1", "unterminated parameter expansion", "shell-expand-line unclosed expansion"
        )
        check_expand_text("echo $x $(exit 7)", "9|echo a b ", "7", "", "shell-expand-line substitution status")
        check_expand_text('echo "a$x', "7|echo a$", None, "", "shell-expand-line unclosed quote")
        check_expand_text('echo $"ab" x', "9|echo ab x", None, "", "shell-expand-line $\"...\"")
        check_expand_text(
            "echo !zzzq $x", "14|echo !zzzq a b", None, "", "shell-expand-line history error"
        )
        # Bash 5.3 gives these results.
        for line, expanded in (
            ("echo 'a' 'b", "echo a "),
            ("echo \"a\\", "echo a"),
            ("echo $'a b", "echo $a b"),
            ("echo $'a' 'b", "echo a "),
            ("echo $\"ab $x", "echo $ab a   b"),
            ("echo a\\", "echo a"),
            ("echo `echo hi`x", "echo hix"),
            ("echo \"$x\" \"", "echo a   b "),
            ("echo <(:) y", "echo /dev/fd/63 y"),
            ("echo a\nb", "echo a\nb"),
            ("echo ((1+2)) $((1+2))", "echo ((1+2)) 3"),
            ("echo [[ a ]] a=(1 $x)", "echo [[ a ]] a=(1 a b)"),
            ("echo # $x 'b", "echo # a b "),
            ("ll 'a", "echo LL "),
            ("for i in $x; do :; done", "for i in a b; do :; done"),
            ("x=$x y=\"$x\"", "x=a b y=a   b"),
        ):
            check_expand_text(line, f"{len(expanded)}|{expanded}", None, "", f"shell-expand-line {line!r}")
        for line in ("echo `echo hi", 'echo "$(echo hi', 'echo "${x', 'echo "`echo', "echo <(echo", "echo $((1+2"):
            check_expand_text(line, "0|", "1", "syntax error", f"shell-expand-line {line!r}")
        session.run_command(b"exec 2>&7 7>&-")

        # 20. Real-world fzf --bash integration (when fzf is available).
        if shutil.which("fzf"):
            start = len(session.output)
            session.run_command(
                b'eval "$(fzf --bash)" && bind -X | grep -q "fzf-file-widget" && '
                b'complete -p fzf | grep -q "_fzf_opts_completion" && echo FZF_LOAD_OK'
            )
            text = normalize_terminal_output(bytes(session.output[start:]))
            if b"FZF_LOAD_OK" not in text or b"cjsh:" in text:
                raise AssertionError(f"fzf --bash load failed: {text[-1400:]!r}")
            passed += 1

            # Exercise fzf's real Ctrl-T widget with a stubbed selector so no interactive TUI blocks.
            session.run_command(b"__fzf_select__() { printf 'picked.txt '; }")
            send_keys_and_wait(b"echo \x14\r", b"picked.txt", "fzf Ctrl-T widget")

            # Exercise fzf's real _fzf_opts_completion via Tab.
            session.run_command(b"fzf() { printf 'FZF_OPT:%s\\n' \"$*\"; }")
            send_keys_and_wait(b"fzf --heig\t\r", b"FZF_OPT:--height", "fzf Tab completion")
        else:
            skipped += 1
    finally:
        session.close()

    return passed, skipped


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <cjsh-binary>", file=sys.stderr)
        return 2
    binary = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="cjsh-bash-readline-") as tmp:
        passed, skipped = run_interactive_suite(binary, Path(tmp).resolve())
    print(f"CJSH_TEST_COUNTS passed={passed} failed=0 skipped={skipped}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
