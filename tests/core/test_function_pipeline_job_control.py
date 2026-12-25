#!/usr/bin/env python3

# test_function_pipeline_job_control.py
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

import errno
import os
from pathlib import Path
import pty
import re
import shlex
import signal
import subprocess
import sys
import tempfile
import termios
import time
from typing import Callable, NamedTuple

from pty_support import (
    CURSOR_RESPONSE,
    append_terminal_output,
    read_pty_chunk,
)


class JobControlResult(NamedTuple):
    return_code: int | None
    output: str
    timed_out: bool


class ControlCharacterResult(NamedTuple):
    command: JobControlResult
    initial_job_foreground: bool
    shell_foreground_before_fg: bool
    resumed_job_foreground: bool
    shell_foreground_after_interrupt: bool


def sanitize_output(text: str) -> str:
    csi = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
    osc = re.compile(r"\x1b\].*?(?:\x07|\x1b\\)", re.DOTALL)
    text = osc.sub("", text)
    text = csi.sub("", text)
    return text.replace("\r", "\n")


def text_between(text: str, start: str, end: str) -> str:
    if start not in text or end not in text:
        return ""
    return text.split(start, 1)[1].split(end, 1)[0]


def drain_pty_output(master_fd: int, output: bytearray) -> None:
    while chunk := read_pty_chunk(master_fd):
        output.extend(chunk)


def wait_for_pty_child(
    pid: int, master_fd: int, output: bytearray, timeout_s: float,
    wait_options: int = os.WNOHANG,
) -> int | None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if chunk := read_pty_chunk(master_fd):
            output.extend(chunk)
        waited_pid, status = os.waitpid(pid, wait_options)
        if waited_pid == pid:
            return status
        time.sleep(0.01)
    return None


def finish_pty_child(
    pid: int, master_fd: int, timeout_s: float,
    timeout_cleanup: Callable[[], None] | None = None,
) -> JobControlResult:
    output = bytearray()
    timed_out = False
    try:
        wait_status = wait_for_pty_child(pid, master_fd, output, timeout_s)
        if wait_status is None:
            timed_out = True
            if timeout_cleanup is not None:
                timeout_cleanup()
            os.kill(pid, signal.SIGKILL)
            _, wait_status = os.waitpid(pid, 0)
        drain_pty_output(master_fd, output)
    finally:
        os.close(master_fd)

    return_code = None if wait_status is None else os.waitstatus_to_exitcode(wait_status)
    return JobControlResult(return_code, sanitize_output(output.decode(errors="replace")), timed_out)


# A slow machine can start a background job late. Wait for the state, not for a fixed time.
# A child shell sends the probe, so that the tested shell reaps the job by its usual path.
WAIT_FOR_EXIT = 'while sh -c "kill -0 $!" 2>/dev/null; do sleep 0.01; done'
WAIT_FOR_STOP = 'until [ -n "$(jobs -s)" ]; do sleep 0.01; done'


def abort_command() -> str:
    # Exercise a real SIGABRT without collecting an intentional crash. RLIMIT_CORE
    # alone does not suppress Linux piped core handlers or macOS crash dialogs.
    # Keep the suppression inside this child so unexpected test crashes are reported.
    script = """import os, resource, sys
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
if sys.platform.startswith('linux'):
    import ctypes
    libc = ctypes.CDLL(None, use_errno=True)
    libc.prctl.argtypes = [ctypes.c_int] + [ctypes.c_ulong] * 4
    PR_SET_DUMPABLE = 4
    if libc.prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))
elif sys.platform == 'darwin':
    import ctypes
    libc = ctypes.CDLL(None)
    task = ctypes.c_uint.in_dll(libc, 'mach_task_self_').value
    libc.task_set_exception_ports.argtypes = [
        ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_int, ctypes.c_int
    ]
    libc.task_set_exception_ports.restype = ctypes.c_int
    # Clear both immediate and deferred crash notifications on macOS.
    EXC_MASK_CRASH = 1 << 10
    EXC_MASK_CORPSE_NOTIFY = 1 << 13
    MACH_PORT_NULL = 0
    EXCEPTION_DEFAULT = 1
    # EXCEPTION_DEFAULT carries no thread state, so the flavor is unused.
    result = libc.task_set_exception_ports(
        task, EXC_MASK_CRASH | EXC_MASK_CORPSE_NOTIFY,
        MACH_PORT_NULL, EXCEPTION_DEFAULT, 0
    )
    if result != 0:
        raise RuntimeError(f'task_set_exception_ports failed: {result}')
os.abort()
"""
    return shlex.join([sys.executable, "-c", script])


def run_job_control_case(
    binary: str,
    command: str = (
        "stty tostop; "
        "f(){ sleep 0.01; printf 'tick\\n' >&2; /bin/echo target; }; "
        "f | grep target"
    ),
) -> JobControlResult:
    master_fd, slave_fd = os.openpty()
    os.set_blocking(master_fd, False)
    env = os.environ.copy()
    env.setdefault("TERM", "xterm-256color")

    process: subprocess.Popen[bytes] | None = None
    output = bytearray()
    timed_out = False

    try:
        process = subprocess.Popen(
            [binary, "--no-source", "--no-titleline", "--minimal", "-i", "-c", command],
            stdin=slave_fd,
            stdout=slave_fd,
            stderr=slave_fd,
            env=env,
            close_fds=True,
            start_new_session=True,
        )
        # Keep slave_fd open until the drain. macOS drops unread output at the last close.
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            # PTY closure can precede process exit. Wait for the child status.
            chunk = read_pty_chunk(master_fd, 65536)

            if chunk:
                output.extend(chunk)
            elif process.poll() is not None:
                break
            else:
                time.sleep(0.02)

        if process.poll() is None:
            timed_out = True
        else:
            drain_pty_output(master_fd, output)
    finally:
        os.close(slave_fd)
        os.close(master_fd)

        if process is not None and process.poll() is None:
            process.kill()
            process.wait(timeout=2.0)

    if process is None:
        raise AssertionError("failed to start cjsh")

    cleaned = sanitize_output(output.decode(errors="replace"))
    return JobControlResult(process.returncode, cleaned, timed_out)


