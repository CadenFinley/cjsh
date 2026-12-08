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

import shlex
import sys
import tempfile
import unittest
from pathlib import Path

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
        "PS1='GIT-HEADER\\ngit \\g> '\n"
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
    finally:
        session.close()


class PromptRedrawTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-redraw-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def test_clean_git_prompt(self):
        check_git_prompt(self.binary, self.root, dirty=False)

    def test_dirty_git_prompt(self):
        check_git_prompt(self.binary, self.root, dirty=True)

    def test_menu_and_final_prompts(self):
        check_menu_and_final_prompts(self.binary, self.root)

    def test_default_terminal_title_tracks_directory(self):
        check_default_terminal_title_tracks_directory(self.binary, self.root)


if __name__ == "__main__":
    PromptRedrawTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)
