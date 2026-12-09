#!/usr/bin/env python3

# test_completion_latency.py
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

"""Check that completion work does not delay the editor.

One Tab starts at most one manual-page reader and shows its menu within
250 ms when each reader takes 100 ms. The test first measures how long the
reader script runs by itself and subtracts the part above 100 ms for each
reader, so a slow runner or interpreter does not fail the check. In a directory with 50,000 entries,
each key takes at most 20% longer than in an empty directory. The time of a
key is the time from the key to the last screen update that it causes.
Completion work costs about 2 ms for each key even in an empty directory, so
the time without completions is printed for reference only. With 2,000 command
words in the buffer, a relative PATH entry must not make each key slower,
because the editor checks every command word on each redraw.
Sanitizer builds check the process counts and skip the time limits.
"""

from __future__ import annotations

import os
from pathlib import Path
import select
import shlex
import statistics
import subprocess
import sys
import tempfile
import time

from pty_support import append_terminal_output, normalize_terminal_output, read_pty_chunk
from test_idle_hook_interactive import IdleHookSession

SANITIZERS = os.environ.get("CJSH_TEST_SANITIZERS") == "1"
MENU_LIMIT_S = 0.25
READER_S = 0.1
KEY_LIMIT_RATIO = 1.2
KEY_NOISE_S = 0.0005  # timer and scheduler noise in a median of about 2 ms
# A shared CI runner can slow one whole session. A real cost fails every attempt.
TIME_ATTEMPTS = 3
ENTRY_COUNT = 50_000
counts = {"passed": 0, "failed": 0, "skipped": 0}


def check(condition: bool, message: str) -> None:
    counts["passed" if condition else "failed"] += 1
    print(f"{'PASS' if condition else 'FAIL'}: {message}")


def check_time(condition: bool, message: str) -> None:
    if SANITIZERS:
        counts["skipped"] += 1
        print(f"SKIP: {message} (sanitizer build)")
    else:
        check(condition, message)


def executable(path: Path, text: str) -> None:
    path.write_text(text, encoding="utf-8")
    path.chmod(0o755)


def start_session(binary: str, home: Path, *extra: str) -> IdleHookSession:
    session = IdleHookSession(
        binary, str(home), editor_args=["--no-syntax-highlighting", "--no-history", *extra],
        terminal_size=(24, 160),
    )
    session.wait_for_prompt(0)
    return session


def read_available(session: IdleHookSession, timeout_s: float) -> bool:
    ready, _, _ = select.select([session.fd], [], [], timeout_s)
    chunk = read_pty_chunk(session.fd) if ready else b""
    if chunk:
        session.query_tail = append_terminal_output(
            session.fd, session.output, chunk, session.query_tail, session.cursor_response
        )
    return bool(chunk)


