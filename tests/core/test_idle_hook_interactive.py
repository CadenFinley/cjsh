#!/usr/bin/env python3

# test_idle_hook_interactive.py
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

from __future__ import annotations

import fcntl
import os
import pty
import re
import shlex
import signal
import stat
import struct
import sys
import tempfile
import termios
import time


from pty_support import (
    CURSOR_RESPONSE,
    normalize_terminal_output,
    pump_pty_output,
    cjsh_binary_argument,
    wait_pty_io,
    write_pty,
)

PROMPT_INPUT_START = b"\x1b]133;B\x1b\\"
COMMAND_OUTPUT_END = b"\x1b]133;D;"


class IdleHookSession:
    def __init__(self, binary: str, home: str, editor_args: list[str] | None = None, *,
                 argv: list[str] | None = None, stdout_path: str | None = None,
                 cursor_response: bytes | None = CURSOR_RESPONSE,
                 terminal_size: tuple[int, int] | None = None) -> None:
        if editor_args is None:
            editor_args = [
                "--no-prompt-vars",
                "--no-completions",
                "--no-syntax-highlighting",
                "--no-history",
            ]
        self.output = bytearray()
        self.query_tail = b""
        self.cursor_response = cursor_response
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            if terminal_size is not None:
                fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack('HHHH', *terminal_size, 0, 0))
            if stdout_path is not None:
                output_fd = os.open(stdout_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
                os.dup2(output_fd, 1)
                os.close(output_fd)
            env = os.environ.copy()
            env["HOME"] = home
            env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
            env["TERM"] = "xterm-256color"
            # The fixture starts the selected test binary directly on its PTY.
            os.execve(  # nosemgrep: dangerous-os-exec-tainted-env-args
                binary,
                argv if argv is not None else [
                    binary,
                    "--no-source",
                    "--no-titleline",
                    *editor_args,
                ],
                env,
            )

        flags = fcntl.fcntl(self.fd, fcntl.F_GETFL)
        fcntl.fcntl(self.fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

    def close(self) -> None:
        try:
            os.close(self.fd)
        except OSError:
            pass
        if self.pid > 0:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except OSError:
                pass
            try:
                os.waitpid(self.pid, 0)
            except ChildProcessError:
                pass

    def pump(self, duration_s: float = 0.05) -> None:
        self.query_tail = pump_pty_output(
            self.fd, self.output, duration_s, self.query_tail, self.cursor_response
        )

    def poll_io(self, timeout_s: float = 0.02) -> tuple[bool, bool]:
        self.query_tail, received, closed = wait_pty_io(
            self.fd, self.output, timeout_s, self.query_tail, self.cursor_response
        )
        return received, closed

    def write(self, data: bytes) -> None:
        write_pty(self.fd, data, lambda: self.poll_io(0.01))

    def wait_for(self, needle: bytes, start: int = 0, timeout_s: float = 6.0) -> int:
        deadline = time.monotonic() + timeout_s
        while True:
            index = self.output.find(needle, start)
            if index >= 0:
                return index
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            _, closed = self.poll_io(min(0.05, remaining))
            if closed:
                index = self.output.find(needle, start)
                if index >= 0:
                    return index
                time.sleep(min(0.01, max(0.0, deadline - time.monotonic())))
        raise AssertionError(
            f"missing {needle!r} in PTY output: {bytes(self.output[start:])!r}"
        )

    def wait_for_normalized(self, needle: bytes, start: int = 0, timeout_s: float = 6.0) -> None:
        deadline = time.monotonic() + timeout_s
        while True:
            output = normalize_terminal_output(bytes(self.output[start:]))
            if needle in output:
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            _, closed = self.poll_io(min(0.05, remaining))
            if closed:
                output = normalize_terminal_output(bytes(self.output[start:]))
                if needle in output:
                    return
                time.sleep(min(0.01, max(0.0, deadline - time.monotonic())))
        raise AssertionError(
            f"missing {needle!r} in normalized PTY output: "
            f"{normalize_terminal_output(bytes(self.output[start:]))!r}"
        )

    def wait_for_prompt(self, start: int, command_completed: bool = False) -> int:
        search_from = start
        if command_completed:
            output_end = self.wait_for(COMMAND_OUTPUT_END, start)
            search_from = output_end + len(COMMAND_OUTPUT_END)
        return self.wait_for(PROMPT_INPUT_START, search_from)

    def run_command(self, command: bytes) -> int:
        start = len(self.output)
        # Paste setup commands as a block. Typing long function definitions
        # redraws the whole buffer for every character and can fill the PTY
        # output queue before a slower runner reaches the command's Return.
        self.write(b"\x1b[200~" + command + b"\x1b[201~\r")
        self.wait_for_prompt(start, command_completed=True)
        return start

    def wait_for_exit(self, timeout_s: float = 4.0) -> int:
        deadline = time.monotonic() + timeout_s
        while True:
            self.poll_io(0.0)
            waited, status = os.waitpid(self.pid, os.WNOHANG)
            if waited == self.pid:
                self.pump(0.05)
                self.pid = -1
                return os.waitstatus_to_exitcode(status)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            _, closed = self.poll_io(min(0.01, remaining))
            if closed:
                time.sleep(0.002)
        raise AssertionError("cjsh did not exit after the idle-hook test")

    def wait_for_stop(self, signum: int, timeout_s: float, failure: str) -> None:
        deadline = time.monotonic() + timeout_s
        while True:
            self.poll_io(0.0)
            waited, status = os.waitpid(self.pid, os.WNOHANG | os.WUNTRACED)
            if waited == self.pid and os.WIFSTOPPED(status):
                if os.WSTOPSIG(status) != signum:
                    raise AssertionError(f"expected stop signal {signum}, got {os.WSTOPSIG(status)}")
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.01, remaining))
        raise AssertionError(failure)


