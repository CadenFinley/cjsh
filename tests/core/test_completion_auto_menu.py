#!/usr/bin/env python3

# test_completion_auto_menu.py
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

"""Check automatic menu behavior and keep passive completion work inexpensive."""

from __future__ import annotations

import fcntl
import os
from pathlib import Path
import re
import shlex
import signal
import struct
import sys
import tempfile
import termios

from test_idle_hook_interactive import IdleHookSession, normalize_terminal_output


def executable(path: Path, script: str = "#!/bin/sh\nexit 0\n") -> None:
    path.write_text(script, encoding="utf-8")
    path.chmod(0o755)


def cancel(session: IdleHookSession) -> None:
    start = len(session.output)
    session.write(b"\x03")
    session.wait_for_prompt(start)
    session.pump()


def type_text(session: IdleHookSession, text: str) -> int:
    start = len(session.output)
    for end, char in enumerate(text, 1):
        start = len(session.output)
        session.write(char.encode())
        session.wait_for_normalized(b"cjsh> " + text[:end].encode(), start)
    return start


def check_status_below_menu(binary: str, home: Path, commands: Path) -> None:
    rows = 8
    session = IdleHookSession(
        binary, str(home), editor_args=["--no-syntax-highlighting", "--no-history"],
        terminal_size=(rows, 120),
    )
    status = b"MENU_STATUS_FIRST\nMENU_STATUS_SECOND"
    try:
        session.wait_for_prompt(0)
        start = session.run_command(
            b"cjshopt status-reporting off; cjshopt status-line-under-menu on"
        )
        shortcuts = b"complete: tab  search: ^r  help: f1"
        session.wait_for_normalized(shortcuts, start)
        start = len(session.output)
        session.write(b"\x1bp")
        menu = session.wait_for(b"command palette:", start)
        if shortcuts in normalize_terminal_output(bytes(session.output[menu:])):
            raise AssertionError("The command palette showed the prompt shortcuts.")
        start = len(session.output)
        session.write(b"\x1b")
        session.wait_for_normalized(shortcuts, start)
        start = session.run_command(
            (
                f"export PATH={shlex.quote(str(commands))}; "
                f"cd {shlex.quote(str(home))}; "
                "PS1='cjsh> '; unset RPS1 RPROMPT PS1_FINAL RPS1_FINAL; "
                "cjshopt hint off; cjshopt status-hints persistent; cjshopt status-line-under-menu off; "
                "menu_status() { CJSH_STATUS_OUTPUT=$'MENU_STATUS_FIRST\\nMENU_STATUS_SECOND'; }; "
                "cjshopt status-line-callback menu_status; cjshopt completion-auto-menu on"
            ).encode()
        )
        session.wait_for_normalized(status, start)
        start = type_text(session, "automenu-")
        session.wait_for(b"tab:activate", start)
        if status in normalize_terminal_output(bytes(session.output[start:])):
            raise AssertionError("the automatic menu showed the status by default")
        cancel(session)

        session.run_command(b"cjshopt status-line-under-menu on")
        start = type_text(session, "automenu-")
        for key, footer in (
            (b"", b"tab:activate"),
            (b"\n", b"tab:activate"),
            (b"\t", b"esc:cancel"),
        ):
            if key:
                start = len(session.output)
                session.write(key)
            session.wait_for(footer, start)
            session.wait_for_normalized(status, start)
            output = normalize_terminal_output(bytes(session.output[start:]))
            menu = output.rsplit(b"Completions", 1)[1]
            if shortcuts in menu:
                raise AssertionError("The completion menu showed the prompt shortcuts.")
            if b"automenu-tool1" not in menu:
                raise AssertionError(f"expected a completion entry: {menu!r}")
            if not (0 <= menu.find(footer) < menu.find(status)):
                raise AssertionError(f"expected the status below the menu: {menu!r}")
            if len(menu.splitlines()) >= rows:
                raise AssertionError(f"menu and status left no input row: {menu!r}")

        start = len(session.output)
        fcntl.ioctl(session.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 2, 120, 0, 0))
        os.kill(session.pid, signal.SIGWINCH)
        session.write(b"\x1b[B")
        input_line = b"cjsh> automenu-"
        session.wait_for_normalized(input_line + b"\nMENU_STATUS_FIRST", start)
        output = normalize_terminal_output(bytes(session.output[start:]))
        redraw = output.rsplit(input_line, 1)[1]
        if b"MENU_STATUS_SECOND" in redraw:
            raise AssertionError(f"expected room for the input and one status row: {redraw!r}")
    finally:
        session.close()


