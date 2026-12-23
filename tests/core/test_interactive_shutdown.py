#!/usr/bin/env python3

# test_interactive_shutdown.py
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
import shlex
import signal
import stat
import subprocess
import sys
import tempfile
import time
from typing import Callable

from pty_support import pump_pty_output, wait_pty_io

COMMAND_OUTPUT_END = b"\x1b]133;D;"
PROMPT_INPUT_START = b"\x1b]133;B\x1b\\"

INTERACTIVE_ARGS = [
    "--no-source",
    "--no-titleline",
    "--minimal",
    "--no-prompt-vars",
]


def set_nonblocking(fd: int) -> None:
    flags = fcntl.fcntl(fd, fcntl.F_GETFL)
    fcntl.fcntl(fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)


class InteractiveSession:
    def __init__(self, binary: str, label: str) -> None:
        self.binary = binary
        self.label = label
        self.master_fd = -1
        self.slave_fd = -1
        self.process: subprocess.Popen[bytes] | None = None
        self.output = bytearray()
        self._query_tail = b""
        self._tmp_home: tempfile.TemporaryDirectory[str] | None = None

    def __enter__(self) -> "InteractiveSession":
        try:
            self.master_fd, self.slave_fd = os.openpty()
            self._tmp_home = tempfile.TemporaryDirectory(prefix="cjsh-shutdown-")

            env = os.environ.copy()
            env.setdefault("TERM", "xterm-256color")
            env["HOME"] = self._tmp_home.name
            env["XDG_CONFIG_HOME"] = os.path.join(self._tmp_home.name, ".config")

            self.process = subprocess.Popen(
                [self.binary, *INTERACTIVE_ARGS],
                stdin=self.slave_fd,
                stdout=self.slave_fd,
                stderr=self.slave_fd,
                env=env,
                close_fds=True,
                start_new_session=True,
            )
            set_nonblocking(self.master_fd)
            return self
        except Exception:
            self.__exit__(None, None, None)
            raise
        finally:
            if self.slave_fd >= 0:
                os.close(self.slave_fd)
                self.slave_fd = -1

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        if self.process is not None and self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=2.0)

        if self.master_fd >= 0:
            try:
                os.close(self.master_fd)
            except OSError:
                pass
            self.master_fd = -1

        if self.slave_fd >= 0:
            try:
                os.close(self.slave_fd)
            except OSError:
                pass
            self.slave_fd = -1

        if self._tmp_home is not None:
            self._tmp_home.cleanup()
            self._tmp_home = None

    def pump(self, duration_s: float) -> None:
        self._query_tail = pump_pty_output(
            self.master_fd, self.output, duration_s, self._query_tail
        )

    def poll_io(self, timeout_s: float = 0.02) -> tuple[bool, bool]:
        self._query_tail, received, closed = wait_pty_io(
            self.master_fd, self.output, timeout_s, self._query_tail
        )
        return received, closed

    def write(self, data: bytes) -> None:
        if self.master_fd < 0:
            raise AssertionError(f"{self.label}: PTY master is closed")
        os.write(self.master_fd, data)

    def wait_for(self, needle: bytes, after: int = 0, timeout_s: float = 3.0) -> int:
        deadline = time.monotonic() + timeout_s
        while True:
            self.poll_io(0.0)
            index = self.output.find(needle, after)
            if index >= 0:
                return index
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.02, remaining))
        raise AssertionError(
            f"{self.label}: missing {needle!r} within {timeout_s:.1f}s: "
            f"{bytes(self.output[after:])!r}"
        )

    def wait_for_prompt(self, after: int, timeout_s: float, command_completed: bool) -> None:
        deadline = time.monotonic() + timeout_s
        while True:
            self.poll_io(0.0)
            search_from = after
            if command_completed:
                command_end = self.output.find(COMMAND_OUTPUT_END, after)
                if command_end < 0:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        break
                    self.poll_io(min(0.02, remaining))
                    continue
                search_from = command_end + len(COMMAND_OUTPUT_END)

            if self.output.find(PROMPT_INPUT_START, search_from) >= 0:
                return

            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.02, remaining))

        raise AssertionError(
            f"{self.label}: prompt was not ready within {timeout_s:.1f}s: "
            f"{bytes(self.output[after:])!r}"
        )

    def run_command(self, command: bytes, timeout_s: float = 3.0) -> None:
        output_start = len(self.output)
        self.write(command + b"\r")
        self.wait_for_prompt(output_start, timeout_s, command_completed=True)

    def close_master(self) -> None:
        if self.master_fd >= 0:
            os.close(self.master_fd)
            self.master_fd = -1

    def wait_for_exit(self, timeout_s: float) -> int:
        if self.process is None:
            raise AssertionError(f"{self.label}: failed to start cjsh process")

        deadline = time.monotonic() + timeout_s
        while True:
            self.poll_io(0.0)
            return_code = self.process.poll()
            if return_code is not None:
                self.pump(0.05)
                return return_code
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            _, closed = self.poll_io(min(0.01, remaining))
            if closed:
                time.sleep(0.002)

        raise AssertionError(
            f"{self.label}: cjsh did not exit within {timeout_s:.1f}s: "
            f"{bytes(self.output[-4096:])!r}"
        )

    def assert_running(self) -> None:
        if self.process is None:
            raise AssertionError(f"{self.label}: failed to start cjsh process")
        self.poll_io(0.0)
        if self.process.poll() is not None:
            raise AssertionError(
                f"{self.label}: cjsh exited unexpectedly with {self.process.returncode}"
            )


