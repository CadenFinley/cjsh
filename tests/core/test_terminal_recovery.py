#!/usr/bin/env python3

# test_terminal_recovery.py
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

"""Exercise the real prompt after foreground programs damage terminal state."""

from __future__ import annotations

import fcntl
import json
import os
from pathlib import Path
import shlex
import signal
import struct
import sys
import tempfile
import termios
import time
import unittest

from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output


INPUT_ABORTED = b"\x1b]133;D\x1b\\"


class TerminalRecoveryTests(unittest.TestCase):
    binary: str

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory(prefix="cjsh-terminal-recovery-")
        self.addCleanup(self.directory.cleanup)
        self.session = IdleHookSession(self.binary, self.directory.name)
        self.addCleanup(self.session.close)
        self.session.wait_for_prompt(0)
        self.editor_modes = termios.tcgetattr(self.session.fd)

    def assert_prompt_recovered(self) -> None:
        self.assertEqual(os.tcgetpgrp(self.session.fd), self.session.pid)
        self.assertEqual(termios.tcgetattr(self.session.fd), self.editor_modes)
        start = len(self.session.output)
        # Exercise ordinary typing, Backspace, Left and Delete after recovery.
        self.session.write(b"printf 'editing-%s\\n' oX\x7fkX\x1b[D\x1b[3~\r")
        output_start = self.session.wait_for(b"editing-ok\r\n", start)
        self.session.wait_for_prompt(output_start, command_completed=True)

    def track_job(self, pid_file: Path) -> None:
        def cleanup() -> None:
            if pid_file.exists():
                for pid in pid_file.read_text().split():
                    try:
                        os.kill(int(pid), signal.SIGKILL)
                    except ProcessLookupError:
                        pass

        self.addCleanup(cleanup)

    def test_raw_terminal_after_exit_or_kill(self) -> None:
        for ending in ("exit 0", "exit 7", "kill -KILL $$"):
            with self.subTest(ending=ending):
                command = "sh -c " + shlex.quote("stty raw -echo; " + ending)
                self.session.run_command(command.encode())
                self.assert_prompt_recovered()

    def test_stdout_redirection_preserves_commands_and_terminal_editor(self) -> None:
        target = Path(self.directory.name) / "stdout"
        marker = Path(self.directory.name) / ".cache" / "cjsh" / ".first_boot"
        marker.parent.mkdir(parents=True, exist_ok=True)
        marker.touch()
        session = IdleHookSession(self.binary, self.directory.name, stdout_path=str(target),
                                  terminal_size=(24, 100))
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        start = len(session.output)
        session.write(b"printf 'COMMAND-ONLY\\n'\r")
        session.wait_for_prompt(start, command_completed=True)
        self.assertEqual(target.read_bytes().strip(), b"COMMAND-ONLY")
        self.assertIn(b"printf", normalize_terminal_output(bytes(session.output)))

    def test_external_sigint_discards_partial_command_and_recovers(self) -> None:
        marker = Path(self.directory.name) / "must-not-run"
        start = len(self.session.output)
        command = ("touch " + shlex.quote(str(marker))).encode()
        # Wait until the whole unsubmitted command reaches the editor before
        # interrupting it; queued typing can otherwise arrive after SIGINT.
        self.session.write(b"\x1b[200~" + command + b"\x1b[201~")
        self.session.wait_for(marker.name.encode(), start)
        start = len(self.session.output)
        os.kill(self.session.pid, signal.SIGINT)
        # Redraws also emit prompt markers. Wait for cancellation, then for the
        # empty command to finish, before checking that the old line was discarded.
        start = self.session.wait_for(INPUT_ABORTED, start)
        self.session.wait_for_prompt(start)
        start = len(self.session.output)
        self.session.write(b"\r")
        self.session.wait_for_prompt(start, command_completed=True)
        self.assertFalse(marker.exists())
        self.assert_prompt_recovered()

    def test_external_signals_unwind_history_menu(self) -> None:
        for signum in (signal.SIGINT, signal.SIGHUP):
            with self.subTest(signum=signum):
                session = IdleHookSession(self.binary, self.directory.name, editor_args=[
                    "--no-prompt-vars", "--no-completions", "--no-syntax-highlighting",
                ])
                self.addCleanup(session.close)
                session.wait_for_prompt(0)
                session.run_command(b"printf 'history-seed\\n'")
                marker = Path(self.directory.name) / f"menu-must-not-run-{signum}"
                start = len(session.output)
                session.write(("touch " + shlex.quote(str(marker))).encode() + b"\x12")
                session.wait_for(b"history search:", start)
                start = len(session.output)
                os.kill(session.pid, signum)
                if signum == signal.SIGHUP:
                    self.assertEqual(session.wait_for_exit(), -signum)
                    self.assertTrue(termios.tcgetattr(session.fd)[3] & termios.ICANON)
                else:
                    start = session.wait_for(INPUT_ABORTED, start)
                    session.wait_for_prompt(start)
                    start = session.run_command(b"printf 'menu-editing-ok\\n'")
                    output = normalize_terminal_output(bytes(session.output[start:]))
                    self.assertIn(b"menu-editing-ok\n", output)
                self.assertFalse(marker.exists())

    def test_reset_ignored_sigint_restores_editor_interrupt(self) -> None:
        self.session.run_command(b"trap '' INT; trap - INT")
        self.test_external_sigint_discards_partial_command_and_recovers()

    def test_external_sighup_exits_with_terminal_still_open(self) -> None:
        os.kill(self.session.pid, signal.SIGHUP)
        self.assertEqual(self.session.wait_for_exit(), -signal.SIGHUP)
        self.assertTrue(termios.tcgetattr(self.session.fd)[3] & termios.ICANON)

    def test_external_sigabrt_restores_terminal_modes(self) -> None:
        # assert(), std::terminate, and malloc checks also end in SIGABRT.
        os.kill(self.session.pid, signal.SIGABRT)
        self.assertEqual(self.session.wait_for_exit(timeout_s=15), -signal.SIGABRT)
        modes = termios.tcgetattr(self.session.fd)[3]
        for flag in (termios.ICANON, termios.ECHO, termios.ISIG):
            self.assertTrue(modes & flag, "SIGABRT left the terminal in raw mode")

    def test_stop_and_continue_restore_raw_editing(self) -> None:
        start = len(self.session.output)
        self.session.write(b"cho resumed-ok")
        self.session.wait_for(b"resumed-ok", start)
        os.kill(self.session.pid, signal.SIGSTOP)
        time.sleep(0.2)
        # A job-control parent shell sets its own cooked modes while cjsh is stopped.
        modes = termios.tcgetattr(self.session.fd)
        modes[0] |= termios.ICRNL
        modes[3] |= termios.ICANON | termios.ECHO
        termios.tcsetattr(self.session.fd, termios.TCSANOW, modes)
        start = len(self.session.output)
        os.kill(self.session.pid, signal.SIGCONT)
        # Other output can cover the input during a stop, so cjsh redraws it at once.
        self.session.wait_for_normalized(b"cjsh> cho resumed-ok", start)
        start = len(self.session.output)
        self.session.write(b"\x01e\r")
        output_start = self.session.wait_for(b"resumed-ok\r\n", start)
        self.session.wait_for_prompt(output_start, command_completed=True)
        self.assert_prompt_recovered()

    def test_continue_redraws_multiline_prompt(self) -> None:
        # PS1 needs prompt variables, which the default test session turns off.
        session = IdleHookSession(
            self.binary, self.directory.name,
            editor_args=["--no-completions", "--no-syntax-highlighting", "--no-history"],
        )
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        session.run_command(b"PS1=$'header-line\\ncjsh> '")
        start = len(session.output)
        session.write(b"cho resumed-ok")
        session.wait_for(b"resumed-ok", start)
        os.kill(session.pid, signal.SIGSTOP)
        time.sleep(0.2)
        start = len(session.output)
        os.kill(session.pid, signal.SIGCONT)
        # Both prompt lines and the input appear again below anything a parent printed.
        session.wait_for_normalized(b"header-line\ncjsh> cho resumed-ok", start)
        start = len(session.output)
        session.write(b"\x01e\r")
        session.wait_for(b"resumed-ok\r\n", start)

    def test_background_continue_keeps_terminal_modes(self) -> None:
        helper = Path(self.directory.name) / "background_terminal.py"
        pid_file = Path(self.directory.name) / "background_terminal.pid"
        self.track_job(pid_file)
        helper.write_text("""
import os
import signal
import sys
import termios

shell_pgid = int(sys.argv[1])
pid_file = sys.argv[2]
tty = os.open('/dev/tty', os.O_RDWR)
signal.signal(signal.SIGTTOU, signal.SIG_IGN)

def foreground(signum, frame):
    os.tcsetpgrp(tty, shell_pgid)
    os.kill(shell_pgid, signal.SIGCONT)

signal.signal(signal.SIGUSR1, foreground)
modes = termios.tcgetattr(tty)
modes[0] |= termios.ICRNL
modes[3] |= termios.ICANON | termios.ECHO | termios.ISIG
termios.tcsetattr(tty, termios.TCSANOW, modes)
os.tcsetpgrp(tty, os.getpgrp())
with open(pid_file, 'w') as output:
    output.write(str(os.getpid()))
while True:
    signal.pause()
""", encoding="utf-8")
        self.session.run_command(b"set -m")
        shell_pgid = os.getpgid(self.session.pid)
        command = shlex.join([sys.executable, str(helper), str(shell_pgid), str(pid_file)])
        self.session.run_command((command + " &").encode())

        deadline = time.monotonic() + 5
        while not pid_file.exists() and time.monotonic() < deadline:
            self.session.pump()
        self.assertTrue(pid_file.exists(), "background helper did not take the terminal")
        helper_pid = int(pid_file.read_text())

        helper_pgid = os.getpgid(helper_pid)
        self.assertNotEqual(helper_pgid, shell_pgid)
        self.assertEqual(os.tcgetpgrp(self.session.fd), helper_pgid)
        os.kill(self.session.pid, signal.SIGSTOP)

        def wait_for_stop() -> int:
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                self.session.pump()
                waited, status = os.waitpid(self.session.pid, os.WNOHANG | os.WUNTRACED)
                if waited == self.session.pid and os.WIFSTOPPED(status):
                    return os.WSTOPSIG(status)
            self.fail("cjsh did not suspend")
            return 0

        self.assertEqual(wait_for_stop(), signal.SIGSTOP)
        os.kill(self.session.pid, signal.SIGCONT)
        self.session.pump(0.2)
        modes = termios.tcgetattr(self.session.fd)
        self.assertEqual(os.tcgetpgrp(self.session.fd), helper_pgid)
        self.assertTrue(modes[3] & termios.ICANON, "background resume enabled raw input")
        self.assertTrue(modes[3] & termios.ECHO, "background resume disabled terminal echo")

        start = len(self.session.output)
        os.kill(helper_pid, signal.SIGUSR1)
        self.session.wait_for_normalized(b"cjsh> ", start)
        self.assert_prompt_recovered()
        os.kill(helper_pid, signal.SIGTERM)
        self.session.run_command(b"wait")

    def test_continue_redraws_input_after_resize_while_stopped(self) -> None:
        session = IdleHookSession(self.binary, self.directory.name, terminal_size=(24, 100))
        self.addCleanup(session.close)
        session.wait_for_prompt(0)
        tty_file = Path(self.directory.name) / "tty-path"
        tty_probe = Path(self.directory.name) / "tty_path.py"
        tty_probe.write_text(
            "import os, sys\nopen(sys.argv[1], 'w').write(os.ttyname(0))\n",
            encoding="utf-8",
        )
        session.run_command(shlex.join([sys.executable, str(tty_probe), str(tty_file)]).encode())
        output_fd = os.open(tty_file.read_text(), os.O_WRONLY | os.O_NOCTTY)
        self.addCleanup(os.close, output_fd)
        start = len(session.output)
        session.write(b"cho resize-ok")
        session.wait_for(b"cho resize-ok", start)
        os.kill(session.pid, signal.SIGSTOP)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            session.pump()
            waited, status = os.waitpid(session.pid, os.WNOHANG | os.WUNTRACED)
            if waited == session.pid and os.WIFSTOPPED(status):
                self.assertEqual(os.WSTOPSIG(status), signal.SIGSTOP)
                break
        else:
            self.fail("cjsh did not suspend before the terminal resize")
        fcntl.ioctl(session.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 18, 48, 0, 0))
        start = len(session.output)
        os.write(output_fd, b"parent-output-on-tty\r\n")
        session.wait_for(b"parent-output-on-tty", start)
        start = len(session.output)
        os.kill(session.pid, signal.SIGCONT)
        session.wait_for_normalized(b"cjsh> cho resize-ok", start)
        session.write(b"\x01e\r")
        session.wait_for(b"resize-ok\r\n", start)

    def run_job_control_shell(self, script: str) -> bytes:
        """Run `script` in `cjsh -i -m` on a new terminal, then report the foreground."""
        import pty

        script_file = Path(self.directory.name) / "job-control-script"
        script_file.write_text(script, encoding="utf-8")
        check = (
            f"{shlex.quote(self.binary)} --no-source -i -m <{shlex.quote(str(script_file))} "
            "2>/dev/null; "
            f"{shlex.quote(sys.executable)} -c "
            "'import os; print(\"foreground-restored\" if os.tcgetpgrp(0) == os.getpgrp() "
            "else \"foreground-lost\")'"
        )
        pid, fd = pty.fork()
        if pid == 0:
            os.environ["HOME"] = self.directory.name
            os.execv("/bin/sh", ["/bin/sh", "-c", check])
        output = b""
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            output += chunk
        os.close(fd)
        os.waitpid(pid, 0)
        return output

    def test_exit_returns_terminal_to_original_group(self) -> None:
        # A later shell on the same terminal needs the foreground back. Without it,
        # that shell cannot take the terminal and a stopped child hangs it.
        output = self.run_job_control_shell("true\n")
        self.assertIn(b"foreground-restored", output, output)

    def test_exec_returns_terminal_to_original_group(self) -> None:
        output = self.run_job_control_shell("exec /usr/bin/true\n")
        self.assertIn(b"foreground-restored", output, output)

    def test_failed_exec_keeps_terminal_and_job_control(self) -> None:
        output = self.run_job_control_shell(
            "exec /nonexistent/cjsh-test-command\nset -o | grep monitor\necho still-here\n"
        )
        self.assertIn(b"still-here", output, output)
        self.assertRegex(output, rb"monitor\s+on", output)
        self.assertIn(b"foreground-restored", output, output)

    def test_external_sigint_runs_trap_before_next_prompt(self) -> None:
        self.session.run_command(b"trap 'printf \"signal-trap-ran\\n\"' INT")
        start = len(self.session.output)
        os.kill(self.session.pid, signal.SIGINT)
        self.session.wait_for(b"signal-trap-ran\r\n", start)
        self.session.wait_for_prompt(start)
        self.assert_prompt_recovered()

    def test_ignored_sigint_does_not_interrupt_editor(self) -> None:
        self.session.run_command(b"trap '' INT")
        start = len(self.session.output)
        self.session.write(b"printf 'ignored-%s\\n' ok")
        self.session.pump(0.1)
        os.kill(self.session.pid, signal.SIGINT)
        self.session.pump(0.1)
        self.session.write(b"\r")
        self.session.wait_for_prompt(start, command_completed=True)
        self.assertIn(b"\nignored-ok\n", normalize_terminal_output(bytes(self.session.output[start:])))

    def test_foreground_cat_receives_lf_immediately(self) -> None:
        target = Path(self.directory.name) / "cat-output"
        start = len(self.session.output)
        self.session.write(("/bin/cat > " + shlex.quote(str(target)) + "\r").encode())
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline and (not target.exists() or
                os.tcgetpgrp(self.session.fd) == self.session.pid):
            self.session.pump()
        self.assertTrue(target.exists())
        self.assertFalse(termios.tcgetattr(self.session.fd)[0] & termios.INLCR)
        self.session.write(b"hello\n")
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline and target.read_bytes() != b"hello\n":
            self.session.pump()
        self.assertEqual(target.read_bytes(), b"hello\n")
        self.session.write(b"\x04")
        self.session.wait_for_prompt(start, command_completed=True)
        self.assert_prompt_recovered()

    def test_stty_changes_persist_but_prompt_echo_recovers(self) -> None:
        probe = Path(self.directory.name) / "tty_settings.py"
        target = Path(self.directory.name) / "tty-settings.json"
        probe.write_text("""
import json, sys, termios
a = termios.tcgetattr(0)
with open(sys.argv[1], 'w') as output:
    json.dump([bool(a[3] & termios.ECHO), bool(a[3] & termios.TOSTOP),
               a[6][termios.VINTR][0], a[6][termios.VERASE][0]], output)
""", encoding="utf-8")
        command = shlex.join([sys.executable, str(probe), str(target)])
        for monitor in (b"set -m", b"set +m"):
            with self.subTest(monitor=monitor):
                self.session.run_command(monitor)
                self.session.run_command(("stty -echo intr '^G' erase '^H' tostop; " + command).encode())
                self.assertEqual(json.loads(target.read_text()), [False, True, 7, 8])
                self.session.run_command(command.encode())
                self.assertEqual(json.loads(target.read_text()), [True, True, 7, 8])
                start = len(self.session.output)
                self.session.write(b"visible-echo-probe")
                # Per-character redraws can outlast a fixed delay on busy CI runners.
                self.session.wait_for(b"visible-echo-probe", start)
                self.session.write(b"\x15")
                self.session.run_command(b"stty echo intr '^C' erase '^?' -tostop")

    def test_custom_fd_redirections_preserve_foreground_launches(self) -> None:
        file_list = Path(self.directory.name) / "files"
        file_list.write_text("sample\n", encoding="utf-8")
        probe = Path(self.directory.name) / "foreground_probe.py"
        probe.write_text("""
import os
import termios
fd = os.open('/dev/tty', os.O_RDWR)
assert os.tcgetpgrp(fd) == os.getpgrp(), 'job launched in the background'
termios.tcsetattr(fd, termios.TCSANOW, termios.tcgetattr(fd))
os.close(fd)
print('foreground-access-ok', flush=True)
""", encoding="utf-8")
        probe_command = shlex.join([sys.executable, str(probe)])

        def check_foreground(command: str) -> None:
            start = self.session.run_command(command.encode())
            output = normalize_terminal_output(bytes(self.session.output[start:]))
            self.assertIn(b"\nforeground-access-ok\n", output)
            self.assertNotIn(b"Stopped", output)
            self.assert_prompt_recovered()

        check_foreground(probe_command)
        for fd in (3, 4, 5, 6, 7, 8, 9):
            with self.subTest(fd=fd):
                # cjcloc reads its list through fd 3. Exercise the same loop with
                # low descriptors that can otherwise collide with shell internals.
                command = (
                    f'while IFS= read -r file <&{fd}; do '
                    f'printf "%s\\n" "$file"; {probe_command}; '
                    f'done {fd}<{shlex.quote(str(file_list))}'
                )
                check_foreground(command)
                check_foreground(probe_command)

    def test_builtin_fd_redirection_does_not_break_next_prompt(self) -> None:
        self.session.run_command(b"true 3</dev/null")
        self.assert_prompt_recovered()

    def test_monitor_off_recovers_before_precmd(self) -> None:
        probe = Path(self.directory.name) / "probe_terminal.py"
        result = Path(self.directory.name) / "terminal-state.json"
        probe.write_text("""
import json
import os
import sys
import termios
with open(sys.argv[1], 'w') as output:
    # Check the modes needed by prompt hooks. Other stty changes now persist.
    a = termios.tcgetattr(0)
    json.dump([os.tcgetpgrp(0), a[0] & (termios.ICRNL | termios.INLCR),
               a[1] & (termios.OPOST | termios.ONLCR),
               a[3] & (termios.ECHO | termios.ICANON | termios.IEXTEN | termios.ISIG)], output)
""", encoding="utf-8")
        self.session.run_command(b"set +m")
        probe_command = shlex.join([sys.executable, str(probe), str(result)])
        self.session.run_command(
            ("terminal_probe() { " + probe_command + "; }; hook add precmd terminal_probe").encode()
        )
        expected = json.loads(result.read_text())
        self.assertEqual(expected[0], self.session.pid)

        thief = Path(self.directory.name) / "steal_terminal_and_exit.py"
        thief.write_text("""
import os
import signal
import tty
os.setpgid(0, 0)
signal.signal(signal.SIGTTOU, signal.SIG_IGN)
os.tcsetpgrp(0, os.getpgrp())
tty.setraw(0)
""", encoding="utf-8")
        for command in (
            "sh -c 'stty raw -echo; exit 7'",
            shlex.join([sys.executable, str(thief)]),
        ):
            with self.subTest(command=command):
                result.unlink()
                self.session.run_command(command.encode())
                self.assertEqual(json.loads(result.read_text()), expected)
                self.assert_prompt_recovered()

    def test_recovery_preserves_queued_input(self) -> None:
        self.session.run_command(b"set +m")
        start = len(self.session.output)
        command = b"sh -c 'stty -echo; printf \"capture-ready\\n\"; sleep 0.3'"
        self.session.write(b"\x1b[200~" + command + b"\x1b[201~\r")
        self.session.wait_for(b"capture-ready\r\n", start)
        self.session.write(b"printf 'queued-%s\\n' ok")
        self.session.wait_for_prompt(start, command_completed=True)
        start = len(self.session.output)
        self.session.write(b"\r")
        self.session.wait_for_prompt(start, command_completed=True)
        output = normalize_terminal_output(bytes(self.session.output[start:]))
        self.assertIn(b"\nqueued-ok\n", output)
        self.assert_prompt_recovered()

    def test_raw_terminal_preserves_queued_return(self) -> None:
        self.session.run_command(b"set +m")
        start = len(self.session.output)
        command = b"sh -c 'stty raw -echo; printf \"raw-ready\\n\"; sleep 0.3'"
        self.session.write(b"\x1b[200~" + command + b"\x1b[201~\r")
        self.session.wait_for(b"raw-ready\n", start)
        self.session.write(b"printf 'raw-queued-%s\\n' ok\r")
        output_start = self.session.wait_for(b"raw-queued-ok\r\n", start)
        self.session.wait_for_prompt(output_start, command_completed=True)
        self.assert_prompt_recovered()

    def test_stopped_raw_job_resumes_with_its_saved_modes(self) -> None:
        script = Path(self.directory.name) / "stopped_raw_job.py"
        pid_file = Path(self.directory.name) / "stopped-job-pid"
        self.track_job(pid_file)
        script.write_text("""
import os
import signal
import sys
import termios
import tty
with open(sys.argv[1], 'w') as output:
    output.write(str(os.getpid()))
tty.setraw(0)
job_modes = termios.tcgetattr(0)
os.kill(os.getpid(), signal.SIGSTOP)
assert termios.tcgetattr(0) == job_modes, 'fg did not restore job modes'
print('job-modes-preserved', flush=True)
os.unlink(sys.argv[1])
""", encoding="utf-8")
        self.session.run_command(shlex.join([sys.executable, str(script), str(pid_file)]).encode())
        self.assert_prompt_recovered()
        start = self.session.run_command(b"fg")
        output = normalize_terminal_output(bytes(self.session.output[start:]))
        self.assertIn(b"job-modes-preserved", output)
        self.assert_prompt_recovered()

    def test_descendant_steals_terminal_and_stops_foreground_job(self) -> None:
        script = Path(self.directory.name) / "steal_terminal.py"
        child_file = Path(self.directory.name) / "child-pid"
        self.track_job(child_file)
        script.write_text("""
import os
import signal
import sys
import time
import tty
child = os.fork()
if child == 0:
    os.setpgid(0, 0)
    with open(sys.argv[1], 'w') as output:
        output.write(f'{os.getppid()} {os.getpid()}')
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    os.tcsetpgrp(0, os.getpgrp())
    tty.setraw(0)
    os.kill(os.getppid(), signal.SIGSTOP)
    time.sleep(0.2)
    os._exit(0)
os.waitpid(child, 0)
os.unlink(sys.argv[1])
""", encoding="utf-8")
        command = shlex.join([sys.executable, str(script), str(child_file)])
        self.session.run_command(command.encode())
        self.assert_prompt_recovered()
        self.session.run_command(b"fg")
        self.assert_prompt_recovered()


if __name__ == "__main__":
    TerminalRecoveryTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)
