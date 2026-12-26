#!/usr/bin/env python3

# test_terminal_contract.py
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

"""Regressions for terminal reply ownership and signal dispositions."""
import contextlib
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import termios
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "core"))
from pty_support import read_pty_chunk
from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output


class TerminalContractTests(unittest.TestCase):
    binary: str

    def assert_replayed(self, output: bytes, query: bytes, data: bytes) -> None:
        self.assertIn(query, output)
        self.assertIn(data.hex().encode() + b"\nREPLAY_DONE", output)

    def open_session(self, scenario: str, *args: str) -> IdleHookSession:
        directory = tempfile.TemporaryDirectory(prefix="isocline-terminal-contract-")
        self.addCleanup(directory.cleanup)
        query = scenario in ("query", "osc", "osc-late")
        session = IdleHookSession(self.binary, directory.name,
                                  argv=[self.binary, scenario, *args],
                                  cursor_response=None if query else b"\x1b[1;1R",
                                  terminal_size=(24, 100))
        self.addCleanup(session.close)
        return session

    def start(self, scenario: str, *args: str) -> IdleHookSession:
        session = self.open_session(scenario, *args)
        session.wait_for({
            "query": b"QUERY_READY", "osc": b"QUERY_READY", "osc-late": b"QUERY_READY",
            "background": b"BACKGROUND_READY", "styles": b"STYLES:", "print": b"PRINT:",
            "keys": b"KEYS:", "attributes": b"ATTRIBUTES:"}.get(scenario, b"SIGNAL_READY"))
        return session

    def test_terminal_styles_match_palette(self):
        cases = (
            ("monochrome", 1, b"", b"", b"", b""),
            ("8color", 3, b"\x1b[1;31m\x1b[1;44m", b"\x1b[22;31m\x1b[22;44m",
             b"\x1b[22;34m\x1b[22;43m", b"\x1b[58;5;9m\x1b[58;5;237m\x1b[59m"),
            ("16color", 4, b"\x1b[91m\x1b[104m", b"\x1b[31m\x1b[44m",
             b"\x1b[34m\x1b[43m", b"\x1b[58;5;9m\x1b[58;5;237m\x1b[59m"),
            ("256color", 8, b"\x1b[91m\x1b[104m", b"\x1b[31m\x1b[44m",
             b"\x1b[38;5;237m\x1b[48;5;58m", b"\x1b[58;5;9m\x1b[58;5;237m\x1b[59m"),
            ("truecolor", 24, b"\x1b[91m\x1b[104m", b"\x1b[31m\x1b[44m",
             b"\x1b[38;2;18;52;86m\x1b[48;2;101;67;33m", b"\x1b[58;5;9m\x1b[58;2;18;52;86m\x1b[59m"),
        )
        for palette, bits, ansi, basic, rgb, underline in cases:
            with self.subTest(palette=palette):
                session = self.start("styles", palette)
                self.assertEqual(session.wait_for_exit(), 0)
                output = bytes(session.output).split(b"STYLES:", 1)[1]
                self.assertEqual(
                    output.splitlines(),
                    [
                        str(bits).encode(),
                        b"\x1b[1mstyle",
                        ansi + b"ansi",
                        basic + b"basic",
                        rgb + b"rgb",
                        underline + b"underline-color",
                        b"\x1b[1m\x1b[3m\x1b[4m\x1b[7mflags",
                        b"\x1b[22m\x1b[23m\x1b[24m\x1b[27m\x1b[mreset",
                    ],
                )

    @unittest.skipUnless(sys.platform == "darwin", "only macOS asks the terminal for its palette")
    def test_colors_match_the_palette_of_the_terminal(self):
        def rgb_line(colors: list[bytes]) -> tuple[int, bytes]:
            session = self.open_session("styles", "16color")
            for index, color in enumerate(colors):
                query = b"\x1b]4;%d;?\x1b\\" % index
                # The sleeps of session.pump use most of the 40 ms that a reply can take.
                while query not in session.output and b"STYLES:" not in session.output:
                    self.assertTrue(select.select([session.fd], [], [], 10)[0])
                    chunk = read_pty_chunk(session.fd)
                    self.assertIsNotNone(chunk, bytes(session.output))
                    session.output.extend(chunk)
                if b"STYLES:" in session.output:
                    break
                with contextlib.suppress(OSError):  # a late reply has no reader
                    session.write(b"\x1b]4;%d;rgb:%s\x1b\\" % (index, color))
            self.assertEqual(session.wait_for_exit(), 0)
            output = bytes(session.output)
            return output.count(b";?\x1b\\"), output.split(b"STYLES:", 1)[1].splitlines()[4]

        for bad in (b"12/34", b"12/34/56/78", b"1/2/34567", b"12/34/"):
            with self.subTest(bad=bad):
                self.assertEqual(rgb_line([bad]), (1, b"\x1b[34m\x1b[43mrgb"))
        # A slow machine can need more than one attempt to send each reply in time.
        colors = [b"00/00/00", b"12/34/56", b"6500/4300/2100", *[b"00/00/00"] * 13]
        self.assertIn((16, b"\x1b[31m\x1b[42mrgb"), (rgb_line(colors) for _ in range(20)))

    def test_initial_dimensions_from_environment(self):
        for columns, lines, size in (("92", "37", "92 x 37"), ("92px", "37x", "80 x 25")):
            with self.subTest(columns=columns, lines=lines):
                result = subprocess.run(
                    [self.binary, "dimensions"], env={**os.environ, "COLUMNS": columns, "LINES": lines},
                    stdin=subprocess.DEVNULL, capture_output=True, text=True, check=True,
                )
                self.assertEqual(result.stdout.strip(), size)

    def test_key_and_mouse_escape_sequences(self):
        session = self.start("keys")
        self.assertEqual(session.wait_for_exit(), 0, bytes(session.output))
        self.assertIn(b"KEYS:1", session.output)
        self.assertIn(b"UTF8:1", session.output)

    def test_graphic_rendition_and_attribute_edits(self):
        session = self.start("attributes")
        self.assertEqual(session.wait_for_exit(), 0, bytes(session.output))
        self.assertIn(b"ATTRIBUTES:1", session.output)

    def test_printing_applies_compound_styles(self):
        session = self.start("print")
        self.assertEqual(session.wait_for_exit(), 0, bytes(session.output))
        output = bytes(session.output).split(b"PRINT:", 1)[1]
        values, aligned, right, left, center = output.splitlines()[1:6]
        for control in (b"\x1b[1m", b"\x1b[31m", b"\x1b[44m"):
            self.assertLess(values.index(control), values.index(b"value=17"))
        self.assertTrue(values.endswith(b" plain"), values)
        self.assertIn(b"....ok", aligned)
        for control in (b"\x1b[3m", b"\x1b[4m"):
            self.assertLess(aligned.index(control), aligned.index(b"both"))
        self.assertEqual((right, left, center), (b"...fgh", b"abc...", b"..ok.."))

    def test_background_continue_keeps_terminal_modes(self):
        session = self.start("background")
        session.wait_for_stop(signal.SIGSTOP, 5, "terminal contract driver did not suspend")
        os.kill(session.pid, signal.SIGCONT)
        self.assertEqual(session.wait_for_exit(timeout_s=8), 0, bytes(session.output))

    def test_rejected_replies_preserve_every_byte(self) -> None:
        for data in (b"ordinary", b"\x00", b"\x1b", b"\x1b[", b"\x1b[12;",
                     b"\x1b[1;2A", b"\x1b[0;1R", b"\x1b[1;0R",
                     f"\x1b[{sys.maxsize + 1};1R".encode(),
                     f"\x1b[1;{sys.maxsize + 1}R".encode(),
                     b"\x1b[99999999999999999999999999999;1R",
                     b"\x1b[200~pasted\x1b[201~",
                     b"\x1b]0;title\x07", b"\x1b[" + b"1" * 260):
            with self.subTest(data=data):
                session = self.start("query", str(len(data)))
                session.wait_for(b"\x1b[6n")
                session.write(data)
                self.assertEqual(session.wait_for_exit(), 0)
                output = normalize_terminal_output(bytes(session.output))
                self.assert_replayed(output, b"QUERY:0:0:0\n", data)

    def test_matching_reply_consumes_only_the_reply(self) -> None:
        for row, column in ((12, 34), (sys.maxsize, sys.maxsize)):
            with self.subTest(row=row, column=column):
                session = self.start("query", "4")
                session.wait_for(b"\x1b[6n")
                session.write(f"\x1b[{row};{column}Rtail".encode())
                self.assertEqual(session.wait_for_exit(), 0)
                output = normalize_terminal_output(bytes(session.output))
                self.assertIn(f"QUERY:1:{row}:{column}\n".encode(), output)
                self.assertIn(b"7461696c\nREPLAY_DONE", output)

    def test_osc_requires_a_complete_matching_reply(self) -> None:
        payload = b"\x1b]4;0;rgb:ff/ff/ff"
        for data in (b"ordinary", payload, payload + b"\x1b",
                     payload + b"\x00typed\x07", b"\x1b]4;1;rgb:ff/ff/ff\x07"):
            with self.subTest(data=data):
                session = self.start("osc", str(len(data)))
                session.wait_for(b"\x1b]4;0;?\x07")
                session.write(data)
                self.assertEqual(session.wait_for_exit(), 0)
                output = normalize_terminal_output(bytes(session.output))
                self.assert_replayed(output, b"QUERY:0:0:0\n", data)
        for ending in (b"\x07", b"\x1b\\"):
            with self.subTest(ending=ending):
                session = self.start("osc", "4")
                session.wait_for(b"\x1b]4;0;?\x07")
                session.write(payload + ending + b"tail")
                self.assertEqual(session.wait_for_exit(), 0)
                output = normalize_terminal_output(bytes(session.output))
                self.assertIn(b"QUERY:1:0:0\n", output)
                self.assertIn(b"7461696c\nREPLAY_DONE", output)

    def test_late_palette_reply_does_not_become_keyboard_input(self) -> None:
        session = self.start("osc-late")
        session.wait_for(b"QUERY:0:0:0")
        session.write(b"\x1b]4;0;rgb:ff/ff/ff\x07x")
        self.assertEqual(session.wait_for_exit(), 0)
        output = normalize_terminal_output(bytes(session.output))
        self.assertIn(b"LATE_KEY:120\n", output)

    def test_default_signal_actions(self) -> None:
        for signum in (signal.SIGINT, signal.SIGHUP, signal.SIGTERM):
            with self.subTest(signum=signum):
                session = self.start("default")
                os.kill(session.pid, signum)
                self.assertEqual(session.wait_for_exit(), -signum)
                self.assertTrue(termios.tcgetattr(session.fd)[3] & termios.ICANON)

    def test_ignored_and_custom_signals_resume_raw_input(self) -> None:
        for scenario in ("ignore", "custom", "siginfo"):
            for signum in (signal.SIGINT, signal.SIGHUP, signal.SIGTERM):
                with self.subTest(scenario=scenario, signum=signum):
                    session = self.start(scenario)
                    original = termios.tcgetattr(session.fd)
                    os.kill(session.pid, signum)
                    if scenario == "ignore":
                        session.pump(0.1)
                    else:
                        session.wait_for(b"HANDLED\r\n")
                    self.assertEqual(termios.tcgetattr(session.fd), original)
                    session.write(b"\r")
                    self.assertEqual(session.wait_for_exit(), 0)
                    output = normalize_terminal_output(bytes(session.output))
                    expected = b"HANDLER:0:0" if scenario == "ignore" else f"HANDLER:{signum}:1".encode()
                    self.assertIn(expected, output)
                    self.assertIn(b"RESTORED:1", output)

    def test_default_disposition_restored_on_teardown(self) -> None:
        session = self.start("default")
        session.write(b"\r")
        self.assertEqual(session.wait_for_exit(), 0)
        self.assertIn(b"RESTORED:1", session.output)

    def test_forked_child_signal_preserves_editor_modes(self) -> None:
        session = self.start("fork-signal")
        modes = termios.tcgetattr(session.fd)
        self.assertEqual(modes[3] & (termios.ICANON | termios.ECHO), 0)
        session.write(b"\r")
        self.assertEqual(session.wait_for_exit(), 0)

    def test_reset_hand_is_honored(self) -> None:
        session = self.start("reset")
        if b"UNREPORTED_RESETHAND" in session.output:
            session.write(b"\r")
            self.assertEqual(session.wait_for_exit(), 77)
            self.skipTest("sigaction does not report SA_RESETHAND on this platform")
        os.kill(session.pid, signal.SIGINT)
        session.wait_for(b"HANDLED\r\n")
        os.kill(session.pid, signal.SIGINT)
        self.assertEqual(session.wait_for_exit(), -signal.SIGINT)


if __name__ == "__main__":
    TerminalContractTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)
