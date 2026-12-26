#!/usr/bin/env python3

# test_startup_interrupt.py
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

"""Make one system call of the shell fail, and check the result and the message.

A fault that the shell can handle, such as EINTR, must give the normal result. Each other fault must
give a message, and the shell must continue. syscall_fault_injector.c explains the faults.
"""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import errno
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output

EXTERNAL = "/bin/echo hi"
SUBSTITUTION = 'x=$(/bin/echo hi); s=$?; echo "<$x>"; (exit $s)'
PROCESS_SUBSTITUTION = "cat <(echo hi)"
LONG_INPUT = 'cat <<< "$LONG" | wc -c | tr -d " "'
COPROCESS = 'coproc { echo hi; }; read x <&"${COPROC[0]-9}"; echo "<$x>"'
BACKGROUND = "/bin/echo hi & wait $!"
READ_FILE = 'x=$(<text); s=$?; echo "<$x>"; (exit $s)'
HERE = "cannot redirect here string"

# Function, calls that pass, error, process, script, status, standard output, message.
FAULTS = [
    # The shell repeats an interrupted call.
    ("read", 0, "EINTR", "shell", READ_FILE, 0, "<hi>\n", None),
    ("read", 0, "EINTR", "shell", SUBSTITUTION, 0, "<hi>\n", None),
    ("read", 0, "EINTR", "shell", "read x < text; echo $x", 0, "hi\n", None),
    ("poll", 0, "EINTR", "shell", SUBSTITUTION, 0, "<hi>\n", None),
    ("write", 0, "EINTR", "shell", "echo hi | cat | cat", 0, "hi\n", None),
    ("write", 0, "EINTR", "child", "cat <<< hi", 0, "hi\n", None),
    ("waitpid", 0, "EINTR", "shell", EXTERNAL, 0, "hi\n", None),
    ("waitpid", 2, "EINTR", "shell", EXTERNAL, 0, "hi\n", None),
    ("waitpid", 0, "EINTR", "shell", BACKGROUND, 0, "hi\n", None),
    # The shell has a second way to do the work.
    ("posix_spawn", 0, "EAGAIN", "shell", EXTERNAL, 0, "hi\n", None),
    ("write", 0, "EIO", "shell", "echo hi | cat | cat", 0, "hi\n", None),
    # A process does not start.
    ("fork", 0, "EAGAIN", "shell", "no-such-command", 71, "", "failed to fork process"),
    ("fork", 0, "EAGAIN", "shell", SUBSTITUTION, 1, "<>\n",
     "command substitution: runtime error: failed to fork process"),
    ("fork", 0, "EAGAIN", "shell", PROCESS_SUBSTITUTION, 71, "", "failed to fork for process substitution"),
    ("fork", 0, "EAGAIN", "shell", COPROCESS, 0, "<>\n", "coproc: runtime error: failed to fork"),
    ("fork", 0, "EAGAIN", "shell", "/bin/echo hi & echo $?", 0, "71\n", "failed to create process"),
    ("fork", 0, "EAGAIN", "shell", "(echo hi)", 1, "", "failed to fork for subshell execution"),
    # A pipe or a descriptor is not available.
    ("pipe", 0, "EMFILE", "shell", "echo hi | cat", 71, "", "failed to create pipe 1 for pipeline"),
    ("pipe", 0, "EMFILE", "shell", SUBSTITUTION, 1, "<>\n",
     "command substitution: runtime error: failed to create pipe"),
    ("pipe", 0, "EMFILE", "shell", PROCESS_SUBSTITUTION, 71, "", "failed to create pipe for process substitution"),
    ("pipe", 0, "EMFILE", "shell", COPROCESS, 0, "<>\n", "coproc: runtime error: failed to create pipes"),
    ("pipe", 0, "EMFILE", "child", "cat <<< hi", 1, "", HERE),
    ("fcntl", 0, "EMFILE", "shell", "echo hi | cat", 71, "", "failed to create pipe 1 for pipeline"),
    ("fcntl", 1, "EMFILE", "shell", SUBSTITUTION, 1, "<>\n", "failed to set close-on-exec"),
    ("fcntl", 2, "EMFILE", "shell", SUBSTITUTION, 1, "<>\n", "failed to get file descriptor flags"),
    ("fcntl", 0, "EMFILE", "child", LONG_INPUT, 0, "0\n", HERE),
    ("fcntl", 0, "EMFILE", "child", COPROCESS, 0, "<>\n", "coproc: runtime error: failed to connect pipes"),
    ("fcntl", 0, "EMFILE", "shell", "echo hi > output", 1, "", "failed to save original file descriptors"),
    ("dup2", 0, "EBADF", "child", SUBSTITUTION, 127, "<>\n", "Failed to duplicate file descriptor"),
    ("dup2", 0, "EBADF", "child", PROCESS_SUBSTITUTION, 0, "", "failed to connect process substitution"),
    ("dup2", 0, "EBADF", "child", COPROCESS, 0, "<>\n", "coproc: runtime error: failed to connect pipes"),
    ("dup2", 0, "EBADF", "child", LONG_INPUT, 0, "0\n", "dup2 pipe output failed"),
    ("dup2", 0, "EBADF", "child", "echo hi | { read x; echo $x; }", 1, "", "dup2 pipe input failed"),
    ("dup2", 0, "EBADF", "shell", "echo hi > output", 1, "", "Failed to duplicate file descriptor"),
    ("dup2", 0, "EBADF", "shell", "exec {fd}> output; echo ${fd-none}", 0, "none\n",
     "Failed to duplicate file descriptor"),
    # A file or a stream gives an error.
    ("open", 0, "EMFILE", "shell", READ_FILE, 1, "<>\n", "text: Too many open files"),
    ("open", 0, "EMFILE", "shell", "echo hi > >(cat)", 1, "", "Too many open files"),
    ("open", 0, "EMFILE", "shell", "read x < text", 1, "", "text: Too many open files"),
    ("read", 0, "EIO", "shell", READ_FILE, 1, "<>\n", "text: Input/output error"),
    ("read", 0, "EIO", "shell", "read x < text", 1, "", "read error: Input/output error"),
    ("write", 0, "EIO", "child", LONG_INPUT, 0, "0\n", HERE),
    ("mkstemp", 0, "EACCES", "child", LONG_INPUT, 0, "0\n", "Cannot create a temporary file"),
    ("unlink", 0, "EACCES", "child", LONG_INPUT, 0, "0\n", "Cannot unlink the temporary file"),
    ("lseek", 0, "EIO", "child", LONG_INPUT, 0, "0\n", "Cannot rewind the temporary file"),
    # The shell cannot get the state of a child.
    ("waitpid", 0, "EINVAL", "shell", EXTERNAL, 71, "hi\n", "failed to wait for child process"),
    ("waitpid", 0, "EINVAL", "shell", "cat <<< hi", 71, "hi\n", "failed to wait for child process"),
    # A limit or a directory is not available.
    ("getrlimit", 0, "EPERM", "shell", "ulimit -n", 1, "", "getrlimit failed"),
    ("setrlimit", 0, "EPERM", "shell", "ulimit -c 0", 1, "", "permission denied when changing resource"),
    ("chdir", 0, "EACCES", "shell", "cd /usr", 1, "", "ermission denied"),
]


