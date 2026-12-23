#!/usr/bin/env python3

# test_menu_scrollbars.py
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

from concurrent.futures import ProcessPoolExecutor
import os
import re
import sys

import test_isocline_pty as pty_tests


ROWS, COLS = 24, 160
OPENINGS = {
    "completion": b"entry\t",
    "history": b"\x12entry",
    "palette": pty_tests.ALT_P + b"zzviewport",
    "custom": pty_tests.F3,
}


def _screen(output):
    return pty_tests.terminal_screen(output, ROWS, COLS)


def _bar_cells(output):
    return [(row + 1, line[COLS - 2]) for row, line in enumerate(_screen(output))
            if len(line) >= COLS - 1 and line[COLS - 2] in "█│"]


def _expect(first, count=8, selected=None):
    def check(output):
        lines = _screen(output)
        entries = [int(match.group(1)) for line in lines
                   if (match := re.match(r"[ →>]+entry(\d{3})", line))]
        if entries != list(range(first, first + count)):
            raise AssertionError(f"expected page {first}/{count}, got {lines!r}")
        if selected is not None and not any(
            re.match(rf"[→>] entry{selected:03d}\b", line) for line in lines
        ):
            raise AssertionError(f"expected selection {selected}, got {lines!r}")
        cells = _bar_cells(output)
        if len(cells) != 8 or sum(char == "█" for _, char in cells) != 1:
            raise AssertionError(f"expected an eight-row track and one-row thumb: {lines!r}")
    return check


def _click_track(bottom):
    def keys(output):
        cells = _bar_cells(output)
        row = cells[-1 if bottom else 0][0]
        # Release over an entry, outside the track. This must not accept that entry.
        return (pty_tests.mouse_left_press(COLS - 1, row)
                + pty_tests.mouse_left_release(4, row))
    return keys


def _click_thumb(output):
    row = next(row for row, char in _bar_cells(output) if char == "█")
    return pty_tests.mouse_left_click(COLS - 1, row)


def _drag_thumb(bottom):
    def keys(output):
        cells = _bar_cells(output)
        row = next(row for row, char in cells if char == "█")
        target = cells[-1][0] + 2 if bottom else 1
        return (pty_tests.mouse_left_press(COLS - 1, row)
                + pty_tests.mouse_left_drag(3, target)
                + pty_tests.mouse_left_release(3, target))
    return keys


def _safe_ready(predicate):
    def ready(output):
        try:
            return predicate(output)
        except AssertionError:
            return False
    return ready


def _wait_expect(first, count=8, selected=None):
    check = _expect(first, count=count, selected=selected)
    return [("wait_until", pty_tests.terminal_check_ready(check)), ("check", check)]


def _observe(binary, kind, suffix, actions, initial_wait=None):
    opening_wait = (
        [("wait_until", _safe_ready(initial_wait))]
        if initial_wait is not None
        else [("wait_until", pty_tests.terminal_check_ready(_expect(0, selected=0)))]
    )
    return pty_tests.run_resize_case(
        binary, "menu_viewport_" + kind + "_limit" + suffix,
        [("send", OPENINGS[kind]), *opening_wait] + actions,
        initial_rows=ROWS, initial_cols=COLS, return_after_actions=True,
        respond_to_cursor_queries=True,
    )


def _expect_quiet_wheel(button):
    before = ""

    def send(output):
        nonlocal before
        before = output
        return f"\x1b[<{button};1;1M".encode() * 4

    def check(output):
        if output != before:
            raise AssertionError(f"boundary wheel input emitted {output[len(before):][:120]!r}")

    return [("idle", 0.12), ("send", send), ("idle", 0.10), ("check", check)]


def _check_kind(binary: str, kind: str) -> int:
    pty_tests.PTY_CASE_COUNT = 0
    _observe(binary, kind, "_mouse", [
        ("check", _expect(0, selected=0)),
        *_expect_quiet_wheel(64),
        ("send", b"\x1b[<65;1;1M"), *_wait_expect(0, selected=1),
        ("send", pty_tests.DOWN * 118), *_wait_expect(112, selected=119),
        *_expect_quiet_wheel(65),
    ])

    disabled = _observe(
        binary, kind, "_off",
        [("send", pty_tests.DOWN * 119),
         ("wait_until", _safe_ready(lambda out: any("entry119" in line for line in _screen(out))))],
        initial_wait=lambda out: any("entry000" in line for line in _screen(out)),
    )
    if _bar_cells(disabled) or not any("entry119" in line for line in _screen(disabled)):
        raise AssertionError(f"{kind}: disabling scrollbars must preserve keyboard scrolling")

    output = _observe(binary, kind, "", [("check", _expect(0, selected=0)),
                                         ("send", pty_tests.DOWN * 119),
                                         *_wait_expect(112, selected=119)])
    cells = _bar_cells(output)
    if cells[-1][1] != "█" or "\x1b[?1000h" in output:
        raise AssertionError("keyboard scrolling must move the thumb without mouse capture")

    for mode in ("_mouse", "_smart"):
        _observe(binary, kind, mode, [
            ("check", _expect(0, selected=0)),
            ("send", _click_track(True)), *_wait_expect(8, selected=11),
            # Clicking a thumb at a rounded position must not change the scroll offset.
            ("send", _click_thumb), ("idle", 0.06),
            ("check", _expect(8, selected=11)),
            ("send", _click_track(True)), *_wait_expect(16, selected=19),
            ("send", _click_track(False)), *_wait_expect(8, selected=11),
            ("send", _drag_thumb(True)), *_wait_expect(112, selected=115),
            ("send", _drag_thumb(False)), *_wait_expect(0, selected=3),
            ("send", pty_tests.DOWN), *_wait_expect(0, selected=4),
        ])

    # Fitting the entire list removes the scrollbar, including after a resize.
    fit = pty_tests.run_resize_case(
        binary, "menu_viewport_" + kind + "_limit",
        [("send", OPENINGS[kind]),
         ("wait_until", pty_tests.terminal_check_ready(_expect(0, selected=0))),
         ("resize", (160, COLS)), ("send", b"\n"),
         ("wait_until", _safe_ready(lambda out: any(
             "entry119" in line for line in pty_tests.terminal_screen(out, 160, COLS)
         )))],
        initial_rows=ROWS, initial_cols=COLS, return_after_actions=True,
    )
    if any("█" in line or "│" in line for line in pty_tests.terminal_screen(fit, 160, COLS)):
        raise AssertionError(f"{kind}: scrollbar must disappear when all items fit")
    return pty_tests.PTY_CASE_COUNT