def run_noninteractive_terminal_ownership_case(binary: str) -> JobControlResult:
    pid, master_fd = pty.fork()
    if pid == 0:
        before_pgid = os.getpgrp()
        before_foreground_pgid = os.tcgetpgrp(0)

        nested_pid = os.fork()
        if nested_pid == 0:
            os.execl(
                binary,
                binary,
                "--no-source",
                "--no-titleline",
                "--minimal",
                "-c",
                "true",
            )

        _, nested_status = os.waitpid(nested_pid, 0)
        after_foreground_pgid = os.tcgetpgrp(0)
        nested_return_code = os.waitstatus_to_exitcode(nested_status)
        preserved = (
            nested_return_code == 0
            and before_foreground_pgid == before_pgid
            and after_foreground_pgid == before_pgid
        )
        message = (
            f"caller_pgid={before_pgid} "
            f"foreground_before={before_foreground_pgid} "
            f"foreground_after={after_foreground_pgid} "
            f"nested_exit={nested_return_code}\n"
        )
        os.write(1, message.encode())
        os._exit(0 if preserved else 1)

    os.set_blocking(master_fd, False)
    output = bytearray()
    timed_out = False

    try:
        wait_status = wait_for_pty_child(pid, master_fd, output, 5.0, os.WNOHANG | os.WUNTRACED)

        if wait_status is None:
            timed_out = True
            os.kill(pid, signal.SIGKILL)
            _, wait_status = os.waitpid(pid, 0)
        elif os.WIFSTOPPED(wait_status):
            stop_signal = os.WSTOPSIG(wait_status)
            output.extend(f"caller stopped by signal {stop_signal}\n".encode())
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)

        drain_pty_output(master_fd, output)
    finally:
        os.close(master_fd)

    return_code = None
    if wait_status is not None and not os.WIFSTOPPED(wait_status):
        return_code = os.waitstatus_to_exitcode(wait_status)

    cleaned = sanitize_output(output.decode(errors="replace"))
    return JobControlResult(return_code, cleaned, timed_out)


def run_script_monitor_handoff_case(binary: str) -> JobControlResult:
    """Run a script with monitor mode on a terminal and report who holds the terminal."""
    probe = shlex.quote(sys.executable) + " -c " + shlex.quote(
        "import os; "
        "print('job-foreground' if os.tcgetpgrp(0) == os.getpgrp() else 'job-background')"
    )
    pid, master_fd = pty.fork()
    if pid == 0:
        before_pgid = os.getpgrp()
        nested_pid = os.fork()
        if nested_pid == 0:
            os.execl(
                binary,
                binary,
                "--no-source",
                "--no-titleline",
                "--minimal",
                "-c",
                f"set -m; {probe}; ({probe}); set +m; {probe}",
            )
        os.waitpid(nested_pid, 0)
        returned = os.tcgetpgrp(0) == before_pgid
        os.write(1, f"terminal-returned={returned}\n".encode())
        os._exit(0)

    os.set_blocking(master_fd, False)
    return finish_pty_child(pid, master_fd, 10.0)


def run_controlling_terminal_case(
    binary: str,
    command: str,
    extra_env: dict[str, str] | None = None,
    enable_tostop: bool = False,
    timeout_cleanup: Callable[[], None] | None = None,
) -> JobControlResult:
    pid, master_fd = pty.fork()
    if pid == 0:
        if enable_tostop:
            terminal_modes = termios.tcgetattr(0)
            terminal_modes[3] |= termios.TOSTOP
            termios.tcsetattr(0, termios.TCSANOW, terminal_modes)
        child_env = os.environ.copy()
        if extra_env is not None:
            child_env.update(extra_env)
        # CTest supplies the locally built cjsh binary, while each command and
        # environment override is defined by this test. The target shell's -c
        # parsing is intentional and no intermediary host shell is invoked.
        os.execve(  # nosemgrep
            binary,
            [
                binary,
                "--no-source",
                "--no-titleline",
                "--minimal",
                "-i",
                "-c",
                command,
            ],
            child_env,
        )

    os.set_blocking(master_fd, False)
    return finish_pty_child(pid, master_fd, 5.0, timeout_cleanup)


def kill_test_children(*pid_files: Path) -> None:
    for pid_file in pid_files:
        if pid_file.exists():
            pid_text = pid_file.read_text().strip()
            if pid_text.isdecimal() and int(pid_text) > 0:
                try:
                    os.kill(int(pid_text), signal.SIGKILL)
                except ProcessLookupError:
                    pass


def check_stopped_subshell(binary: str) -> None:
    for stop in (signal.SIGSTOP, signal.SIGTSTP):
        with tempfile.TemporaryDirectory() as directory:
            pid_file = Path(directory) / "child.pid"
            child = shlex.join([
                sys.executable, "-c",
                "import os, sys; from pathlib import Path; "
                "Path(sys.argv[1]).write_text(str(os.getpid())); "
                "assert os.tcgetpgrp(0) == os.getpgrp(); "
                "os.kill(os.getpid(), int(sys.argv[2])); "
                "assert os.tcgetpgrp(0) == os.getpgrp(); sys.exit(7)",
                str(pid_file), str(int(stop)),
            ])
            result = run_controlling_terminal_case(
                binary, "trap 'echo unexpected-terminal-signal' TTOU; "
                f"(case $- in *m*) ;; *) exit 1 ;; esac; exec {child}); "
                "echo stopped=$?; fg >/dev/null; exit $?",
                timeout_cleanup=lambda: kill_test_children(pid_file),
            )
            try:
                require(
                    not result.timed_out
                    and "unexpected-terminal-signal" not in result.output.splitlines()
                    and "tcsetpgrp" not in result.output
                    and f"stopped={128 + stop}" in result.output.splitlines()
                    and result.return_code == 7,
                    f"{stop.name} subshell returned {result.return_code}\n{result.output}",
                )
            except AssertionError:
                if not result.timed_out:
                    kill_test_children(pid_file)
                raise


