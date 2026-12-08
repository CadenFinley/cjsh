#!/usr/bin/env python3

# test_terminal_selection.py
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

"""Terminal selection and foreground ownership during interactive startup."""

from __future__ import annotations

import errno
import fcntl
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import termios
import unittest

TESTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TESTS))
sys.path.insert(0, str(TESTS / "runner"))
from time_startup_binaries import run_startup_test
from test_terminal_safety import run_in_terminal


def run_probe(binary: str, scenario: str, directory: str) -> None:
    os.environ.update(HOME=directory, XDG_CONFIG_HOME=directory,
                      CJSH_CONFIG_HOME=directory, TERM="xterm-256color")
    # Fail if the environment blocks /dev/tty: otherwise the broken selection
    # falls back to stdin and this regression would incorrectly pass.
    controlling = os.open("/dev/tty", os.O_RDWR)
    try:
        original_group = os.tcgetpgrp(controlling)
        original_modes = termios.tcgetattr(controlling)
        assert original_group == os.getpgrp()
        for external in (False, True):
            if scenario == "startup":
                assert run_startup_test(Path(binary), external=external) >= 0
            else:
                run_redirected_command(binary, scenario)
            assert os.tcgetpgrp(controlling) == original_group, "caller lost foreground ownership"
            assert termios.tcgetattr(controlling) == original_modes, "caller terminal modes changed"
    finally:
        os.close(controlling)
    print("terminal-selection-ok", flush=True)


def run_redirected_command(binary: str, scenario: str) -> None:
    master, slave = os.openpty()
    readonly = -1
    process = None
    try:
        assert os.fstat(slave).st_rdev != os.fstat(0).st_rdev
        if scenario == "readonly-stdin":
            readonly = os.open(os.ttyname(slave), os.O_RDONLY | os.O_NOCTTY)
        process = subprocess.Popen(
            [binary, "--no-config", "--minimal", "--no-history", "-i", "-c",
             "printf 'child-ok\\n'"],
            stdin=(subprocess.DEVNULL if scenario == "stdout" else
                   readonly if readonly >= 0 else slave),
            stdout=slave if scenario == "stdout" else subprocess.PIPE,
            stderr=subprocess.PIPE,
            close_fds=True,
        )
        # Keep the slave open while draining stdout: macOS can discard unread
        # PTY output when the final slave descriptor closes.
        stdout, stderr = process.communicate(timeout=5)
        assert process.returncode == 0, (process.returncode, stderr)
        if scenario == "stdout":
            os.set_blocking(master, False)
            output = bytearray()
            while True:
                try:
                    chunk = os.read(master, 4096)
                except OSError as exc:
                    if exc.errno in (errno.EIO, errno.EAGAIN):
                        break
                    raise
                if not chunk:
                    break
                output.extend(chunk)
            stdout = bytes(output)
        assert b"child-ok" in stdout, (stdout, stderr)
    finally:
        if process is not None:
            if process.poll() is None:
                process.kill()
            process.wait()
        for fd in (master, slave, readonly):
            if fd >= 0:
                os.close(fd)


def run_orphan_probe(binary: str, directory: str) -> None:
    assert os.getsid(0) == os.getpid() == os.getpgrp(), "probe needs its own session"
    fcntl.ioctl(0, termios.TIOCSCTTY, 0)
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    signal.signal(signal.SIGTTIN, signal.SIG_DFL)
    foreground = None
    shell = None
    try:
        foreground = subprocess.Popen(
            [sys.executable, "-c",
             "import os,sys; os.setpgid(0, 0); print('ready', flush=True); sys.stdin.read()"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        assert select.select([foreground.stdout], [], [], 3)[0], "foreground helper did not start"
        assert foreground.stdout.readline() == b"ready\n", "foreground helper failed"
        assert os.getpgid(foreground.pid) == foreground.pid
        os.tcsetpgrp(0, foreground.pid)
        assert os.tcgetpgrp(0) == foreground.pid != os.getpgrp()

        # The probe and cjsh share the session leader's group. Every member's
        # parent is in this group or outside the session, so SIGTTIN cannot stop
        # the orphaned group. Keep its foreground sibling alive throughout.
        shell = subprocess.Popen(
            [binary, "--no-config", "--minimal", "--no-history", "-i", "-c",
             "printf 'startup-body\\n'"],
            env=dict(os.environ, HOME=directory, TERM="xterm-256color"),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        try:
            stdout, stderr = shell.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            raise AssertionError(
                "orphaned background cjsh did not finish startup within 3 seconds") from None

        assert foreground.poll() is None, "foreground helper exited during startup"
        assert os.tcgetpgrp(0) == foreground.pid, "background cjsh stole the foreground terminal"
        assert shell.returncode in (0, 1), (shell.returncode, stdout, stderr)
        if shell.returncode == 0:
            assert stdout == b"startup-body\n", (stdout, stderr)
        else:
            assert stdout == b"" and stderr, "startup refusal must report an error before execution"
        print("orphaned-startup-ok", flush=True)
    finally:
        for process in (shell, foreground):
            if process is not None:
                if process.poll() is None:
                    process.kill()
                process.communicate()
        os.tcsetpgrp(0, os.getpgrp())


class TerminalSelectionTests(unittest.TestCase):
    binary: str

    def check_selection(self, scenario: str) -> None:
        with tempfile.TemporaryDirectory(prefix="cjsh-terminal-selection-") as directory:
            code, output = run_in_terminal(
                [sys.executable, str(Path(__file__).resolve()), "--probe",
                 self.binary, scenario, directory], timeout=15,
            )
        self.assertEqual(code, 0, output)
        self.assertIn("terminal-selection-ok", output)

    def test_repeated_startup_benchmarks_preserve_callers_terminal(self) -> None:
        self.check_selection("startup")

    def test_interactive_command_prefers_stdin_pty(self) -> None:
        self.check_selection("stdin")

    def test_interactive_command_prefers_stdout_pty_with_redirected_stdin(self) -> None:
        self.check_selection("stdout")

    def test_interactive_command_accepts_readonly_stdin_pty(self) -> None:
        self.check_selection("readonly-stdin")

    def test_orphaned_background_startup_does_not_spin_or_steal_terminal(self) -> None:
        with tempfile.TemporaryDirectory(prefix="cjsh-orphan-startup-") as directory:
            master, slave = os.openpty()
            process = None
            try:
                process = subprocess.Popen(
                    [sys.executable, str(Path(__file__).resolve()), "--orphan-probe",
                     self.binary, directory],
                    stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    text=True, start_new_session=True,
                )
                stdout, stderr = process.communicate(timeout=10)
                self.assertEqual(process.returncode, 0, stdout + stderr)
                self.assertIn("orphaned-startup-ok", stdout)
            finally:
                if process is not None:
                    if process.poll() is None:
                        # The probe normally reaps both helpers itself. Also handle
                        # a wedged probe without leaving its private session alive.
                        groups = {process.pid}
                        try:
                            foreground = os.tcgetpgrp(master)
                            if foreground > 0 and os.getsid(foreground) == process.pid:
                                groups.add(foreground)
                        except OSError:
                            pass
                        for group in groups:
                            try:
                                os.killpg(group, signal.SIGKILL)
                            except ProcessLookupError:
                                pass
                    process.communicate()
                os.close(slave)
                os.close(master)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--orphan-probe":
        run_orphan_probe(*sys.argv[2:])
    elif len(sys.argv) > 1 and sys.argv[1] == "--probe":
        run_probe(*sys.argv[2:])
    else:
        TerminalSelectionTests.binary = str(Path(sys.argv.pop(1)).resolve())
        unittest.main(verbosity=2)