def _check_extra(binary: str) -> int:
    pty_tests.PTY_CASE_COUNT = 0
    _observe(
        binary, "custom", "_preview_mouse",
        [("check", _expect(0, count=6, selected=0)),
         ("send", _drag_thumb(True)), *_wait_expect(112, selected=116)],
        initial_wait=pty_tests.terminal_check_ready(_expect(0, count=6, selected=0)),
    )

    # A passive completion menu displays the same track without capturing mouse input.
    pty_tests.run_resize_case(
        binary, "menu_viewport_completion_limit_passive",
        [("send", b"entry"), *_wait_expect(0)],
        initial_rows=ROWS, initial_cols=COLS, return_after_actions=True,
    )

    # Filtering to a single match must remove both the track and its hit area.
    filtered = _observe(binary, "custom", "_mouse", [
        ("send", b"entry119"),
        ("wait_until", _safe_ready(lambda out: not _bar_cells(out)
         and any("entry119" in line for line in _screen(out)))),
    ])
    if _bar_cells(filtered):
        raise AssertionError("filtering to one result left a stale scrollbar")

    def press_thumb(output):
        row = next(row for row, char in _bar_cells(output) if char == "█")
        return pty_tests.mouse_left_press(COLS - 1, row)

    def release_on_item(output):
        return pty_tests.mouse_left_release(4, _bar_cells(output)[0][0])

    _observe(binary, "custom", "_mouse", [
        ("send", press_thumb), ("wait", b"\x1b[?1002h"),
        ("send", pty_tests.DOWN), ("wait", b"\x1b[?1002l"),
        ("send", release_on_item), ("idle", 0.05),
        ("check", _expect(0, selected=1)),
    ])

    # Focus loss, keyboard input, resize and dismissal all end temporary motion capture.
    for ending in (b"\x1b[O", pty_tests.DOWN, b"\x1b"):
        output = _observe(binary, "custom", "_mouse", [
            ("send", press_thumb), ("wait", b"\x1b[?1002h"),
            ("send", ending), ("wait", b"\x1b[?1002l"),
            *(
                [("wait_until", _safe_ready(lambda out: not _bar_cells(out)))]
                if ending == b"\x1b"
                else [("idle", 0.05)]
            ),
        ])
        if output.rfind("\x1b[?1002l") < output.rfind("\x1b[?1002h"):
            raise AssertionError("temporary drag reporting leaked after focus/key/cancel")
        if ending == b"\x1b" and _bar_cells(output):
            raise AssertionError("dismissal left a scrollbar on the prompt")

    resized = _observe(binary, "custom", "_mouse", [
        ("send", press_thumb), ("wait", b"\x1b[?1002h"),
        ("resize", (12, 60)),
        ("wait", b"\x1b[?1002l"),
        ("wait_until", _safe_ready(lambda out: any(
            len(line) == 59 and line[-1] in "█│"
            for line in pty_tests.terminal_screen(out, 12, 60)
        ))),
    ])
    if resized.rfind("\x1b[?1002l") < resized.rfind("\x1b[?1002h"):
        raise AssertionError(f"resizing must end temporary motion capture: {resized!r}")
    narrow = pty_tests.terminal_screen(resized, 12, 60)
    if not any(len(line) == 59 and line[-1] in "█│" for line in narrow):
        raise AssertionError(f"scrollbar must follow the terminal width: {narrow!r}")

    for marker, margin in (("_wide_marker", 2), ("_marker_off", 1)):
        def marker_ready(output, m=margin):
            items = [line for line in _screen(output) if re.match(r"[ →>]+entry\d{3}", line)]
            return len(items) == 8 and all(
                len(line) == COLS - m and line[-1] in "█│" for line in items
            )

        output = _observe(binary, "custom", marker, [], initial_wait=marker_ready)
        lines = _screen(output)
        items = [line for line in lines if re.match(r"[ →>]+entry\d{3}", line)]
        if len(items) != 8 or any(len(line) != COLS - margin or line[-1] not in "█│"
                                  for line in items):
            raise AssertionError(f"wrap marker setting moved bars off item rows: {lines!r}")
    return pty_tests.PTY_CASE_COUNT


def check_scrollbars(binary: str) -> None:
    workers = min(4, max(1, os.cpu_count() or 1))
    with ProcessPoolExecutor(max_workers=workers) as pool:
        futures = [pool.submit(_check_kind, binary, kind) for kind in OPENINGS]
        futures.append(pool.submit(_check_extra, binary))
        pty_tests.PTY_CASE_COUNT = sum(future.result() for future in futures)


if __name__ == "__main__":
    check_scrollbars(sys.argv[1])
    print(f"All {pty_tests.PTY_CASE_COUNT} menu scrollbar tests passed")
