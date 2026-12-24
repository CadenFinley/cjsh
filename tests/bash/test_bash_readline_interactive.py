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


def run_interactive_suite(binary: str, home: Path) -> tuple[int, int]:
    (home / "subd").mkdir()
    (home / "subd" / "file").write_text("ok\n")
    cgen = home / "cgen.sh"
    cgen.write_text("#!/bin/sh\nprintf 'cgen_%s_%s_%s\\n' \"$1\" \"$2\" \"$3\"\n")
    cgen.chmod(0o755)

    rc_lines = [
        "PS1='RLMARK> '",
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

        # 12. Dynamic completion retry on exit status 124.
        send_keys_and_wait(b"myretry rel\t\r", b"R:reloaded_ok", "complete status 124 retry")

        # 13. Initial command completion (-I) and empty-line completion (-E).
        send_keys_and_wait(b"initc\t\r", b"INIT_OK", "complete -I")
        send_keys_and_wait(b"\t\r", b"EMPTY_OK", "complete -E")

        # 14. Readline function binding (\eh -> beginning-of-line) and -o dirnames fallback.
        send_keys_and_wait(b"tail\x1bhecho \r", b"tail", "bind beginning-of-line function")
        send_keys_and_wait(b"mydironly su\t\r", b"DIR:subd/", "complete -o dirnames fallback")

        # 15. Real-world fzf --bash integration (when fzf is available).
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