LIVE_STAMP_RE = re.compile(rb"live-(\d+)> ")


def check_live_prompt_refresh(binary: str, home: str) -> None:
    # A seconds clock in PS1 must redraw while input is pending and keep that input.
    session = IdleHookSession(
        binary, home, ["--no-completions", "--no-syntax-highlighting", "--no-history"]
    )
    try:
        session.wait_for_prompt(0)
        session.run_command(b"PS1='live-\\D{%s}> '")
        session.run_command(b"cjshopt prompt-refresh 1")
        edit_start = len(session.output)
        shown = LIVE_STAMP_RE.findall(normalize_terminal_output(bytes(session.output)))
        if not shown:
            raise AssertionError(f"PS1 clock is missing: {bytes(session.output)!r}")
        baseline = int(shown[-1])

        session.write(b"echo LIVE-INPUT")
        deadline = time.monotonic() + 4.0
        refreshed = False
        while not refreshed and time.monotonic() < deadline:
            session.pump()
            output = normalize_terminal_output(bytes(session.output[edit_start:]))
            refreshed = any(
                int(match.group(1)) > baseline
                for match in re.finditer(rb"live-(\d+)> echo LIVE-INPUT", output)
            )
        if not refreshed:
            raise AssertionError(
                "prompt-refresh did not redraw the clock with the pending input: "
                f"{bytes(session.output[edit_start:])!r}"
            )

        submit_start = len(session.output)
        session.write(b"\r")
        session.wait_for_prompt(submit_start, command_completed=True)
        if b"\nLIVE-INPUT\n" not in normalize_terminal_output(bytes(session.output[submit_start:])):
            raise AssertionError(
                f"refreshed prompt lost the pending input: {bytes(session.output[submit_start:])!r}"
            )

        session.run_command(b"cjshopt prompt-refresh off")
        disabled_start = len(session.output)
        session.pump(2.2)
        if LIVE_STAMP_RE.search(normalize_terminal_output(bytes(session.output[disabled_start:]))):
            raise AssertionError("the prompt redrew after prompt-refresh was disabled")

        session.write(b"exit --force\r")
        result = session.wait_for_exit()
        if result != 0:
            raise AssertionError(f"cjsh exited with {result}, expected 0")
    finally:
        session.close()


