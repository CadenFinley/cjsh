#!/usr/bin/env python3

# test_prompt_security_interactive.py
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

# The prompt shows text from the file system and from git repositories. These
# tests check that this text cannot run code, change the terminal, or add markup.

import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

from pty_support import normalize_terminal_output
from test_agent_mode_interactive import PROMPT_INPUT_START, Session

DIRTY_MARKER = "✗".encode()


def git(*args: str) -> None:
    subprocess.run(
        ["git", "-c", "user.name=cjsh", "-c", "user.email=cjsh@example.invalid", *args],
        check=True,
        capture_output=True,
    )


def start(binary: str, root: Path, cwd: Path, ps1: str | None) -> Session:
    home = root / "home"
    home.mkdir(parents=True, exist_ok=True)
    (home / ".cjshrc").write_text("" if ps1 is None else f"PS1={shlex.quote(ps1)}\n")
    return Session(binary, str(home), cwd=str(cwd), prompt_vars=True)


def check_git_prompt_runs_no_repository_code(binary: str, root: Path) -> None:
    marker = root / "MARKER"
    fsmonitor = root / "fsmonitor"
    git("init", "-q", str(fsmonitor))
    git("-C", str(fsmonitor), "config", "core.fsmonitor", f"touch {shlex.quote(str(marker))}; false")
    (fsmonitor / "untracked").write_text("dirty\n")

    hooked = root / "hooked"
    git("init", "-q", str(hooked))
    (hooked / "tracked").write_text("same\n")
    git("-C", str(hooked), "add", "tracked")
    git("-C", str(hooked), "commit", "-q", "-m", "initial")
    hook = hooked / ".git" / "hooks" / "post-index-change"
    hook.write_text(f"#!/bin/sh\ntouch {shlex.quote(str(marker))}\n")
    hook.chmod(0o755)
    # New stat data makes git status refresh the index and run the hook.
    future = os.stat(hooked / "tracked").st_mtime + 100
    os.utime(hooked / "tracked", (future, future))
    (hooked / "untracked").write_text("dirty\n")

    for repo in (fsmonitor, hooked):
        session = start(binary, root / f"{repo.name}-home", repo, "\\g> ")
        try:
            session.wait_for(PROMPT_INPUT_START)
            # The dirty marker shows that git status completed.
            session.wait_for(DIRTY_MARKER)
            session.pump(0.3)
        finally:
            session.close()
        if marker.exists():
            raise AssertionError(f"the git prompt ran code from the {repo.name} repository")


def check_git_prompt_shows_dirty_marker(binary: str, root: Path) -> None:
    repo = root / "plain"
    git("init", "-q", str(repo))
    (repo / "untracked").write_text("dirty\n")
    session = start(binary, root / "plain-home", repo, "\\g> ")
    try:
        session.wait_for(PROMPT_INPUT_START)
        session.wait_for(DIRTY_MARKER)
    finally:
        session.close()


def check_literal_prompt(
    binary: str, root: Path, cwd: Path, ps1: str | None, expected: bytes, raw: bytes | None = None
) -> None:
    session = start(binary, root / f"home-{len(os.listdir(root))}", cwd, ps1)
    try:
        # A prompt that does not show in 2 seconds is a failure.
        session.wait_for(PROMPT_INPUT_START, timeout=2.0)
        session.wait_for_normalized(expected, timeout=2.0)
        if raw is not None and raw in session.output:
            raise AssertionError(f"the prompt sent {raw!r} to the terminal: {bytes(session.output)!r}")
    finally:
        session.close()


def check_prompt_values_are_literal(binary: str, root: Path) -> None:
    width = root / "[width=99999999999]z[/]x"
    width.mkdir(parents=True)
    check_literal_prompt(binary, root, width, "\\w > ", b"[width=99999999999]z[/]x > ")

    red = root / "[red]x[/red]"
    red.mkdir(parents=True)
    check_literal_prompt(binary, root, red, "\\w > ", b"[red]x[/red] > ")
    # The default prompt abbreviates parent directories, so use a name without '/'.
    unclosed = root / "[red]x"
    unclosed.mkdir()
    check_literal_prompt(binary, root, unclosed, "\\W > ", b"[red]x > ")
    check_literal_prompt(binary, root, unclosed, None, b"[red]x")

    title = root / "a\x1b]0;TITLE\x07b"
    title.mkdir()
    check_literal_prompt(
        binary, root, title, "\\W > ", b"a^[]0;TITLE^Gb > ", raw=b"\x1b]0;TITLE"
    )

    head = root / "head"
    (head / ".git").mkdir(parents=True)
    (head / ".git" / "HEAD").write_bytes(b"ref: refs/heads/x\x1b]0;T\x07[u]U\n")
    check_literal_prompt(binary, root, head, "\\g> ", b"x^[]0;T^G[u]U", raw=b"\x1b]0;T")

    # A width larger than the terminal is limited to the terminal width.
    check_literal_prompt(binary, root, root, "[width=99999999999]w[/]> ", b"w")

    # PS4 is not markup, so the trace shows the directory name without escapes.
    trace = subprocess.run(
        [binary, "-c", 'PS4="\\W+ "; set -x; :'],
        cwd=unclosed,
        env=dict(os.environ, HOME=str(root / "trace-home")),
        capture_output=True,
    )
    if trace.stderr != b"[red]x+ :\n":
        raise AssertionError(f"PS4 changed the directory name: {trace.stderr!r}")


def main() -> int:
    binary = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="cjsh-prompt-security-") as directory:
        root = Path(directory)
        for name, check in (
            ("git", check_git_prompt_runs_no_repository_code),
            ("dirty", check_git_prompt_shows_dirty_marker),
            ("literal", check_prompt_values_are_literal),
        ):
            (root / name).mkdir()
            check(binary, root / name)
    print("Prompt security tests passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