def run_partial_pipeline_case(
    binary: str, startup_delay: float = 0, exit_delay: float = 0
) -> JobControlResult:
    with tempfile.TemporaryDirectory(prefix="cjsh-partial-pipeline-") as directory:
        left_pid = Path(directory) / "left.pid"
        right_pid = Path(directory) / "right.pid"
        release = shlex.quote(str(Path(directory) / "release"))
        snapshot = shlex.quote(str(Path(directory) / "stopped"))
        left = shlex.join([
            "sh", "-c",
            f'sleep {startup_delay}; echo $$ > "$1"; kill -STOP $$; exit 0',
            "left", str(left_pid),
        ])
        right = shlex.join([
            "sh", "-c",
            'echo $$ > "$1"; while [ ! -f "$2" ]; do sleep 0.01; done; '
            f"sleep {exit_delay}; exit 9",
            "right", str(right_pid), str(Path(directory) / "release"),
        ])
        # Hold the right member alive until the partial-state checks finish.
        # Observe the left member's actual stop, then wait for the shell to reap
        # the right member's exit instead of assuming either happened after a sleep.
        command = (
            f"{left} | {right} & p=$!; "
            f"while [ ! -s {shlex.quote(str(left_pid))} ] || "
            f"[ ! -s {shlex.quote(str(right_pid))} ]; do sleep 0.01; done; "
            f"left_pid=$(cat {shlex.quote(str(left_pid))}); "
            "while :; do state=$(ps -o stat= -p \"$left_pid\") || exit 1; "
            "case \"$state\" in *T*) break ;; esac; sleep 0.01; done; "
            "printf 'partial-running-begin\\n'; jobs -r %1; "
            "printf 'partial-running-end\\n'; "
            "printf 'partial-stopped-begin\\n'; jobs -s %1; "
            "printf 'partial-stopped-end\\n'; "
            f"touch {release}; "
            f"while :; do jobs -s %1 > {snapshot}; "
            f"[ -s {snapshot} ] && break; sleep 0.01; done; "
            f"printf 'all-stopped-begin\\n'; cat {snapshot}; "
            "printf 'all-stopped-end\\n'; kill -CONT %1; "
            "wait $p; printf 'partial-pipeline-status=%s\\n' \"$?\"; exit 0"
        )
        completed = False
        try:
            result = run_controlling_terminal_case(
                binary, command, timeout_cleanup=lambda: kill_test_children(left_pid, right_pid)
            )
            completed = not result.timed_out and result.return_code == 0
            return result
        finally:
            if not completed:
                kill_test_children(left_pid, right_pid)


def require_partial_pipeline_state(result: JobControlResult) -> None:
    require(
        not result.timed_out
        and result.return_code == 0
        and "Running" in text_between(
            result.output, "partial-running-begin", "partial-running-end"
        )
        and "Stopped" not in text_between(
            result.output, "partial-stopped-begin", "partial-stopped-end"
        )
        and "Stopped" in text_between(
            result.output, "all-stopped-begin", "all-stopped-end"
        )
        and "partial-pipeline-status=9" in result.output,
        "partial pipeline state aggregation failed:\n" + result.output,
    )


