# pty_support.py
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

import errno
import os
import re
import sys
import time
from collections.abc import Callable

CURSOR_QUERY = b"\x1b[6n"
CURSOR_RESPONSE = b"\x1b[1;1R"
ANSI_CSI_RE = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")
ANSI_OSC_RE = re.compile(rb"\x1b\].*?(?:\x07|\x1b\\)", re.S)


def cjsh_binary_argument() -> str | None:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <cjsh>", file=sys.stderr)
        return None
    return os.path.abspath(sys.argv[1])


def normalize_terminal_output(output: bytes) -> bytes:
    normalized = output.replace(b"\r", b"")
    normalized = ANSI_OSC_RE.sub(b"", normalized)
    return ANSI_CSI_RE.sub(b"", normalized)


def read_pty_chunk(fd: int, size: int = 4096) -> bytes | None:
    try:
        return os.read(fd, size)
    except BlockingIOError:
        return b""
    except OSError as exc:
        if exc.errno == errno.EIO:
            return None
        raise


def append_terminal_output(
    fd: int, output: bytearray, chunk: bytes, query_tail: bytes,
    cursor_response: bytes | None,
) -> bytes:
    output.extend(chunk)
    pending = query_tail + chunk
    if cursor_response is not None:
        for _ in range(pending.count(CURSOR_QUERY)):
            os.write(fd, cursor_response)
    return pending[-(len(CURSOR_QUERY) - 1) :]


def pump_pty_output(
    fd: int, output: bytearray, duration_s: float, query_tail: bytes,
    cursor_response: bytes | None = CURSOR_RESPONSE,
) -> bytes:
    deadline = time.monotonic() + duration_s
    while fd >= 0 and time.monotonic() < deadline:
        chunk = read_pty_chunk(fd)
        if chunk is None:
            break
        if not chunk:
            time.sleep(0.01)
            continue
        query_tail = append_terminal_output(fd, output, chunk, query_tail, cursor_response)
    return query_tail


def write_pty(fd: int, data: bytes, pump: Callable[[], None]) -> None:
    deadline = time.monotonic() + 4.0
    offset = 0
    while offset < len(data):
        try:
            written = os.write(fd, data[offset:])
        except BlockingIOError:
            if time.monotonic() >= deadline:
                raise AssertionError("timed out writing to the cjsh PTY")
            pump()
            continue
        if written == 0:
            raise AssertionError("cjsh PTY accepted a zero-length write")
        offset += written
