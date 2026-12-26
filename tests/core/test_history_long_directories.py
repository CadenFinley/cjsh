#!/usr/bin/env python3

# test_history_long_directories.py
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

"""Check that history entries keep their metadata for long working directories.

A history header holds the percent-encoded working directory, so a long or
non-ASCII path makes a long header line. Each entry must load as one entry,
with its directory and exit code, after the shell starts again.
"""

from __future__ import annotations

import os
from pathlib import Path
import re
import shlex
import sys
import tempfile
import unittest
from urllib.parse import unquote

from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output

EDITOR_ARGS = ["--no-prompt-vars", "--no-completions", "--no-syntax-highlighting"]


class HistoryLongDirectoryTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory(prefix="cjsh-history-cwd-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.home = self.root / "home"
        self.home.mkdir()
        self.history_file = self.home / ".cache" / "cjsh" / "history.txt"

    def run_session(self, commands: list[str]) -> bytes:
        session = IdleHookSession(self.binary, str(self.home), editor_args=EDITOR_ARGS)
        try:
            session.wait_for_prompt(0)
            start = len(session.output)
            for command in commands:
                session.run_command(command.encode())
            output = bytes(session.output[start:])
            session.write(b"exit\r")
            self.assertEqual(session.wait_for_exit(), 0)
            return output
        finally:
            session.close()

    def history_commands(self) -> list[str]:
        output = normalize_terminal_output(self.run_session(["history"])).decode()
        return [m.group(1) for m in re.finditer(r"^\s*\d+\s+(.+?)\s*$", output, re.MULTILINE)]

    def headers_for(self, command: str) -> list[str]:
        lines = self.history_file.read_text(encoding="utf-8").splitlines()
        return [lines[i - 1] for i, line in enumerate(lines) if line == command and i > 0]

    def check_directory(self, directory: Path) -> None:
        directory.mkdir(parents=True)
        cd = f"cd {shlex.quote(str(directory))}"
        self.run_session([cd, "echo first-marker", "false; echo second-marker"])
        commands = self.history_commands()
        self.assertEqual(
            commands[:3], [cd, "echo first-marker", "false; echo second-marker"], commands
        )
        for command in ("echo first-marker", "false; echo second-marker"):
            headers = self.headers_for(command)
            self.assertEqual(len(headers), 1, headers)
            cwd = re.search(r"\bcwd=(\S+)", headers[0])
            self.assertIsNotNone(cwd, headers[0])
            self.assertEqual(os.path.realpath(unquote(cwd.group(1))), os.path.realpath(directory))
            self.assertRegex(headers[0], r"\bcode=0\b")

    def test_long_ascii_directory(self) -> None:
        directory = self.root
        while len(str(directory)) < 527:
            directory = directory / ("b" * 100)
        self.check_directory(directory)

    def test_long_cjk_directory(self) -> None:
        self.check_directory(self.root / ("中" * 60))

    def test_skip_oversized_header_line(self) -> None:
        # A damaged file can hold a huge '#' line. It is skipped; the next entry loads.
        self.history_file.parent.mkdir(parents=True)
        self.history_file.write_text(
            "# " + "x" * 70_000 + "\necho after-large-line\n", encoding="utf-8"
        )
        commands = self.history_commands()
        self.assertEqual(commands[0], "echo after-large-line", commands[:3])

    def test_load_file_with_long_header(self) -> None:
        cwd = "%2F" + "%E4%B8%AD" * 200
        self.history_file.parent.mkdir(parents=True)
        self.history_file.write_text(
            f"# timestamp=1 frequency=1 code=3 ms=0 cwd={cwd}\necho old-marker\n", encoding="utf-8"
        )
        commands = self.history_commands()
        self.assertEqual(commands[0], "echo old-marker", commands)
        self.assertNotIn("%E4", " ".join(commands))
        self.assertEqual(len(self.headers_for("echo old-marker")), 1)
        self.assertIn(f"cwd={cwd}", self.headers_for("echo old-marker")[0])

    def test_history_append_file_gets_session_entries(self) -> None:
        # history -a FILE appends the entries of this session that no earlier -a wrote.
        self.history_file.parent.mkdir(parents=True)
        self.history_file.write_text("echo old-marker\n", encoding="utf-8")
        target = self.root / "appended"
        append = f"history -a {shlex.quote(str(target))}"
        self.run_session(["echo first-new", append, "echo second-new", append])
        self.assertEqual(
            target.read_text(encoding="utf-8").splitlines(),
            ["echo first-new", append, "echo second-new"],
        )

    def test_history_read_file_adds_entries(self) -> None:
        # history -r FILE adds every entry of FILE, and -n FILE adds only the new ones.
        source = self.root / "source"
        source.write_text("#1700000000\necho read-one\necho read-two\\n\n", encoding="utf-8")
        name = shlex.quote(str(source))
        copy = self.root / "copy"
        self.run_session(
            [f"history -r {name}", f"printf 'echo read-three\\n' >> {name}", f"history -n {name}",
             f"history -w {shlex.quote(str(copy))}"]
        )
        # The files keep a backslash as it is, so -r reads what -w wrote.
        self.assertIn("echo read-two\\n", copy.read_text(encoding="utf-8").splitlines())
        commands = self.history_commands()
        self.assertEqual(commands.count("echo read-one"), 1, commands)
        self.assertEqual(commands.count("echo read-three"), 1, commands)
        self.assertLess(commands.index("echo read-one"), commands.index("echo read-three"))

    def test_oversized_histsize_does_not_rewrite_ignored_commands(self) -> None:
        session = IdleHookSession(self.binary, str(self.home), editor_args=EDITOR_ARGS)
        try:
            session.wait_for_prompt(0)
            session.run_command(b"HISTSIZE=50000; HISTIGNORE='*'")
            status = self.history_file.stat()
            session.run_command(b": ignored")
            self.assertEqual(self.history_file.stat().st_ino, status.st_ino)
            self.assertEqual(self.history_file.stat().st_mtime_ns, status.st_mtime_ns)
        finally:
            session.close()


if __name__ == "__main__":
    HistoryLongDirectoryTests.binary = os.path.abspath(sys.argv[1])
    unittest.main(argv=[sys.argv[0]], verbosity=2)