def run_hangup_iteration(binary: str, iteration: int) -> None:
    with InteractiveSession(binary, f"hangup iteration {iteration}") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.close_master()

        if session.process is None:
            raise AssertionError("failed to start cjsh process")

        try:
            session.process.wait(timeout=3.0)
        except subprocess.TimeoutExpired as exc:
            raise AssertionError(
                f"iteration {iteration}: cjsh did not exit after PTY hangup"
            ) from exc


def run_ctrl_d_exits(binary: str) -> None:
    with InteractiveSession(binary, "ctrl-d eof") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.write(b"\x04")

        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 0:
            raise AssertionError(f"Ctrl-D exit returned {return_code}, expected 0")


def run_exit_status_command(binary: str) -> None:
    with InteractiveSession(binary, "exit status") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.write(b"exit 37\r")

        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 37:
            raise AssertionError(f"interactive exit returned {return_code}, expected 37")


def run_always_confirm_exit(binary: str) -> None:
    with InteractiveSession(binary, "always confirm exit") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.run_command(b"cjshopt exit-confirmation always")
        mark = len(session.output)
        session.write(b"exit 31\r")
        warning = session.wait_for(b"Exit confirmation is required", after=mark)
        session.wait_for_prompt(after=warning, timeout_s=3.0, command_completed=False)
        session.assert_running()

        session.write(b"exit 32\r")
        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 32:
            raise AssertionError(
                f"confirmed interactive exit returned {return_code}, expected 32"
            )


def run_active_job_warning_satisfies_always_confirmation(binary: str) -> None:
    with InteractiveSession(binary, "active job satisfies always confirmation") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.run_command(b"cjshopt exit-confirmation always")
        session.run_command(b"sleep 3 &")
        mark = len(session.output)
        session.write(b"exit 41\r")
        warning = session.wait_for(b"There are running jobs", after=mark)
        session.wait_for_prompt(after=warning, timeout_s=3.0, command_completed=False)
        session.assert_running()

        session.write(b"exit 42\r")
        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 42:
            raise AssertionError(
                "the active-job warning should satisfy always-mode confirmation; "
                f"second exit returned {return_code}, expected 42"
            )

        if session.output.count(b"There are running jobs") != 1:
            raise AssertionError(
                f"second exit requested another confirmation: {bytes(session.output)!r}"
            )


