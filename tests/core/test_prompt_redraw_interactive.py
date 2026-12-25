#!/usr/bin/env python3

# test_prompt_redraw_interactive.py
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

import os
import re
import shlex
import socket
import sys
import tempfile
import unittest
from pathlib import Path

from pty_support import normalize_terminal_output
from test_agent_mode_interactive import COMMAND_OUTPUT_END, PROMPT_INPUT_START, Session

SYNC_UPDATE_BEGIN = b"\x1b[?2026h"
SYNC_UPDATE_END = b"\x1b[?2026l"


def assert_synchronized_redraw(session: Session, text: bytes, start: int) -> None:
    session.wait_for(text, start=start)
    repaint = session.output.index(text, start)
    # The closing marker can arrive in a later PTY read.
    session.wait_for(SYNC_UPDATE_END, start=repaint + len(text))

    output = session.output
    begin = output.rfind(SYNC_UPDATE_BEGIN, start, repaint)
    clear = output.find(b"\r\x1b[K", begin, repaint)
    end = output.find(SYNC_UPDATE_END, begin)
    next_begin = output.find(SYNC_UPDATE_BEGIN, repaint, end)
    if not start <= begin < clear < repaint < end or next_begin >= 0:
        raise AssertionError(
            f"The terminal can show a blank frame before {text!r}. "
            f"The PTY output is {bytes(output[start:])!r}."
        )


def check_git_prompt(binary: str, root: Path, dirty: bool) -> None:
    repo = root / "repo"
    (repo / ".git").mkdir(parents=True)
    (repo / ".git" / "HEAD").write_text("ref: refs/heads/redraw-test\n")
    git = root / "git"
    release = root / "release-status"
    done = root / "status-done"
    git.write_text(
        "#!/bin/sh\n"
        # The filter check finds no filter driver.
        'test "$4" = config && exit 1\n'
        # The prompt passes options that stop repository code from running.
        'test "$3 $4 $5 $6 $7 $8" = '
        "'--no-optional-locks -c core.fsmonitor=false -c core.hooksPath=/dev/null status' "
        "|| exit 1\n"
        "attempt=0\n"
        f"while [ ! -f {shlex.quote(str(release))} ] && [ \"$attempt\" -lt 300 ]; do\n"
        "  attempt=$((attempt + 1))\n"
        "  sleep 0.01\n"
        "done\n"
        + ("printf '?? probe\n'\n" if dirty else "")
        + f"touch {shlex.quote(str(done))}\n"
    )
    git.chmod(0o755)
    (root / ".cjshrc").write_text(
        f"export PATH={shlex.quote(str(root))}:$PATH\n"
        "PS1='GIT-HEADER \\g\\ngit \\g> '\n"
        "unset RPROMPT RPS1_FINAL\n"
        "RPS1='LIVE-RIGHT'\n"
        "PS1_FINAL='final> '\n"
    )
    session = Session(binary, str(root), cwd=str(repo), prompt_vars=True, columns=80)
    try:
        session.wait_for(PROMPT_INPUT_START)
        session.wait_for_normalized(b"(redraw-test)")
        session.pump(0.1)
        start = len(session.output)
        release.touch()
        session.wait_for_file(str(done))
        if dirty:
            assert_synchronized_redraw(session, "✗".encode(), start)
            session.wait_for_normalized("GIT-HEADER git:(redraw-test) ✗".encode(), start=start)
            session.paste("echo café".encode())
            row = "git git:(redraw-test) ✗ > echo café".ljust(80 - len("LIVE-RIGHT"))
            session.wait_for_normalized((row + "LIVE-RIGHT").encode(), start=start)
            start = len(session.output)
            session.write(b"\r")
            session.wait_for_next_prompt(start)
            final = session.output.index(b"final>", start)
            end = session.output.index(COMMAND_OUTPUT_END, final)
            if b"LIVE-RIGHT" in session.output[final:end]:
                raise AssertionError("The submitted line retained the active right prompt.")
            session.wait_for(b"LIVE-RIGHT", start=end)
        else:
            session.pump(0.25)
            if b"GIT-HEADER" in session.output[start:] or b"\r\x1b[K" in session.output[start:]:
                raise AssertionError("A clean Git status cleared or repainted the prompt.")
    finally:
        session.close()


