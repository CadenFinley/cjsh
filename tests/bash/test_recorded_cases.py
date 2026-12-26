#!/usr/bin/env python3

# test_recorded_cases.py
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

"""Compare cjsh with recorded output.

Each case file holds blocks of this form:

    === name
    script lines
    --- status
    expected standard output

HOME and BIN in the output stand for the temporary home and tool directories.
A script can start the shell under test again with "$SELF".
The expected output of bash_cases.txt comes from Bash 5.3. To record it again, run:
    test_recorded_cases.py --record BASH bash_cases.txt
"""

from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

TOOLS = ("awk", "cat", "chmod", "cut", "diff", "echo", "env", "false", "grep", "head", "ln", "ls",
         "mkdir", "mkfifo", "od", "printenv", "rm", "rmdir", "sed", "seq", "sh", "sleep", "sort",
         "tail", "tee", "touch", "tr", "true", "wc")


def read_cases(path: Path) -> list[tuple[str, str, int, str]]:
    cases = []
    for block in path.read_text().split("=== ")[1:]:
        name, _, rest = block.partition("\n")
        script, _, expected = rest.partition("\n--- ")
        status, _, output = expected.partition("\n")
        cases.append((name, script, int(status or 0), output))
    return cases


def run(argv: list[str], script: str, launcher: Path) -> tuple[int, str, str]:
    with tempfile.TemporaryDirectory(prefix="cjsh-recorded-") as tmp:
        root = Path(tmp).resolve()
        home, tools = root / "home", root / "bin"
        home.mkdir()
        tools.mkdir()
        # The system directories of these tools differ between platforms.
        for tool in TOOLS:
            if target := shutil.which(tool, path="/usr/bin:/bin"):
                (tools / tool).symlink_to(target)
        (tools / "shell").symlink_to(launcher)
        env = {"HOME": str(home), "PATH": str(tools), "LC_ALL": "C", "TERM": "dumb",
               "SELF": str(tools / "shell")}
        result = subprocess.run([*argv, "-c", script], cwd=home, env=env, timeout=60, check=False,
                                stdin=subprocess.DEVNULL, capture_output=True)
        text = result.stdout.decode("utf-8", "backslashreplace")
        text = text.replace(str(home), "HOME").replace(str(tools), "BIN")
        return result.returncode, text, result.stderr.decode(errors="replace")


def main() -> int:
    record = sys.argv[1] == "--record"
    path = Path(sys.argv[3 if record else 2])
    if record:
        argv = [sys.argv[2], "--noprofile", "--norc"]
    else:
        argv = [os.path.abspath(sys.argv[1]), *sys.argv[3:]]
    cases = read_cases(path)
    with tempfile.TemporaryDirectory(prefix="cjsh-recorded-") as tmp:
        # Linux does not start a script that a process has open for writing. A process that a
        # thread starts holds each open file of this process until it calls exec. Thus this
        # script must exist before the threads start.
        launcher = Path(tmp).resolve() / "shell"
        launcher.write_text(f"#!/bin/sh\nexec {shlex.join(argv)} \"$@\"\n")
        launcher.chmod(0o755)
        if record:
            blocks = []
            for name, script, _, _ in cases:
                status, output, _ = run(argv, script, launcher)
                blocks.append(f"=== {name}\n{script}\n--- {status}\n{output}")
            path.write_text("".join(blocks))
            return 0
        with ThreadPoolExecutor(os.cpu_count()) as pool:
            results = list(pool.map(lambda case: run(argv, case[1], launcher), cases))
    failed = 0
    for (name, script, status, output), actual in zip(cases, results):
        if actual[:2] != (status, output):
            failed += 1
            print(f"FAIL: {name}\n{script}\nexpected {(status, output)}\nactual   {actual}")
    print(f"CJSH_TEST_COUNTS passed={len(cases) - failed} failed={failed} skipped=0")
    return int(failed > 0)


if __name__ == "__main__":
    raise SystemExit(main())
