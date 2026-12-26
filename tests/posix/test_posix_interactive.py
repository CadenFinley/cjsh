#!/usr/bin/env python3

# test_posix_interactive.py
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

"""Exercise POSIX option effects while a real terminal owns the shell."""

import os
from pathlib import Path
import re
import signal
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "core"))
from test_idle_hook_interactive import IdleHookSession


class PosixInteractiveTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="cjsh-posix-pty-")
        self.addCleanup(self.directory.cleanup)
        self.home = Path(self.directory.name)
        self.sh = self.home / "sh"
        self.sh.symlink_to(self.binary)

    def session(self, entry):
        argv = [self.binary, "--posix"] if entry == "flag" else [str(self.sh)]
        argv += ["--no-config", "--no-sh-warning", "--no-titleline", "-i"]
        session = IdleHookSession(argv[0], str(self.home), argv=argv)
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        return session

    def test_interactive_errors_preserve_shell(self):
        for entry in ("flag", "sh"):
            with self.subTest(entry=entry):
                session = self.session(entry)
                session.run_command(b'set -u; echo "$missing"')
                start = session.run_command(b"set +u; echo alive")
                session.wait_for_normalized(b"\nalive\n", start)
                session.run_command(b"set -o no_such_option")
                start = session.run_command(b"echo alive")
                session.wait_for_normalized(b"\nalive\n", start)

    def test_ignoreeof(self):
        for entry in ("flag", "sh"):
            with self.subTest(entry=entry):
                session = self.session(entry)
                session.run_command(b"set -o ignoreeof")
                start = len(session.output)
                session.write(b"\x04")
                session.wait_for(b"Use 'exit'", start)
                start = session.run_command(b"echo alive")
                session.wait_for_normalized(b"\nalive\n", start)
                session.run_command(b"set +o ignoreeof")
                session.write(b"\x04")
                self.assertEqual(session.wait_for_exit(), 0)

    def test_notify_timing_and_wait_status(self):
        for entry in ("flag", "sh"):
            for notify in (False, True):
                with self.subTest(entry=entry, notify=notify):
                    session = self.session(entry)
                    session.run_command(b"set -b" if notify else b"set +b")
                    start = session.run_command(b"sleep 60 &")
                    pid = int(re.search(rb"\[\d+\] (\d+)", session.output[start:]).group(1))
                    # POSIX: the notice has the format of the jobs utility.
                    notice = f"[1] + {signal.strsignal(signal.SIGTERM)} sleep 60".encode()
                    try:
                        session.write(b"echo ready")
                        session.pump(0.1)
                        start = len(session.output)
                        os.kill(pid, signal.SIGTERM)
                        session.pump(0.3)
                        if notify:
                            session.wait_for(notice, start)
                        else:
                            self.assertNotIn(notice, session.output[start:])
                        session.write(b"\r")
                        session.wait_for_prompt(start, command_completed=True)
                        session.wait_for(notice, start)
                        self.assertEqual(session.output[start:].count(notice), 1)
                        start = session.run_command(f'wait {pid}; echo "status:$?"'.encode())
                        session.wait_for_normalized(f"\nstatus:{128 + signal.SIGTERM}\n".encode(), start)
                    finally:
                        try:
                            os.kill(pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass

    def test_ampersand_before_a_redirection_starts_a_job(self):
        output = self.home / "output"
        for command in ("sleep 60 &", "sleep 60 &> output"):
            with self.subTest(command=command):
                session = self.session("flag")
                session.run_command(f"cd '{self.home}'".encode())
                start = session.run_command(command.encode())
                pid = int(re.search(rb"\[1\] (\d+)", session.output[start:]).group(1))
                try:
                    start = session.run_command(b"jobs")
                    session.wait_for(b"[1] + Running sleep 60", start)
                finally:
                    os.kill(pid, signal.SIGKILL)
        self.assertEqual(output.read_bytes(), b"")

    def test_posix_env_expansion_error_does_not_abort(self):
        from unittest import mock

        with mock.patch.dict(os.environ, {"ENV": "${UNSET_ENV_VAR:?boom}"}):
            argv = [self.binary, "--posix", "--no-sh-warning", "--no-titleline", "-i"]
            session = IdleHookSession(argv[0], str(self.home), argv=argv)
            self.addCleanup(session.close)
            session.wait_for_prompt(0)
            start = session.run_command(b"echo env_survived")
            session.wait_for_normalized(b"\nenv_survived\n", start)

    def test_posix_dumb_terminal_prompt_and_no_exit_banner(self):
        import pty
        import select
        import subprocess
        import time

        master, slave = pty.openpty()
        env = os.environ.copy()
        env.update({"HOME": str(self.home), "TERM": "dumb", "PS1": "!-!!$ "})
        proc = subprocess.Popen(
            [self.binary, "--posix", "--no-config", "--no-sh-warning", "--no-titleline", "-i"],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=env,
            close_fds=True,
        )
        os.close(slave)
        try:
            initial = b""
            deadline = time.time() + 3.0
            while time.time() < deadline:
                ready, _, _ = select.select([master], [], [], 0.1)
                if ready:
                    initial += os.read(master, 4096)
                    if b"1-!$ " in initial:
                        break
            self.assertIn(b"1-!$ ", initial)
            self.assertNotIn(b"\x1b", initial)
            os.write(master, b"sleep 30 &\n")
            time.sleep(0.2)
            os.write(master, b"exit\n")
            rest = b""
            deadline = time.time() + 3.0
            while time.time() < deadline:
                ready, _, _ = select.select([master], [], [], 0.1)
                if ready:
                    try:
                        chunk = os.read(master, 4096)
                        if not chunk:
                            break
                        rest += chunk
                    except OSError:
                        break
                if proc.poll() is not None and not ready:
                    break
            self.assertEqual(proc.wait(timeout=3), 0)
            decoded = (initial + rest).decode("utf-8", errors="replace")
            self.assertNotIn("\x1b", decoded)
            self.assertNotIn("cjsh exit", decoded)
            self.assertNotIn("running job", decoded.lower())
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            os.close(master)

    def test_dumb_terminal_reads_the_next_lines_of_a_command(self):
        import pty
        import select
        import subprocess
        import time

        master, slave = pty.openpty()
        env = os.environ.copy()
        env.update({"HOME": str(self.home), "TERM": "dumb", "PS1": "$ "})
        proc = subprocess.Popen(
            [self.binary, "--posix", "--no-config", "--no-sh-warning", "--no-titleline", "-i"],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=env,
            close_fds=True,
        )
        os.close(slave)
        output = b""

        def send(line, marker):
            # Wait for MARKER in the output that follows LINE.
            nonlocal output
            start = len(output)
            if line is not None:
                os.write(master, line + b"\n")
            deadline = time.time() + 5.0
            while marker not in output[start:] and time.time() < deadline:
                ready, _, _ = select.select([master], [], [], 0.1)
                if ready:
                    try:
                        output += os.read(master, 4096)
                    except OSError:
                        break
            self.assertIn(marker, output[start:])

        try:
            send(None, b"$ ")
            send(b"PS2='more> '", b"$ ")
            # The terminal shows each line that the test sends, so each result has text
            # that no line has.
            for line, marker in (
                (b"if true; then", b"more> "),
                (b"echo if-$((40 + 2))", b"more> "),
                (b"fi", b"if-42"),
                (b"cat <<END", b"more> "),
                (b"doc-$((1 + 1))", b"more> "),
                (b"END", b"doc-2"),
                (b'echo "open', b"more> "),
                (b'quote-$((2 + 1))"', b"quote-3"),
                (b"echo pipe-$((3 + 3)) |", b"more> "),
                (b"cat", b"pipe-6"),
            ):
                send(line, marker)
            os.write(master, b"exit\n")
            self.assertEqual(proc.wait(timeout=5), 0)
            self.assertNotIn(b"syntax error", output)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            os.close(master)


if __name__ == "__main__":
    PosixInteractiveTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)
