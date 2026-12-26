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
import shlex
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

    def start_shell(self, script: str, dialect: list[str], env: dict[str, str]):
        return subprocess.Popen(
            [self.binary, *dialect, "-c", script],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            cwd=self.root, env=env, text=True, start_new_session=True,
        )

    def run_shell(self, script: str, dialect: list[str],
                  timeout: float = 10) -> tuple[subprocess.CompletedProcess[str], float]:
        env = os.environ.copy()
        env["HOME"] = str(self.root)
        env["XDG_CONFIG_HOME"] = str(self.root / ".config")
        # the ASan quarantine keeps freed memory, so an RSS check needs it off.
        env["ASAN_OPTIONS"] = (env.get("ASAN_OPTIONS", "") + ":quarantine_size_mb=0").lstrip(":")
        start = time.monotonic()
        process = self.start_shell(script, dialect, env)
        try:
            stdout, stderr = process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.communicate()
            self.fail(f"cjsh did not finish: {script!r}")
        elapsed = time.monotonic() - start
        # CompletedProcess only records the result.
        # nosemgrep: dangerous-subprocess-use-tainted-env-args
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

    def test_orphaned_group_discards_default_tstp(self) -> None:
        # run_shell starts a new session, so its process group is orphaned.
        previous = signal.signal(signal.SIGTSTP, signal.SIG_DFL)
        self.addCleanup(signal.signal, signal.SIGTSTP, previous)
        self.assert_result("(kill -s TSTP $$ && kill -s CONT $$) || exit 1\n"
                           "trap 'echo trapped' TSTP\nkill -s TSTP $$\n"
                           "trap - TSTP\nkill -s TSTP $$\necho done", "trapped\ndone\n")

    def test_interactive_term_follows_the_active_dialect(self) -> None:
        script = """trap 'echo trapped' TERM
kill -s TERM $$
trap - TERM
/bin/sh -c 'kill -s TERM "$PPID"'
/bin/sh -c 'kill -s TERM $$'
echo child=$?
"""
        for args, switch in ((["--posix", "-i"], ""), (["-i"], "cjshopt dialect posix\n")):
            with self.subTest(args=args):
                result, _ = self.run_shell(switch + script, args)
                self.assertEqual((result.returncode, result.stdout), (0, "trapped\nchild=143\n"))
        native_script = """cjshopt dialect cjsh
/bin/sh -c 'kill -TERM "$PPID"'
echo survived
"""
        result, _ = self.run_shell(native_script, ["--posix", "-i"])
        self.assertEqual((result.returncode, result.stdout), (-signal.SIGTERM, ""))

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

    def interrupt_shell(self, script: str, dialect: list[str]) -> subprocess.CompletedProcess[str]:
        """Run cjsh in its own process group and send SIGINT to the group when ./ready exists."""
        ready = self.root / "ready"
        ready.unlink(missing_ok=True)
        env = os.environ.copy()
        env["HOME"] = str(self.root)
        process = self.start_shell(script, dialect, env)
        deadline = time.monotonic() + 10
        while not ready.exists() and process.poll() is None and time.monotonic() < deadline:
            time.sleep(0.01)
        time.sleep(0.1)
        os.killpg(process.pid, signal.SIGINT)
        try:
            stdout, stderr = process.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.communicate()
            self.fail(f"cjsh did not finish after SIGINT: {script!r}")
        # CompletedProcess only records the result.
        # nosemgrep: dangerous-subprocess-use-tainted-env-args
        return subprocess.CompletedProcess(process.args, process.returncode, stdout, stderr)

    def test_sigint_waits_for_child_that_handles_it(self) -> None:
        script = ("perl -e '$SIG{INT}=sub{print \"caught\\n\"}; open(F, \">ready\"); close(F); "
                  "sleep 2; print \"child-done\\n\"'; echo after")
        # POSIX mode also waits for the child. Then SIGINT ends the shell, as in dash and yash.
        expected = {(): ("caught\nchild-done\nafter\n", "", 0),
                    ("--posix",): ("caught\nchild-done\n", "", -signal.SIGINT)}
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                result = self.interrupt_shell(script, dialect)
                self.assertEqual((result.stdout, result.stderr, result.returncode),
                                 expected[tuple(dialect)])

    def test_sigint_kills_shell_after_child_dies_from_it(self) -> None:
        trap = 'trap "echo exit-trap" EXIT; '
        scripts = [
            trap + "(: > ready; sleep 2; echo survived); echo after",
            trap + 'x=$(: > ready; sleep 2; echo survived); echo "after $x"',
            trap + "sh -c ': > ready; exec sleep 2'; echo after",
            trap + "sh -c ': > ready; exec sleep 2' | cat; echo after",
            trap + ": > ready; while :; do :; done",
        ]
        for script in scripts:
            for dialect in DIALECTS:
                with self.subTest(script=script, dialect=dialect):
                    result = self.interrupt_shell(script, dialect)
                    self.assertEqual((result.stdout, result.stderr, result.returncode),
                                     ("exit-trap\n", "", -signal.SIGINT))

    def test_wait_returns_after_trapped_signal(self) -> None:
        trap = 'me=$$; trap "echo trap" USR1; (sleep 0.3; kill -USR1 $me) & sleep 2 >/dev/null 2>&1 & '
        expected = f"trap\nwait={128 + signal.SIGUSR1}\n"
        for dialect in DIALECTS:
            for waiter in ("wait $!", "wait", "wait -n"):
                with self.subTest(waiter=waiter, dialect=dialect):
                    result, elapsed = self.run_shell(trap + waiter + "; echo wait=$?", dialect)
                    self.assertEqual((result.stdout, result.stderr, result.returncode),
                                     (expected, "", 0))
                    self.assertLess(elapsed, 1.5)

    def test_wait_ends_quietly_after_sigint(self) -> None:
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                result = self.interrupt_shell(": > ready; sleep 3 & wait; echo after", dialect)
                self.assertEqual((result.stdout, result.stderr, result.returncode),
                                 ("", "", -signal.SIGINT))

    def test_interactive_stdin_continues_after_sigint(self) -> None:
        script = 'trap - INT\nkill -s INT $$; echo abandoned\necho status=$?\necho survived\n'
        for dialect in DIALECTS:
            with self.subTest(dialect=dialect):
                result = subprocess.run([self.binary, *dialect, "-i", "-m"], input=script,
                                        capture_output=True, text=True, cwd=self.root,
                                        env=dict(os.environ, HOME=str(self.root)), timeout=10,
                                        start_new_session=True)
                self.assertEqual((result.stdout, result.stderr, result.returncode),
                                 ("status=130\nsurvived\n", "", 0))

    def test_untrapped_sigint_kills_shell_in_every_input_mode(self) -> None:
        # without a trap and without a child, cjsh dies by SIGINT. It does not exit with 130.
        script = "kill -INT $$\necho after\n"
        path = self.root / "script.sh"
        path.write_text(script, encoding="utf-8")
        for dialect in DIALECTS:
            for mode, argv, stdin in (("-c", ["-c", script], ""), ("file", [str(path)], ""),
                                      ("stdin", [], script)):
                with self.subTest(mode=mode, dialect=dialect):
                    result = subprocess.run([self.binary, *dialect, *argv], input=stdin,
                                            capture_output=True, text=True, cwd=self.root,
                                            env=dict(os.environ, HOME=str(self.root)), timeout=10)
                    self.assertEqual((result.stdout, result.stderr, result.returncode),
                                     ("", "", -signal.SIGINT))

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

    def test_async_list_commands_inherit_ignored_signals(self) -> None:
        # yash sig*-p.tst: a command in the list also ignores SIGINT and SIGQUIT until the list resets them.
        # The sh of BusyBox ignores SIGQUIT, so the child is cjsh.
        child = shlex.quote(self.binary) + " -c 'kill -s {0} $$; echo survived'"
        # The shell that waits for the command names each signal except SIGINT, as Bash does.
        quit_message = f"cjsh: line 1: {self.binary}: {signal.strsignal(signal.SIGQUIT)}\n"
        for name, status, message in (("INT", 130, ""), ("QUIT", 131, quit_message)):
            for reset, stdout, stderr in (("", "survived\nstatus=0\n", ""),
                                          (f"trap - {name}; ", f"status={status}\n", message)):
                script = (f"ulimit -c 0; {{ {reset}{child.format(name)}; }} &\n"
                          "wait $!\necho status=$?\n")
                for dialect in DIALECTS:
                    with self.subTest(signal=name, reset=reset, dialect=dialect):
                        result, _ = self.run_shell(script, dialect)
                        # Linux sets the core flag also with a core limit of 0, when a
                        # program reads the core.
                        error = result.stderr.replace(" (core dumped)", "")
                        self.assertEqual((result.stdout, error, result.returncode),
                                         (stdout, stderr, 0))

    def test_trap_runs_for_signal_without_own_flag(self) -> None:
        # yash sigurg*-p.tst: the handler recorded SIGURG but never ran its trap.
        self.assert_result('trap "echo trapped" URG\nkill -s URG $$\necho ok\n', "trapped\nok\n")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("Usage: test_execution_jobs_signals.py <cjsh-binary> [unittest options]")
    ExecutionJobsSignalsTests.binary = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
