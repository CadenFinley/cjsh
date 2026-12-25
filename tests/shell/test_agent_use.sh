#!/usr/bin/env sh

# test_agent_use.sh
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

set -eu
cjsh=${CJSH:-"$(dirname "$0")/../../build/release/cjsh"}
exec python3 - "$cjsh" <<'PYTHON'
from contextlib import contextmanager
import errno
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

CJSH = str(Path(sys.argv.pop()).resolve())


def session_process_groups(session_id):
    if sys.platform.startswith("linux"):
        processes = []
        for path in Path("/proc").glob("[0-9]*/stat"):
            try:
                state = path.read_bytes().rsplit(b") ", 1)[1][:1]
                processes.append((int(path.parent.name), state == b"Z"))
            except (OSError, IndexError):
                continue
    else:
        result = subprocess.run(["ps", "-axo", "pid=,stat="], capture_output=True,
                                text=True, timeout=2, check=True)
        processes = [(int(pid), state.startswith("Z")) for pid, state in
                     (line.split() for line in result.stdout.splitlines())]
    groups = set()
    for pid, zombie in processes:
        try:
            if not zombie and os.getsid(pid) == session_id:
                groups.add(os.getpgid(pid))
        except (ProcessLookupError, PermissionError):
            pass
    return groups


def kill_session_groups(session_id, timeout=2):
    deadline = time.monotonic() + timeout
    while True:
        groups = session_process_groups(session_id)
        if not groups:
            return
        for pgid in groups:
            try:
                os.killpg(pgid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        if time.monotonic() >= deadline:
            raise AssertionError(f"Processes remain in private session {session_id}: {sorted(groups)}")
        time.sleep(.02)


class AgentUse(unittest.TestCase):
    @contextmanager
    def start(self, args, **env):
        home = Path(self.enter_home())
        history = home / "history"
        history.write_text('echo HISTORY_REPLAYED\n')
        child_env = dict(os.environ, HOME=str(home), CJSH_HISTORY_FILE=str(history),
                         XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
                         XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
                         FCEDIT="true", **env)
        child = subprocess.Popen([CJSH, "--no-config", *args], env=child_env, cwd=home,
                                 stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, start_new_session=True, text=True)
        try:
            yield child, home
        finally:
            kill_session_groups(child.pid)
            child.wait(timeout=3)
            child.communicate(timeout=3)

    def enter_home(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-agent-use-")
        self.addCleanup(directory.cleanup)
        return directory.name

    def run_case(self, args, **env):
        with self.start(args, **env) as (child, _):
            out, err = child.communicate(timeout=4)
            return child.returncode, out, err

    def test_cleanup_kills_private_session_groups(self):
        home = Path(self.enter_home())
        marker = home / "worker.pid"
        fixture = (
            "import os, pathlib, sys, time\n"
            "pid = os.fork()\n"
            "if pid == 0:\n"
            " os.setpgid(0, 0)\n"
            " os.close(1); os.close(2)\n"
            " pathlib.Path(sys.argv[1]).write_text(str(os.getpid()))\n"
            " while True: time.sleep(1)\n"
            "while not pathlib.Path(sys.argv[1]).exists(): time.sleep(.01)\n"
        )
        child = subprocess.Popen([sys.executable, "-c", fixture, str(marker)],
                                 cwd=home, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, start_new_session=True, text=True)
        try:
            out, err = child.communicate(timeout=3)
            self.assertEqual((child.returncode, out, err), (0, "", ""))
            worker_pid = int(marker.read_text())
        finally:
            kill_session_groups(child.pid)
            child.wait(timeout=1)
        groups = session_process_groups(child.pid)
        self.assertFalse(groups, f"Fixture worker {worker_pid} remained active in {groups}")

    def test_substitution_signals(self):
        delay = 5
        sleeper = f"""sh -c 'echo "$$ $PPID" > starting; mv starting ready; exec sleep {delay}'"""
        background = 'sleep 5 & echo $! > starting; mv starting ready'
        grandchild = """sh -c 'sleep 5 & echo "$$ $!" > starting; mv starting ready; wait'"""
        orphan = """sh -c 'sleep 5 & echo "$!" > starting; mv starting ready'"""
        redirected_orphan = """sh -c 'sleep 5 >/dev/null & echo $! > starting; mv starting ready'; sleep 5"""
        stubborn = """sh -c 'trap "" TERM HUP; echo "$$ $PPID" > starting; mv starting ready; exec sleep 5'"""
        for command in (f"x=$(exec {grandchild})", f"x=$({stubborn})", f"x=$({background})", f"x=$({grandchild})", f"x=`{grandchild}`",
                        f"cat <({grandchild})", f"x=$({orphan})", f"cat <({orphan})",
                        f"x=$({redirected_orphan})", f"cat <({redirected_orphan})",
                        f"x=$({sleeper})", f"x=`{sleeper}`", f"echo $({sleeper})",
                        f"cat <({sleeper})", f"x=$({sleeper} >&-)", f"x=$(x=$({sleeper}))",
                        f"x=$( ( {sleeper} ) )", f"x=$({sleeper} | cat)"):
            for sig in (signal.SIGTERM, signal.SIGHUP):
                run = self.start(["-c", command + "; echo unexpected"])
                with self.subTest(command=command, signal=sig), run as (child, home):
                    ready = home / "ready"
                    deadline = time.monotonic() + 3
                    while not ready.exists() and time.monotonic() < deadline:
                        time.sleep(.01)
                    self.assertTrue(ready.exists(), "Substitution missed its startup deadline")
                    pids = [int(pid) for pid in ready.read_text().split()]
                    worker = os.getpgid(pids[0])
                    start = time.monotonic()
                    child.send_signal(sig)
                    out, err = child.communicate(timeout=delay / 5)
                    self.assertLess(time.monotonic() - start, delay / 5)
                    self.assertEqual((child.returncode, out), (-sig, ""), err)
                    if worker != child.pid:
                        with self.assertRaises(ProcessLookupError, msg=f"Worker {worker} remained"):
                            os.kill(worker, 0)
                    for pid in pids:
                        if sys.platform.startswith("linux") and pid != worker:
                            # The shell can reap its worker before Linux finishes killing a grandchild.
                            while True:
                                try:
                                    state = Path(f"/proc/{pid}/stat").read_bytes().rsplit(b") ", 1)[1][:1]
                                except (FileNotFoundError, ProcessLookupError):
                                    break
                                if state == b"Z":
                                    break
                                self.assertLess(time.monotonic() - start, delay / 5, f"PID {pid} survived")
                                time.sleep(.01)
                        else:
                            # A killed process can also stay visible for a moment on macOS.
                            while True:
                                try:
                                    os.kill(pid, 0)
                                except ProcessLookupError:
                                    break
                                self.assertLess(time.monotonic() - start, delay / 5, f"PID {pid} survived")
                                time.sleep(.01)

    def test_substitution_sigint_delivery(self):
        for target_group in (False, True):
            with self.subTest(target_group=target_group):
                home = Path(self.enter_home())
                marker = home / "sleep-ready"
                tools = home / "tools"
                tools.mkdir()
                sleeper = tools / "sleep"
                sleeper.write_text('#!/bin/sh\n: > "$CJSH_TEST_READY"\nexec /bin/sleep .3\n')
                sleeper.chmod(0o755)
                run = self.start(["-c", "x=$(sleep .3); echo after"],
                                 PATH=f"{tools}:{os.environ.get('PATH', '')}",
                                 CJSH_TEST_READY=str(marker))
                with run as (child, _):
                    deadline = time.monotonic() + 3
                    while not marker.exists() and time.monotonic() < deadline:
                        time.sleep(.01)
                    self.assertTrue(marker.exists(), "Command substitution missed its startup deadline")
                    if target_group:
                        os.killpg(child.pid, signal.SIGINT)
                    else:
                        child.send_signal(signal.SIGINT)
                    out, err = child.communicate(timeout=3)
                    if target_group:
                        self.assertEqual((child.returncode, out), (-signal.SIGINT, ""), err)
                    else:
                        self.assertIn("after\n", out)
                        self.assertEqual(child.returncode, 0, err)

    def run_pty_case(self, argv, home, ready_markers, input_bytes=None, interrupt=False, timeout=4):
        import pty
        import select
        output = bytearray()
        markers = tuple(ready_markers)
        pid, master = pty.fork()
        if pid == 0:
            os.chdir(home)
            child_env = dict(os.environ, HOME=str(home),
                             CJSH_HISTORY_FILE=str(home / "history"),
                             XDG_CONFIG_HOME=str(home / "config"),
                             XDG_CACHE_HOME=str(home / "cache"),
                             XDG_DATA_HOME=str(home / "data"),
                             XDG_STATE_HOME=str(home / "state"), LC_ALL="C", TERM="dumb")
            os.execve(argv[0], argv, child_env)
        status = None
        sent = False
        seen = set()
        deadline = time.monotonic() + timeout
        try:
            while time.monotonic() < deadline and status is None:
                ready, _, _ = select.select([master], [], [], .03)
                if ready:
                    try:
                        chunk = os.read(master, 4096)
                        if not chunk:
                            break
                        output.extend(chunk)
                    except OSError as error:
                        if error.errno != errno.EIO:
                            raise
                        break
                seen.update(marker for marker in markers if marker in output)
                if not sent and len(seen) == len(markers):
                    os.write(master, b"\x03" if interrupt else input_bytes or b"")
                    sent = True
                waited, result = os.waitpid(pid, os.WNOHANG)
                if waited:
                    status = result
            self.assertEqual(seen, set(markers), f"PTY markers missed deadline: {output!r}")
            self.assertTrue(sent, f"PTY input was not sent: {output!r}")
            reap_deadline = time.monotonic() + 1
            while status is None and time.monotonic() < reap_deadline:
                waited, result = os.waitpid(pid, os.WNOHANG)
                if waited:
                    status = result
                else:
                    time.sleep(.01)
            self.assertIsNotNone(status, f"PTY child did not exit after EOF or EIO: {output!r}")
            return os.waitstatus_to_exitcode(status), bytes(output)
        finally:
            kill_session_groups(pid)
            if status is None:
                reap_deadline = time.monotonic() + 1
                while status is None and time.monotonic() < reap_deadline:
                    try:
                        waited, result = os.waitpid(pid, os.WNOHANG)
                    except ChildProcessError:
                        status = 0
                        break
                    if waited:
                        status = result
                    else:
                        time.sleep(.01)
                if status is None:
                    os.kill(pid, signal.SIGKILL)
                    os.waitpid(pid, 0)
            os.close(master)

    def test_substitution_tty_reads(self):
        cases = (
            ("command", "x=$(sh -c 'printf READY >&2; IFS= read -r value < /dev/tty; printf \"%s\" \"$value\"'); printf '<%s>\\n' \"$x\"", b"<typed-command>"),
            ("process", "cat <(sh -c 'printf READY >&2; IFS= read -r value < /dev/tty; printf \"<%s>\" \"$value\"')", b"<typed-process>"),
        )
        for name, command, expected in cases:
            with self.subTest(entry=name):
                home = Path(self.enter_home())
                (home / "history").touch()
                code, output = self.run_pty_case([CJSH, "--no-config", "-c", command], home,
                                                 (b"READY",), ("typed-" + name + "\n").encode())
                self.assertEqual(code, 0, output.decode(errors="replace"))
                self.assertIn(expected, output, output.decode(errors="replace"))

    def test_process_substitution_tty_and_pipeline_sigint(self):
        import shlex

        shell = shutil.which("sh")
        self.assertIsNotNone(shell, "The host sh executable is required")
        with self.subTest(issue="external process substitution reads the terminal"):
            home = Path(self.enter_home())
            (home / "history").touch()
            command = (
                "sh -c 'exec 3<\"$1\"; sleep .15; echo MAIN-READ >&2; "
                "IFS= read -r value < /dev/tty; printf \"read:%s:%s\\n\" \"$?\" \"$value\"; cat <&3' "
                "sh <(sh -c 'echo WORKER >&2; sleep .75; echo stream-data')"
            )
            code, output = self.run_pty_case([CJSH, "--no-config", "-c", command], home,
                                             (b"MAIN-READ",), b"typed-main\n")
            self.assertEqual(code, 0, output.decode(errors="replace"))
            self.assertIn(b"read:0:typed-main", output, output.decode(errors="replace"))
            self.assertIn(b"stream-data", output, output.decode(errors="replace"))

        with self.subTest(issue="Ctrl-C reaches the caller pipeline"):
            home = Path(self.enter_home())
            (home / "history").touch()
            inner = "x=$(sh -c 'echo CMD-READY >&2; exec sleep 5'); echo CJSH-DONE"
            sibling = "echo SIBLING-READY >&2; sleep 5; echo SIBLING-DONE"
            pipeline = f"{shlex.quote(CJSH)} --no-config -c {shlex.quote(inner)} | sh -c {shlex.quote(sibling)}"
            started = time.monotonic()
            code, output = self.run_pty_case([shell, "-c", pipeline], home,
                                             (b"CMD-READY", b"SIBLING-READY"), interrupt=True,
                                             timeout=2.5)
            self.assertLess(time.monotonic() - started, 1.5, output.decode(errors="replace"))
            self.assertIn(code, (-signal.SIGINT, 128 + signal.SIGINT),
                          f"Caller returned status {code}: {output!r}")
            self.assertNotIn(b"CJSH-DONE", output, output.decode(errors="replace"))
            self.assertNotIn(b"SIBLING-DONE", output, output.decode(errors="replace"))

    def test_trapped_term(self):
        command = ('owner=$$; trap "echo caught" TERM; '
                   'x=$(kill -TERM "$owner"; echo result); echo "$x"')
        self.assertEqual(self.run_case(["-c", command]), (0, "caught\nresult\n", ""))

    def test_multiple_process_substitution_cancellation(self):
        import shlex

        cases = (("input producers ignoring TERM", 12, True),
                 ("ordinary output consumers", 2, False))
        for name, count, ignore_term in cases:
            with self.subTest(kind=name):
                home = Path(self.enter_home())
                markers = [home / f"ready-{index}" for index in range(count)]
                substitutions = []
                for marker in markers:
                    worker = ("trap '' TERM HUP; " if ignore_term else "")
                    worker += 'touch "$1"; exec sleep 5'
                    direction = "<" if ignore_term else ">"
                    substitutions.append(
                        direction + "(sh -c " + shlex.quote(worker) + " sh " +
                        shlex.quote(str(marker)) + ")")

                if ignore_term:
                    command = "sh -c 'for fifo do cat \"$fifo\" >/dev/null & done; wait' sh "
                    command += " ".join(substitutions)
                else:
                    command = "tee " + " ".join(substitutions) + " < /dev/null"

                with self.start(["-c", command]) as (child, _):
                    ready_deadline = time.monotonic() + 3
                    while (sum(marker.exists() for marker in markers) < count and
                           time.monotonic() < ready_deadline):
                        time.sleep(.01)
                    self.assertTrue(all(marker.exists() for marker in markers),
                                    "Process substitutions missed their startup deadline")

                    started = time.monotonic()
                    child.send_signal(signal.SIGTERM)
                    try:
                        child.wait(timeout=1)
                    except subprocess.TimeoutExpired:
                        self.fail("Shell did not cancel all process substitutions within one second")
                    self.assertLess(time.monotonic() - started, 1,
                                    "Cancellation exceeded one fifth of the five second sleep")

    def test_runtime_lines(self):
        source = ("echo start\nx=1\nehco typo\ncd /nope\ncat < /nope/file\n"
                  'if [ "$x" = 1 ]; then\n  echo $((1/0))\nfi\necho end\n')
        script = Path(self.enter_home()) / "err.sh"
        script.write_text(source)
        for name, args in (("script", [str(script)]), ("command", ["-c", source]),
                           ("source", ["-c", '. "$1"', "cjsh", str(script)]),
                           ("eval", ["-c", 'eval "$1"', "cjsh", source])):
            with self.subTest(entry=name):
                log = script.parent / (name + ".log")
                status, out, err = self.run_case(args, CJSH_ERROR_LOG=str(log))
                self.assertEqual((status, out), (0, "start\nend\n"))
                prefix = str(script) if name in ("script", "source") else "cjsh"
                for line, cause in ((3, "ehco: command not found"), (4, "/nope"),
                                    (5, "/nope/file"), (7, "Division by zero")):
                    for diagnostic in (err, log.read_text()):
                        self.assertTrue(any(text.startswith(f"{prefix}: line {line}: ")
                                            and cause in text for text in diagnostic.splitlines()),
                                        diagnostic)
        for stage in ("cat < /nope/file", "echo $((1/0))"):
            _, _, err = self.run_case(["-c", "echo start |\n" + stage])
            self.assertTrue(err.startswith("cjsh: line 2: "), err)
        _, _, err = self.run_case(["-c", "x=$(echo $((1/0)))\nehco typo"])
        self.assertIn("line 1: runtime error: Division by zero", err)
        self.assertIn("line 2: ehco: command not found", err)
        substitution_cases = (
            ("command", "true\nx=$(\ntrue\n\n\n\necho $((1/0))\n)", 2),
            ("process", "true\ncat <(\ntrue\n\n\n\necho $((1/0))\n)", 0),
            ("backquote", "true\nx=`\ntrue\n\n\n\necho $((1/0))\n`", 2),
        )
        for name, command, expected_status in substitution_cases:
            with self.subTest(substitution=name):
                status, out, err = self.run_case(["-c", command])
                self.assertEqual((status, out), (expected_status, ""), err)
                self.assertIn("line 7: runtime error: Division by zero", err)

    def test_redirection_diagnostic(self):
        for command, status in (("cat < missing/file", 1), ("echo v > missing/file", 1),
                                ("{ echo v; } > missing/file", 1), ("echo v | cat < missing/file", 1)):
            with self.subTest(command=command):
                self.assertEqual(self.run_case(["-c", command], LC_ALL="C"),
                                 (status, "", "cjsh: line 1: missing/file: No such file or directory\n"))

    def test_syntax_diagnostic(self):
        for args, output in ((["-c", "echo before\nif true; then echo x"], "before\n"),
                             (["-c", "echo before; done"], "")):
            status, out, err = self.run_case(args)
            self.assertEqual((status, out, len(err.splitlines())), (2, output, 1))
            self.assertIn("syntax error", err)
        script = Path(self.enter_home()) / "incomplete.sh"
        script.write_text("if\n")
        status, out, err = self.run_case(["--posix", "-c", '. "$1"; echo after', "cjsh", str(script)])
        self.assertEqual((status, out, len(err.splitlines())), (2, "", 1))
        self.assertIn("syntax error: [SYN004]", err)

    def test_cd_option(self):
        self.assertEqual(self.run_case(["-c", "cd --bogus"]),
                         (2, "", "cjsh: line 1: cd: invalid option: --bogus\n"))

    def test_expansion_diagnostics(self):
        for command, cause, status in (("unset NOPE; set -u; echo $NOPE", "NOPE: parameter not set", 127),
                                       ("echo $((1/0))", "Division by zero", 2)):
            with self.subTest(command=command):
                code, out, err = self.run_case(["-c", command])
                self.assertEqual((code, out, len(err.splitlines())), (status, "", 1))
                self.assertIn(cause, err)

    def test_command_suggestions(self):
        commands = Path(self.enter_home())
        for name in ("pico", "who", "shcomp"):
            command = commands / name
            command.touch(mode=0o755)
        for name in ("atos", "llvm-symbolizer"):
            symbolizer = shutil.which(name)
            if symbolizer:
                (commands / name).symlink_to(symbolizer)
        code, out, err = self.run_case(["-c", "ehco hi"], PATH=str(commands))
        self.assertEqual((code, out, err),
                         (127, "", "cjsh: line 1: ehco: command not found. Did you mean: echo?\n"))

    def test_cjshopt_usage(self):
        status, out, err = self.run_case(["-c", "cjshopt"])
        self.assertEqual((status, out, len(err.splitlines())), (1, "", 1))
        self.assertIn("Usage: cjshopt <subcommand> [options]", err)
        self.assertIn("cjshopt --help", err)
        status, out, err = self.run_case(["-c", "cjshopt --help"])
        self.assertEqual((status, err), (0, ""))
        self.assertIn("keybind", out)
        self.assertIn("agent-mode", out)

    def test_firstboot_banner_term_dumb(self):
        import pty
        import select

        def run(term):
            home = Path(self.enter_home())
            history = home / "history"
            marker = b"PROMPT_READY_10_5"
            history.write_text("echo PRIVATE_HISTORY\n")
            (home / ".cjshrc").write_text(
                "PROMPT_COMMAND='printf PROMPT_READY_10_5 >&2'\n"
                "PS1='PROMPT_TEST> '\n"
            )
            child_env = dict(os.environ, HOME=str(home), CJSH_HISTORY_FILE=str(history),
                             XDG_CONFIG_HOME=str(home / "config"),
                             XDG_CACHE_HOME=str(home / "cache"),
                             XDG_DATA_HOME=str(home / "data"),
                             XDG_STATE_HOME=str(home / "state"), TERM=term)
            master, slave = pty.openpty()
            child = subprocess.Popen([CJSH, "-i"], env=child_env, cwd=home,
                                     stdin=slave, stdout=slave, stderr=slave,
                                     start_new_session=True)
            os.close(slave)
            output = bytearray()
            try:
                deadline = time.monotonic() + 5
                expected = marker if term == "dumb" else b"PROMPT_TEST> "
                while expected not in output and time.monotonic() < deadline:
                    if child.poll() is not None:
                        break
                    ready, _, _ = select.select([master], [], [], 0.05)
                    if ready:
                        try:
                            output.extend(os.read(master, 4096))
                        except OSError:
                            break
                self.assertIn(marker, output, f"{term} prompt hook missed its deadline")
                marker_index = output.index(marker)
                startup_output = bytes(output[:marker_index])
                if term == "dumb":
                    self.assertNotIn(b"Be sure to give us a star on GitHub!", startup_output)
                else:
                    self.assertIn(b"Be sure to give us a star on GitHub!", startup_output)
                    self.assertIn(expected, output[marker_index + len(marker):])
            finally:
                kill_session_groups(child.pid)
                child.wait(timeout=2)
                os.close(master)

        for term in ("dumb", "xterm-256color"):
            with self.subTest(term=term):
                run(term)

    def test_fc(self):
        for command in ("fc", "fc -e true", "fc -s", "fc -l"):
            with self.subTest(command=command):
                status, out, err = self.run_case(["-c", command])
                self.assertEqual((status, out), (1, ""))
                self.assertIn("Saved history requires an interactive shell", err)
        for option in ("-c", "--command"):
            status, out, err = self.run_case(["-c", f"fc {option} 'echo explicit'"])
            self.assertEqual(status, 0, err)
            self.assertIn("explicit", out.splitlines())
            self.assertNotIn("HISTORY_REPLAYED", out)


if __name__ == "__main__":
    result = unittest.main(exit=False).result
    failed = len({getattr(case, "test_case", case).id() for case, _ in result.failures + result.errors})
    print(f"CJSH_TEST_COUNTS passed={result.testsRun - failed} failed={failed} skipped=0")
    sys.exit(not result.wasSuccessful())
PYTHON