def run_control_character_case(binary: str) -> ControlCharacterResult:
    prompt_input_start = b"\x1b]133;B\x1b\\"
    pid, master_fd = pty.fork()
    if pid == 0:
        child_env = os.environ.copy()
        child_env.setdefault("TERM", "xterm-256color")
        os.execve(  # nosemgrep
            binary,
            [
                binary,
                "--no-source",
                "--no-titleline",
                "--minimal",
                "--no-prompt-vars",
                "-i",
            ],
            child_env,
        )

    os.set_blocking(master_fd, False)
    output = bytearray()
    wait_status: int | None = None
    timed_out = False
    sent_stop = False
    released_fg = False
    sent_interrupt = False
    initial_job_foreground = False
    shell_foreground_before_fg = False
    resumed_job_foreground = False
    shell_foreground_after_interrupt = False
    initial_command_sent = False
    followup_commands_sent = False
    exit_command_sent = False
    cursor_tail = b""
    stop_start = 0
    interrupt_start = 0

    try:
        # Give each terminal handoff its own deadline. Startup and command
        # highlighting can otherwise consume the whole budget on a busy runner
        # before Ctrl-Z has even been sent.
        deadline = time.monotonic() + 10.0
        waiting_for = "initial prompt"
        while time.monotonic() < deadline:
            if chunk := read_pty_chunk(master_fd):
                cursor_tail = append_terminal_output(
                    master_fd, output, chunk, cursor_tail, CURSOR_RESPONSE
                )

            current_output = sanitize_output(output.decode(errors="replace"))
            # Wait for the editor at each handoff. Sending setup text during a
            # cursor query or terminal recovery can consume its first bytes.
            if not initial_command_sent and prompt_input_start in output:
                # The job is one process that starts nothing after it is ready. A Ctrl-Z
                # during a vfork stops only the child, and one during an exec can be lost.
                job = (
                    "import signal, time; signal.signal(signal.SIGINT, signal.SIG_DFL); "
                    'print("foreground-" + "ready", flush=True); time.sleep(300)'
                )
                os.write(
                    master_fd,
                    b"\x1b[200~" + f"{shlex.quote(sys.executable)} -c '{job}'".encode()
                    + b"\x1b[201~\r",
                )
                initial_command_sent = True
                deadline = time.monotonic() + 10.0
                waiting_for = "foreground command readiness"

            if not sent_stop and "foreground-ready" in current_output:
                initial_job_foreground = os.tcgetpgrp(master_fd) != pid
                stop_start = len(output)
                os.write(master_fd, b"\x1a")
                sent_stop = True
                deadline = time.monotonic() + 10.0
                waiting_for = "prompt after Ctrl-Z"

            if (
                sent_stop
                and not followup_commands_sent
                and "Stopped" in current_output
                and prompt_input_start in output[stop_start:]
            ):
                os.write(
                    master_fd,
                    b"\x1b[200~jobs -s; bg; jobs -r; printf 'about-to-%s\\n' fg; "
                    b"read fg_gate; fg\x1b[201~\r",
                )
                followup_commands_sent = True
                deadline = time.monotonic() + 10.0
                waiting_for = "foreground resume gate"

            if followup_commands_sent and not released_fg and "about-to-fg" in current_output:
                shell_foreground_before_fg = os.tcgetpgrp(master_fd) == pid
                os.write(master_fd, b"continue-to-fg\r")
                released_fg = True
                deadline = time.monotonic() + 10.0
                waiting_for = "resumed foreground ownership"

            if released_fg and not sent_interrupt:
                foreground_pgid = os.tcgetpgrp(master_fd)
                if foreground_pgid > 0 and foreground_pgid != pid:
                    resumed_job_foreground = True
                    interrupt_start = len(output)
                    os.write(master_fd, b"\x03")
                    sent_interrupt = True
                    deadline = time.monotonic() + 10.0
                    waiting_for = "prompt after Ctrl-C"

            if sent_interrupt and not exit_command_sent:
                try:
                    shell_foreground_after_interrupt = os.tcgetpgrp(master_fd) == pid
                except OSError:
                    shell_foreground_after_interrupt = False
                if (
                    shell_foreground_after_interrupt
                    and prompt_input_start in output[interrupt_start:]
                ):
                    os.write(
                        master_fd,
                        b"\x1b[200~printf 'after-int=%s shell-%s\\n' \"$?\" alive; "
                        b"exit\x1b[201~\r",
                    )
                    exit_command_sent = True
                    deadline = time.monotonic() + 10.0
                    waiting_for = "shell exit"

            waited_pid, status = os.waitpid(pid, os.WNOHANG)
            if waited_pid == pid:
                wait_status = status
                break
            time.sleep(0.01)

        if wait_status is None:
            timed_out = True
            output.extend(f"\nTimed out waiting for {waiting_for}\n".encode())
    finally:
        if wait_status is None:
            try:
                foreground_pgid = os.tcgetpgrp(master_fd)
                if foreground_pgid > 0 and foreground_pgid != pid:
                    os.killpg(foreground_pgid, signal.SIGKILL)
            except (OSError, ProcessLookupError):
                pass
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            _, wait_status = os.waitpid(pid, 0)

        drain_pty_output(master_fd, output)
        os.close(master_fd)

    return_code = (
        None if wait_status is None else os.waitstatus_to_exitcode(wait_status)
    )
    cleaned = sanitize_output(output.decode(errors="replace"))
    return ControlCharacterResult(
        JobControlResult(return_code, cleaned, timed_out),
        initial_job_foreground,
        shell_foreground_before_fg,
        resumed_job_foreground,
        shell_foreground_after_interrupt,
    )