def wait_for_all(session: IdleHookSession, needles: list[bytes], start: int,
                 timeout_s: float = 5.0) -> float:
    """Return the time when every needle is visible after `start`."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if read_available(session, 0.002):
            output = normalize_terminal_output(bytes(session.output[start:]))
            if all(needle in output for needle in needles):
                return time.monotonic()
    raise AssertionError(f"missing {needles!r}: {bytes(session.output[start:])!r}")


def wait_until_idle(session: IdleHookSession, needle: bytes, start: int,
                    idle_s: float = 0.03, timeout_s: float = 5.0) -> float:
    """Return the time of the last output byte after `needle` appears."""
    deadline = time.monotonic() + timeout_s
    last_output = time.monotonic()
    seen = False
    while time.monotonic() < deadline:
        if read_available(session, 0.002):
            last_output = time.monotonic()
            seen = seen or needle in normalize_terminal_output(bytes(session.output[start:]))
        elif seen and time.monotonic() - last_output >= idle_s:
            return last_output
    raise AssertionError(f"missing {needle!r}: {bytes(session.output[start:])!r}")


def documentation_lookup_trial(
    binary: str, root: Path, check_followups: bool
) -> tuple[float, float, float]:
    root.mkdir()
    home = root / "home-man"
    commands = root / "bin"
    home.mkdir()
    commands.mkdir()
    for number in range(1, 6):
        executable(commands / f"tool19_{number}", "#!/bin/sh\nexit 0\n")
    executable(commands / "subtool", "#!/bin/sh\nexit 0\n")
    for name in ("zqdoc1", "zqdoc2"):
        executable(commands / name, "#!/bin/sh\nexit 0\n")
    calls = root / "man-calls"
    reader = root / "fake-man"
    executable(
        reader,
        "#!/bin/sh\n"
        f"printf '%s\\n' \"$*\" >> {shlex.quote(str(calls))}\n"
        f"sleep {READER_S}\n"
        'for target do :; done\n'
        'case "$target" in\n'
        "    subtool) printf 'NAME\\n    subtool - root\\n\\nCOMMANDS\\n"
        "    alpha  Alpha command\\n' ;;\n"
        "    subtool-alpha) printf 'NAME\\n    subtool-alpha - alpha\\n\\nOPTIONS\\n"
        "    --sample    Sample option\\n' ;;\n"
        "    zqdoc*) printf 'NAME\\n    %s - summary-%s\\n' \"$target\" \"$target\" ;;\n"
        "    *) printf 'NAME\\n    tool - fixture command\\n' ;;\n"
        "esac\n",
    )
    reader_s = READER_S
    for _ in range(3):
        started = time.monotonic()
        subprocess.run([str(reader), "-P", "cat", "warmup"], stdout=subprocess.DEVNULL, check=True)
        reader_s = min(reader_s if _ else float("inf"), time.monotonic() - started)
    calls.unlink()
    session = start_session(binary, home)
    try:
        session.run_command(
            f"export PATH={shlex.quote(str(commands))}:/usr/bin:/bin "
            f"CJSH_MAN_PATH={shlex.quote(str(root / 'fake-man'))}; PS1='lt> '; "
            "unset RPS1 RPROMPT PS1_FINAL RPS1_FINAL; cjshopt status-line off; "
            "cjshopt status-hints off; cjshopt completion-learning on; "
            "cjshopt completion-auto-menu off".encode()
        )
        start = len(session.output)
        session.write(b"tool19_")
        wait_until_idle(session, b"lt> tool19_", start)
        start = len(session.output)
        pressed = time.monotonic()
        session.write(b"\t")
        names = [f"tool19_{number}".encode() for number in range(1, 6)]
        elapsed = wait_for_all(session, names, start) - pressed
        session.pump(0.3)
        lines = calls.read_text().splitlines() if calls.exists() else []
        check(len(lines) <= 1, f"one Tab started {len(lines)} manual-page readers (limit 1)")
        adjusted = elapsed - len(lines) * max(0.0, reader_s - READER_S)
        if check_followups:
            check_subcommand_lookup(session, calls)
            check_deferred_descriptions(session)
        return adjusted, elapsed, reader_s
    finally:
        session.close()


def check_documentation_lookup(binary: str, root: Path) -> None:
    for attempt in range(1, TIME_ATTEMPTS + 1):
        adjusted, elapsed, reader_s = documentation_lookup_trial(
            binary, root / f"documentation-{attempt}", check_followups=attempt == 1
        )
        if SANITIZERS or adjusted <= MENU_LIMIT_S:
            break
    check_time(
        adjusted <= MENU_LIMIT_S,
        f"the menu appeared after {adjusted * 1000:.0f} ms with a 100 ms reader "
        f"(limit 250 ms, measured {elapsed * 1000:.0f} ms, "
        f"one reader run {reader_s * 1000:.0f} ms, attempt {attempt} of {TIME_ATTEMPTS})",
    )


def check_subcommand_lookup(session: IdleHookSession, calls: Path) -> None:
    """Documentation for each command level arrives one reader per Tab."""
    start = len(session.output)
    session.write(b"\x03")
    session.wait_for_prompt(start)
    calls.write_text("")
    start = len(session.output)
    session.write(b"subtool alpha --s")
    wait_until_idle(session, b"lt> subtool alpha --s", start)
    counts_per_tab = []
    for _ in range(4):
        before = len(calls.read_text().splitlines())
        start = len(session.output)
        session.write(b"\t")
        session.pump(0.4)
        counts_per_tab.append(len(calls.read_text().splitlines()) - before)
        if b"--sample" in session.output[start:]:
            break
    check(max(counts_per_tab) <= 1,
          f"Tabs on an uncached subcommand started {counts_per_tab} readers (limit 1 each)")
    check(b"--sample" in session.output[start:], "later Tabs completed the subcommand option")


def check_deferred_descriptions(session: IdleHookSession) -> None:
    """A description that one Tab skips arrives on a later Tab."""
    seen = set()
    for typed in (b"zq", b"zqdoc", b"zqdoc", b"zqdoc"):
        start = len(session.output)
        session.write(b"\x03")
        session.wait_for_prompt(start)
        start = len(session.output)
        session.write(typed)
        wait_until_idle(session, b"lt> " + typed, start)
        start = len(session.output)
        session.write(b"\t")
        session.pump(0.4)
        seen |= {name for name in (b"summary-zqdoc1", b"summary-zqdoc2")
                 if name in session.output[start:]}
    check(len(seen) == 2, f"later Tabs showed the skipped descriptions {sorted(seen)}")


def key_times(binary: str, home: Path, directory: Path, word: str, *extra: str) -> list[float]:
    session = start_session(binary, home, *extra)
    try:
        session.run_command(
            f"cd {shlex.quote(str(directory))}; PS1='lt> '; "
            "unset RPS1 RPROMPT PS1_FINAL RPS1_FINAL; cjshopt status-line off; "
            "cjshopt status-hints off; cjshopt completion-learning off".encode()
        )
        times = []
        for repeat in range(3):
            for end in range(1, len(word) + 1):
                start = len(session.output)
                pressed = time.monotonic()
                session.write(word[end - 1].encode())
                finished = wait_until_idle(session, f"lt> {word[:end]}".encode(), start)
                if repeat:  # the first pass warms the caches
                    times.append(finished - pressed)
            start = len(session.output)
            session.write(b"\x03")
            session.wait_for_prompt(start)
        return times
    finally:
        session.close()


def redraw_time(binary: str, home: Path, path_value: str) -> float:
    # Pass PATH through the environment. An assignment in cjsh would expand its "~".
    saved_path = os.environ["PATH"]
    os.environ["PATH"] = path_value
    try:
        # Keep syntax highlighting on: it runs the command checks on each key.
        session = IdleHookSession(
            binary, str(home), editor_args=["--no-prompt-vars", "--no-history"],
            terminal_size=(24, 160),
        )
        session.wait_for_prompt(0)
    finally:
        os.environ["PATH"] = saved_path
    try:
        session.run_command(b"PS1='lt> '; unset RPS1 RPROMPT PS1_FINAL RPS1_FINAL")
        words = "; ".join(f"zq{number:04d}cmd" for number in range(2000)).encode()
        start = len(session.output)
        session.write(b"\x1b[200~" + words + b"\x1b[201~")
        wait_until_idle(session, b"zq1999cmd", start, idle_s=0.3, timeout_s=30)
        times = []
        for key in range(12):
            start = len(session.output)
            pressed = time.monotonic()
            session.write(b"x" if key % 2 == 0 else b"\x7f")
            times.append(wait_until_idle(session, b"", start) - pressed)
        return statistics.median(times)
    finally:
        session.close()


def check_relative_path_redraw(binary: str, root: Path) -> None:
    home = root / "home-redraw"
    home.mkdir()
    for attempt in range(1, TIME_ATTEMPTS + 1):
        absolute = redraw_time(binary, home, "/usr/bin:/bin")
        relative = redraw_time(binary, home, "/usr/bin:/bin:~/relative-bin")
        if relative <= absolute * KEY_LIMIT_RATIO + 0.002:
            break
    check_time(
        relative <= absolute * KEY_LIMIT_RATIO + 0.002,
        f"a key with 2,000 command words took {relative * 1000:.1f} ms with a relative PATH "
        f"entry and {absolute * 1000:.1f} ms without it (limit 120% + 2 ms, "
        f"attempt {attempt} of {TIME_ATTEMPTS})",
    )


def check_large_directory(binary: str, root: Path) -> None:
    home = root / "home-keys"
    home.mkdir()
    empty = root / "empty"
    empty.mkdir()
    directory = root / "many"
    directory.mkdir()
    for number in range(ENTRY_COUNT):
        os.close(os.open(directory / f"entry{number:05d}", os.O_CREAT | os.O_WRONLY, 0o644))
    word = "zzcommand"
    plain = statistics.median(key_times(binary, home, directory, word, "--no-completions"))
    for attempt in range(1, TIME_ATTEMPTS + 1):
        small = statistics.median(key_times(binary, home, empty, word))
        large = statistics.median(key_times(binary, home, directory, word))
        if large <= small * KEY_LIMIT_RATIO + KEY_NOISE_S:
            break
    check_time(
        large <= small * KEY_LIMIT_RATIO + KEY_NOISE_S,
        f"each key took {large * 1000:.2f} ms in {ENTRY_COUNT} entries and "
        f"{small * 1000:.2f} ms in an empty directory (limit 120%, attempt {attempt} of "
        f"{TIME_ATTEMPTS}); {plain * 1000:.2f} ms without completions",
    )


def main(binary: str) -> int:
    with tempfile.TemporaryDirectory(prefix="cjsh-completion-latency-") as temp:
        root = Path(temp)
        check_documentation_lookup(binary, root)
        check_large_directory(binary, root)
        check_relative_path_redraw(binary, root)
    print(f"CJSH_TEST_COUNTS passed={counts['passed']} failed={counts['failed']} "
          f"skipped={counts['skipped']}")
    return 1 if counts["failed"] else 0


if __name__ == "__main__":
    raise SystemExit(main(os.path.abspath(sys.argv[1])))
