#!/usr/bin/env python3

# test_control_flow_interactive.py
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
"""Interactive contracts for compound commands and the script error rules."""
from __future__ import annotations

import os
from pathlib import Path
import sys
import tempfile
import unittest

from test_idle_hook_interactive import IdleHookSession


class ControlFlowInteractiveTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory(prefix="cjsh-control-flow-")
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name).resolve()

    def session(self) -> IdleHookSession:
        argv = [self.binary, "--no-source", "--no-titleline", "--no-prompt-vars",
                "--no-history", "--no-completions", "--no-syntax-highlighting"]
        session = IdleHookSession(self.binary, str(self.home), argv=argv)
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        return session

    def output_since(self, session: IdleHookSession, start: int) -> bytes:
        return bytes(session.output[start:])

    def test_reserved_word_after_redirection_keeps_shell_alive(self) -> None:
        session = self.session()
        session.run_command(b"cd " + str(self.home).encode())
        for keyword in (b"for", b"while", b"until", b"if", b"select"):
            with self.subTest(keyword=keyword):
                start = session.run_command(b">o " + keyword)
                self.assertIn(keyword + b": command not found", self.output_since(session, start))
        start = session.run_command(b"echo alive-$((1+1))")
        self.assertIn(b"alive-2", self.output_since(session, start))

    def test_errexit_keeps_the_interactive_shell(self) -> None:
        session = self.session()
        session.run_command(b"set -e")
        start = session.run_command(b"false; echo NOT-REACHED")
        output = self.output_since(session, start)
        self.assertNotIn(b"NOT-REACHED", output[output.index(b"\x1b]133;C"):])
        start = session.run_command(b"echo alive")
        self.assertIn(b"alive", self.output_since(session, start))

    def test_exit_with_jobs_asks_in_an_interactive_shell(self) -> None:
        session = self.session()
        session.run_command(b"sleep 5 &")
        start = session.run_command(b"exit 3")
        self.assertIn(b"There are running jobs", self.output_since(session, start))
        session.write(b"exit 3\r")
        self.assertEqual(session.wait_for_exit(), 3)

    def test_status_130_is_ordinary_but_interrupt_stops_the_line(self) -> None:
        session = self.session()
        start = session.run_command(b'sh -c "exit 130"; echo after-$?')
        self.assertIn(b"after-130", self.output_since(session, start))
        start = len(session.output)
        session.write(b"sh -c 'echo ready; exec sleep 5'; echo NOT-REACHED\r")
        session.wait_for(b"\x1b]133;C", start)
        mark = session.output.index(b"\x1b]133;C", start)
        session.wait_for(b"ready", mark)
        session.write(b"\x03")
        session.wait_for_prompt(start, command_completed=True)
        output = self.output_since(session, start)
        # The terminal echoes the command before the command-start marker.
        self.assertNotIn(b"NOT-REACHED", output[output.index(b"\x1b]133;C"):])
        start = session.run_command(b"f() { return 130; }; f; echo after-$?")
        self.assertIn(b"after-130", self.output_since(session, start))


if __name__ == "__main__":
    ControlFlowInteractiveTests.binary = os.path.abspath(sys.argv.pop(1))
    unittest.main(verbosity=2)