def check_git_status_runs_one_at_a_time(binary: str, root: Path) -> None:
    repo = root / "repo"
    (repo / ".git").mkdir(parents=True)
    (repo / ".git" / "HEAD").write_text("ref: refs/heads/serial-test\n")
    git = root / "git"
    release = root / "release-status"
    runs = root / "runs"
    running = root / "running"
    runs.mkdir()
    running.mkdir()
    git.write_text(
        "#!/bin/sh\n"
        'test "$4" = config && exit 1\n'
        f"runs={shlex.quote(str(runs))}\n"
        f"running={shlex.quote(str(running))}\n"
        # Each run records how many status runs are active when it starts.
        'mkdir "$running/$$"\n'
        'echo "$(ls "$running" | wc -l)" > "$runs/start.$$"\n'
        "attempt=0\n"
        f"while [ ! -f {shlex.quote(str(release))} ] && [ \"$attempt\" -lt 1000 ]; do\n"
        "  attempt=$((attempt + 1))\n"
        "  sleep 0.01\n"
        "done\n"
        # Only a run that started after the first one reports a change.
        'test "$(ls "$runs" | grep -c start)" -gt 1 && printf "?? probe\\n"\n'
        'rmdir "$running/$$"\n'
        'touch "$runs/end.$$"\n'
    )
    git.chmod(0o755)
    (root / ".cjshrc").write_text(
        f"export PATH={shlex.quote(str(root))}:$PATH\n"
        "PS1='git \\g> '\n"
        "unset RPROMPT RPS1 RPS1_FINAL PS1_FINAL\n"
    )

    def names(prefix: str) -> list[str]:
        return [name for name in os.listdir(runs) if name.startswith(prefix)]

    session = Session(binary, str(root), cwd=str(repo), prompt_vars=True, columns=80)
    try:
        session.wait_for(PROMPT_INPUT_START)
        # Each new prompt finds no fresh status while the first run waits.
        for _ in range(3):
            start = len(session.output)
            session.write(b"\r")
            session.wait_for_next_prompt(start)
        # Give any extra runs time to start before the first run ends.
        session.pump(0.5)
        start = len(session.output)
        release.touch()
        session.wait_for_normalized("git git:(serial-test) ✗ >".encode(), start=start)
        session.pump(0.25)
        counts = [int((runs / name).read_text()) for name in names("start.")]
        if len(counts) != 2 or max(counts) != 1 or len(names("end.")) != 2:
            raise AssertionError(
                "The prompt must run one Git status at a time, then one run for the newest "
                f"prompt. Active runs at each start: {counts}."
            )
    finally:
        session.close()


def check_menu_and_final_prompts(binary: str, root: Path) -> None:
    executor = root / "agent"
    executor.write_text(
        "#!/bin/sh\n"
        """printf '%s\\n' '[{"command":"echo suggestion","description":"An example"}]'\n"""
    )
    executor.chmod(0o755)
    (root / ".cjshrc").write_text(
        "PS1='PROMPT-HEADER\\nready> '\n"
        "PS1_FINAL='final> '\n"
        "RPS1_FINAL='FINAL-RIGHT'\n"
        f"cjshopt agent-mode set --trigger-prefix 'agent: ' --command {shlex.quote(str(executor))}\n"
    )
    session = Session(binary, str(root), cwd=str(root), prompt_vars=True)
    try:
        session.wait_for(PROMPT_INPUT_START)
        session.run_command(b"echo history entry")
        for key, menu in (
            (b"\x12", b"history search:"),
            (b"\x1bp", b"command palette:"),
            (b"\r", b"agent command:"),
        ):
            if menu == b"agent command:":
                session.paste(b"agent: write a command")
                session.wait_for_normalized(b"ready> agent: write a command")
            start = len(session.output)
            session.write(key)
            assert_synchronized_redraw(session, menu, start)
            start = len(session.output)
            session.write(b"\x1b")
            assert_synchronized_redraw(session, b"PROMPT-HEADER", start)
        session.write(b"\x15")
        session.paste(b"echo final-check")
        session.wait_for_normalized(b"ready> echo final-check")
        start = len(session.output)
        session.write(b"\r")
        session.wait_for_normalized(b"final> echo final-check", start=start)
        assert_synchronized_redraw(session, b"FINAL-RIGHT", start)
    finally:
        session.close()


