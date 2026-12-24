#!/usr/bin/env python3

# test_substitution_terminal.py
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

"""Compare spawned command substitutions with forked ones on a terminal.

On a terminal, $(command) starts one external command without a fork of the shell.
A backquote substitution always forks, so it is the reference.
"""

from __future__ import annotations

import os
from pathlib import Path
import signal
import sys
import tempfile
import time
import unittest

from test_idle_hook_interactive import IdleHookSession


# Each command writes its process IDs to the file "ready" in the current directory.
COMMANDS = {
    "one process": """sh -c 'echo $$ > starting; mv starting ready; exec sleep 5'""",
    "waited child": """sh -c 'sleep 5 & echo "$$ $!" > starting; mv starting ready; wait'""",
    "orphan": """sh -c 'sleep 5 & echo $! > starting; mv starting ready'""",
    "ignored signal": """sh -c 'trap "" TERM HUP; echo $$ > starting; mv starting ready; exec sleep 5'""",
}

RESULT_SCRIPT = r"""
x="a  b"; n=42; empty=; file=$PWD/out.txt; printf 'in\n' > in.txt
for body in \
    '/bin/echo hi' \
    'echo-missing-command hi' \
    '/bin/echo "$x"' \
    '/bin/echo $x' \
    '/bin/echo $n "$n" pre$n "pre $n post"' \
    '/bin/echo "$empty" end' \
    "/bin/echo 'single  quoted'" \
    'uname' \
    '/bin/sh -c "exit 7"' \
    '/bin/echo hidden >/dev/null' \
    '/bin/echo saved >"$file"' \
    '/bin/echo more >>$file' \
    '/bin/cat <in.txt' \
    '/bin/cat <>in.txt' \
    '/bin/sh -c "echo o; echo e >&2" 2>&1' \
    '/bin/sh -c "echo o; echo e >&2" 2>/dev/null' \
    '/bin/sh -c "echo o; echo e >&2" >&2' \
    '/bin/sh -c "echo o; echo e >&2" &>/dev/null' \
    '/bin/sh -c "echo o; echo e >&2" &>>$file' \
    '/bin/sh -c "echo o >&3" 3>&1' \
    '/bin/sh -c "echo o >&3" 3>&1-' \
    '/bin/cat <&-' \
    '/bin/echo closed >&-'; do
    eval "a=\$($body); sa=\$?"
    saved_a=$(cat "$file" 2>/dev/null); rm -f "$file"
    eval "b=\`$body\`; sb=\$?"
    saved_b=$(cat "$file" 2>/dev/null); rm -f "$file"
    [ "$a/$sa/$saved_a" = "$b/$sb/$saved_b" ] ||
        echo "mismatch: $body: [$a/$sa/$saved_a] [$b/$sb/$saved_b]"
done
echo compared
"""


def gone(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return True
    try:
        # Linux can keep a dead process as a zombie when its new parent does not wait.
        return Path(f"/proc/{pid}/stat").read_bytes().rsplit(b") ", 1)[1][:1] == b"Z"
    except FileNotFoundError:
        return sys.platform.startswith("linux")
    except ProcessLookupError:
        return True


class SubstitutionTerminalTests(unittest.TestCase):
    binary: str

    def start(self, text: str | None) -> tuple[IdleHookSession, Path]:
        directory = tempfile.TemporaryDirectory(prefix="cjsh-substitution-terminal-")
        self.addCleanup(directory.cleanup)
        home = Path(directory.name)
        previous = os.getcwd()
        os.chdir(home)
        try:
            argv = None if text is None else [self.binary, "--no-source", "-c", text]
            session = IdleHookSession(self.binary, str(home), argv=argv)
        finally:
            os.chdir(previous)
        self.addCleanup(session.close)
        return session, home

    def wait_for_exit(self, session: IdleHookSession, timeout_s: float = 4.0) -> int:
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            waited, status = os.waitpid(session.pid, os.WNOHANG)
            if waited:
                session.pid = 0
                return -os.WTERMSIG(status) if os.WIFSIGNALED(status) else os.WEXITSTATUS(status)
            session.pump(0.01)
        self.fail(f"The shell did not exit: {bytes(session.output)!r}")

    def signal_result(self, text: str, signum: int, interactive: bool) -> tuple[int, list[bool]]:
        session, home = self.start(None if interactive else text + "; echo unexpected")
        if interactive:
            session.wait_for_prompt(0)
            session.write(text.encode() + b"\r")
        ready = home / "ready"
        deadline = time.monotonic() + 4
        while not ready.exists() and time.monotonic() < deadline:
            session.pump(0.01)
        self.assertTrue(ready.exists(), f"The substitution did not start: {bytes(session.output)!r}")
        pids = [int(pid) for pid in ready.read_text().split()]
        self.addCleanup(lambda: [os.kill(pid, signal.SIGKILL) for pid in pids if not gone(pid)])
        os.kill(session.pid, signum)
        status = self.wait_for_exit(session)
        # A process that ignores the signal stays. Give the others time to end.
        deadline = time.monotonic() + 1
        while not all(gone(pid) for pid in pids) and time.monotonic() < deadline:
            time.sleep(0.01)
        return status, [gone(pid) for pid in pids]

    def test_exit_signals_match_the_forked_path(self) -> None:
        for interactive in (False, True):
            for name, command in COMMANDS.items():
                for signum in (signal.SIGTERM, signal.SIGHUP):
                    with self.subTest(interactive=interactive, command=name, signal=signum.name):
                        forked = self.signal_result(f"x=`{command}`", signum, interactive)
                        spawned = self.signal_result(f"x=$({command})", signum, interactive)
                        self.assertEqual(forked[0], -signum)
                        self.assertEqual(spawned, forked)

    def test_results_match_the_forked_path(self) -> None:
        session, _ = self.start(RESULT_SCRIPT)
        status = self.wait_for_exit(session, 20)
        session.pump(0.05)
        output = bytes(session.output).replace(b"\r\n", b"\n")
        self.assertNotIn(b"mismatch", output)
        self.assertIn(b"compared\n", output)
        self.assertEqual(status, 0)


if __name__ == "__main__":
    SubstitutionTerminalTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)
