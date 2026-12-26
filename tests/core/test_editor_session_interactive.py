#!/usr/bin/env python3

# test_editor_session_interactive.py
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

"""Commands bound to keys and the palette, history rules, end of input and status messages."""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from test_idle_hook_interactive import IdleHookSession

PALETTE = b"\x1bp"
CTRL_D = b"\x04"
CTRL_G = b"\x07"
CTRL_R = b"\x12"
UP = b"\x1b[A"


class EditorSessionTests(unittest.TestCase):
    binary: str

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-editor-pty-")
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name).resolve()

    def session(self, *extra):
        args = [self.binary, "--no-config", "--no-titleline", "--no-prompt-vars", *extra]
        with mock.patch.dict(os.environ):
            os.environ.pop("NO_COLOR", None)
            os.environ.pop("HISTFILE", None)
            session = IdleHookSession(self.binary, str(self.home), argv=args,
                                      terminal_size=(30, 160))
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        session.run_command(b"cd")
        return session

    def enter(self, session, keys):
        """Type keys, press Return, and wait for the next prompt."""
        start = len(session.output)
        session.write(keys + b"\r")
        session.wait_for_prompt(start, command_completed=True)

    def result(self, name="out"):
        path = self.home / name
        return path.read_text() if path.exists() else None

    def bind(self, session, command, key="ctrl-g"):
        (self.home / "bind").write_text(f"cjshopt keybind ext set {key} {command}\n")
        session.run_command(b". ./bind")

    def test_key_command_edits_the_line(self):
        session = self.session("--no-history", "--no-completions")
        cases = (
            # The bound command, the keys to type after it, and the line that must run.
            ("'READLINE_LINE=\"echo new:$READLINE_LINE\" READLINE_POINT=5'", b"X", "Xnew:abc"),
            ("'READLINE_LINE=\"echo $READLINE_POINT\" READLINE_POINT=999'", b"X", "3X"),
            ("'READLINE_LINE=\"echo keep\" READLINE_POINT=bad'", b"", "keep"),
            ("'READLINE_LINE=\"echo low\" READLINE_POINT=-1'", b"", "low"),
            ("'CJSH_LINE=\"echo own:$CJSH_LINE\" CJSH_POINT=5'", b"X", "Xown:abc"),
        )
        for command, keys, expected in cases:
            with self.subTest(command=command):
                self.bind(session, command)
                session.write(b"abc" + CTRL_G)
                session.pump(0.3)
                self.enter(session, keys + b"\x05 > out")
                self.assertEqual(self.result().strip(), expected)

    def test_palette_runs_named_and_key_commands(self):
        session = self.session("--no-history", "--no-completions")
        self.bind(session, "--title 'Write stamp' 'echo named > named'", "palette:stamp")
        self.bind(session, "--title 'Write other' 'echo key > key'")
        for title, name in ((b"write stamp", "named"), (b"write other", "key")):
            session.write(PALETTE)
            session.pump(0.3)
            session.write(title)
            session.pump(0.3)
            session.write(b"\r")
            session.pump(0.5)
            self.assertEqual(self.result(name), f"{name}\n")

    def test_expansion_can_print_without_execution(self):
        session = self.session("--no-completions")
        self.enter(session, b"echo run >> out")
        start = len(session.output)
        session.write(b"!!:p\r")
        session.wait_for_prompt(start)
        session.pump(0.3)
        self.assertEqual(self.result(), "run\n")
        # The printed command is the newest history entry.
        self.enter(session, UP)
        self.assertEqual(self.result(), "run\nrun\n")

    def test_nolog_keeps_functions_out_of_history(self):
        session = self.session("--no-completions")
        session.run_command(b"set -o nolog")
        for command in (b"one() { :; }", b"function two { :; }", b"  three () { :; }",
                        b"echo four", b"5 () { :; }"):
            session.run_command(command)
        session.run_command(b"history > out")
        listing = self.result()
        for name in ("one", "two", "three"):
            self.assertNotIn(name, listing)
        self.assertIn("echo four", listing)
        self.assertIn("5 ()", listing)

    def test_history_builtin_edits_the_stored_entries(self):
        session = self.session("--no-completions")
        for command in (b"echo first", b"echo second", b"echo third"):
            session.run_command(command)
        for command, status in ((b"history -d", "2"), (b"history -d 999", "1"),
                                (b"history -d x", "1"), (b"history -c x", "2")):
            session.run_command(b"{ " + command + b"; } 2>/dev/null; echo $? > out")
            self.assertEqual(self.result().strip(), status)
        session.run_command(b"history > before")
        before = self.result("before").splitlines()
        number = next(line.split()[0] for line in before if line.endswith("echo second"))
        session.run_command(f"history -d {number}; history > out".encode())
        self.assertNotIn("echo second", self.result())
        self.assertIn("echo third", self.result())
        session.run_command(b"history -s added words; history > out")
        self.assertIn("added words", self.result())
        session.run_command(b"history -c; history > out")
        self.assertNotIn("echo third", self.result())

    def test_ignoreeof_counts_end_of_input(self):
        session = self.session("--no-history", "--no-completions")
        session.run_command(b"set -o ignoreeof")
        session.run_command(b"IGNOREEOF=1")
        start = len(session.output)
        session.write(CTRL_D)
        session.wait_for_normalized(b"Use 'exit' to leave the shell.", start)
        session.wait_for_prompt(start)
        session.write(CTRL_D)
        self.assertEqual(session.wait_for_exit(), 0)

    def test_status_line_names_the_problem(self):
        (self.home / "folder").mkdir()
        session = self.session("--no-history", "--no-completions")
        for text, message in (
            (b"sudo nosuchtool now", b"nosuchtool"),
            (b"folder/", b"Auto cd dir: folder/"),
            (b"if true; then", b"if"),
        ):
            with self.subTest(text=text):
                start = len(session.output)
                session.write(text)
                session.wait_for_normalized(message, start)
                session.write(b"\x15")
                session.pump(0.2)

    def test_menu_edits_and_pages(self):
        for index in range(140):
            (self.home / f"entry{index:03}").touch()
        (self.home / "entryzz").touch()
        session = self.session("--no-history")
        for mode in ("all", "single", "reverse"):
            session.run_command(f"cjshopt menu-highlighting {mode}".encode())
            session.write(b"echo entry\t")
            session.pump(0.5)
            session.write(b"\x1b[6~\x1b[6~\x1b[5~")
            session.pump(0.5)
            # Letters narrow the list, and Backspace widens it again.
            for key in (b"z", b"\x7f", b"z", b"\r"):
                session.write(key)
                session.pump(0.5)
            self.enter(session, b" > out")
            self.assertEqual(self.result().strip(), "entryzz")

    def test_history_search_marks_and_sorts(self):
        session = self.session("--no-completions")
        for command in (b"echo alpha one >> out", b"echo beta two >> out",
                        b"echo 'alpha\nthree' >> out"):
            session.run_command(command)
        for mode in ("all", "single", "reverse", "none"):
            session.run_command(f"cjshopt menu-highlighting {mode}".encode())
            session.write(CTRL_R + b"beta")
            session.pump(0.5)
            before = self.result()
            session.write(b"\r")
            session.pump(0.3)
            self.enter(session, b"")
            self.assertEqual(self.result(), before + "beta two\n")

    def test_history_search_underlines_matches_in_highlighted_commands(self):
        session = self.session("--no-completions")
        for command in (b"echo beta one", b"echo 'two\nbeta'", b"echo alphabeta", b"echo beta"):
            session.run_command(command)
        for mode in (b"all", b"single", b"reverse", b"none"):
            session.run_command(b"cjshopt menu-highlighting " + mode)
            start = len(session.output)
            session.write(CTRL_R + b"beta")
            session.pump(0.5)
            menu = bytes(session.output[start:]).rsplit(b"4 matches found", 1)[-1]
            self.assertEqual([line.count(b"\x1b[4mbeta\x1b") for line in menu.split(b"\n")[1:5]],
                             [0, 1, 0, 1], (mode, menu))
            session.write(b"\x1b[27u")
            session.pump(0.2)

    def test_read_changes_the_terminal_only_for_its_input(self):
        session = self.session()
        # The octal digits keep the prompts apart from the echo of the command.
        start = len(session.output)
        session.write(b"read -s -p $'hid\\144en:' x; read -n 3 -p $'ke\\171s:' y; "
                      b"echo \"[$x$y]\" > out\r")
        session.wait_for(b"hidden:", start)
        session.write(b"secret\r")
        session.wait_for(b"keys:", start)
        session.write(b"abc")
        session.wait_for_prompt(start, command_completed=True)
        self.assertEqual(self.result(), "[secretabc]\n")
        self.assertNotIn(b"secret", session.output)
        self.assertIn(b"keys:abc", session.output)

    def test_commands_run_without_bracketed_paste(self):
        session = self.session()
        for _ in range(2):
            start = len(session.output)
            # The octal digits keep the output apart from the echo of the command.
            session.write(b"sh -c 'printf \"child\\137output\\n\"'\r")
            session.wait_for_prompt(start, command_completed=True)
            output = bytes(session.output)
            child = output.index(b"child_output", start)
            self.assertGreater(output.rfind(b"\x1b[?2004l", start, child),
                               output.rfind(b"\x1b[?2004h", 0, child))
            self.assertIn(b"\x1b[?2004h", output[child:])


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_editor_session_interactive.py <cjsh>")
    EditorSessionTests.binary = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
