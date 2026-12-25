#!/usr/bin/env python3

# test_history_file_size.py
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

"""Check that HISTFILESIZE limits the history file and HISTSIZE limits only the editor.

The history file comes from bash: it holds plain lines, `#<epoch>` lines, comments, and
more records than the editor loads. The expected sizes are the results of bash 5.3.
"""

from __future__ import annotations

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output

EDITOR_ARGS = ["--no-prompt-vars", "--no-completions", "--no-syntax-highlighting", "--no-agent"]
RECORDS = 8000
HISTORY_VARIABLES = ("CJSH_HISTORY_FILE", "HISTSIZE", "HISTFILESIZE", "HISTCONTROL", "HISTIGNORE",
                     "XDG_CACHE_HOME", "CJSH_CONFIG_HOME")


def shared_history() -> str:
    lines = []
    for index in range(RECORDS):
        if index % 4:
            lines.append(f"#{1700000000 + index}")
        if index % 1000 == 0:
            lines.append("# a comment that the user typed")
        # One of ten commands repeats. Bash does not escape a backslash.
        lines.append("ls -l" if index % 10 == 0 else rf"grep '\.c{index}' old")
    return "\n".join(lines) + "\n"


def count_records(text: str) -> int:
    return sum(1 for line in text.splitlines() if line and not line.startswith("#"))


class HistoryFileSizeTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory(prefix="cjsh-history-size-")
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name)
        self.history = self.home / "shared-history"
        self.original = shared_history()
        self.reset()

    def reset(self) -> None:
        self.history.write_text(self.original)
        self.history.chmod(0o600)

    def environment(self, **variables: str | None) -> dict[str, str]:
        env = {name: value for name, value in os.environ.items() if name not in HISTORY_VARIABLES}
        env.update({"HOME": str(self.home), "HISTFILE": str(self.history),
                    "XDG_CONFIG_HOME": str(self.home / ".config")})
        env.update({name: value for name, value in variables.items() if value is not None})
        return env

    def session(self, startup: str | None = None, options: tuple[str, ...] = (),
                **variables: str | None) -> IdleHookSession:
        (self.home / ".cjshrc").write_text(startup or "")
        args = [self.binary, "--no-titleline", *EDITOR_ARGS, *options]
        with mock.patch.dict(os.environ, self.environment(**variables), clear=True):
            session = IdleHookSession(self.binary, str(self.home), argv=args)
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        return session

    def end(self, session: IdleHookSession, command: bytes = b"exit") -> None:
        session.write(command + b"\r")
        self.assertEqual(session.wait_for_exit(10), 0)

    def output(self, session: IdleHookSession, command: bytes) -> str:
        start = session.run_command(command)
        return normalize_terminal_output(bytes(session.output[start:])).decode()

    def listed(self, session: IdleHookSession, command: bytes = b"history") -> list[str]:
        return re.findall(r"^ *\d+  (.+?)\s*$", self.output(session, command), re.MULTILINE)

    def check_unlimited(self, *commands: str) -> None:
        """The file holds all old records without a change, then the new commands."""
        text = self.history.read_text()
        self.assertTrue(text.startswith(self.original), text[:200])
        added = [line for line in text[len(self.original):].splitlines()
                 if not line.startswith("#")]
        self.assertEqual(added, list(commands))

    def check_limit(self, limit: int, *commands: str) -> None:
        """The file holds the newest records only, and the old records did not change."""
        text = self.history.read_text()
        self.assertEqual(count_records(text), limit)
        old = text[:text.index("# timestamp=")]
        self.assertTrue(self.original.endswith(old))
        self.assertEqual(count_records(old), limit - len(commands))

    def test_values_without_a_limit(self) -> None:
        for size, file_size in ((None, "-1"), (None, "-5"), (None, ""), (None, "abc"),
                                (None, "30x"), (None, "99999999999999999999"),
                                ("5000", "2000000"), ("10", "-1"),
                                # The file gets the value of HISTSIZE when HISTFILESIZE is unset.
                                ("20000", None), ("-1", None), ("abc", None), ("", None)):
            with self.subTest(HISTSIZE=size, HISTFILESIZE=file_size):
                self.reset()
                session = self.session(HISTSIZE=size, HISTFILESIZE=file_size)
                session.run_command(b"echo new")
                self.check_unlimited("echo new")
                self.end(session)
                self.check_unlimited("echo new", "exit")

    def test_numeric_values(self) -> None:
        for size, file_size, limit in ((None, "6000", 6000), ("20000", "3000", 3000),
                                       ("10", " +700 ", 700), (None, None, 1000),
                                       ("2000", None, 2000), ("6000", None, 6000)):
            with self.subTest(HISTSIZE=size, HISTFILESIZE=file_size):
                self.reset()
                session = self.session(HISTSIZE=size, HISTFILESIZE=file_size)
                self.assertEqual(count_records(self.history.read_text()), limit)
                session.run_command(b"echo new")
                self.end(session)
                self.check_limit(limit, "echo new", "exit")

    def test_limit_below_the_editor_applies_at_exit(self) -> None:
        for file_size, limit in (("0", 0), ("3", 3)):
            with self.subTest(HISTFILESIZE=file_size):
                self.reset()
                session = self.session(HISTFILESIZE=file_size)
                self.assertEqual(count_records(self.history.read_text()), limit)
                for index in range(6):
                    session.run_command(f"echo new-{index}".encode())
                # Recall works in the session, as in bash.
                self.assertEqual(self.listed(session)[-6:], [f"echo new-{i}" for i in range(6)])
                self.end(session)
                text = self.history.read_text()
                self.assertEqual(count_records(text), limit)
                self.assertEqual(text == "", limit == 0)

    def test_startup_file_and_session_changes(self) -> None:
        # Only the last value of the startup file applies.
        session = self.session("HISTFILESIZE=5\nhistory -r\nhistory -d 0\nHISTFILESIZE=-1\n",
                               HISTFILESIZE="10")
        first = self.history.read_text()
        self.assertEqual(count_records(first), RECORDS - 1)
        self.original = first
        session.run_command(b"HISTSIZE=5")
        self.assertLessEqual(len(self.listed(session)), 5)
        self.check_unlimited("HISTSIZE=5", "history")
        # As in bash, `unset` removes the limit.
        session.run_command(b"HISTFILESIZE=9000")
        session.run_command(b"unset HISTFILESIZE HISTSIZE")
        self.check_unlimited("HISTSIZE=5", "history", "HISTFILESIZE=9000",
                             "unset HISTFILESIZE HISTSIZE")
        session.run_command(b"HISTFILESIZE=4000")
        self.assertLessEqual(count_records(self.history.read_text()), 4001)
        self.end(session)
        self.check_limit(4000, "HISTSIZE=5", "history", "HISTFILESIZE=9000",
                         "unset HISTFILESIZE HISTSIZE", "HISTFILESIZE=4000", "exit")

        self.original = shared_history()
        self.reset()
        self.end(self.session("HISTFILESIZE=4000\nunset HISTFILESIZE\nHISTSIZE=20000\n"))
        self.check_unlimited("exit")
        self.end(self.session("HISTFILESIZE=-1\n"), b"HISTFILESIZE=100; exit")
        self.assertEqual(count_records(self.history.read_text()), 100)

    def test_repeated_commands_and_history_builtin(self) -> None:
        session = self.session(HISTFILESIZE="-1", HISTSIZE="50")
        for command in (b"echo one", b"echo two", b"echo one", b"history -a", b"history -r"):
            session.run_command(command)
        self.check_unlimited("echo two", "echo one", "history -a", "history -r")
        entries = self.listed(session)
        self.assertLessEqual(len(entries), 50)
        self.assertEqual(entries[-4:], ["echo two", "echo one", "history -a", "history -r"])
        position = self.listed(session).index("echo two")
        session.run_command(f"history -d {position}".encode())
        self.check_unlimited("echo one", "history -a", "history -r", "history",
                             f"history -d {position}")
        self.assertIn("The history file has no limit",
                      self.output(session, b"cjshopt set-history-max status"))
        session.run_command(b"cjshopt set-history-max 20")
        self.assertTrue(self.history.read_text().startswith(self.original))
        session.run_command(b"history -c")
        self.assertEqual(count_records(self.history.read_text()), 1)
        self.end(session)

    def test_bash_mode_range_and_write_to_the_history_file(self) -> None:
        session = self.session(options=("--dialect=bash",), HISTFILESIZE="-1", HISTSIZE="50")
        for command in (b"echo one", b"echo two", b"echo three"):
            session.run_command(command)
        # The editor adds a command after it runs, so the last entry is "echo three".
        session.run_command(b"history -d -3--2")
        self.check_unlimited("echo three", "history -d -3--2")
        self.assertIn("status=1", self.output(session, b"history -d -51--1; echo status=$?"))
        self.assertTrue(self.history.read_text().startswith(self.original))
        # The editor holds 50 entries. This command must not reduce the file to them.
        session.run_command(b'history -w "$HISTFILE"')
        self.assertTrue(self.history.read_text().startswith(self.original))
        # The editor saved each entry before, so this command must not add it again.
        session.run_command(b'history -a "$HISTFILE"')
        self.assertEqual(self.history.read_text().count("\necho three\n"), 1)
        self.end(session)

    def test_concurrent_sessions_and_another_shell(self) -> None:
        sessions = [self.session(HISTFILESIZE="-1", HISTSIZE=size) for size in ("20", "5000")]
        expected = []
        for index in range(3):
            for name, session in enumerate(sessions):
                command = f"echo session-{name}-{index}"
                session.run_command(command.encode())
                expected.append(command)
            # Bash appends to the file without the lock of cjsh.
            with self.history.open("a") as history:
                history.write(f"#1800000000\necho bash-{index}\n")
            expected.append(f"echo bash-{index}")
            sessions[index % 2].run_command(b"echo repeated")
            if "echo repeated" in expected:
                expected.remove("echo repeated")
            expected.append("echo repeated")
        self.check_unlimited(*expected)
        for session in sessions:
            self.end(session)
        self.check_unlimited(*expected, "exit")

    def test_builtins_without_an_editor_keep_the_file(self) -> None:
        def run(command: str) -> subprocess.CompletedProcess[str]:
            return subprocess.run([self.binary, "--no-config", "-c", command],
                                  env=self.environment(), capture_output=True, text=True,
                                  timeout=60, check=False)

        self.assertEqual(run("history -r; history -a").returncode, 0)
        self.check_unlimited()
        result = run("history -d 0")
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        # The first command that decodes is in the first record. A comment line replaces it.
        self.assertEqual(self.history.read_text(), self.original.replace("ls -l\n", "#    \n", 1))
        self.assertEqual(run("history -c").returncode, 0)
        self.assertEqual(self.history.read_text(), "")


if __name__ == "__main__":
    HistoryFileSizeTests.binary = os.path.abspath(sys.argv[1])
    unittest.main(argv=[sys.argv[0]], verbosity=2)