def check_default_terminal_title_tracks_directory(binary: str, root: Path) -> None:
    root = root.resolve()
    home = root / "title-home"
    home.mkdir()
    (home / ".cjshrc").write_text("unset TWINPROMPT\n")
    subdirectory = root / "title-subdirectory"
    subdirectory.mkdir()
    session = Session(binary, str(home), cwd=str(root), prompt_vars=True)
    try:
        session.wait_for(PROMPT_INPUT_START)
        session.wait_for(f"\x1b]0;cjsh - {root}\x07".encode())
        start = len(session.output)
        session.run_command(f"cd {shlex.quote(str(subdirectory))}".encode())
        session.wait_for(f"\x1b]0;cjsh - {subdirectory}\x07".encode(), start=start)
        start = len(session.output)
        session.run_command(b"TWINPROMPT='build session'")
        session.wait_for(b"\x1b]0;build session\x07", start=start)
        start = len(session.output)
        session.run_command(b"unset TWINPROMPT PWD")
        session.wait_for(f"\x1b]0;cjsh - {subdirectory}\x07".encode(), start=start)
    finally:
        session.close()


class PromptRedrawTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-redraw-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def test_default_prompt_respects_terminal_color_capabilities(self):
        cases = (
            ("xterm-256color", None, False, True),
            ("xterm-nocolor", None, False, False),
            ("xterm-256color", None, True, False),
            ("xterm-256color", "monochrome", False, False),
        )
        color_code = re.compile(rb"\x1b\[(?:3[0-7]|9[0-7]|38;[^m]*|38:[^m]*)m")
        for term, colorterm, no_color, expected_color in cases:
            with self.subTest(term=term, colorterm=colorterm, no_color=no_color):
                home = self.root / f"home-{term}-{colorterm}-{no_color}"
                home.mkdir()
                session = Session(
                    self.binary, str(home), cwd=str(home), prompt_vars=True,
                    no_color=no_color, term=term, colorterm=colorterm,
                )
                try:
                    session.wait_for(PROMPT_INPUT_START)
                    prompt_output = bytes(session.output)
                    self.assertEqual(color_code.search(prompt_output) is not None,
                                     expected_color, prompt_output)
                finally:
                    session.close()

    def test_clean_git_prompt(self):
        check_git_prompt(self.binary, self.root, dirty=False)

    def test_dirty_git_prompt(self):
        check_git_prompt(self.binary, self.root, dirty=True)

    def test_git_status_runs_one_at_a_time(self):
        check_git_status_runs_one_at_a_time(self.binary, self.root)

    def test_menu_and_final_prompts(self):
        check_menu_and_final_prompts(self.binary, self.root)

    def test_default_terminal_title_tracks_directory(self):
        check_default_terminal_title_tracks_directory(self.binary, self.root)

    def test_prompt_escapes_and_right_prompt_precedence(self):
        prompt = (
            r"IDs:\h|\H|\j|\l|\v|\V\n"
            r"Clock:\d|\t|\T|\@|\A|\D{%Z}|\D\n"
            r"Raw:\a\e[0m\E[0m\[L\]\101\7X\z\n"
            r"CR:\rEND:" + "\\"
        )
        (self.root / ".cjshrc").write_text(
            f"export LC_ALL=C TZ=UTC0\nPS1={shlex.quote(prompt)}\n"
            "RPS1=FALLBACK-RIGHT\nRPROMPT=\n"
        )
        session = Session(self.binary, str(self.root), cwd=str(self.root), prompt_vars=True)
        self.addCleanup(session.close)
        session.wait_for(b"END:\\")
        session.wait_for(PROMPT_INPUT_START)
        output = normalize_terminal_output(bytes(session.output))
        host = socket.gethostname()
        self.assertIn(f"IDs:{host.split('.')[0]}|{host}|0|".encode(), output)
        self.assertRegex(output, rb"\|[a-zA-Z0-9._-]+\|\d+\.\d+\|\d+\.\d+\.\d+")
        self.assertRegex(
            output,
            rb"Clock:[A-Z][a-z]{2} [A-Z][a-z]{2} +\d+\|\d\d:\d\d:\d\d\|"
            rb"\d\d:\d\d:\d\d\|\d\d:\d\d [AP]M\|\d\d:\d\d\|UTC\|D",
        )
        self.assertIn(b"Raw:\a\x1b[0m\x1b[0mLA\aXz", session.output)
        self.assertIn(b"CR:\rEND:\\", session.output)
        self.assertNotIn(b"FALLBACK-RIGHT", session.output)

        start = len(session.output)
        session.run_command(rb"unset RPROMPT; PS1='status=\? > '; false")
        command_end = session.output.index(COMMAND_OUTPUT_END, start)
        session.wait_for_normalized(b"status=1 >", start=command_end)
        session.wait_for(b"FALLBACK-RIGHT", start=command_end)

    def test_primary_prompt_expansions(self):
        for dialect in ("cjsh", "posix"):
            with self.subTest(dialect=dialect):
                home = self.root / dialect
                home.mkdir()
                session = Session(
                    self.binary, str(home), cwd=str(home), prompt_vars=True,
                    shell_args=("--dialect", dialect),
                )
                try:
                    session.wait_for(PROMPT_INPUT_START)
                    session.run_command(b'__zoxide_hook() { echo visit >> visits; }')
                    session.run_command(
                        rb"""PS1='status=$? $(printf "%s" "$(echo ok)") $((2+3))> '; """
                        rb'PS1="${PS1}\$(__zoxide_hook)"; false'
                    )
                    session.wait_for_normalized(b"status=1 ok 5>")
                    self.assertEqual((home / "visits").read_text(), "visit\n")
                    session.run_command(b'echo "previous=$?"')
                    session.wait_for_normalized(b"previous=1")
                    self.assertEqual((home / "visits").read_text(), "visit\nvisit\n")
                finally:
                    session.close()

    def test_secure_prompt_skips_substitutions(self):
        session = Session(
            self.binary, str(self.root), cwd=str(self.root), prompt_vars=True,
            shell_args=("--secure",),
        )
        self.addCleanup(session.close)
        session.wait_for(PROMPT_INPUT_START)
        session.run_command(b"PS1='$(echo visit > visits)> '")
        self.assertFalse((self.root / "visits").exists())

    def test_invalid_prompt_expansion_keeps_shell_usable(self):
        session = Session(self.binary, str(self.root), cwd=str(self.root), prompt_vars=True)
        self.addCleanup(session.close)
        session.wait_for(PROMPT_INPUT_START)
        for text in (b"$(echo incomplete", b"$((1/0))"):
            session.run_command(b"PS1='" + text + b"> '")
            end = session.output.rindex(COMMAND_OUTPUT_END)
            session.wait_for_normalized(text + b">", start=end)
        session.run_command(b"PS1='$(echo recovered)> '")
        session.wait_for_normalized(b"recovered>", start=session.output.rindex(COMMAND_OUTPUT_END))

    def test_prompt_expansion_results_stay_literal(self):
        directory = self.root / "$(touch marker)"
        directory.mkdir()
        (self.root / ".cjshrc").write_text(
            "text='[red]$(touch marker)\\n'\n"
            r"""PS1='\W|$(printf "%s" "$text")|\$(touch marker)> '""" + "\n"
        )
        session = Session(self.binary, str(self.root), cwd=str(directory), prompt_vars=True)
        self.addCleanup(session.close)
        session.wait_for_normalized(rb"$(touch marker)|[red]$(touch marker)\n|")
        self.assertFalse((directory / "marker").exists())

    def test_first_prompt_after_command_uses_new_terminal_width(self):
        (self.root / ".cjshrc").write_text("PS1='LEFT> '\nRPROMPT=RIGHT\n")
        session = Session(
            self.binary, str(self.root), cwd=str(self.root), prompt_vars=True, columns=100
        )
        self.addCleanup(session.close)
        session.wait_for(b"RIGHT")
        start = len(session.output)
        session.run_command(b"stty columns 60")
        end = session.output.index(COMMAND_OUTPUT_END, start)
        session.wait_for(b"RIGHT", start=end)
        first = normalize_terminal_output(bytes(session.output[end:])).split(b"RIGHT", 1)[0]
        self.assertTrue(first.endswith(b"LEFT>".ljust(60 - len(b"RIGHT"))), first)

    def test_live_right_prompt_updates_after_worktree_head_changes(self):
        self.check_live_prompt("PS1='$(echo sub >> \"$HOME/prompt-ticks\")LIVE> '\n")

    def test_bash_redraw_reuses_prompt_callback(self):
        self.check_live_prompt(
            'render() { echo sub >> "$HOME/prompt-ticks"; printf "LIVE> "; }\n'
            "PS1='$(render)'\n",
            shell_args=("--dialect", "bash"),
        )

    def check_live_prompt(self, setup, shell_args=()):
        worktree = self.root / "worktree"
        worktree.mkdir()
        metadata = self.root / "git-metadata"
        metadata.mkdir()
        (worktree / ".git").write_text("gitdir: ../git-metadata\n")
        head = metadata / "HEAD"
        head.write_text("a1b2c3d4e5f60718293a4b5c6d7e8f9a0b1c2d3e\n")

        git = self.root / "git"
        git.write_text("#!/bin/sh\nexit 0\n")
        git.chmod(0o755)
        (self.root / ".cjshrc").write_text(
            'export PATH="$HOME:$PATH"\n'
            + setup
            + "RPROMPT='right:\\g'\n"
            "PROMPT_COMMAND='printf \"%s\\n\" tick >> \"$HOME/prompt-ticks\"'\n"
            "cjshopt prompt-refresh 1\n"
        )
        ticks = self.root / "prompt-ticks"
        session = Session(
            self.binary, str(self.root), cwd=str(worktree), prompt_vars=True, columns=100,
            shell_args=shell_args,
        )
        self.addCleanup(session.close)
        session.wait_for(PROMPT_INPUT_START)
        session.wait_for_normalized(b"right:git:(a1b2c3d)")
        session.paste(b"echo retained")
        session.wait_for_normalized(b"LIVE> echo retained")

        start = len(session.output)
        head.write_text("ref: refs/heads/user/fix/renamed-worktree\n")
        session.wait_for_normalized(b"right:git:(user/fix/renamed-worktree)", start=start)
        self.assertEqual(ticks.read_text(), "tick\nsub\n")

        start = len(session.output)
        session.write(b"\r")
        session.wait_for_next_prompt(start)
        session.wait_for_normalized(b"\nretained\n", start=start)
        self.assertEqual(ticks.read_text(), "tick\nsub\ntick\nsub\n")


if __name__ == "__main__":
    PromptRedrawTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)