def main() -> int:
    binary = cjsh_binary_argument()
    if binary is None:
        return 2
    with tempfile.TemporaryDirectory(prefix="cjsh-idle-hook-") as home:
        foreground_probe = os.path.join(home, "foreground-widget-probe")
        with open(foreground_probe, "w", encoding="utf-8") as probe_file:
            probe_file.write(
                "#!/bin/sh\n"
                "printf 'FOREGROUND-WIDGET\\n'\n"
                "IFS= read -r response </dev/tty\n"
                "printf 'echo FOREGROUND-%s' \"$response\" >&2\n"
            )
        os.chmod(foreground_probe, stat.S_IRWXU)

        session = IdleHookSession(binary, home)
        try:
            session.wait_for_prompt(0)
            session.run_command(b"cjshopt status-line off")

            session.run_command(
                b"preexec_probe() { printf 'PREEXEC-ARG:%s\\n' \"$1\"; }"
            )
            session.run_command(
                b"precmd_probe() { printf 'PRECMD-STATUS:%s:DURATION:%s\\n' "
                b'"$?" "$CJSH_COMMAND_DURATION_MS"; }'
            )
            session.run_command(b"hook add preexec preexec_probe")
            session.run_command(b"hook add precmd precmd_probe")
            hook_start = session.run_command(b"false")
            hook_output = normalize_terminal_output(bytes(session.output[hook_start:]))
            if b"PREEXEC-ARG:false" not in hook_output:
                raise AssertionError(
                    f"preexec hook did not receive the command: {hook_output!r}"
                )
            if re.search(rb"PRECMD-STATUS:1:DURATION:[0-9]+", hook_output) is None:
                raise AssertionError(
                    "precmd hook did not receive status and duration metadata: "
                    f"{hook_output!r}"
                )
            session.run_command(b"hook remove preexec preexec_probe")
            session.run_command(b"hook remove precmd precmd_probe")

            session.run_command(
                b"cursor_left_widget() { cjsh-widget action cursor-left; }"
            )
            session.run_command(b"cjshopt keybind ext set F6 cursor_left_widget")
            widget_start = len(session.output)
            session.write(b"echo AB\x1b[17~X\r")
            session.wait_for_prompt(widget_start, command_completed=True)
            widget_output = normalize_terminal_output(
                bytes(session.output[widget_start:])
            )
            if b"\nAXB\n" not in widget_output:
                raise AssertionError(
                    f"editor action did not preserve its cursor move: {widget_output!r}"
                )

            probe_command = (
                "foreground_widget() { local selection; "
                f'{shlex.quote(foreground_probe)} 2>"$HOME/widget-result"; '
                'selection=$(cat "$HOME/widget-result"); '
                'rm -f "$HOME/widget-result"; CJSH_LINE=$selection; }'
            )
            session.run_command(probe_command.encode())
            session.run_command(b"cjshopt keybind ext set F7 foreground_widget")
            foreground_start = len(session.output)
            session.write(b"discarded\x1b[18~")
            session.wait_for(b"FOREGROUND-WIDGET", foreground_start)
            session.write(b"OK\r")
            # Wait for the widget to finish and the editor to apply its replacement.
            # A fixed delay can send Return while a slower ASan build is still cooked.
            session.wait_for(b"echo FOREGROUND-OK", foreground_start)
            session.write(b"\r")
            session.wait_for_prompt(foreground_start, command_completed=True)
            foreground_output = normalize_terminal_output(
                bytes(session.output[foreground_start:])
            )
            if b"\nFOREGROUND-OK\n" not in foreground_output:
                raise AssertionError(
                    "foreground external widget did not update the editor: "
                    f"{foreground_output!r}"
                )
            if b"Stopped" in foreground_output:
                raise AssertionError(
                    "foreground external widget was stopped by terminal job control"
                )

            probe = (
                b"idle_probe() { /bin/sh -c 'set -- $(ps -o tpgid= -o pgid= -p $$); "
                b'if [ "$1" = "$2" ]; then echo IDLE-FOREGROUND; '
                b"else echo IDLE-BACKGROUND; fi'; }"
            )
            session.run_command(probe)
            session.run_command(b"hook add idle idle_probe")
            session.run_command(b"cjshopt idle-timeout 1")
            session.run_command(b"prompt_probe() { echo PROMPT-RAN; }")
            prompt_command_start = session.run_command(b"PROMPT_COMMAND=prompt_probe")
            if b"PROMPT-RAN" not in session.output[prompt_command_start:]:
                raise AssertionError(
                    "PROMPT_COMMAND probe did not run before the idle test"
                )

            edit_start = len(session.output)
            session.write(b"echo AB\x1b[D\x1b[D")
            idle_marker = session.wait_for(
                b"IDLE-FOREGROUND", edit_start, timeout_s=3.0
            )
            if session.output.find(b"IDLE-BACKGROUND", edit_start) >= 0:
                raise AssertionError(
                    "idle hook command did not own the foreground terminal"
                )

            session.wait_for_prompt(idle_marker)
            if b"PROMPT-RAN" in session.output[edit_start:]:
                raise AssertionError(
                    "idle resume reran PROMPT_COMMAND for the same prompt"
                )
            submission_start = len(session.output)
            session.write(b"X\r")
            session.wait_for_prompt(submission_start, command_completed=True)

            normalized = normalize_terminal_output(bytes(session.output[edit_start:]))
            if b"XAB" not in normalized.splitlines():
                raise AssertionError(
                    "idle hook did not restore the pending input and cursor position: "
                    f"{normalized!r}"
                )

            session.run_command(b"cjshopt idle-timeout off")
            disabled_start = len(session.output)
            session.pump(1.3)
            if b"IDLE-FOREGROUND" in session.output[disabled_start:]:
                raise AssertionError("idle hook fired after idle-timeout was disabled")

            session.write(b"exit --force\r")
            result = session.wait_for_exit()
            if result != 0:
                raise AssertionError(f"cjsh exited with {result}, expected 0")
        finally:
            session.close()

        check_live_prompt_refresh(binary, home)

    print("Interactive idle-hook integration test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
