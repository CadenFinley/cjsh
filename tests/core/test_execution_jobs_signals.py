#!/usr/bin/env python3

# test_execution_jobs_signals.py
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

"""Regression tests for background redirections, signals, wait, and the job table."""

from __future__ import annotations

import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time
import unittest

DIALECTS = ([], ["--posix"])


class ExecutionJobsSignalsTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory(prefix="cjsh-exec-jobs-")
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def run_shell(self, script: str, dialect: list[str],
                  timeout: float = 10) -> tuple[subprocess.CompletedProcess[str], float]:
        env = os.environ.copy()
        env["HOME"] = str(self.root)
        env["XDG_CONFIG_HOME"] = str(self.root / ".config")
        # the ASan quarantine keeps freed memory, so an RSS check needs it off.
        env["ASAN_OPTIONS"] = (env.get("ASAN_OPTIONS", "") + ":quarantine_size_mb=0").lstrip(":")
        start = time.monotonic()
        process = subprocess.Popen(
            [self.binary, *dialect, "-c", script],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            cwd=self.root, env=env, text=True, start_new_session=True,
        )
        try:
            stdout, stderr = process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.communicate()
            self.fail(f"cjsh did not finish: {script!r}")
        elapsed = time.monotonic() - start
        return subprocess.CompletedProcess(process.args, process.returncode, stdout,
                                           stderr), elapsed

    def assert_result(self, script: str, stdout: str, stderr: str = "", status: int = 0) -> None:
        for dialect in DIALECTS:
            with self.subTest(script=script, dialect=dialect):
                result, _ = self.run_shell(script, dialect)
                self.assertEqual((result.stdout, result.stderr, result.returncode),
                                 (stdout, stderr, status))

    def test_background_command_keeps_redirections(self) -> None:
        self.assert_result("/bin/echo ext > h & wait; cat h", "ext\n")
        self.assert_result("echo in > in; cat < in > out & wait; cat out", "in\n")

    def test_background_function_runs(self) -> None:
        self.assert_result("f() { echo func; }; f > g & wait; cat g", "func\n")
        self.assert_result("f() { echo func; }; f & wait", "func\n")

    def test_background_subshell_keeps_redirections(self) -> None:
        self.assert_result("(echo sub) > log 2>&1 & wait; cat log", "sub\n")

    def test_background_pid_is_job_pid(self) -> None:
        self.assert_result('sh -c \'echo $$ > p\' & pid=$!; wait; [ "$(cat p)" = "$pid" ] && echo same',
                           "same\n")

    def test_trapped_signal_keeps_command_substitution_output(self) -> None:
        self.assert_result('me=$$; trap "echo got-term >&2" TERM; sh -c "sleep 0.3; kill -TERM $me" & '
                           'x=$(sleep 1; echo full-output); echo "x=[$x]"',
                           "x=[full-output]\n", "got-term\n")

    def test_trapped_signal_waits_for_subshell(self) -> None:
        script = ('me=$$; trap "echo got-term >&2" TERM; sh -c "sleep 0.3; kill -TERM $me" & '
                  '(sleep 1; echo sub-done); echo status=$?')
        self.assert_result(script, "sub-done\nstatus=0\n", "got-term\n")
        self.assert_result(script.replace("sub-done)", "sub-done) 2>/dev/null"),
                           "sub-done\nstatus=0\n", "got-term\n")

    def test_wait_returns_after_trapped_signal(self) -> None:
        trap = 'me=$$; trap "echo trap" USR1; (sleep 0.3; kill -USR1 $me) & sleep 2 >/dev/null 2>&1 & '
        expected = f"trap\nwait={128 + signal.SIGUSR1}\n"
        for dialect in DIALECTS:
            for waiter in ("wait $!", "wait"):
                with self.subTest(waiter=waiter, dialect=dialect):
                    result, elapsed = self.run_shell(trap + waiter + "; echo wait=$?", dialect)
                    self.assertEqual((result.stdout, result.stderr, result.returncode),
                                     (expected, "", 0))
                    self.assertLess(elapsed, 1.5)

    def test_waited_background_jobs_leave_job_table(self) -> None:
        # Before the fix, each job kept about 600 bytes, so 2,000 jobs grew RSS by about 1.2 MB.
        script = ("i=0\nwhile [ $i -lt 3 ]; do\n j=0\n while [ $j -lt 1000 ]; do\n"
                  "  /usr/bin/true &\n  wait $!\n  j=$((j+1))\n done\n"
                  " ps -o rss= -p $$\n i=$((i+1))\ndone\n")
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                result, _ = self.run_shell(script, dialect, timeout=180)
                self.assertEqual(result.returncode, 0, result.stderr)
                rss = [int(line) for line in result.stdout.split()]
                self.assertEqual(len(rss), 3, result.stdout)
                self.assertLess(rss[2] - rss[0], 512, f"RSS in KB: {rss}")

    def test_non_interactive_shell_prints_no_job_notices(self) -> None:
        for dialect in DIALECTS:
            for script, stdout in (("sleep 0.1 & wait; echo ok", "ok\n"), ("(exit 7) & wait", ""),
                                   ("true & sleep 0.3; echo ok", "ok\n")):
                with self.subTest(script=script, dialect=dialect):
                    result, _ = self.run_shell(script, dialect)
                    self.assertEqual((result.stdout, result.stderr, result.returncode),
                                     (stdout, "", 0))

    def test_interactive_jobs_show_subshell_text(self) -> None:
        result, _ = self.run_shell("(sleep 0.5) & jobs; wait", ["-i"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("__INTERNAL_SUBSHELL__", result.stdout + result.stderr)
        self.assertIn("(sleep 0.5)", result.stdout)

    def test_async_list_ignores_sigint_and_sigquit(self) -> None:
        # yash sig*-p.tst: without job control, an asynchronous list ignores SIGINT and SIGQUIT.
        script = "sh -c 'kill -s INT $$; kill -s QUIT $$; echo survived' &\nwait $!\necho status=$?\n"
        self.assert_result(script, "survived\nstatus=0\n")

    def test_trap_runs_for_signal_without_own_flag(self) -> None:
        # yash sigurg*-p.tst: the handler recorded SIGURG but never ran its trap.
        self.assert_result('trap "echo trapped" URG\nkill -s URG $$\necho ok\n', "trapped\nok\n")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("Usage: test_execution_jobs_signals.py <cjsh-binary> [unittest options]")
    ExecutionJobsSignalsTests.binary = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