def main(binary: str) -> None:
    with tempfile.TemporaryDirectory(prefix="cjsh-auto-menu-") as temp:
        root = Path(temp)
        home = root / "home"
        commands = root / "bin"
        home.mkdir()
        commands.mkdir()
        for number in range(1, 5):
            executable(commands / f"automenu-tool{number}")
        for name in ("gen_bridge_metadata", "gzz", "git"):
            executable(commands / name, f"#!/bin/sh\nprintf 'RANKING_SELECTED_{name}\\n'\n")
        calls = root / "man-calls"
        man = root / "fake-man"
        executable(
            man,
            "#!/bin/sh\n"
            f"printf 'called\\n' >> {shlex.quote(str(calls))}\n"
            "printf 'NAME\\n    automenu-tool1 - fixture command\\n"
            "OPTIONS\\n    --sample    Sample option\\n'\n",
        )
        session = IdleHookSession(
            os.path.abspath(binary), str(home),
            editor_args=["--no-syntax-highlighting", "--no-history"],
            terminal_size=(24, 120),
        )
        try:
            session.wait_for_prompt(0)
            session.run_command(
                (
                    f"export PATH={shlex.quote(str(commands))} "
                    f"CJSH_MAN_PATH={shlex.quote(str(man))}; "
                    f"cd {shlex.quote(str(home))}; "
                    "PS1='cjsh> '; unset RPS1 RPROMPT PS1_FINAL RPS1_FINAL; "
                    "cjshopt status-line off; cjshopt status-hints off; "
                    "cjshopt completion-learning on; cjshopt completion-auto-menu on"
                ).encode()
            )
            session.pump()

            # First letters must not fetch documentation. The automatic list must
            # retain its menu-sized result budget rather than the two-hint limit.
            start = type_text(session, "automenu-")
            session.wait_for(b"tab:activate", start)
            for number in range(1, 5):
                session.wait_for(f"automenu-tool{number}".encode(), start)
            if calls.exists():
                raise AssertionError("typing a command launched the manual-page reader")
            cancel(session)

            # Escape dismissal lasts for one prompt. Submitting or interrupting
            # starts a fresh prompt with the configured automatic menu restored.
            for finish in (b"\r", b"\x03"):
                start = type_text(session, "automenu-tool")
                session.wait_for(b"tab:activate", start)
                start = len(session.output)
                session.write(b"\x1b")
                session.wait_for_normalized(b"cjsh> automenu-tool", start)
                for key, expected in (
                    (b"1", b"automenu-tool1"),
                    (b"\x7f", b"automenu-tool"),
                    (b"1", b"automenu-tool1"),
                ):
                    start = len(session.output)
                    session.write(key)
                    session.wait_for_normalized(b"cjsh> " + expected, start)
                    session.pump()
                    if b"Completions" in session.output[start:]:
                        raise AssertionError("editing reopened an Escape-dismissed menu")
                start = len(session.output)
                session.write(finish)
                session.wait_for_prompt(start, command_completed=(finish == b"\r"))
                session.pump()

            start = type_text(session, "automenu-")
            session.wait_for(b"tab:activate", start)
            cancel(session)

            # With no cached option documentation, typing a new argument leaves
            # the menu hidden and must still avoid launching the manual reader.
            type_text(session, "automenu-tool1 ")
            for prefix, char in (("-", b"-"), ("--", b"-"), ("--s", b"s")):
                start = len(session.output)
                session.write(char)
                session.wait_for_normalized(
                    f"cjsh> automenu-tool1 {prefix}".encode(), start
                )
            output = normalize_terminal_output(bytes(session.output[start:]))
            if calls.exists():
                raise AssertionError("typing an uncached argument launched the manual-page reader")
            if b"Completions" in output:
                raise AssertionError(f"uncached argument fixture unexpectedly has matches: {output!r}")

            start = len(session.output)
            session.write(b"\t")
            session.wait_for(b"--sample", start)
            if not calls.exists():
                raise AssertionError("Tab did not fetch missing completion documentation")
            fetched = calls.read_bytes()
            cancel(session)
            start = type_text(session, "automenu-tool1 --s")
            session.wait_for(b"--sample", start)
            session.wait_for(b"tab:complete", start)
            if calls.read_bytes() != fetched:
                raise AssertionError("passive completion fetched cached documentation again")
            cancel(session)

            # Descriptions do not make an exact option match useful.
            start = type_text(session, "automenu-tool1 --sample")
            session.pump()
            if b"Completions" in session.output[start:]:
                raise AssertionError(
                    "an exact option match kept the automatic menu open: "
                    f"{normalize_terminal_output(bytes(session.output[start:]))!r}"
                )
            start = len(session.output)
            session.write(b"\x7f")
            session.wait_for(b"tab:complete", start)
            cancel(session)

            # Finishing the only matching command hides its redundant menu.
            # Tab still adds the command separator. Deleting it and the final
            # character makes the remaining matches useful again.
            start = type_text(session, "automenu-tool1")
            session.pump()
            if b"Completions" in session.output[start:]:
                raise AssertionError(
                    "an exact command match kept the automatic menu open: "
                    f"{normalize_terminal_output(bytes(session.output[start:]))!r}"
                )
            start = len(session.output)
            session.write(b"\t")
            session.wait_for_normalized(b"cjsh> automenu-tool1 ", start)
            start = len(session.output)
            session.write(b"\x7f\x7f")
            session.wait_for(b"tab:activate", start)
            cancel(session)

            # A command installed during editing must not trigger PATH rescans
            # on each key. An explicit Tab refresh must still discover it.
            type_text(session, "freshmenu-")
            executable(commands / "freshmenu-new")
            start = len(session.output)
            session.write(b"n")
            session.wait_for_normalized(b"cjsh> freshmenu-n", start)
            if b"freshmenu-new" in session.output[start:]:
                raise AssertionError("passive completion rebuilt the prompt's PATH snapshot")
            start = len(session.output)
            session.write(b"\t")
            session.wait_for(b"freshmenu-new", start)
            cancel(session)

            # Rank before applying a small result limit, in both passive menus
            # and explicit Tab completion. Accepting the first entry must run git.
            for automatic in (True, False):
                mode = "on" if automatic else "off"
                session.run_command(
                    f"cjshopt completion-learning off; cjshopt set-completion-max 2; "
                    f"cjshopt completion-auto-menu {mode}".encode()
                )
                start = type_text(session, "g")
                if not automatic:
                    session.write(b"\t")
                session.wait_for(b"tab:activate" if automatic else b"esc:cancel", start)
                render = normalize_terminal_output(bytes(session.output[start:])).decode()
                menu = render.rsplit("Completions", 1)[-1]
                names = re.findall(r"^(?:[→>] | {2})(\S+)", menu, re.MULTILINE)
                if names != ["git", "gzz"]:
                    raise AssertionError(f"{mode} menu did not rank shortest commands first: {menu!r}")
                if automatic:
                    session.write(b"\t")
                start = len(session.output)
                session.write(b"\r\r")
                session.wait_for(b"RANKING_SELECTED_git", start)
                session.wait_for_prompt(start, command_completed=True)

            # Inline hints coexist with the passive list and are controlled by
            # hint, independently of selected-entry completion previews.
            for hints, preview in (("on", "on"), ("on", "off"), ("off", "on")):
                session.run_command(
                    f"cjshopt completion-auto-menu on; cjshopt set-completion-max 10; "
                    f"cjshopt hint {hints}; cjshopt completion-preview {preview}".encode()
                )
                start = type_text(session, "automenu-tool")
                session.wait_for(b"tab:activate", start)
                session.pump()
                output = normalize_terminal_output(bytes(session.output[start:]))
                has_hint = b"cjsh> automenu-tool1" in output
                if has_hint != (hints == "on"):
                    raise AssertionError(
                        f"automatic menu did not honor hint {hints} with preview {preview}: "
                        f"{output!r}"
                    )
                session.wait_for(b"automenu-tool4", start)
                cancel(session)
        finally:
            session.close()
        check_status_below_menu(os.path.abspath(binary), home, commands)
    print("All 19 automatic completion menu integration tests passed")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <cjsh>", file=sys.stderr)
        sys.exit(2)
    main(sys.argv[1])