def run_dot_slash_directory_is_execution_error(binary: str) -> None:
    with tempfile.TemporaryDirectory(prefix="cjsh-auto-cd-") as working_directory:
        resolved_working_directory = os.path.realpath(working_directory)
        os.makedirs(os.path.join(resolved_working_directory, "single"))
        os.makedirs(os.path.join(resolved_working_directory, "x", "x"))

        executable_path = os.path.join(resolved_working_directory, "x", "tool")
        with open(executable_path, "w", encoding="utf-8") as executable:
            executable.write("#!/bin/sh\nprintf '__NESTED_EXEC_RAN__\\n'\n")
        os.chmod(executable_path, stat.S_IRWXU)

        with InteractiveSession(binary, "dot-slash directory") as session:
            session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
            quoted_directory = shlex.quote(resolved_working_directory)
            session.run_command(f"cd {quoted_directory}".encode())

            session.run_command(b"single")
            session.run_command(b"printf '__BARE_AUTO_CD__:%s:%s\\n' \"$?\" \"$PWD\"")

            expected_bare = f"__BARE_AUTO_CD__:0:{resolved_working_directory}/single".encode()
            if expected_bare not in session.output:
                raise AssertionError(
                    f"bare directory should still auto-cd: {bytes(session.output)!r}"
                )

            session.run_command(f"cd {quoted_directory}".encode())
            session.run_command(b"./single")
            session.run_command(b"printf '__SINGLE_DIR_RESULT__:%s:%s\\n' \"$?\" \"$PWD\"")

            expected_single = (
                f"__SINGLE_DIR_RESULT__:126:{resolved_working_directory}".encode()
            )
            if expected_single not in session.output:
                raise AssertionError(
                    "single-component ./directory should fail execution without changing PWD: "
                    f"{bytes(session.output)!r}"
                )

            session.run_command(b"./x/tool")
            if b"__NESTED_EXEC_RAN__" not in session.output:
                raise AssertionError(
                    f"nested executable did not run: {bytes(session.output)!r}"
                )

            session.run_command(b"./x/x")
            session.run_command(b"printf '__NESTED_DIR_RESULT__:%s:%s\\n' \"$?\" \"$PWD\"")

            expected_nested = (
                f"__NESTED_DIR_RESULT__:126:{resolved_working_directory}".encode()
            )
            if expected_nested not in session.output:
                raise AssertionError(
                    "nested ./directory should fail execution without changing PWD: "
                    f"{bytes(session.output)!r}"
                )

            session.write(b"exit 0\r")
            return_code = session.wait_for_exit(timeout_s=3.0)
            if return_code != 0:
                raise AssertionError(
                    f"exit after auto-cd probe returned {return_code}, expected 0"
                )


def run_terminal_region_marking(binary: str) -> None:
    with InteractiveSession(binary, "terminal region marking") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.run_command(b"false")
        session.assert_running()

        prompt_start = b"\x1b]133;A\x1b\\"
        input_start = b"\x1b]133;B\x1b\\"
        output_start = b"\x1b]133;C\x1b\\"
        output_end = b"\x1b]133;D;1\x1b\\"

        command_start_index = session.output.find(output_start)
        command_end_index = session.output.find(output_end, command_start_index + 1)
        input_start_index = session.output.rfind(input_start, 0, command_start_index)
        prompt_start_index = session.output.rfind(prompt_start, 0, input_start_index)

        if min(
            prompt_start_index,
            input_start_index,
            command_start_index,
            command_end_index,
        ) < 0:
            raise AssertionError(
                f"missing OSC 133 marker in interactive output: {bytes(session.output)!r}"
            )
        if not (
            prompt_start_index
            < input_start_index
            < command_start_index
            < command_end_index
        ):
            raise AssertionError(
                f"OSC 133 markers are out of order: {bytes(session.output)!r}"
            )

        session.write(b"exit 0\r")
        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 0:
            raise AssertionError(
                f"exit after terminal-region probe returned {return_code}, expected 0"
            )


def run_interrupt_then_exit(binary: str) -> None:
    with InteractiveSession(binary, "ctrl-c interrupt") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        interrupt_start = len(session.output)
        session.write(b"\x03")
        session.wait_for_prompt(
            after=interrupt_start, timeout_s=3.0, command_completed=False
        )
        session.assert_running()
        session.write(b"exit 0\r")

        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 0:
            raise AssertionError(f"exit after Ctrl-C returned {return_code}, expected 0")


