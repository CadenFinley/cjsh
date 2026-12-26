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
import pty
import re
import select
import signal
import subprocess
import sys
import tempfile
import time
import unittest

from test_idle_hook_interactive import COMMAND_OUTPUT_END, IdleHookSession

DIALECTS = ((), ("--posix",), ("--dialect", "bash"))


class PlainTerminal:
    """A shell on a terminal without the line editor. The terminal sends SIGINT for Ctrl-C."""

    def __init__(self, binary: str, home: Path, *dialect: str) -> None:
        self.output = b""
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            env = dict(os.environ, HOME=str(home), TERM="dumb", PS1="$ ", PS2="> ")
            argv = [binary, *dialect, "--no-config", "--no-sh-warning", "--no-titleline", "-i"]
            # The fixture starts the selected test binary directly on its PTY.
            os.execve(binary, argv, env)  # nosemgrep: dangerous-os-exec-tainted-env-args

    def read(self) -> bool:
        """Read the output that is ready. Return False when the terminal has no more output."""
        if not select.select([self.fd], [], [], 0.05)[0]:
            return True
        try:
            data = os.read(self.fd, 4096)
        except OSError:
            return False
        self.output += data
        return bool(data)

    def wait(self, marker: bytes, start: int) -> bytes:
        """Return the output from START when it holds MARKER."""
        deadline = time.monotonic() + 5.0
        while marker not in self.output[start:]:
            if not self.read() or time.monotonic() > deadline:
                raise AssertionError(f"missing {marker!r} in {self.output[start:]!r}")
        return self.output[start:]

    def send(self, data: bytes, marker: bytes) -> bytes:
        """Write DATA. Return the output that follows it when that output holds MARKER."""
        start = len(self.output)
        os.write(self.fd, data)
        return self.wait(marker, start)

    def exit_status(self) -> int:
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            waited, status = os.waitpid(self.pid, os.WNOHANG)
            if waited == self.pid:
                self.pid = -1
                return os.waitstatus_to_exitcode(status)
            self.read()
        raise AssertionError(f"the shell did not end: {self.output!r}")

    def close(self) -> None:
        # Close the terminal first. A shell cannot end while its terminal holds output.
        if self.fd >= 0:
            os.close(self.fd)
        if self.pid > 0:
            os.kill(self.pid, signal.SIGKILL)
            os.waitpid(self.pid, 0)


class ControlFlowInteractiveTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory(prefix="cjsh-control-flow-")
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name).resolve()

    def plain_terminal(self, *dialect: str) -> PlainTerminal:
        terminal = PlainTerminal(self.binary, self.home, *dialect)
        self.addCleanup(terminal.close)
        terminal.wait(b"$ ", 0)
        return terminal

    def session(self, *dialect: str) -> IdleHookSession:
        argv = [self.binary, *dialect, "--no-source", "--no-titleline", "--no-prompt-vars",
                "--no-history", "--no-completions", "--no-syntax-highlighting"]
        session = IdleHookSession(self.binary, str(self.home), argv=argv)
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        return session

    def output_since(self, session: IdleHookSession, start: int) -> bytes:
        return bytes(session.output[start:])

    def command_output(self, session: IdleHookSession, command: bytes) -> bytes:
        # The terminal echoes the command before the command-start marker.
        output = self.output_since(session, session.run_command(command))
        return output[output.index(b"\x1b]133;C"):]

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

    def test_errexit_ends_an_interactive_posix_or_bash_shell(self) -> None:
        # POSIX has no exception for an interactive shell. dash and Bash end that shell too.
        for dialect in (("--posix",), ("--dialect", "bash")):
            with self.subTest(dialect=dialect):
                session = self.session(*dialect)
                session.run_command(b"set -e")
                start = len(session.output)
                session.write(b"(exit 3); echo NOT-REACHED\r")
                self.assertEqual(session.wait_for_exit(), 3)
                output = self.output_since(session, start)
                self.assertNotIn(b"NOT-REACHED", output[output.index(b"\x1b]133;C"):])

    def test_a_fatal_posix_error_stops_the_line_of_an_interactive_shell(self) -> None:
        # An assignment or expansion error ends a non-interactive POSIX shell. An interactive
        # shell does not run the rest of the line, as dash, Bash, ksh, yash, and zsh do.
        session = self.session("--posix")
        session.run_command(b"readonly r=1")
        for command in (b"r=2", b"r=2 :", b"r=2 true", b"! r=2", b"r=2 || echo IN-LINE",
                        b"echo $((1/0))", b"{ r=2; echo IN-LINE; }",
                        b"f() { r=2; echo IN-LINE; }; f", b"eval 'r=2; echo IN-LINE'",
                        b"while r=2; do echo IN-LINE; break; done"):
            with self.subTest(command=command):
                output = self.command_output(session, command + b"; echo NOT-REACHED")
                self.assertNotIn(b"NOT-REACHED", output)
                self.assertNotIn(b"IN-LINE", output)
                self.assertIn(b"status-2", self.command_output(session, b"echo status-$?"))

    def test_a_subshell_of_an_interactive_posix_shell_ends_after_a_fatal_error(self) -> None:
        # POSIX: a subshell of an interactive shell behaves as a non-interactive shell.
        session = self.session("--posix")
        session.run_command(b"readonly r=1")
        for command, result in ((b"(r=2; echo IN-SUBSHELL)", b"AFTER-2"),
                                (b"(echo $((1/0)); echo IN-SUBSHELL)", b"AFTER-2"),
                                (b"(export r=2; echo IN-SUBSHELL)", b"AFTER-1"),
                                (b"(unset r; echo IN-SUBSHELL)", b"AFTER-1"),
                                (b"(exec 3</cjsh/no/such; echo IN-SUBSHELL)", b"AFTER-1"),
                                (b"(shift 5; echo IN-SUBSHELL)", b"AFTER-1"),
                                (b"(. /cjsh/no/such; echo IN-SUBSHELL)", b"AFTER-1"),
                                (b"(eval 'fi'; echo IN-SUBSHELL)", b"AFTER-2"),
                                (b"echo x | { r=2; echo IN-SUBSHELL; }", b"AFTER-2"),
                                (b'x=$(r=2; echo IN-SUBSHELL); echo "[$x]"', b"[]")):
            with self.subTest(command=command):
                output = self.command_output(session, command + b"; echo AFTER-$?")
                self.assertNotIn(b"IN-SUBSHELL", output)
                self.assertIn(result, output)

    def test_fatal_posix_errors_of_an_interactive_shell_without_a_terminal(self) -> None:
        # The same rules apply to -i with a command string and to -i with a pipe.
        cases = (("r=2; echo NOT-REACHED", "next 2\n"),
                 ("echo $((1/0)); echo NOT-REACHED", "next 2\n"),
                 ("! r=2; echo NOT-REACHED", "next 2\n"),
                 ('(r=2; echo NOT-REACHED); echo "after $?"', "after 2\nnext 0\n"),
                 ('x=$(r=2; echo NOT-REACHED); echo "[$x] $?"', "[] 2\nnext 0\n"),
                 ('echo x | { r=2; echo NOT-REACHED; }; echo "after $?"', "after 2\nnext 0\n"))
        environment = {**os.environ, "HOME": str(self.home)}
        for body, expected in cases:
            script = f'readonly r=1\n{body}\necho "next $?"\n'
            for arguments, text in ((["-c", script], None), ([], script)):
                with self.subTest(body=body, arguments=arguments[:1]):
                    result = subprocess.run(
                        [self.binary, "--no-config", "--posix", "-i", *arguments], input=text,
                        stdin=None if text is not None else subprocess.DEVNULL,
                        capture_output=True, text=True, env=environment, timeout=20, check=False)
                    self.assertEqual(result.stdout, expected)

    def stop_foreground_job(self, session: IdleHookSession) -> None:
        start = len(session.output)
        session.write(b"sh -c 'echo ready; exec sleep 30'\r")
        session.wait_for(b"\x1b]133;C", start)
        session.wait_for(b"ready", session.output.index(b"\x1b]133;C", start))
        session.write(b"\x1a")
        session.wait_for_prompt(start, command_completed=True)

    def test_exit_with_a_stopped_job_asks_in_an_interactive_posix_shell(self) -> None:
        # dash, Bash, ksh, and yash warn about stopped jobs. A running job does not stop exit.
        session = self.session("--posix")
        self.stop_foreground_job(session)
        start = session.run_command(b"exit 3")
        self.assertIn(b"There are stopped jobs", self.output_since(session, start))
        # A different command between the two requests starts the count again.
        session.run_command(b":")
        start = session.run_command(b"exit 3")
        self.assertIn(b"There are stopped jobs", self.output_since(session, start))
        session.write(b"exit 3\r")
        self.assertEqual(session.wait_for_exit(), 3)
        session = self.session("--posix")
        session.run_command(b"sleep 30 &")
        session.write(b"exit 4\r")
        self.assertEqual(session.wait_for_exit(), 4)

    def test_interrupt_at_the_prompt_gives_status_130(self) -> None:
        # dash, Bash, and zsh give the status of SIGINT after Ctrl-C at the prompt.
        for dialect in ((), ("--posix",), ("--dialect", "bash")):
            with self.subTest(dialect=dialect):
                session = self.session(*dialect)
                start = len(session.output)
                session.write(b"echo partial\x03")
                session.wait_for_prompt(start)
                self.assertIn(b"status-130", self.command_output(session, b"echo status-$?"))

    def test_interrupt_at_the_prompt_runs_the_int_trap_action(self) -> None:
        # dash, Bash, ksh, and zsh run the INT trap action after Ctrl-C at the prompt.
        for dialect in ((), ("--posix",), ("--dialect", "bash")):
            with self.subTest(dialect=dialect):
                session = self.session(*dialect)
                session.run_command(b"trap 'echo trapped-$((40+2))' INT")
                start = len(session.output)
                session.write(b"echo partial\x03")
                session.wait_for(b"trapped-42", start)
                session.wait_for_prompt(start)
                self.assertIn(b"status-130", self.command_output(session, b"echo status-$?"))
                # A signal that another process sends runs the action one time too.
                start = len(session.output)
                os.kill(session.pid, signal.SIGINT)
                session.wait_for(b"trapped-42", start)
                session.wait_for_prompt(start)
                session.run_command(b"echo after-$((1+1))")
                self.assertEqual(self.output_since(session, start).count(b"trapped-42"), 1)
                session.run_command(b"trap 'exit 7' INT")
                session.write(b"\x03")
                self.assertEqual(session.wait_for_exit(), 7)

    def test_interrupt_without_the_line_editor_gives_a_new_prompt(self) -> None:
        # dash and Bash show a new prompt with status 130. The interrupt drops a partial
        # line and an incomplete command.
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                terminal = self.plain_terminal(*dialect)
                for keys in (b"\x03", b"echo part-$((1+1))\x03", b"\x03"):
                    terminal.send(keys, b"^C\r\n$ ")
                    terminal.send(b"echo status-$?\n", b"status-130\r\n$ ")
                terminal.send(b"if true; then\n", b"> ")
                terminal.send(b"echo in-$((2+2))\n", b"> ")
                terminal.send(b"\x03", b"^C\r\n$ ")
                terminal.send(b"echo status-$?\n", b"status-130\r\n$ ")
                # A signal that another process sends has no character on the terminal.
                os.kill(terminal.pid, signal.SIGINT)
                terminal.wait(b"\r\n$ ", len(terminal.output))
                terminal.send(b"echo status-$?\n", b"status-130\r\n$ ")
                terminal.send(b"exit 5\n", b"exit 5")
                self.assertEqual(terminal.exit_status(), 5)
                for text in (b"part-2", b"in-4", b"syntax error"):
                    self.assertNotIn(text, terminal.output)

    def test_interrupt_without_the_line_editor_runs_the_int_trap_action(self) -> None:
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                terminal = self.plain_terminal(*dialect)
                terminal.send(b"trap 'echo trapped-$((40+2))-$?' INT\n", b"\n$ ")
                terminal.send(b"\x03", b"trapped-42-130\r\n$ ")
                terminal.send(b"echo status-$?\n", b"status-130\r\n$ ")
                self.assertEqual(terminal.output.count(b"trapped-42"), 1)
                terminal.send(b"trap 'exit 7' INT\n", b"\n$ ")
                os.write(terminal.fd, b"\x03")
                self.assertEqual(terminal.exit_status(), 7)

    def test_a_trapped_signal_keeps_a_partial_line_without_the_line_editor(self) -> None:
        # The action runs before the command of the line, as it does in dash and Bash.
        for dialect in DIALECTS:
            for name in ("USR1", "TERM"):
                with self.subTest(dialect=dialect, signal=name):
                    terminal = self.plain_terminal(*dialect)
                    terminal.send(b"trap 'echo action-$((3+4))' %s\n" % name.encode(), b"\n$ ")
                    terminal.send(b"echo par", b"echo par")
                    start = len(terminal.output)
                    os.kill(terminal.pid, getattr(signal, "SIG" + name))
                    terminal.send(b"tial-$((5+6))\n", b"partial-11\r\n$ ")
                    output = terminal.output[start:]
                    self.assertLess(output.index(b"action-7"), output.index(b"partial-11"))

    def test_a_job_that_ends_keeps_a_partial_line_without_the_line_editor(self) -> None:
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect), tempfile.TemporaryDirectory() as directory:
                terminal = self.plain_terminal(*dialect)
                # The job ends when the test opens the FIFO, also on a slow machine.
                gate = os.path.join(directory, "gate")
                os.mkfifo(gate)
                output = terminal.send(f"cat {gate} &\n".encode(), b"\n$ ")
                job = re.search(rb"\[1\] (\d+)", output).group(1).decode()
                terminal.send(b"echo par", b"echo par")
                os.close(os.open(gate, os.O_WRONLY))
                # The job is a zombie from its end until the shell reads its status.
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline:
                    state = subprocess.run(["ps", "-o", "stat=", "-p", job], capture_output=True,
                                           text=True, check=False).stdout.strip()
                    if not state or "Z" in state:
                        break
                    terminal.read()
                # The notice waits for the end of the line. A new terminal size or the
                # end-of-input key does not print it.
                os.kill(terminal.pid, signal.SIGWINCH)
                terminal.read()
                os.write(terminal.fd, b"\x04")
                terminal.read()
                self.assertNotIn(b"Done", terminal.output)
                terminal.send(b"tial-$((5+6))\n", b"partial-11\r\n")
                terminal.send(b"echo next-$((6+7))\n", b"next-13\r\n")
                self.assertEqual(terminal.output.count(b"Done"), 1)

    def test_sigterm_at_a_posix_prompt_without_the_line_editor_is_ignored(self) -> None:
        terminal = self.plain_terminal("--posix")
        os.kill(terminal.pid, signal.SIGTERM)
        terminal.send(b"echo alive-$((3+4))\n", b"alive-7\r\n$ ")

    def test_a_lost_terminal_ends_the_shell_without_the_line_editor(self) -> None:
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect, event="hangup signal"):
                terminal = self.plain_terminal(*dialect)
                os.kill(terminal.pid, signal.SIGHUP)
                self.assertIn(terminal.exit_status(), (-signal.SIGHUP, 128 + signal.SIGHUP))
            with self.subTest(dialect=dialect, event="closed terminal"):
                terminal = self.plain_terminal(*dialect)
                os.close(terminal.fd)
                terminal.fd = -1
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline and os.waitpid(terminal.pid, os.WNOHANG)[0] == 0:
                    time.sleep(0.01)
                self.assertLess(time.monotonic(), deadline, "the shell stays without a terminal")
                terminal.pid = -1

    def test_the_end_of_a_fifo_ends_the_shell_without_the_line_editor(self) -> None:
        # macOS reports the end of a FIFO one time. A partial line or a command takes it.
        rest = b"echo last-$((1+2))"
        for dialect in DIALECTS:
            for command, marker in ((b"echo go-$((1+1))\n", b"last-3\r\n"),
                                    (b"echo go-$((1+1)); cat\n", rest)):
                with self.subTest(dialect=dialect, command=command):
                    terminal = self.plain_terminal(*dialect)
                    fifo = Path(tempfile.mkdtemp(dir=self.home)) / "fifo"
                    os.mkfifo(fifo)
                    start = len(terminal.output)
                    os.write(terminal.fd, b"exec <'%s'\n" % os.fsencode(fifo))
                    with open(fifo, "wb", buffering=0) as writer:
                        writer.write(command)
                        terminal.wait(b"go-2\r\n", start)
                        writer.write(rest)
                    self.assertEqual(terminal.exit_status(), 0)
                    self.assertIn(marker, terminal.output[start:])

    def test_job_notices_have_the_format_of_the_jobs_utility(self) -> None:
        # POSIX: "[%d] %d\n" for a new background job, and the format of the jobs utility
        # for a job that ended or stopped. Bash prints its notices in its jobs format.
        killed = signal.strsignal(signal.SIGKILL).encode()
        cases = ((("--posix",), rb"\[1\] \+ Done sleep 0\.2\r?\n", rb"\[1\] \+ Stopped sh -c ",
                  rb"\[1\] \+ " + re.escape(killed) + rb" sh -c "),
                 (("--dialect", "bash"), rb"\[1\]\+  Done +sleep 0\.2\r?\n",
                  rb"\[1\]\+  Stopped +sh -c ", rb"\[1\]\+  " + re.escape(killed) + rb" +sh -c "))
        for dialect, done, stopped, ended in cases:
            with self.subTest(dialect=dialect):
                session = self.session(*dialect)
                start = session.run_command(b"sleep 0.2 &")
                # The process ID ends the line. The cjsh dialect adds the command name.
                self.assertRegex(self.output_since(session, start), rb"\[1\] \d+\r?\n")
                start = session.run_command(b"sleep 0.6")
                session.run_command(b":")
                self.assertRegex(self.output_since(session, start), done)
                start = len(session.output)
                self.stop_foreground_job(session)
                self.assertRegex(self.output_since(session, start), stopped)
                start = session.run_command(b"kill -s KILL %1")
                session.run_command(b":")
                self.assertRegex(self.output_since(session, start), ended)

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

    def interrupt_foreground_job(self, session: IdleHookSession, command: bytes) -> bytes:
        start = len(session.output)
        session.write(command + b"; echo AFTER-$?\r")
        session.wait_for(b"\x1b]133;C", start)
        mark = session.output.index(b"\x1b]133;C", start)
        session.wait_for(b"ready", mark)
        session.write(b"\x03")
        session.wait_for_prompt(start, command_completed=True)
        return bytes(session.output[mark:])

    def test_interrupt_of_the_foreground_job_continues_a_line_that_traps_sigint(self) -> None:
        # With job control, Ctrl-C goes to the foreground job only. A shell that traps or
        # ignores SIGINT continues the line, as Bash does. The trap action does not run,
        # because the shell did not receive the signal.
        reset = ("import signal, time; signal.signal(signal.SIGINT, signal.SIG_DFL); "
                 "print('ready', flush=True); time.sleep(5)")
        for dialect in ((), ("--posix",), ("--dialect", "bash")):
            with self.subTest(dialect=dialect):
                session = self.session(*dialect)
                session.run_command(b"trap 'echo TRAP-RAN' INT")
                output = self.interrupt_foreground_job(session, b"sh -c 'echo ready; exec sleep 5'")
                self.assertIn(b"AFTER-130", output)
                self.assertNotIn(b"TRAP-RAN", output)
                session.run_command(b"trap '' INT")
                command = f'{sys.executable} -c "{reset}"'.encode()
                self.assertIn(b"AFTER-130", self.interrupt_foreground_job(session, command))

    def type_line(self, session: IdleHookSession, keys: bytes, runs: bool) -> int:
        # Type the keys one at a time so auto-pairing sees each one, then press Enter.
        start = len(session.output)
        for key in keys:
            session.write(bytes([key]))
        session.write(b"\r")
        if runs:
            session.wait_for_prompt(start, command_completed=True)
        else:
            session.pump(0.3)
            self.assertNotIn(COMMAND_OUTPUT_END, self.output_since(session, start))
        return start

    def test_enter_before_auto_inserted_closer_continues_an_unfinished_block(self) -> None:
        session = self.session()
        # Typing "{" inserts "}" after the cursor. Enter between them opens a block.
        start = self.type_line(session, b"greet() {", runs=False)
        self.type_line(session, b'for name in "$@"; do', runs=False)
        self.type_line(session, b"printf 'hello, %s\\n' \"$name\"", runs=False)
        self.type_line(session, b"done", runs=True)
        self.assertNotIn(b"syntax error", self.output_since(session, start))
        start = self.type_line(session, b"greet a b", runs=True)
        self.assertIn(b"hello, a\r\nhello, b", self.output_since(session, start))

    def test_enter_keeps_submitting_complete_and_invalid_buffers(self) -> None:
        session = self.session()
        left = b"\x1b[D"
        # A complete buffer runs with the cursor before an auto-inserted closer.
        self.type_line(session, b"body() {", runs=False)
        self.type_line(session, b"echo in-body", runs=True)
        start = self.type_line(session, b"body", runs=True)
        self.assertIn(b"in-body", self.output_since(session, start))
        # A complete buffer runs with the cursor inside a line.
        start = self.type_line(session, b"echo mid-line" + left * 4, runs=True)
        self.assertIn(b"mid-line", self.output_since(session, start))
        # A syntax error runs and reports the error, at the end and inside a line.
        for keys in (b"done", b"if then fi", b"if then fi" + left * 7):
            with self.subTest(keys=keys):
                start = self.type_line(session, keys, runs=True)
                self.assertIn(b"syntax error", self.output_since(session, start))
        # Enter at the end of an unfinished buffer continues on a new line.
        self.type_line(session, b"if true; then", runs=False)
        self.type_line(session, b"echo then-branch", runs=False)
        start = self.type_line(session, b"fi", runs=True)
        self.assertIn(b"then-branch", self.output_since(session, start))

    def test_a_dumb_terminal_gets_no_window_title(self) -> None:
        # A dumb terminal shows an escape sequence as text.
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                terminal = self.plain_terminal(*dialect)
                terminal.send(b"echo out-$((1+1))\n", b"out-2\r\n$ ")
                self.assertNotIn(b"\x1b", terminal.output)

    def test_empty_lines_without_the_line_editor(self) -> None:
        # An empty line keeps the shell, the status, and an incomplete command.
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                terminal = self.plain_terminal(*dialect)
                terminal.send(b"false\n", b"\n$ ")
                for _ in range(3):
                    terminal.send(b"\n", b"\r\n$ ")
                terminal.send(b"echo status-$?\n", b"status-1\r\n$ ")
                terminal.send(b"if true; then\n", b"> ")
                terminal.send(b"\n", b"\r\n> ")
                terminal.send(b"echo in-$((2+2))\n", b"> ")
                terminal.send(b"fi\n", b"in-4\r\n$ ")
                terminal.send(b"cat <<END\n", b"> ")
                terminal.send(b"\n", b"\r\n> ")
                terminal.send(b"echo body-$((3+3))\n", b"> ")
                terminal.send(b"END\n", b"\r\n\r\necho body-6\r\n$ ")

    def test_lines_typed_ahead_run_without_the_line_editor(self) -> None:
        # The terminal holds the second line while the shell reads the first line.
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                terminal = self.plain_terminal(*dialect)
                terminal.send(b"echo first-$((1+1))\necho second-$((2+2))\n", b"second-4\r\n$ ")
                self.assertIn(b"first-2\r\n", terminal.output)

    def test_end_of_input_without_the_line_editor_is_not_permanent(self) -> None:
        # dash and Bash read the terminal again after the end-of-input key.
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                terminal = self.plain_terminal(*dialect)
                # The key after a partial line gives the line to the shell.
                terminal.send(b"echo part-$((1+1))\x04\x04", b"part-2\r\n$ ")
                terminal.send(b"set -o ignoreeof\n", b"\n$ ")
                start = len(terminal.output)
                terminal.send(b"\x04", b"Use 'exit' to leave the shell.\r\n$ ")
                terminal.send(b"echo alive-$((3+4))\n", b"alive-7\r\n$ ")
                self.assertEqual(terminal.output[start:].count(b"Use 'exit'"), 1)


if __name__ == "__main__":
    ControlFlowInteractiveTests.binary = os.path.abspath(sys.argv.pop(1))
    unittest.main(verbosity=2)
