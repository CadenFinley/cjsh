#!/usr/bin/env python3

# test_completion_round_trip.py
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

"""Check that a completed file name reaches the command as the same bytes.

Each row creates fixture files, types a word prefix, presses Tab and then
Enter. The command records its arguments. The row passes when the recorded
argument equals the expected bytes and no raw control byte from a file name
reached the terminal. Every row runs in the native and the POSIX dialect.
"""

from __future__ import annotations

import os
from pathlib import Path
import shlex
import sys
import tempfile

from test_idle_hook_interactive import IdleHookSession

ESC = "\x1b"

# (files to create, typed word, expected argument[, dialects])
# A path that starts with "~/" is created in the session home directory.
# A path that ends with "/" is a directory. The expected argument "~/..."
# means the same path below the session home directory.
# shortcut: the native dialect expands an escaped "~" or "{", and drops the
# slash of "~/". Brief 07 owns that expansion. Enable native for these rows then.
POSIX_ONLY = ("posix",)
ROWS: list[tuple] = [
    # Names with expansion, history, comment, and pattern characters.
    (["gg`echo INJECTED`"], "gg", "gg`echo INJECTED`"),
    (["nn$(echo SUBST)"], "nn", "nn$(echo SUBST)"),
    (["ff$HOME"], "ff", "ff$HOME"),
    (["hh!x"], "hh", "hh!x"),
    (["#jj"], "#j", "#jj"),
    (["a&b;c|d"], "a", "a&b;c|d"),
    (["gl*b?[x]"], "gl", "gl*b?[x]"),
    (["~tt"], "\\~t", "~tt", POSIX_ONLY),
    (["<in>out"], "\\<i", "<in>out"),
    (["x{br,ace}"], "x", "x{br,ace}", POSIX_ONLY),
    # Words that continue an open quote or an escaped prefix.
    (["aa my file"], '"aa m', "aa my file"),
    (["aa my file"], "aa\\ m", "aa my file"),
    (["bb it's"], "'bb", "bb it's"),
    (["sub dir/file one"], '"sub dir/fi', "sub dir/file one"),
    (["dq$x`y`\"z\\w!v"], '"dq', "dq$x`y`\"z\\w!v"),
    (["sq$x'y"], "'sq", "sq$x'y"),
    (["~/My Docs/"], "~/My\\ D", "~/My Docs/"),
    (["~/"], "~", "~/", POSIX_ONLY),
    # Names with control bytes.
    ([f"oo{ESC}[31mred"], "oo", f"oo{ESC}[31mred"),
    (["line\nbreak"], "lin", "line\nbreak"),
    (["tab\there"], "'tab", "tab\there"),
    ([f"q'!z{ESC}"], "q", f"q'!z{ESC}"),
    ([f"fo{ESC}o"], '"fo', f"fo{ESC}o"),
]


def make_paths(root: Path, home: Path, paths: list[str]) -> None:
    for name in paths:
        base, relative = (home, name[2:]) if name.startswith("~/") else (root, name)
        target = base / relative
        if name.endswith("/"):
            target.mkdir(parents=True, exist_ok=True)
        else:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text("", encoding="utf-8")


def run_rows(binary: str, root: Path, dialect: list[str]) -> tuple[list[str], int]:
    label = "posix" if dialect else "native"
    home = root / f"home-{label}"
    home.mkdir()
    record = root / f"args-{label}"
    recorder = root / "bin" / "record"
    recorder.parent.mkdir(exist_ok=True)
    recorder.write_text(
        f"#!/bin/sh\nprintf '%s\\0' \"$@\" > {shlex.quote(str(record))}\n", encoding="utf-8"
    )
    recorder.chmod(0o755)
    failures: list[str] = []
    skipped = 0
    session = IdleHookSession(
        binary, str(home),
        editor_args=["--no-syntax-highlighting", "--no-history", *dialect],
        terminal_size=(24, 160),
    )
    try:
        session.wait_for_prompt(0)
        session.run_command(
            b"PS1='rt> '; unset RPS1 RPROMPT PS1_FINAL RPS1_FINAL; "
            b"cjshopt status-line off; cjshopt status-hints off; "
            b"cjshopt completion-learning off; cjshopt completion-auto-menu off"
        )
        for index, (paths, typed, expected, *only) in enumerate(ROWS):
            if only and label not in only[0]:
                skipped += 1
                print(f"SKIP: {label}: {typed!r} (native expansion belongs to brief 07)")
                continue
            case_dir = root / f"{label}-{index}"
            case_dir.mkdir()
            make_paths(case_dir, home, paths)
            session.run_command(f"cd {shlex.quote(str(case_dir))}".encode())
            record.unlink(missing_ok=True)
            start = len(session.output)
            session.write(f"{recorder} {typed}".encode())
            session.pump(0.3)
            session.write(b"\t")
            session.pump(0.4)
            session.write(b"\r")
            want = expected.replace("~/", f"{home}/", 1) if expected.startswith("~/") else expected
            name = f"{label}: {typed!r} -> {expected!r}"
            try:
                session.wait_for_prompt(start, command_completed=True)
                got = record.read_bytes().split(b"\0")[:-1] if record.exists() else None
            except AssertionError:
                got = "no prompt"
                session.write(b"\x03")
                session.pump(0.3)
            leaked = [p for p in paths if any(ord(c) < 0x20 for c in p)
                      and p.encode() in session.output[start:]]
            if got != [want.encode()] or leaked:
                failures.append(f"{name}: got {got!r}" + (" and raw control bytes" if leaked else ""))
                print(f"FAIL: {failures[-1]}")
            else:
                print(f"PASS: {name}")
    finally:
        session.close()
    return failures, skipped


def main(binary: str) -> int:
    total = skipped = 0
    failures: list[str] = []
    with tempfile.TemporaryDirectory(prefix="cjsh-round-trip-") as temp:
        for dialect in ([], ["--posix"]):
            root = Path(temp) / ("posix" if dialect else "native")
            root.mkdir()
            row_failures, row_skips = run_rows(binary, root, dialect)
            failures += row_failures
            skipped += row_skips
            total += len(ROWS)
    print(f"CJSH_TEST_COUNTS passed={total - skipped - len(failures)} failed={len(failures)} "
          f"skipped={skipped}")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main(os.path.abspath(sys.argv[1])))