class SyscallFaultTests(unittest.TestCase):
    binary: str
    injector: str

    def fault(self, directory: str, function: str, skip: int, error: str, process: str) -> dict[str, str]:
        return {
            "CJSH_TEST_FAULT": f"{function}:{skip}:1:{getattr(errno, error)}:{process}",
            "CJSH_TEST_FAULT_MARK": f"{directory}/mark",
            "DYLD_INSERT_LIBRARIES": self.injector,
        }

    def run_fault(self, row: tuple) -> tuple[int, str, str, bool]:
        function, skip, error, process, script = row[:5]
        with tempfile.TemporaryDirectory(prefix="cjsh-fault-") as directory:
            Path(directory, "text").write_text("hi\n")
            env = {**os.environ, "HOME": directory, "TMPDIR": directory, "LONG": "x" * 2000,
                   **self.fault(directory, function, skip, error, process)}
            result = subprocess.run(
                [self.binary, "--no-config", "-c", "umask 0123; " + script], cwd=directory, env=env,
                stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30, check=False)
            return result.returncode, result.stdout, result.stderr, Path(directory, "mark").exists()

    def test_scripts(self) -> None:
        with ThreadPoolExecutor(2) as pool:
            for row, (status, output, errors, happened) in zip(FAULTS, pool.map(self.run_fault, FAULTS)):
                with self.subTest(fault=row[:5]):
                    self.assertTrue(happened, "the fault did not happen")
                    self.assertEqual((status, output), row[5:7], errors)
                    if row[7] is None:
                        self.assertEqual(errors, "")
                    else:
                        self.assertIn(row[7].lower(), errors.lower())

    def interactive(self, function: str, skip: int, error: str,
                    commands: list[tuple[str, str]]) -> tuple[str, str]:
        with tempfile.TemporaryDirectory(prefix="cjsh-fault-") as directory:
            marker = Path(directory, ".cache/cjsh/.first_boot")
            marker.parent.mkdir(parents=True)
            marker.touch()
            with patch.dict(os.environ, self.fault(directory, function, skip, error, "shell")):
                session = IdleHookSession(self.binary, directory, [
                    "--no-prompt-vars", "--no-completions", "--no-syntax-highlighting"])
            try:
                session.wait_for_prompt(0)
                begin = len(session.output)
                session.run_command(b"umask 0123")
                for command, expected in commands:
                    start = session.run_command(command.encode())
                    session.wait_for_normalized(expected.encode(), start)
                session.write(b"\x04")
                self.assertEqual(session.wait_for_exit(), 0)
            finally:
                session.close()
            self.assertTrue(Path(directory, "mark").exists(), "the fault did not happen")
            history = "".join(path.read_text() for path in Path(directory).rglob("*history*.txt"))
            return normalize_terminal_output(bytes(session.output[begin:])).decode(), history

    def test_interactive_shell_continues(self) -> None:
        commands = [("echo o''ne", "\none\n"), ("/bin/echo t''wo", "\ntwo\n")]
        for function, skip, error in (
                ("tcsetpgrp", 0, "EIO"), ("tcsetattr", 9, "EIO"), ("fcntl", 6, "EMFILE"),
                ("getcwd", 1, "EACCES"), ("waitpid", 2, "EINTR"), ("read", 0, "EINTR"),
                ("read", 2, "EINTR"), ("write", 0, "EINTR"), ("poll", 0, "EINTR"),
                ("open", 4, "EMFILE"), ("fstat", 1, "EIO")):
            with self.subTest(fault=(function, skip, error)):
                output, _ = self.interactive(function, skip, error, commands)
                self.assertNotIn("history storage unavailable", output)

    def test_history_reports_that_it_stops(self) -> None:
        commands = [("echo o''ne", "\none\n"), ("echo t''wo", "\ntwo\n")]
        for function in ("open", "fstat", "fsync", "close"):
            with self.subTest(function=function):
                output, history = self.interactive(function, 0, "EIO", commands)
                self.assertEqual(output.count("history storage unavailable"), 1)
                self.assertNotIn("echo t''wo", history)

    def test_job_control(self) -> None:
        stop = "sh -c 'kill -STOP $$; echo res''umed'"
        for function, skip, error, commands in (
                ("fork", 0, "EAGAIN", [("/bin/sleep 0 & echo a''fter", "\nafter\n"), ("true", "")]),
                ("tcsetpgrp", 1, "EIO", [(stop, "Stopped"), ("fg || kill -KILL %1; wait; echo d''one", "\ndone\n")]),
                ("tcsetpgrp", 2, "EIO", [(stop, "Stopped"), ("fg || kill -KILL %1; wait; echo d''one", "\ndone\n")])):
            with self.subTest(fault=(function, skip, error)):
                self.interactive(function, skip, error, commands)


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit("Usage: test_syscall_faults.py <cjsh-binary> <injector-library>")
    SyscallFaultTests.injector = str(Path(sys.argv.pop(2)).resolve())
    SyscallFaultTests.binary = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
