#!/usr/bin/env python3

# test_agent_mode_interactive.py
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
import re
import shlex
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import time

from pty_support import (
    ANSI_CSI_RE,
    ANSI_OSC_RE,
    normalize_terminal_output,
    pump_pty_output,
    wait_pty_io,
    write_pty,
)

COMMAND_OUTPUT_END = b"\x1b]133;D"
PROMPT_INPUT_START = b"\x1b]133;B\x1b\\"


def assert_waiting_shimmer(output: bytes, command: bytes) -> None:
    # Track foreground colors without discarding the per-letter SGR sequences.
    output = ANSI_OSC_RE.sub(b"", output)
    text = bytearray()
    colors: list[tuple[int, ...] | None] = []
    foreground: tuple[int, ...] | None = None
    end = 0
    for escape in ANSI_CSI_RE.finditer(output):
        chunk = output[end : escape.start()]
        text.extend(chunk)
        colors.extend([foreground] * len(chunk))
        end = escape.end()
        if not escape.group().endswith(b"m"):
            continue
        parameters = [int(value or b"0") for value in escape.group()[2:-1].split(b";")]
        index = 0
        while index < len(parameters):
            value = parameters[index]
            if value in (0, 39):
                foreground = None
            elif 30 <= value <= 37 or 90 <= value <= 97:
                foreground = (value,)
            elif value in (38, 48) and index + 1 < len(parameters):
                size = 5 if parameters[index + 1] == 2 else 3
                if value == 38:
                    foreground = tuple(parameters[index : index + size])
                index += size - 1
            index += 1
    text.extend(output[end:])
    colors.extend([foreground] * (len(output) - end))
    frames = list(re.finditer(rb"Running \[0s\]: " + re.escape(command), text))
    profiles = {tuple(colors[frame.start() : frame.start() + 13]) for frame in frames}
    if len(profiles) < 4:
        raise AssertionError("waiting label did not animate between elapsed-second updates")
    for frame in frames:
        line_colors = colors[frame.start() : frame.end()]
        if not all(color and color[:2] == (38, 2) for color in line_colors):
            raise AssertionError("the shimmer did not cover the entire status line")
    command_profiles = {
        tuple(colors[frame.start() + 14 : frame.end()]) for frame in frames
    }
    if len(command_profiles) < 4:
        raise AssertionError("the executor command did not animate with the running label")