def run_interrupt_with_queued_exit(binary: str) -> None:
    with InteractiveSession(binary, "ctrl-c queued exit") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.write(b"\x03exit 0\r")

        return_code = session.wait_for_exit(timeout_s=3.0)
        if return_code != 0:
            raise AssertionError(f"queued exit after Ctrl-C returned {return_code}, expected 0")


def run_sigterm_at_prompt(binary: str) -> None:
    with InteractiveSession(binary, "sigterm at prompt") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        session.assert_running()

        if session.process is None:
            raise AssertionError("failed to start cjsh process")

        os.kill(session.process.pid, signal.SIGTERM)
        return_code = session.wait_for_exit(timeout_s=3.0)
        expected_codes = {128 + signal.SIGTERM, -signal.SIGTERM}
        if return_code not in expected_codes:
            raise AssertionError(
                f"SIGTERM exit returned {return_code}, expected one of {sorted(expected_codes)}"
            )


def run_posix_sigterm_at_prompt(binary: str) -> None:
    with InteractiveSession(binary, "POSIX SIGTERM at prompt") as session:
        session.wait_for_prompt(after=0, timeout_s=3.0, command_completed=False)
        mark = len(session.output)
        session.write(b"cjshopt dialect posix\r")
        session.wait_for_prompt(after=mark, timeout_s=3.0, command_completed=True)
        assert session.process is not None
        os.kill(session.process.pid, signal.SIGTERM)
        mark = len(session.output)
        session.write(b"exit 37")
        # Wait for the editor to redraw before sending Enter.
        deadline = time.monotonic() + 3.0
        while PROMPT_INPUT_START + b"exit 37" not in session.output[mark:]:
            session.assert_running()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f"POSIX prompt did not redraw: {bytes(session.output[mark:])!r}")
            session.poll_io(min(0.02, remaining))
        session.write(b"\r")
        status = session.wait_for_exit(timeout_s=3.0)
        if status != 37:
            raise AssertionError(f"POSIX shell returned {status} after SIGTERM, expected 37")


def run_cases(cases: list[tuple[str, Callable[[], None]]], suite_name: str) -> int:
    failures = 0
    for label, case in cases:
        try:
            case()
        except Exception as exc:
            failures += 1
            message = f"{type(exc).__name__}: {exc}".replace("\n", "\n    ")
            print(f"FAIL: {label}: {message}", file=sys.stderr)
        else:
            print(f"PASS: {label}")

    if failures:
        print(f"{failures}/{len(cases)} {suite_name} tests failed", file=sys.stderr)
        return 1

    print(f"All {len(cases)} {suite_name} tests passed")
    return 0


def main(argv: list[str]) -> int:
    if len(argv) != 1:
        print("usage: test_interactive_shutdown.py <cjsh_binary>", file=sys.stderr)
        return 2

    binary = argv[0]
    cases: list[tuple[str, Callable[[], None]]] = [
        (
            f"hangup iteration {iteration}",
            lambda iteration=iteration: run_hangup_iteration(binary, iteration),
        )
        for iteration in range(1, 6)
    ]
    cases.extend(
        [
            ("ctrl-d exits", lambda: run_ctrl_d_exits(binary)),
            ("exit status command", lambda: run_exit_status_command(binary)),
            ("always confirm exit", lambda: run_always_confirm_exit(binary)),
            (
                "active job warning satisfies always confirmation",
                lambda: run_active_job_warning_satisfies_always_confirmation(binary),
            ),
            (
                "dot-slash directory is execution error",
                lambda: run_dot_slash_directory_is_execution_error(binary),
            ),
            ("terminal region marking", lambda: run_terminal_region_marking(binary)),
            ("ctrl-c then exit", lambda: run_interrupt_then_exit(binary)),
            ("ctrl-c queued exit", lambda: run_interrupt_with_queued_exit(binary)),
            ("sigterm at prompt", lambda: run_sigterm_at_prompt(binary)),
            ("POSIX SIGTERM at prompt", lambda: run_posix_sigterm_at_prompt(binary)),
        ]
    )

    return run_cases(cases, "interactive shutdown")


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