def run_background_shell_startup_case(
    binary: str, login_shell: bool = False
) -> JobControlResult:
    driver_pid, master_fd = pty.fork()
    if driver_pid == 0:
        nested_pid = os.fork()
        if nested_pid == 0:
            # Ignored dispositions survive exec. A robust interactive shell must still restore
            # SIGTTIN before performing its background-startup handshake.
            signal.signal(signal.SIGTTIN, signal.SIG_IGN)
            signal.signal(signal.SIGTTOU, signal.SIG_DFL)
            signal.signal(signal.SIGTSTP, signal.SIG_DFL)
            os.setpgid(0, 0)
            child_env = os.environ.copy()
            child_env.setdefault("TERM", "xterm-256color")
            os.execve(  # nosemgrep
                binary,
                [
                    "-cjsh" if login_shell else binary,
                    "--no-source",
                    "--no-titleline",
                    "--minimal",
                    "-i",
                    "-c",
                    "printf 'background-init-ok\\n'",
                ],
                child_env,
            )

        try:
            os.setpgid(nested_pid, nested_pid)
        except OSError as exc:
            if exc.errno not in (errno.EACCES, errno.EPERM):
                raise

        os.write(
            1,
            (
                f"startup-driver-pgid={os.getpgrp()} "
                f"foreground={os.tcgetpgrp(0)} "
                f"nested-pgid={os.getpgid(nested_pid)}\n"
            ).encode(),
        )

        first_status: int | None = None
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            waited_pid, status = os.waitpid(
                nested_pid, os.WNOHANG | os.WUNTRACED
            )
            if waited_pid == nested_pid:
                first_status = status
                break
            time.sleep(0.01)

        stop_signal = 0
        nested_exit = -1
        restored = False
        if (
            not login_shell
            and first_status is not None
            and os.WIFSTOPPED(first_status)
        ):
            stop_signal = os.WSTOPSIG(first_status)
            signal.signal(signal.SIGTTOU, signal.SIG_IGN)
            os.tcsetpgrp(0, nested_pid)
            os.killpg(nested_pid, signal.SIGCONT)

            final_status: int | None = None
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                waited_pid, status = os.waitpid(nested_pid, os.WNOHANG)
                if waited_pid == nested_pid:
                    final_status = status
                    break
                time.sleep(0.01)

            if final_status is None:
                os.killpg(nested_pid, signal.SIGKILL)
                _, final_status = os.waitpid(nested_pid, 0)
            nested_exit = os.waitstatus_to_exitcode(final_status)
            os.tcsetpgrp(0, os.getpgrp())
            restored = os.tcgetpgrp(0) == os.getpgrp()
        elif first_status is not None and not os.WIFSTOPPED(first_status):
            nested_exit = os.waitstatus_to_exitcode(first_status)
        else:
            if first_status is not None and os.WIFSTOPPED(first_status):
                stop_signal = os.WSTOPSIG(first_status)
            if first_status is None:
                try:
                    os.killpg(nested_pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                _, first_status = os.waitpid(nested_pid, 0)
            else:
                try:
                    os.killpg(nested_pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                _, first_status = os.waitpid(nested_pid, 0)
            nested_exit = os.waitstatus_to_exitcode(first_status)

        signal.signal(signal.SIGTTOU, signal.SIG_IGN)
        os.tcsetpgrp(0, os.getpgrp())
        restored = os.tcgetpgrp(0) == os.getpgrp()

        message = (
            f"startup_stop={stop_signal} nested_exit={nested_exit} "
            f"foreground_restored={int(restored)}\n"
        )
        os.write(1, message.encode())
        expected = (
            stop_signal == 0 if login_shell else stop_signal == signal.SIGTTIN
        ) and nested_exit == 0 and restored
        os._exit(0 if expected else 1)

    os.set_blocking(master_fd, False)
    return finish_pty_child(driver_pid, master_fd, 8.0)


def run_injected_foreground_race_case(
    binary: str, injector: str
) -> tuple[JobControlResult, bool, bool]:
    unique_suffix = f"{os.getpid()}-{time.monotonic_ns()}"
    target_file = f"/tmp/cjsh-fg-race-target-{unique_suffix}"
    arm_file = f"/tmp/cjsh-fg-race-arm-{unique_suffix}"
    result_file = f"/tmp/cjsh-fg-race-result-{unique_suffix}"
    preload_leak_file = f"/tmp/cjsh-fg-race-preload-leak-{unique_suffix}"
    paths = (target_file, arm_file, result_file, preload_leak_file)

    preload_variable = (
        "DYLD_INSERT_LIBRARIES" if sys.platform == "darwin" else "LD_PRELOAD"
    )
    existing_preload = os.environ.get(preload_variable, "")
    preload_value = injector
    if existing_preload:
        preload_value += os.pathsep + existing_preload

    env = {
        preload_variable: preload_value,
        "CJSH_TEST_FG_RACE_TARGET_FILE": target_file,
        "CJSH_TEST_FG_RACE_ARM_FILE": arm_file,
        "CJSH_TEST_FG_RACE_RESULT_FILE": result_file,
    }

    for path in paths:
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass

    try:
        result = run_controlling_terminal_case(
            binary,
            "sh -c 'if [ -n "
            '"${DYLD_INSERT_LIBRARIES-}${LD_PRELOAD-}"'
            f" ]; then touch {preload_leak_file}; fi; "
            f"echo $$ > {target_file}; kill -TSTP $$; sleep 30'; "
            f"touch {arm_file}; fg; fg_status=$?; "
            "printf 'jobs-count=%s\\n' \"$(jobs | wc -l | tr -d ' ')\"; exit $fg_status",
            env,
        )
        injection_triggered = os.path.exists(result_file)
        child_preload_clean = not os.path.exists(preload_leak_file)
    finally:
        for path in paths:
            try:
                os.unlink(path)
            except FileNotFoundError:
                pass

    return result, injection_triggered, child_preload_clean


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def check_interrupted_foreground_stop(binary: str, injector: str) -> None:
    preload_variable = (
        "DYLD_INSERT_LIBRARIES" if sys.platform == "darwin" else "LD_PRELOAD"
    )
    for prefix in ("", "printf input | "):
        with tempfile.TemporaryDirectory(prefix="cjsh-wait-stop-race-") as directory:
            marker = os.path.join(directory, "injected")
            result = run_controlling_terminal_case(
                binary,
                prefix + "sh -c 'kill -STOP $$; exit 7'; "
                "fg; printf 'resumed=%s\\n' \"$?\"",
                {
                    preload_variable: injector,
                    "CJSH_TEST_WAIT_STOP_RACE_RESULT_FILE": marker,
                },
            )
            require(
                os.path.exists(marker)
                and not result.timed_out
                and result.return_code == 0
                and "Stopped" in result.output
                and "resumed=7" in result.output,
                "interrupted foreground wait lost a stop report:\n"
                f"pipeline={bool(prefix)} timed_out={result.timed_out}\n{result.output}",
            )


def run_checks(checks: list[tuple[str, Callable[[], None]]], suite_name: str) -> int:
    failures = 0
    for label, check in checks:
        try:
            check()
        except Exception as exc:
            failures += 1
            message = f"{type(exc).__name__}: {exc}".replace("\n", "\n    ")
            print(f"FAIL: {label}: {message}", file=sys.stderr)
        else:
            print(f"PASS: {label}")

    if failures:
        print(f"{failures}/{len(checks)} {suite_name} tests failed", file=sys.stderr)
        return 1

    print(f"All {len(checks)} {suite_name} tests passed")
    return 0


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(
            "usage: test_function_pipeline_job_control.py <cjsh_binary> "
            "<fg_race_injector>",
            file=sys.stderr,
        )
        return 2

    try:
        result = run_job_control_case(argv[0])
        abort_result = run_job_control_case(argv[0], abort_command())
        pipeline_abort_result = run_job_control_case(
            argv[0], "printf ignored | " + abort_command()
        )
        term_result = run_job_control_case(argv[0], "sh -c 'kill -TERM $$'")
        kill_result = run_job_control_case(argv[0], "sh -c 'kill -KILL $$'")
        background_term_result = run_job_control_case(
            argv[0], "sh -c 'kill -TERM $$' & " + WAIT_FOR_EXIT
        )
        background_exit_result = run_job_control_case(
            argv[0], "sh -c 'exit 42' & " + WAIT_FOR_EXIT
        )
        foreground_exit_result = run_job_control_case(argv[0], "sh -c 'exit 42'")
        ownership_result = run_noninteractive_terminal_ownership_case(argv[0])
        script_handoff_result = run_script_monitor_handoff_case(argv[0])
        sigttin_result = run_controlling_terminal_case(
            argv[0],
            "cat & " + WAIT_FOR_STOP + "; jobs -s; "
            "kill -CONT %1; kill -TERM %1; wait %1; exit 0",
        )
        sigttou_result = run_controlling_terminal_case(
            argv[0],
            "sh -c 'printf background-writer\\n' & " + WAIT_FOR_STOP + "; "
            "printf 'sigttou-jobs-begin\\n'; jobs -s %1; "
            "printf 'sigttou-jobs-end\\n'; "
            "kill -KILL %1; wait %1; exit 0",
            enable_tostop=True,
        )
        monitor_off_reader_result = run_controlling_terminal_case(
            argv[0],
            "set +m; cat & p=$!; wait $p; s=$?; "
            "printf 'monitor_off_flags=%s status=%s\\n' \"$-\" \"$s\"",
        )
        monitor_toggle_result = run_controlling_terminal_case(
            argv[0],
            "set +m; off=$-; set -m; on=$-; "
            "printf 'monitor_flags=%s|%s\\n' \"$off\" \"$on\"",
        )
        pipeline_lifetime_result = run_controlling_terminal_case(
            argv[0],
            "sh -c 'sleep 0.2' | sh -c 'exit 7' & p=$!; "
            "sleep 0.05; jobs -r; wait $p; printf 'pipeline_status=%s\\n' \"$?\"",
        )
        subshell_exec_parent = run_controlling_terminal_case(
            argv[0],
            """(p=$(exec sh -c 'echo "$PPID"'); sh -c 'test "$PPID" = "$1"' sh "$p")""",
        )
        partial_pipeline_result = run_partial_pipeline_case(argv[0])
        delayed_partial_pipeline_result = run_partial_pipeline_case(
            argv[0], startup_delay=0.6, exit_delay=0.6,
        )
        control_character_result = run_control_character_case(argv[0])
        background_startup_result = run_background_shell_startup_case(argv[0])
        login_startup_result = run_background_shell_startup_case(
            argv[0], login_shell=True
        )
        termios_state_file = f"/tmp/cjsh-termios-state-{os.getpid()}-{time.monotonic_ns()}"
        try:
            os.unlink(termios_state_file)
        except FileNotFoundError:
            pass
        try:
            termios_result = run_controlling_terminal_case(
                argv[0],
                "initial=$(stty -g); "
                "sh -c 'stty -echo; stty -g > "
                f"{termios_state_file}; kill -TSTP $$; "
                "if [ \"$(stty -g)\" = \"$(cat "
                f"{termios_state_file})\" ]; then echo job-mode-restored; "
                "else echo job-mode-lost; fi; stty echo'; "
                "after_stop=$(stty -g); "
                "if [ \"$initial\" = \"$after_stop\" ]; then "
                "echo shell-mode-restored; else echo shell-mode-lost; fi; "
                "fg; final=$(stty -g); "
                "if [ \"$initial\" = \"$final\" ]; then "
                "echo final-mode-restored; else echo final-mode-lost; fi; exit 0",
            )
        finally:
            try:
                os.unlink(termios_state_file)
            except FileNotFoundError:
                pass
        resumed_termination_result = run_controlling_terminal_case(
            argv[0], "sh -c 'kill -TSTP $$; kill -INT $$'; fg"
        )
        termination_marker = f"/tmp/cjsh-fg-termination-{os.getpid()}"
        try:
            os.unlink(termination_marker)
        except FileNotFoundError:
            pass
        try:
            externally_terminated_result = run_controlling_terminal_case(
                argv[0],
                "sh -c 'target=$$; "
                f"(while [ ! -e {termination_marker} ]; do sleep 0.01; done; "
                "kill -TERM $target) & kill -TSTP $$'; "
                f"jobs -l; touch {termination_marker}; sleep 0.1; fg",
            )
        finally:
            try:
                os.unlink(termination_marker)
            except FileNotFoundError:
                pass
        skip_preload_injection = (
            os.environ.get("CJSH_TEST_SKIP_PRELOAD_INJECTION") == "1"
        )
        if not skip_preload_injection:
            (
                injected_race_result,
                injection_triggered,
                child_preload_clean,
            ) = run_injected_foreground_race_case(argv[0], argv[1])
    except Exception as exc:
        message = f"{type(exc).__name__}: {exc}".replace("\n", "\n    ")
        print(
            f"FAIL: function pipeline command setup: {message}",
            file=sys.stderr,
        )
        print("1/1 function pipeline job-control tests failed", file=sys.stderr)
        return 1

    checks: list[tuple[str, Callable[[], None]]] = [
        (
            "exec inside a monitored substitution preserves its parent PID",
            lambda: require(
                not subshell_exec_parent.timed_out and subshell_exec_parent.return_code == 0,
                f"exec reported a different parent PID\n{subshell_exec_parent.output}",
            ),
        ),
        ("fg resumes a stopped subshell", lambda: check_stopped_subshell(argv[0])),
        (
            "function pipeline command completes",
            lambda: require(
                not result.timed_out,
                f"cjsh did not finish the function pipeline command in time:\n{result.output}",
            ),
        ),
        (
            "function pipeline exits successfully",
            lambda: require(
                result.return_code == 0,
                f"cjsh exited with {result.return_code}:\n{result.output}",
            ),
        ),
        (
            "function pipeline stays in foreground",
            lambda: require(
                "Stopped" not in result.output,
                f"pipeline job unexpectedly stopped:\n{result.output}",
            ),
        ),
        (
            "function pipeline produces grep output",
            lambda: require(
                "target" in result.output,
                f"expected grep output was missing:\n{result.output}",
            ),
        ),
        (
            "non-interactive cjsh preserves caller terminal ownership",
            lambda: require(
                not ownership_result.timed_out and ownership_result.return_code == 0,
                "non-interactive cjsh changed its caller's foreground process group:\n"
                f"{ownership_result.output}",
            ),
        ),
        (
            "a script with monitor mode gives the terminal to a foreground job",
            lambda: require(
                not script_handoff_result.timed_out
                and script_handoff_result.output.count("job-foreground") == 3
                and "terminal-returned=True" in script_handoff_result.output,
                "the job did not get the terminal, or the caller did not get it back:\n"
                f"{script_handoff_result.output}",
            ),
        ),
        (
            "background terminal reader stops through SIGTTIN",
            lambda: require(
                not sigttin_result.timed_out
                and sigttin_result.return_code == 0
                and "Stopped" in sigttin_result.output
                and "cat" in sigttin_result.output,
                "background terminal input did not produce a stopped job:\n"
                f"{sigttin_result.output}",
            ),
        ),
        (
            "background terminal writer stops through SIGTTOU",
            lambda: require(
                not sigttou_result.timed_out
                and sigttou_result.return_code == 0
                and "Stopped" in text_between(
                    sigttou_result.output, "sigttou-jobs-begin", "sigttou-jobs-end"
                )
                and "background-writer" in sigttou_result.output,
                "background terminal output with TOSTOP did not stop the job:\n"
                f"{sigttou_result.output}",
            ),
        ),
        (
            "monitor-off asynchronous stdin uses devnull",
            lambda: require(
                not monitor_off_reader_result.timed_out
                and monitor_off_reader_result.return_code == 0
                and "status=0" in monitor_off_reader_result.output
                and "Stopped" not in monitor_off_reader_result.output
                and "monitor_off_flags=hiB" in monitor_off_reader_result.output,
                "set +m background terminal input handling failed:\n"
                f"{monitor_off_reader_result.output}",
            ),
        ),
        (
            "set plus/minus m toggles monitor flag",
            lambda: require(
                not monitor_toggle_result.timed_out
                and monitor_toggle_result.return_code == 0
                and "monitor_flags=hiBc|himBc" in monitor_toggle_result.output,
                "monitor flag did not toggle in $-:\n"
                f"{monitor_toggle_result.output}",
            ),
        ),
        (
            "pipeline remains running after last process exits",
            lambda: require(
                not pipeline_lifetime_result.timed_out
                and pipeline_lifetime_result.return_code == 0
                and "Running" in pipeline_lifetime_result.output
                and "pipeline_status=7" in pipeline_lifetime_result.output,
                "pipeline job lifetime/status aggregation failed:\n"
                f"{pipeline_lifetime_result.output}",
            ),
        ),
        (
            "partially stopped pipeline remains running until all live members stop",
            lambda: require_partial_pipeline_state(partial_pipeline_result),
        ),
        (
            "partial pipeline state checks tolerate delayed child startup and exit",
            lambda: require_partial_pipeline_state(delayed_partial_pipeline_result),
        ),
        (
            "terminal control characters drive stop background foreground interrupt",
            lambda: require(
                not control_character_result.command.timed_out
                and control_character_result.command.return_code == 0
                and "Stopped" in control_character_result.command.output
                and "Running" in control_character_result.command.output
                and "after-int=130 shell-alive" in control_character_result.command.output,
                "Ctrl-Z/bg/fg/Ctrl-C lifecycle failed:\n"
                f"{control_character_result.command.output}",
            ),
        ),
        (
            "terminal ownership follows control-character foreground lifecycle",
            lambda: require(
                control_character_result.initial_job_foreground
                and control_character_result.shell_foreground_before_fg
                and control_character_result.resumed_job_foreground
                and control_character_result.shell_foreground_after_interrupt,
                "foreground process-group ownership was incorrect during "
                "Ctrl-Z/bg/fg/Ctrl-C lifecycle:\n"
                f"initial_job={control_character_result.initial_job_foreground} "
                f"shell_before_fg={control_character_result.shell_foreground_before_fg} "
                f"resumed_job={control_character_result.resumed_job_foreground} "
                f"shell_after_interrupt="
                f"{control_character_result.shell_foreground_after_interrupt}\n"
                f"{control_character_result.command.output}",
            ),
        ),
        (
            "background-started interactive shell waits through SIGTTIN",
            lambda: require(
                not background_startup_result.timed_out
                and background_startup_result.return_code == 0
                and "background-init-ok" in background_startup_result.output
                and f"startup_stop={signal.SIGTTIN}" in background_startup_result.output
                and "nested_exit=0" in background_startup_result.output
                and "foreground_restored=1" in background_startup_result.output,
                "interactive startup did not honor foreground process-group semantics:\n"
                f"{background_startup_result.output}",
            ),
        ),
        (
            "login shell claims its launcher's foreground terminal",
            lambda: require(
                not login_startup_result.timed_out
                and login_startup_result.return_code == 0
                and "background-init-ok" in login_startup_result.output
                and "startup_stop=0" in login_startup_result.output
                and "nested_exit=0" in login_startup_result.output
                and "foreground_restored=1" in login_startup_result.output,
                "login shell startup deadlocked before claiming the terminal:\n"
                f"{login_startup_result.output}",
            ),
        ),
        (
            "stopped foreground job and shell preserve their terminal modes",
            lambda: require(
                not termios_result.timed_out
                and termios_result.return_code == 0
                and "shell-mode-restored" in termios_result.output
                and "job-mode-restored" in termios_result.output
                and "final-mode-restored" in termios_result.output
                and "\njob-mode-lost\n" not in termios_result.output
                and "\nshell-mode-lost\n" not in termios_result.output
                and "\nfinal-mode-lost\n" not in termios_result.output,
                "terminal modes were not preserved across stop and fg:\n"
                f"return_code={termios_result.return_code} "
                f"timed_out={termios_result.timed_out}\n{termios_result.output}",
            ),
        ),
        (
            "foreground SIGABRT preserves signal exit status",
            lambda: require(
                not abort_result.timed_out
                and abort_result.return_code == 128 + signal.SIGABRT,
                "SIGABRT command returned the wrong status:\n"
                f"return_code={abort_result.return_code} "
                f"timed_out={abort_result.timed_out}\n{abort_result.output}",
            ),
        ),
        (
            "foreground SIGABRT reports Abort",
            lambda: require(
                "Abort (SIGABRT)" in abort_result.output
                and abort_result.output.count("SIGABRT") == 1,
                f"SIGABRT diagnostic was missing or duplicated:\n{abort_result.output}",
            ),
        ),
        (
            "foreground pipeline SIGABRT preserves status and diagnostic",
            lambda: require(
                not pipeline_abort_result.timed_out
                and pipeline_abort_result.return_code == 128 + signal.SIGABRT
                and "Abort" in pipeline_abort_result.output,
                "pipeline SIGABRT handling failed:\n"
                f"return_code={pipeline_abort_result.return_code} "
                f"timed_out={pipeline_abort_result.timed_out}\n"
                f"{pipeline_abort_result.output}",
            ),
        ),
        (
            "foreground SIGTERM uses centralized signal notification",
            lambda: require(
                not term_result.timed_out
                and term_result.return_code == 128 + signal.SIGTERM
                and term_result.output.count("SIGTERM") == 1,
                "SIGTERM handling failed or reported more than once:\n"
                f"return_code={term_result.return_code}\n{term_result.output}",
            ),
        ),
        (
            "foreground SIGKILL uses centralized signal notification",
            lambda: require(
                not kill_result.timed_out
                and kill_result.return_code == 128 + signal.SIGKILL
                and kill_result.output.count("SIGKILL") == 1,
                "SIGKILL handling failed or reported more than once:\n"
                f"return_code={kill_result.return_code}\n{kill_result.output}",
            ),
        ),
        (
            "background signal notification is emitted once",
            lambda: require(
                not background_term_result.timed_out
                and background_term_result.return_code == 0
                and background_term_result.output.count("SIGTERM") == 1,
                "background SIGTERM notification failed:\n"
                f"return_code={background_term_result.return_code}\n"
                f"{background_term_result.output}",
            ),
        ),
        (
            "background nonzero exit notification is emitted once",
            lambda: require(
                not background_exit_result.timed_out
                and background_exit_result.return_code == 0
                and background_exit_result.output.count("Exit 42") == 1,
                "background exit notification failed:\n"
                f"return_code={background_exit_result.return_code}\n"
                f"{background_exit_result.output}",
            ),
        ),
        (
            "foreground nonzero exit stays silent",
            lambda: require(
                not foreground_exit_result.timed_out
                and foreground_exit_result.return_code == 42
                and "Exit 42" not in foreground_exit_result.output,
                "foreground exit was reported as a background job:\n"
                f"return_code={foreground_exit_result.return_code}\n"
                f"{foreground_exit_result.output}",
            ),
        ),
        (
            "resumed foreground job reports signal termination",
            lambda: require(
                not resumed_termination_result.timed_out
                and resumed_termination_result.return_code == 128 + signal.SIGINT
                and resumed_termination_result.output.count("SIGINT") == 1,
                "stopped job terminated after fg was not reported exactly once:\n"
                f"return_code={resumed_termination_result.return_code}\n"
                f"{resumed_termination_result.output}",
            ),
        ),
        (
            "externally terminated stopped job is not handed the terminal",
            lambda: require(
                not externally_terminated_result.timed_out
                and externally_terminated_result.output.count("SIGTERM") == 1
                and "tcsetpgrp" not in externally_terminated_result.output,
                "fg attempted terminal handoff for an externally terminated job:\n"
                f"return_code={externally_terminated_result.return_code}\n"
                f"{externally_terminated_result.output}",
            ),
        ),
    ]

    if not skip_preload_injection:
        checks.append(
            (
                "interrupted foreground waits preserve child stop reports",
                lambda: check_interrupted_foreground_stop(argv[0], argv[1]),
            )
        )
        checks.append(
            (
                "fg recovers when termination races with terminal handoff",
                lambda: require(
                    injection_triggered
                    and child_preload_clean
                    and not injected_race_result.timed_out
                    and injected_race_result.return_code == 128 + signal.SIGTERM
                    and injected_race_result.output.count("SIGTERM") == 1
                    and "tcsetpgrp" not in injected_race_result.output
                    and "killpg" not in injected_race_result.output
                    and "jobs-count=0" in injected_race_result.output,
                    "fg did not recover cleanly from termination during terminal handoff:\n"
                    f"injection_triggered={injection_triggered}\n"
                    f"child_preload_clean={child_preload_clean}\n"
                    f"return_code={injected_race_result.return_code}\n"
                    f"{injected_race_result.output}",
                ),
            )
        )

    return run_checks(checks, "function pipeline job-control")


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