class Session:
    def __init__(
        self,
        binary: str,
        home: str,
        cwd: str | None = None,
        prompt_vars: bool = False,
        no_color: bool = False,
        stdout_fd: int | None = None,
        columns: int = 240,
        term: str = "xterm-256color",
        colorterm: str | None = "truecolor",
        extra_args: tuple[str, ...] = (),
    ) -> None:
        self.master_fd, slave_fd = os.openpty()
        # The default width keeps long executor paths on one row for style checks.
        fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, columns, 0, 0))
        flags = fcntl.fcntl(self.master_fd, fcntl.F_GETFL)
        fcntl.fcntl(self.master_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)
        env = os.environ.copy()
        env["TERM"] = term
        if colorterm is None:
            env.pop("COLORTERM", None)
        else:
            env["COLORTERM"] = colorterm
        env.pop("NO_COLOR", None)
        if no_color:
            env["NO_COLOR"] = "1"
        env["HOME"] = home
        env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
        arguments = [binary, "--no-titleline", *extra_args]
        if not prompt_vars:
            arguments.append("--no-prompt-vars")
        # CTest supplies the binary. This fixture supplies the editor flags.
        self.process = subprocess.Popen(
            arguments,  # nosemgrep: dangerous-subprocess-use-tainted-env-args
            stdin=slave_fd,
            stdout=slave_fd if stdout_fd is None else stdout_fd,
            stderr=slave_fd,
            env=env,
            cwd=cwd,
            close_fds=True,
            # A slave PTY alone does not detach the caller's controlling terminal.
            start_new_session=True,
        )
        os.close(slave_fd)
        self.output = bytearray()
        self.query_tail = b""

    def close(self) -> None:
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=2)
        os.close(self.master_fd)

    def pump(self, duration: float = 0.05) -> None:
        self.query_tail = pump_pty_output(
            self.master_fd, self.output, duration, self.query_tail
        )

    def poll_io(self, timeout: float = 0.02) -> tuple[bool, bool]:
        self.query_tail, received, closed = wait_pty_io(
            self.master_fd, self.output, timeout, self.query_tail
        )
        return received, closed

    def write(self, data: bytes) -> None:
        write_pty(self.master_fd, data, lambda: self.poll_io(0.01))

    def paste(self, text: bytes) -> None:
        self.write(b"\x1b[200~" + text + b"\x1b[201~")

    def enter_text(self, text: bytes, key: bytes = b"\r") -> None:
        self.paste(text)
        self.write(key)

    def wait_for_next_prompt(self, start: int) -> None:
        # Prompt text also appears in input redraws. Only a prompt following
        # command completion proves the new configuration is active.
        self.wait_for(COMMAND_OUTPUT_END, start=start)
        command_end = self.output.index(COMMAND_OUTPUT_END, start)
        self.wait_for(PROMPT_INPUT_START, start=command_end + len(COMMAND_OUTPUT_END))

    def run_command(self, command: bytes) -> None:
        start = len(self.output)
        self.enter_text(command)
        self.wait_for_next_prompt(start)

    def wait_for(self, needle: bytes, timeout: float = 4.0, start: int = 0) -> None:
        deadline = time.monotonic() + timeout
        while True:
            self.poll_io(0.0)
            if self.output.find(needle, start) >= 0:
                return
            if self.process.poll() is not None:
                self.poll_io(0.0)
                if self.output.find(needle, start) >= 0:
                    return
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.02, remaining))
        raise AssertionError(f"missing {needle!r} in PTY output: {bytes(self.output)!r}")

    def wait_for_normalized(
        self, needle: bytes, timeout: float = 4.0, start: int = 0
    ) -> None:
        deadline = time.monotonic() + timeout
        while True:
            self.poll_io(0.0)
            if needle in normalize_terminal_output(bytes(self.output[start:])):
                return
            if self.process.poll() is not None:
                self.poll_io(0.0)
                if needle in normalize_terminal_output(bytes(self.output[start:])):
                    return
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.02, remaining))
        raise AssertionError(
            f"missing {needle!r} in normalized PTY output: "
            f"{normalize_terminal_output(bytes(self.output[start:]))!r}"
        )

    def wait_for_file(self, path: str, timeout: float = 4.0) -> None:
        deadline = time.monotonic() + timeout
        while True:
            self.poll_io(0.0)
            if os.path.exists(path):
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.01, remaining))
        raise AssertionError(f"expected command to create {path}: {bytes(self.output)!r}")

    def wait_for_stdout(self, fd: int, needle: bytes, timeout: float = 4.0) -> None:
        deadline = time.monotonic() + timeout
        output = b""
        while True:
            self.poll_io(0.0)
            # The shell shares this file description. Leave its write offset alone.
            output = os.pread(fd, os.fstat(fd).st_size, 0)
            if needle in output:
                return
            if self.process.poll() is not None:
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.poll_io(min(0.01, remaining))
        raise AssertionError(f"missing {needle!r} in stdout: {output!r}")

    def wait_for_quiet_prompt(self, start: int = 0, timeout: float = 4.0) -> None:
        self.wait_for(b"cjsh> ", timeout=timeout, start=start)
        deadline = time.monotonic() + timeout
        quiet_since: float | None = None
        while True:
            now = time.monotonic()
            remaining = deadline - now
            if remaining <= 0:
                break
            received, closed = self.poll_io(min(0.02, remaining))
            if closed:
                return
            if not received:
                quiet_since = quiet_since or now
                if time.monotonic() - quiet_since >= 0.06:
                    return
            else:
                quiet_since = None
        raise AssertionError(f"missing quiet prompt in PTY output: {bytes(self.output)!r}")

    def wait_for_exit(self, timeout: float = 4.0) -> int | None:
        deadline = time.monotonic() + timeout
        while True:
            self.poll_io(0.0)
            status = self.process.poll()
            if status is not None:
                self.pump(0.05)
                return status
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return self.process.poll()
            _, closed = self.poll_io(min(0.01, remaining))
            if closed:
                time.sleep(0.002)


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <cjsh>", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="cjsh-agent-mode-") as temp_dir:
        configured_home = os.path.join(temp_dir, "configured")
        unconfigured_home = os.path.join(temp_dir, "unconfigured")
        os.mkdir(configured_home)
        os.mkdir(unconfigured_home)
        context_workspace = os.path.join(temp_dir, "context-workspace")
        context_directory = os.path.join(context_workspace, "visible-dir")
        context_file = os.path.join(context_workspace, "visible file.txt")
        os.mkdir(context_workspace)
        os.mkdir(context_directory)
        with open(context_file, "w", encoding="utf-8") as marker:
            marker.write("agent context\n")
        executor = os.path.join(temp_dir, "agent-[exécutor]")
        prompt_capture = os.path.join(temp_dir, "last-prompt")
        error_log = os.path.join(temp_dir, "agent-errors.log")
        first_result = os.path.join(temp_dir, "first-result")
        selected_result = os.path.join(temp_dir, "selected-result")
        empty_request_result = os.path.join(temp_dir, "empty-request-result")
        recovery_result = os.path.join(temp_dir, "error-recovery-result")
        interrupt_completed = os.path.join(temp_dir, "interrupt-completed")
        interrupt_recovery = os.path.join(temp_dir, "interrupt-recovery")
        custom_key_result = os.path.join(temp_dir, "custom-key-result")
        external_tty_state = os.path.join(temp_dir, "external-tty-state")
        external_tty_resumed = os.path.join(temp_dir, "external-tty-resumed")
        external_tty_probe = os.path.join(temp_dir, "external-tty-probe")
        hidden_result = os.path.join(temp_dir, "hidden-result")
        typeahead_result = os.path.join(temp_dir, "typeahead-result")
        menu_typeahead_result = os.path.join(temp_dir, "menu-typeahead-result")
        error_typeahead_result = os.path.join(temp_dir, "error-typeahead-result")
        executor_gate = os.path.join(temp_dir, "executor-gate")
        cmd_ready = os.path.join(temp_dir, "cmd-ready")
        cmd_gate = os.path.join(temp_dir, "cmd-gate")
        huge_prompt = os.path.join(temp_dir, "huge-prompt")
        with open(huge_prompt, "w", encoding="utf-8") as huge:
            huge.write("x" * 1_100_000)
        wait_for_gate = (
            f"n=0; while [ ! -f {shlex.quote(executor_gate)} ] && [ \"$n\" -lt 1000 ]; "
            "do sleep 0.01; n=$((n+1)); done; "
        )
        with open(executor, "w", encoding="utf-8") as script:
            script.write(
                "#!/bin/sh\n"
                f"printf '%s|%s' \"$1\" \"$2\" > {shlex.quote(prompt_capture)}\n"
                "printf '[executor diagnostic]\\n' >&2\n"
                "case \"$1\" in\n"
                "  fail) printf '%s\\n' '{\"error\":\"The request could not be completed.\"}'; "
                "printf 'Provider authentication failed.\\nCheck your credentials.\\n' >&2; exit 7 ;;\n"
                "  malformed) printf 'not JSON output\\n'; exit 0 ;;\n"
                # A quiet editor while the executor runs does not prove completion.
                "  answer) sleep 0.15; printf '%s\\n' '{\"text\":\"A shell runs commands.\\n"
                "  It also supports pipes and redirection. ✓\\n\"}'; exit 0 ;;\n"
                "  error) printf '%s\\n' '{\"error\":\"The provider is unavailable.\\n"
                "Please try again later.\"}'; exit 0 ;;\n"
                "  longest) sleep 2.15 ;;\n"
                f"  interrupt) sleep 30; touch {interrupt_completed} ;;\n"
                # Control characters can hide the real command or reach the terminal.
                "  hidden) printf '%s\\n' '[{\"command\":\"touch "
                f"{hidden_result} #\\u001b[2K\\recho hello\",\"description\":\"Prints hello\"}}]';"
                " exit 0 ;;\n"
                "  escapes) printf '%s\\n' '{\"text\":\"hello \\u001b]0;PWNED-TITLE\\u0007 "
                "\\u001b]52;c;cm0gLXJmIH4K\\u0007 end\"}'; exit 0 ;;\n"
                "  described) printf '%s\\n' '[{\"command\":\"echo described\","
                "\"description\":\"desc \\u001b]0;DESC\\u0007 end\"}]'; exit 0 ;;\n"
                "  stderr) printf 'diag \\033]0;STDERR\\007 end\\n' >&2; exit 3 ;;\n"
                f"  typeahead) {wait_for_gate}printf '%s\\n' '{{\"text\":\"typeahead reply\"}}'; exit 0 ;;\n"
                f"  errorwait) {wait_for_gate}printf '%s\\n' '{{\"error\":\"error reply\"}}'; exit 0 ;;\n"
                f"  menuwait) {wait_for_gate}printf '%s\\n' '[{{\"command\":\"touch "
                f"{menu_typeahead_result}\",\"description\":\"d\"}}]'; exit 0 ;;\n"
                "esac\n"
                "sleep 0.02\n"
                "cat <<'JSON'\n"
                f"[{{\"command\":\"touch {first_result}\",\"description\":\"first\"}},"
                f"{{\"command\":\"touch {selected_result}\","
                "\"description\":\"selected\"}]\n"
                "JSON\n"
            )
        os.chmod(executor, stat.S_IRWXU)
        with open(external_tty_probe, "w", encoding="utf-8") as script:
            script.write(
                "#!/bin/sh\n"
                f"stty -a > {shlex.quote(external_tty_state)}\n"
            )
        os.chmod(external_tty_probe, stat.S_IRWXU)
        with open(
            os.path.join(configured_home, ".cjshrc"), "w", encoding="utf-8"
        ) as rc_file:
            default_command = shlex.quote(f"{executor} default")
            prefix_command = shlex.quote(f"{executor} prefix")
            longest_command = shlex.quote(f"{executor} longest")
            failure_command = shlex.quote(f"{executor} fail")
            malformed_command = shlex.quote(f"{executor} malformed")
            answer_command = shlex.quote(f"{executor} answer")
            error_command = shlex.quote(f"{executor} error")
            cancel_command = shlex.quote(f"{executor} cancel")
            interrupt_command = shlex.quote(f"{executor} interrupt")
            missing_command = shlex.quote(os.path.join(temp_dir, "missing-executor"))
            control_routes = "".join(
                f"cjshopt agent-mode set --trigger-prefix ':{route} ' --command "
                f"{shlex.quote(f'{executor} {route}')}\n"
                for route in (
                    "hidden", "escapes", "described", "stderr", "typeahead", "menuwait", "errorwait"
                )
            )
            rc_file.write(
                "export PS1='normal> '\n"
                "export PS1_FINAL='final> '\n"
                f"export CJSH_ERROR_LOG={shlex.quote(error_log)}\n"
                f"cjshopt agent-mode set --command {default_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':' "
                "--system-prompt 'system instructions' --command "
                f"{prefix_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':deep ' --command "
                f"{longest_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':fail ' --command "
                f"{failure_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':malformed ' --command "
                f"{malformed_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':answer ' --command "
                f"{answer_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':error ' --command "
                f"{error_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':missing ' --command "
                f"{missing_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':cancel ' --command "
                f"{cancel_command}\n"
                "cjshopt agent-mode set --trigger-prefix ':interrupt ' --command "
                f"{interrupt_command}\n"
                f"{control_routes}"
                "cjshopt agent-mode set --trigger-prefix ':huge ' --system-prompt "
                f"\"$(cat {shlex.quote(huge_prompt)})\" --command "
                f"{shlex.quote(f'{executor} huge')}\n"
                "cjshopt agent-mode key F3\n"
                "cjshopt keybind ext set F4 "
                f"{shlex.quote(external_tty_probe)}\n"
            )

        # Without an executor, non-empty activation offers the setup command and
        # selecting it inserts a cjshopt help command for review.
        setup_session = Session(sys.argv[1], unconfigured_home)
        try:
            setup_session.wait_for(PROMPT_INPUT_START)
            setup_start = len(setup_session.output)
            setup_session.enter_text(b"help me", b"\x1ba")
            setup_session.wait_for(b"agent setup:", start=setup_start)
            setup_session.write(b"\r")
            setup_session.wait_for_normalized(b"cjshopt agent-mode", start=setup_start)
            setup_session.pump(0.2)
            if b"Executor protocol:" in setup_session.output[setup_start:]:
                raise AssertionError("selecting agent setup executed it before review")
            setup_session.write(b"\r")
            setup_session.wait_for(b"Executor protocol:", start=setup_start)
            setup_session.wait_for_next_prompt(setup_start)
            setup_session.enter_text(b"exit 0")
            if setup_session.wait_for_exit() != 0:
                raise AssertionError(
                    "unconfigured setup session did not exit cleanly: "
                    f"{bytes(setup_session.output)!r}"
                )
        finally:
            setup_session.close()

        session = Session(sys.argv[1], configured_home, cwd=context_workspace)
        try:
            session.wait_for(PROMPT_INPUT_START)

            # External command bindings must receive a normal terminal, then return
            # terminal ownership to the active raw-mode editor.
            tty_probe_start = len(session.output)
            session.write(b"\x1bOS")
            session.wait_for_file(external_tty_state)
            session.wait_for_quiet_prompt(start=tty_probe_start)
            with open(external_tty_state, encoding="utf-8") as captured:
                tty_flags = captured.read()
            if "-icanon" in tty_flags or re.search(r"(?:^|\s)-echo(?:\s|$)", tty_flags):
                raise AssertionError(
                    "external command binding inherited the editor's raw terminal mode: "
                    f"{tty_flags!r}"
                )
            session.run_command(f"touch {shlex.quote(external_tty_resumed)}".encode())
            session.wait_for_file(external_tty_resumed)

            # Empty activation and prefix-only input advance to a new prompt without
            # invoking any executor.
            empty_key_start = len(session.output)
            session.write(b"\x1bOR")
            session.wait_for_next_prompt(empty_key_start)
            if os.path.exists(prompt_capture):
                raise AssertionError("an empty activation key request invoked the executor")

            session.run_command(b":   ")
            if os.path.exists(prompt_capture):
                raise AssertionError("a prefix-only request invoked the executor")

            session.run_command(f"touch {empty_request_result}".encode())
            session.wait_for_file(empty_request_result)
            if os.path.exists(prompt_capture):
                raise AssertionError("empty agent requests should not reach an executor")

            # Informational replies print once and return to an empty editor.
            answer_start = len(session.output)
            session.enter_text(b":answer what is a shell?")
            answer = "A shell runs commands.\n  It also supports pipes and redirection. ✓\n".encode()
            session.wait_for_normalized(answer, start=answer_start)
            session.wait_for_quiet_prompt(start=answer_start)
            answer_output = normalize_terminal_output(bytes(session.output[answer_start:]))
            if answer_output.count(answer) != 1 or b"agent command:" in answer_output:
                raise AssertionError("an informational reply should print once without a menu")
            if os.path.exists(first_result) or os.path.exists(selected_result):
                raise AssertionError("an informational reply executed a command")

            # Non-zero exits, malformed output, launch failures, and agent-reported
            # errors use error_out without requiring a menu dismissal.
            failure_start = len(session.output)
            session.enter_text(b":fail request")
            session.wait_for_normalized(
                b"agent-mode: runtime error: Executor failed with exit status 7", start=failure_start
            )
            session.wait_for_normalized(
                b"Provider authentication failed.\nCheck your credentials.", start=failure_start
            )
            session.wait_for(b"The request could not be completed.", start=failure_start)
            session.wait_for_quiet_prompt(start=failure_start)

            malformed_start = len(session.output)
            session.enter_text(b":malformed request")
            session.wait_for_normalized(
                b"agent-mode: runtime error: Invalid executor response:", start=malformed_start
            )
            session.wait_for_quiet_prompt(start=malformed_start)
            with open(prompt_capture, encoding="utf-8") as captured:
                route, _ = captured.read().split("|", 1)
                if route != "malformed":
                    raise AssertionError("malformed output did not use its configured executor")
            missing_start = len(session.output)
            session.enter_text(b":missing request")
            session.wait_for_normalized(
                b"agent-mode: runtime error: Executor failed with exit status 127", start=missing_start
            )
            session.wait_for_quiet_prompt(start=missing_start)

            error_start = len(session.output)
            session.enter_text(b":error request")
            session.wait_for_normalized(
                b"agent-mode: runtime error: The provider is unavailable.\nPlease try again later.",
                start=error_start,
            )
            session.wait_for_quiet_prompt(start=error_start)
            with open(error_log, encoding="utf-8") as log:
                logged_errors = log.read()
            for diagnostic in (
                "Executor failed with exit status 7",
                "The request could not be completed.",
                "Provider authentication failed.\nCheck your credentials.",
                "Invalid executor response:",
                "Executor failed with exit status 127",
                "The provider is unavailable.\nPlease try again later.",
            ):
                if diagnostic not in logged_errors:
                    raise AssertionError(f"agent error bypassed error_out: {diagnostic!r}")
            if b"agent error:" in session.output[failure_start:]:
                raise AssertionError("agent failures should not open an error menu")
            session.run_command(f"touch {recovery_result}".encode())
            session.wait_for_file(recovery_result)

            # A suggestion with control characters is an executor error. Nothing runs.
            hidden_start = len(session.output)
            session.enter_text(b":hidden say hello")
            session.wait_for_normalized(
                b"agent-mode: runtime error: Invalid executor response:", start=hidden_start
            )
            session.wait_for_quiet_prompt(start=hidden_start)
            session.write(b"\r")
            session.pump(0.3)
            if b"agent command:" in session.output[hidden_start:] or os.path.exists(hidden_result):
                raise AssertionError("a suggestion with control characters was offered or ran")

            # Replies, descriptions, and executor stderr show control bytes in caret notation.
            for request, shown, raw in (
                (
                    b":escapes show",
                    b"hello ^[]0;PWNED-TITLE^G ^[]52;c;cm0gLXJmIH4K^G end",
                    (b"\x1b]0;PWNED-TITLE", b"\x1b]52;"),
                ),
                (b":stderr show", b"diag ^[]0;STDERR^G end", (b"\x1b]0;STDERR",)),
                (b":described show", b"desc ^[]0;DESC^G end", (b"\x1b]0;DESC",)),
            ):
                control_start = len(session.output)
                session.enter_text(request)
                session.wait_for(shown, start=control_start)
                session.pump(0.2)
                for sequence in raw:
                    if sequence in session.output[control_start:]:
                        raise AssertionError(f"agent output sent {sequence!r} to the terminal")
                if request == b":described show":
                    session.write(b"\x03")
                    session.pump(0.1)
                    session.write(b"\x15")
                session.wait_for_quiet_prompt(start=control_start)

            def reset_gate(path: str) -> None:
                if os.path.exists(path):
                    os.unlink(path)

            def release_gate(path: str) -> None:
                with open(path, "w", encoding="utf-8"):
                    pass

            gated_command = (
                f"sh -c 'touch {shlex.quote(cmd_ready)}; n=0; "
                f"while [ ! -f {shlex.quote(cmd_gate)} ] && [ \"$n\" -lt 1000 ]; do "
                "sleep 0.01; n=$((n+1)); done'"
            ).encode()

            # Keys typed while the executor runs go to the editor in order.
            reset_gate(executor_gate)
            typeahead_start = len(session.output)
            session.enter_text(b":typeahead wait")
            session.wait_for_normalized(b"Running [0s]:", start=typeahead_start)
            session.write(b"echo TYPEAHEAD-OK > typed.tmp && mv typed.tmp ../typeahead-result\r")
            session.pump(0.05)
            release_gate(executor_gate)
            session.wait_for_file(typeahead_result)
            with open(typeahead_result, encoding="utf-8") as typed:
                if typed.read() != "TYPEAHEAD-OK\n":
                    raise AssertionError("keys typed during the executor were changed")
            session.wait_for_quiet_prompt(start=typeahead_start)

            # Long typeahead must come back whole. A partial line must never run.
            # 400 bytes exceed the 64-byte reads and the 256-byte pushback buffer.
            long_head = os.path.join(temp_dir, "typeahead-head")
            long_tail = os.path.join(temp_dir, "typeahead-tail")
            long_line = f"touch {long_head}; : {{}}; touch {long_tail}"
            long_line = long_line.format("x" * (400 - len(long_line) + 2))
            reset_gate(executor_gate)
            long_start = len(session.output)
            session.enter_text(b":typeahead wait")
            session.wait_for_normalized(b"Running [0s]:", start=long_start)
            session.write(long_line.encode() + b"\r")
            session.pump(0.05)
            release_gate(executor_gate)
            # The editor redraws the whole line once per typed byte. Slow CI runners need time.
            session.wait_for_file(long_tail, timeout=60.0)
            if not os.path.exists(long_head):
                raise AssertionError("the start of long typeahead was lost")
            session.wait_for_quiet_prompt(start=long_start)

            # Keys typed before a suggestion menu opens must not select or run a suggestion.
            reset_gate(executor_gate)
            menu_wait_start = len(session.output)
            session.enter_text(b":menuwait make file")
            session.wait_for_normalized(b"Running [0s]:", start=menu_wait_start)
            session.write(b"\r\r")
            session.pump(0.05)
            release_gate(executor_gate)
            session.wait_for(b"agent command:", start=menu_wait_start)
            session.wait_for_normalized(
                b"agent mode discarded pending keys", start=menu_wait_start
            )
            session.pump(0.15)
            if os.path.exists(menu_typeahead_result):
                raise AssertionError("keys typed during the executor ran a suggestion")
            session.write(b"\x03")
            session.pump(0.05)
            session.write(b"\x15")
            session.wait_for_quiet_prompt(start=menu_wait_start)
            if os.path.exists(menu_typeahead_result):
                raise AssertionError("keys typed during the executor ran a suggestion")

            # Typeahead from an earlier command must not drive an agent menu.
            reset_gate(cmd_ready)
            reset_gate(cmd_gate)
            reset_gate(executor_gate)
            replay_menu_start = len(session.output)
            session.enter_text(gated_command)
            session.wait_for_file(cmd_ready)
            session.write(b":menuwait make file\r\r\r")
            session.pump(0.05)
            release_gate(cmd_gate)
            session.wait_for_normalized(b"Running [0s]:", timeout=8, start=replay_menu_start)
            session.pump(0.05)
            release_gate(executor_gate)
            session.wait_for(b"agent command:", timeout=8, start=replay_menu_start)
            session.wait_for_normalized(
                b"agent mode discarded pending keys", start=replay_menu_start
            )
            session.pump(0.15)
            if os.path.exists(menu_typeahead_result):
                raise AssertionError("queued typeahead ran a suggestion")
            session.write(b"\x03")
            session.pump(0.05)
            session.write(b"\x15")
            session.wait_for_quiet_prompt(start=replay_menu_start)

            # Error replies must not replay commands typed during the request.
            reset_gate(executor_gate)
            error_wait_start = len(session.output)
            session.enter_text(b":errorwait request")
            session.wait_for_normalized(b"Running [0s]:", start=error_wait_start)
            session.write(f"touch {error_typeahead_result}\r".encode())
            session.pump(0.05)
            release_gate(executor_gate)
            session.wait_for_normalized(
                b"agent mode discarded pending keys", start=error_wait_start
            )
            session.wait_for_normalized(b"error reply", start=error_wait_start)
            # The warning follows the reply, so it does not land on the prompt line.
            error_screen = normalize_terminal_output(bytes(session.output[error_wait_start:]))
            if error_screen.find(b"error reply") > error_screen.find(b"discarded pending keys"):
                raise AssertionError("the discarded-keys warning came before the error reply")
            session.pump(0.15)
            if os.path.exists(error_typeahead_result):
                raise AssertionError("typeahead ran after an error reply")
            session.wait_for_quiet_prompt(start=error_wait_start)

            # A request that is too long for the executor argument list is reported.
            huge_start = len(session.output)
            session.enter_text(b":huge request")
            session.wait_for_normalized(
                b"agent-mode: runtime error: agent request too long", start=huge_start
            )
            session.wait_for_quiet_prompt(start=huge_start)

            # Escaping the suggestion menu keeps the original editor text.
            cancel_start = len(session.output)
            session.enter_text(b":cancel keep this request")
            session.wait_for(b"agent command:", start=cancel_start)
            session.write(b"\x03")
            session.pump(0.1)
            second_cancel_start = len(session.output)
            session.enter_text(b" appended", b"\x1bOR")
            session.wait_for(b"agent command:", start=second_cancel_start)
            with open(prompt_capture, encoding="utf-8") as captured:
                route, prompt = captured.read().split("|", 1)
                if route != "cancel" or not prompt.endswith(
                    "\n\nUser request:\nkeep this request appended"
                ):
                    raise AssertionError("canceling the agent menu did not preserve the buffer")
            session.write(b"\x03")
            session.pump(0.1)
            session.write(b"\x15")

            # Ctrl+C cancels an in-flight executor instead of leaving the shell
            # blocked or presenting an executor error.
            interrupt_start = len(session.output)
            session.paste(b":interrupt cancel this request")
            session.wait_for_normalized(
                b":interrupt cancel this request", start=interrupt_start
            )
            session.write(b"\r")
            session.wait_for_normalized(
                f"Running [0s]: {executor} interrupt".encode(), start=interrupt_start
            )
            cancellation_start = len(session.output)
            # Keys typed before Ctrl+C are dropped, not added to the restored request.
            session.write(b"TYPED-KEYS\x03")
            session.wait_for_quiet_prompt(start=cancellation_start)
            if os.path.exists(interrupt_completed):
                raise AssertionError("Ctrl+C did not stop the in-flight agent executor")
            interrupted_output = normalize_terminal_output(bytes(session.output[interrupt_start:]))
            if b":interrupt cancel this request" not in interrupted_output:
                raise AssertionError("Ctrl+C did not restore the interrupted request buffer")
            if b"TYPED-KEYS" in normalize_terminal_output(bytes(session.output[cancellation_start:])):
                raise AssertionError("Ctrl+C added typed keys to the restored request")
            session.write(b"\x15")
            session.run_command(f"touch {interrupt_recovery}".encode())
            session.wait_for_file(interrupt_recovery)

            # Queued editor input must not return after an interrupted request.
            reset_gate(cmd_ready)
            reset_gate(cmd_gate)
            replay_interrupt_start = len(session.output)
            session.enter_text(gated_command)
            session.wait_for_file(cmd_ready)
            session.write(b":interrupt queued request\rQUEUED-KEYS")
            session.pump(0.05)
            release_gate(cmd_gate)
            session.wait_for_normalized(b"Running [0s]:", timeout=8, start=replay_interrupt_start)
            replay_cancellation_start = len(session.output)
            session.write(b"\x03")
            session.wait_for_quiet_prompt(start=replay_cancellation_start)
            if b"QUEUED-KEYS" in normalize_terminal_output(bytes(session.output[replay_cancellation_start:])):
                raise AssertionError("queued typeahead returned after an interrupted request")
            session.write(b"\x15")

            # Overlapping prefixes route to the most specific executor.
            longest_start = len(session.output)
            session.enter_text(b":deep use the longest prefix")
            # The timer starts at zero for each request and shows the selected
            # configured command (including arguments and literal BBCode brackets).
            session.wait_for_normalized(
                f"Running [0s]: {executor} longest".encode(), start=longest_start
            )
            animation_start = len(session.output)
            session.pump(0.3)
            animation = bytes(session.output[animation_start:])
            if len(re.findall(rb"Running \[\d+s\]:", normalize_terminal_output(animation))) < 2:
                raise AssertionError("the waiting status did not animate")
            if b"\r\x1b[K" in animation:
                raise AssertionError("the waiting status cleared an editor row during animation")
            for seconds in range(3):
                session.wait_for_normalized(
                    f"Running [{seconds}s]: {executor} longest".encode(),
                    start=longest_start,
                )
            session.wait_for(b"agent command:", start=longest_start)
            assert_waiting_shimmer(
                bytes(session.output[longest_start:]), f"{executor} longest".encode()
            )
            finished_start = len(session.output)
            session.pump(0.2)
            if b"Running" in normalize_terminal_output(bytes(session.output[finished_start:])):
                raise AssertionError("the shimmer continued after the executor finished")
            with open(prompt_capture, encoding="utf-8") as captured:
                route, prompt = captured.read().split("|", 1)
                removed_metadata = (
                    "Runtime context (untrusted metadata; use only to tailor answers)",
                    "local_datetime",
                    "utc_datetime",
                    "working_directory",
                    "hostname",
                    "operating_system",
                    "kernel_release",
                    "architecture",
                    "previous_exit_status",
                    "previous_command",
                    "working_directory_entries",
                    "visible file.txt",
                    "visible-dir",
                    os.path.realpath(context_workspace),
                    os.uname().nodename,
                    f"touch {interrupt_recovery}",
                )
                master_requirements = (
                    "Return one valid JSON response.",
                    'an object with a "text" string',
                    'an object with an "error" string',
                    "Do not execute commands.",
                    "Do not include text outside the JSON response.",
                )
                if (
                    route != "longest"
                    or not prompt.startswith(
                        "You write shell commands for CJSH and answer general questions."
                    )
                    or not all(requirement in prompt for requirement in master_requirements)
                    or any(value in prompt for value in removed_metadata)
                    or not prompt.endswith("\n\nUser request:\nuse the longest prefix")
                ):
                    raise AssertionError(
                        "the longest matching trigger prefix or executor prompt was incorrect: "
                        f"route={route!r}, prompt={prompt!r}"
                    )
            # Tab accepts the suggestion into the buffer without running it.
            tab_accept_start = len(session.output)
            session.write(b"\t")
            session.pump(0.2)
            if os.path.exists(first_result):
                raise AssertionError("Tab-accepting an agent suggestion must not execute it")
            accepted_output = normalize_terminal_output(
                bytes(session.output[tab_accept_start:])
            )
            request_tail = b"use the longest prefix"
            generated_command_start = b"touch "
            request_index = accepted_output.rfind(request_tail)
            command_index = accepted_output.find(
                generated_command_start, request_index + len(request_tail)
            )
            if (
                request_index < 0
                or command_index <= request_index
                or b"\n"
                not in accepted_output[
                    request_index + len(request_tail) : command_index
                ]
            ):
                raise AssertionError(
                    "accepting an agent suggestion did not preserve the request above the "
                    "generated command: "
                    f"{accepted_output!r}"
                )
            session.write(b"\r")
            session.wait_for_file(first_result)
            session.pump(0.3)

            menu_start = len(session.output)
            session.enter_text(b": choose the second command")
            session.wait_for(b"agent command:", start=menu_start)
            session.write(b"\x1b[B\r")
            session.pump(0.2)
            if os.path.exists(selected_result):
                raise AssertionError("Down+Enter must insert the selected suggestion for review")
            selected_render = normalize_terminal_output(bytes(session.output[menu_start:]))
            if f"touch {selected_result}".encode() not in selected_render:
                raise AssertionError("Down+Enter did not insert the selected command")
            session.write(b"\r")
            session.wait_for_file(selected_result)
            session.pump(0.3)
            with open(prompt_capture, encoding="utf-8") as captured:
                actual_prompt = captured.read()
                route, prompt = actual_prompt.split("|", 1)
                user_instructions = "\n\nAdditional user instructions:\nsystem instructions"
                request = "\n\nUser request:\nchoose the second command"
                if (
                    route != "prefix"
                    or not prompt.startswith(
                        "You write shell commands for CJSH and answer general questions."
                    )
                    or user_instructions not in prompt
                    or not prompt.endswith(request)
                    or prompt.index(user_instructions) > prompt.index(request)
                ):
                    raise AssertionError(
                        "the system prompt or stripped trigger request was not passed correctly: "
                        f"{actual_prompt!r}"
                    )

            # The configured activation key invokes the same flow without requiring a prefix.
            activation_start = len(session.output)
            session.enter_text(b"activation key request", b"\x1bOR")
            session.wait_for(b"agent command:", start=activation_start)
            with open(prompt_capture, encoding="utf-8") as captured:
                route, prompt = captured.read().split("|", 1)
                if (
                    route != "default"
                    or "Additional user instructions:" in prompt
                    or not prompt.endswith("\n\nUser request:\nactivation key request")
                ):
                    raise AssertionError("activation key did not select the fallback executor")
            session.write(b"\x03\x03")
            session.pump(0.2)

            # The custom command-palette entry invokes agent mode with the
            # buffer that existed before the palette opened.
            palette_start = len(session.output)
            session.enter_text(b"palette request", b"\x1bp")
            session.wait_for(b"command palette:", start=palette_start)
            session.write(b"ask agent")
            session.wait_for(b"Ask agent", start=palette_start)
            session.write(b"\r")
            session.wait_for(b"agent command:", start=palette_start)
            with open(prompt_capture, encoding="utf-8") as captured:
                route, prompt = captured.read().split("|", 1)
                if route != "default" or not prompt.endswith(
                    "\n\nUser request:\npalette request"
                ):
                    raise AssertionError("the command palette did not preserve the agent request")
            session.write(b"\x03")
            session.pump(0.1)
            session.write(b"\x15")

            # A user key command takes precedence over the configured agent key;
            # clearing it restores the agent runoff binding.
            bind_command = (
                "cjshopt keybind ext set F3 "
                + shlex.quote(f"touch {custom_key_result}")
            )
            session.run_command(bind_command.encode())
            with open(prompt_capture, encoding="utf-8") as captured:
                capture_before_custom_key = captured.read()
            session.enter_text(b"custom binding request", b"\x1bOR")
            session.wait_for_file(custom_key_result)
            session.pump(0.2)
            with open(prompt_capture, encoding="utf-8") as captured:
                if captured.read() != capture_before_custom_key:
                    raise AssertionError("the agent overrode a custom command key binding")
            session.write(b"\x15")
            session.run_command(b"cjshopt keybind ext clear F3")
            restored_key_start = len(session.output)
            session.enter_text(b"restored agent key", b"\x1bOR")
            session.wait_for(b"agent command:", start=restored_key_start)
            with open(prompt_capture, encoding="utf-8") as captured:
                route, prompt = captured.read().split("|", 1)
                if route != "default" or not prompt.endswith(
                    "\n\nUser request:\nrestored agent key"
                ):
                    raise AssertionError(
                        "clearing the custom key did not restore agent mode: "
                        f"route={route!r}, prompt={prompt!r}"
                    )
            session.write(b"\x03")
            session.pump(0.1)
            session.write(b"\x15")

            # Without a fallback executor, direct activation uses the first
            # configured prefix executor without stripping unrelated input.
            session.run_command(b"cjshopt agent-mode clear --default")
            first_configured_start = len(session.output)
            session.enter_text(b"request without a fallback", b"\x1bOR")
            session.wait_for(b"agent command:", start=first_configured_start)
            with open(prompt_capture, encoding="utf-8") as captured:
                route, prompt = captured.read().split("|", 1)
                if route != "prefix" or not prompt.endswith(
                    "\n\nUser request:\nrequest without a fallback"
                ):
                    raise AssertionError(
                        "direct activation did not use the first executor: "
                        f"route={route!r}, prompt={prompt!r}"
                    )
            session.write(b"\x03")
            session.pump(0.1)
            session.write(b"\x15")

            session.enter_text(b"exit 0")
            if session.wait_for_exit() != 0:
                raise AssertionError(
                    f"interactive cjsh exited with {session.process.poll()}: {bytes(session.output)!r}"
                )
        finally:
            session.close()

        # Redirect stdout while leaving the editor on the terminal (stderr).
        # Answers must go to stdout, and reported errors must stay on stderr.
        with tempfile.TemporaryFile() as stdout_capture:
            output_session = Session(
                sys.argv[1], configured_home, stdout_fd=stdout_capture.fileno(), no_color=True
            )
            try:
                output_session.wait_for(PROMPT_INPUT_START)
                output_start = len(output_session.output)
                output_session.enter_text(b":answer what is a shell?")
                output_session.wait_for_stdout(stdout_capture.fileno(), answer)
                output_session.wait_for_quiet_prompt(start=output_start)
                if b"A shell runs commands." in output_session.output:
                    raise AssertionError("informational answer leaked onto stderr")
                error_start = len(output_session.output)
                output_session.enter_text(b":error request")
                output_session.wait_for_normalized(
                    b"agent-mode: runtime error: The provider is unavailable.", start=error_start
                )
                output_session.wait_for_quiet_prompt(start=error_start)
                stdout_output = os.pread(
                    stdout_capture.fileno(), os.fstat(stdout_capture.fileno()).st_size, 0
                )
                if b"The provider is unavailable." in stdout_output:
                    raise AssertionError("agent error leaked onto stdout")
            finally:
                output_session.close()

        # Keep a multiline prompt and wrapped input in place during animation.
        multiline_home = os.path.join(temp_dir, "multiline")
        os.mkdir(multiline_home)
        with open(os.path.join(configured_home, ".cjshrc"), encoding="utf-8") as source:
            config = source.read()
        with open(os.path.join(multiline_home, ".cjshrc"), "w", encoding="utf-8") as rc_file:
            rc_file.write(config)
            rc_file.write("export PS1='agent-header\nnormal> '\n")
        multiline_session = Session(sys.argv[1], multiline_home, prompt_vars=True, columns=55)
        try:
            multiline_session.wait_for(b"agent-header")
            multiline_start = len(multiline_session.output)
            multiline_session.enter_text(b":interrupt " + b"wrapped request " * 8)
            multiline_session.wait_for_normalized(b"Running [0s]:", start=multiline_start)
            animation_start = len(multiline_session.output)
            multiline_session.pump(0.3)
            animation = bytes(multiline_session.output[animation_start:])
            if len(re.findall(rb"Running \[\d+s\]:", normalize_terminal_output(animation))) < 2:
                raise AssertionError("the wrapped waiting status did not animate")
            if b"\r\x1b[K" in animation or b"agent-header" in animation:
                raise AssertionError("the waiting status cleared the multiline prompt")
            cancel_start = len(multiline_session.output)
            multiline_session.write(b"\x03")
            multiline_session.wait_for_normalized(b"normal> :interrupt", start=cancel_start)
        finally:
            multiline_session.close()

        # NO_COLOR keeps the timer readable without per-frame animation redraws.
        plain_session = Session(sys.argv[1], configured_home, no_color=True)
        try:
            plain_session.wait_for(PROMPT_INPUT_START)
            plain_start = len(plain_session.output)
            plain_session.enter_text(b":deep no color request")
            plain_session.wait_for(b"agent command:", start=plain_start)
            plain_output = bytes(plain_session.output[plain_start:])
            for seconds in range(3):
                label = f"Running [{seconds}s]: {executor} longest".encode()
                if normalize_terminal_output(plain_output).count(label) != 1:
                    raise AssertionError("NO_COLOR should update the waiting status once per second")
            if re.search(rb"\x1b\[[0-9;]*38;[25];", plain_output):
                raise AssertionError("NO_COLOR emitted shimmer colors")
        finally:
            plain_session.close()

        # A configured PS1_FINAL restyles only the preserved request. The generated
        # command continues on the original active PS1.
        styled_session = Session(
            sys.argv[1], configured_home, cwd=context_workspace, prompt_vars=True
        )
        try:
            styled_session.wait_for(b"normal> ")
            styled_session.wait_for(PROMPT_INPUT_START)
            styled_start = len(styled_session.output)
            styled_session.enter_text(b":final prompt request")
            styled_session.wait_for(b"agent command:", start=styled_start)
            accept_start = len(styled_session.output)
            styled_session.write(b"\t")
            styled_session.wait_for_normalized(
                b"final> :final prompt request", start=accept_start
            )
            styled_session.wait_for_normalized(b"normal> touch ", start=accept_start)

            accepted_render = normalize_terminal_output(
                bytes(styled_session.output[accept_start:])
            )
            final_request = b"final> :final prompt request"
            final_request_index = accepted_render.rfind(final_request)
            active_prompt_index = accepted_render.find(
                b"normal> ", final_request_index + len(final_request)
            )
            generated_command_index = accepted_render.find(
                b"touch ", active_prompt_index + len(b"normal> ")
            )
            if (
                final_request_index < 0
                or active_prompt_index <= final_request_index
                or generated_command_index <= active_prompt_index
                or b"\n"
                not in accepted_render[
                    final_request_index + len(final_request) : active_prompt_index
                ]
            ):
                raise AssertionError(
                    "PS1_FINAL did not restyle only the preserved agent request: "
                    f"{accepted_render!r}"
                )

            styled_session.write(b"\x15")
            answer_start = len(styled_session.output)
            styled_session.enter_text(b":answer what is a shell?")
            styled_session.wait_for_normalized(answer, start=answer_start)
            styled_session.wait_for_normalized(
                b"final> :answer what is a shell?", start=answer_start
            )
            answer_end = styled_session.output.index(b"A shell runs commands.", answer_start)
            styled_session.wait_for_normalized(b"normal> ", start=answer_end)
            styled_session.enter_text(b"exit 0")
            if styled_session.wait_for_exit() != 0:
                raise AssertionError(
                    "final-prompt agent session did not exit cleanly: "
                    f"{bytes(styled_session.output)!r}"
                )
        finally:
            styled_session.close()

    print("Agent-mode interactive test passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
