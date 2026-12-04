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

"""Compare the legacy parser with the syntax tree parser on the acceptance inputs."""
import os
from pathlib import Path
import subprocess
import sys


def fields(record):
    return dict(field.split("=", 1) for field in record.split(" candidate_error=")[0].split())


def main():
    probe = sys.argv[1]
    here = Path(__file__).parent
    fixture = here / "test_multiline_command_substitution.sh"
    suites = sorted(str(path) for path in (here.parent / "shell").glob("test_*.sh"))
    env = dict(os.environ, LC_ALL="C")
    records = []

    def run(args, source=None):
        result = subprocess.run([probe, *args], input=source, text=True, env=env,
                                capture_output=True, timeout=120, check=True)
        return result.stdout

    for dialect in ([], ["--posix"]):
        # (candidate verdict, candidate lines, differences)
        for source, expected in (
            ("echo one\necho two", ("accept", "2", "0")),
            ("echo 'one\ntwo'\necho three\n", ("accept", "2", "0")),
            ('echo "$(\necho one\n)"\n', ("accept", "1", "0")),
            ("echo $(\necho one\n)\n", ("accept", "1", "1")),
            ("echo $(\necho one\n", ("reject", "0", "1")),
        ):
            record = fields(run(dialect, source))
            actual = (record["candidate"], record["candidate_lines"], record["differences"])
            if actual != expected:
                raise AssertionError((dialect, source, expected, record))
            records.append(record)

        # Each shell suite is a valid sh script, so the candidate must accept it.
        for line in run(dialect + suites).splitlines():
            name, record = line.split("\t", 1)
            record = fields(record)
            if record["candidate"] != "accept":
                raise AssertionError(f"candidate rejects {name}: {line}")
            records.append(record)

    # Each multiline substitution input is one complete command.
    result = subprocess.run(["sh", str(fixture), probe, "--shadow"], env=env, text=True,
                            capture_output=True, timeout=30, check=True)
    fixture_records = [fields(line.split("\t", 1)[1]) for line in result.stdout.splitlines()]
    if len(fixture_records) != 14 or any(
            (r["candidate"], r["candidate_lines"]) != ("accept", "1") for r in fixture_records):
        raise AssertionError(result.stdout)
    records += fixture_records
    print(result.stdout, end="")

    compared = sum(int(r["compared"]) for r in records)
    differences = sum(int(r["differences"]) for r in records)
    verdicts = sum(r["legacy"] != r["candidate"] for r in records)
    if compared != 10 + 2 * len(suites) + 14:
        raise AssertionError(f"Compared {compared} inputs.")
    print(f"Shadow totals: {compared} compared, {differences} different, "
          f"{verdicts} with different verdicts.")
    print(f"CJSH_TEST_COUNTS passed={compared} failed=0 skipped=0")


if __name__ == "__main__":
    main()
