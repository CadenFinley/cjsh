#!/usr/bin/env python3

# test_editor_control_bytes.py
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

"""Check that control bytes in the edit buffer show as caret notation.

A control byte can reach the buffer from a history entry. The terminal must
receive "^[" instead of a raw ESC, the cursor column must count each control
byte as two columns, and the command must still run with the original bytes.
Agent mode rejects a suggestion with a control byte before it reaches the buffer.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shlex
import sys
import tempfile
import unittest

from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output

PROMPT = "cjsh> "
# ESC and DEL show as caret notation. The C1 control U+009B (CSI) and a stray byte
# 0x9b show as <9b>. Ordinary UTF-8 text, which uses bytes 0x80..0x9f inside its
# characters, stays unchanged.
# JSON cannot carry the stray byte, so the agent path uses only valid UTF-8.
VALID_RAW = b"X\x1b[31mY\x7fZ\xc2\x9bW\xe2\x82\xac\xf0\x9f\x98\x80\xd1\x80"
VALID_SHOWN = b"X^[[31mY^?Z<9b>W\xe2\x82\xac\xf0\x9f\x98\x80\xd1\x80"
RAW = VALID_RAW + b"a\x9bb"
SHOWN = VALID_SHOWN + b"a<9b>b"


def columns(text: bytes) -> int:
    """Terminal columns of UTF-8 text without control characters (emoji take two)."""
    return sum(2 if ord(char) >= 0x1F300 else 1 for char in text.decode("utf-8"))


class EditorControlByteTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory(prefix="cjsh-control-bytes-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.home = self.root / "home"
        (self.home / ".cache" / "cjsh").mkdir(parents=True)
        self.out = self.root / "out"
        self.use_text(RAW, SHOWN)

    def use_text(self, raw: bytes, shown: bytes) -> None:
        self.raw, self.shown = raw, shown
        self.command = b"printf '[%s]' '" + raw + b"' > " + str(self.out).encode()

    def start(self, source_config: bool = False) -> IdleHookSession:
        args = ["--no-titleline", "--no-prompt-vars", "--no-completions"]
        session = IdleHookSession(
            self.binary, str(self.home),
            argv=[self.binary, *args] if source_config else [self.binary, "--no-source", *args],
            terminal_size=(24, 250),
        )
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        return session

    def check_buffer(self, session: IdleHookSession, start: int) -> None:
        shown = self.command.replace(self.raw, self.shown)
        session.wait_for_normalized(shown, start)
        drawn = bytes(session.output[start:])
        self.assertNotIn(b"\x1b[31mY", drawn, "a raw ESC reached the terminal")
        self.assertIn(b"\xe2\x82\xac\xf0\x9f\x98\x80\xd1\x80", drawn, "UTF-8 text changed")
        # Move to the start and back to the end. The editor places the cursor with CSI n C.
        start = len(session.output)
        session.write(b"\x01")
        session.pump(0.2)
        start = len(session.output)
        session.write(b"\x05")
        session.pump(0.3)
        columns = [int(n) for n in re.findall(rb"\x1b\[(\d+)C", bytes(session.output[start:]))]
        self.assertTrue(columns, bytes(session.output[start:]))
        self.assertEqual(columns[-1], len(PROMPT) + globals()["columns"](shown),
                         "cursor column after Ctrl-E")
        start = len(session.output)
        session.write(b"\r")
        session.wait_for_prompt(start, command_completed=True)
        self.assertEqual(self.out.read_bytes(), b"[" + self.raw + b"]")

    def test_history_recall(self) -> None:
        (self.home / ".cache" / "cjsh" / "history.txt").write_bytes(
            b"# timestamp=1 frequency=1 code=0 ms=0 cwd=%2F\n" + self.command + b"\n"
        )
        session = self.start()
        start = len(session.output)
        session.write(b"\x1b[A")
        self.check_buffer(session, start)

    def test_malformed_multibyte_history_recall(self) -> None:
        self.use_text(VALID_RAW + b" before\xe2\x9bafter",
                      VALID_SHOWN + b" before\\xE2<9b>after")
        (self.home / ".cache" / "cjsh" / "history.txt").write_bytes(
            b"# timestamp=1 frequency=1 code=0 ms=0 cwd=%2F\n" + self.command + b"\n"
        )
        session = self.start()
        start = len(session.output)
        session.write(b"\x1b[A")
        self.check_buffer(session, start)

    def test_agent_suggestion(self) -> None:
        self.use_text(VALID_RAW, VALID_SHOWN)
        executor = self.root / "agent"
        suggestion = json.dumps([{"command": self.command.decode(), "description": "fixture"}])
        executor.write_text(f"#!/bin/sh\nprintf '%s\\n' {shlex.quote(suggestion)}\n")
        executor.chmod(0o755)
        (self.home / ".cjshrc").write_text(
            "PS1='cjsh> '\n"
            f"cjshopt agent-mode set --trigger-prefix 'agent: ' --command {shlex.quote(str(executor))}\n"
        )
        session = self.start(source_config=True)
        session.write(b"\x1b[200~agent: write a command\x1b[201~")
        session.wait_for(b"write a command")
        start = len(session.output)
        session.write(b"\r")
        session.wait_for(b"a command contains a control character", start)
        session.pump(0.3)
        output = bytes(session.output[start:])
        self.assertNotIn(b"agent command:", output)
        self.assertNotIn(VALID_RAW[:6], output, "the terminal received the raw control bytes")
        self.assertFalse(self.out.exists(), "a rejected suggestion ran")


if __name__ == "__main__":
    EditorControlByteTests.binary = os.path.abspath(sys.argv[1])
    unittest.main(argv=[sys.argv[0]], verbosity=2)
