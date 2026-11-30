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


def main() -> int:
    binary = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="cjsh-prompt-security-") as directory:
        root = Path(directory)
        for name, check in (
            ("git", check_git_prompt_runs_no_repository_code),
            ("dirty", check_git_prompt_shows_dirty_marker),
        ):
            (root / name).mkdir()
            check(binary, root / name)
    print("Prompt security tests passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
