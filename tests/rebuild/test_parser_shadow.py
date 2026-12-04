#!/usr/bin/env python3

# test_parser_shadow.py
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

"""Batch 2 invocation, startup paths, environment and persistence contracts."""
from pathlib import os
from pathlib import Path
import subprocess
import sys


def counts(record):
    fields = dict(field.split("=", 1) for field in record.split())
    return tuple(int(fields[key]) for key in ("compared", "differences", "skipped"))


def main():
    probe = sys.argv[1]
    fixture = Path(__file__).with_name("test_multiline_command_substitution.sh")
    env = dict(os.environ, LC_ALL="C")

    checked = 0
    for dialect in ([], ["--posix"]):
        for source, expected in (
            ("echo one\necho two", (1, 0, 0)),
            ("echo 'one\ntwo'\necho three\n", (1, 0, 0)),
            ('echo "$(\necho one\n)"\n', (1, 0, 0)),
            ("echo $(\necho one\n)\n", (1, 1, 0)),
            ("echo $(\necho one\n", (0, 0, 1)),
        ):
            result = subprocess.run([probe, *dialect], input=source, text=True, env=env,
                                    capture_output=True, timeout=10, check=True)
            if counts(result.stdout) != expected:
                raise AssertionError((dialect, source, expected, result.stdout))
            checked += 1

    result = subprocess.run(["sh", str(fixture), probe, "--shadow"], env=env, text=True,
                            capture_output=True, timeout=30, check=True)
    records = [counts(line.split("\t", 1)[1]) for line in result.stdout.splitlines()]
    if len(records) != 14 or any(compared + skipped != 1 for compared, _, skipped in records):
        raise AssertionError(result.stdout)
    compared, differences, skipped = map(sum, zip(*records))
    if compared < 10:
        raise AssertionError(f"Compare at least 10 multiline inputs.\n{result.stdout}")
    print(result.stdout, end="")
    print(f"Shadow totals: {compared} compared, {differences} different, {skipped} skipped.")
    print(f"CJSH_TEST_COUNTS passed={checked + compared} failed=0 skipped={skipped}")


if __name__ == "__main__":
    main()
