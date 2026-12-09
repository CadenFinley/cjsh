#!/usr/bin/env python3

# coverage.py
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

"""Measure executable lines in the macOS build of cjsh."""

import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build" / "coverage"
PROFILES = BUILD / "profiles"


def complete(covered: int, count: int) -> bool:
    return count > 0 and covered == count


def report() -> bool:
    cache = (BUILD / "CMakeCache.txt").read_text().splitlines()
    compiler = next(line.split("=", 1)[1] for line in cache if line.startswith("CMAKE_C_COMPILER:"))
    llvm_bin = Path(compiler).parent
    merged = BUILD / "coverage.profdata"
    subprocess.run(
        [llvm_bin / "llvm-profdata", "merge", "-sparse", PROFILES, "-o", merged], check=True
    )
    # Tests can instantiate inline functions from production headers.
    test_binaries = sorted(p for p in (BUILD / "tests").iterdir() if p.is_file() and os.access(p, os.X_OK))
    # The archives include production functions that the linker omits from the shell.
    sources = [
        f"-instr-profile={merged}",
        BUILD / "cjsh",
        f"-object={BUILD}/modules/cjsh-core/libcjsh_core.a",
        f"-object={BUILD}/modules/cjsh-isocline/libcjsh_isocline.a",
        *(f"-object={binary}" for binary in test_binaries),
        ROOT / "cjsh-core",
        ROOT / "cjsh-isocline",
    ]
    summary = BUILD / "coverage.json"
    with summary.open("wb") as output:
        subprocess.run(
            [llvm_bin / "llvm-cov", "export", "-summary-only", *sources], stdout=output, check=True
        )
    lines = json.loads(summary.read_bytes())["data"][0]["totals"]["lines"]
    covered, count = lines["covered"], lines["count"]
    result = (f"Runtime line coverage: {covered:,}/{count:,} ({lines['percent']:.4f}%). "
              f"{count - covered:,} lines missed. Target: 100%.")
    print(result, flush=True)
    if summary_path := os.getenv("GITHUB_STEP_SUMMARY"):
        with Path(summary_path).open("a", encoding="utf-8") as step_summary:
            print(result, file=step_summary)
    subprocess.run(
        [llvm_bin / "llvm-cov", "show", "-format=html", f"-output-dir={BUILD}/html", *sources],
        check=True,
    )
    return complete(covered, count)


def main() -> int:
    if sys.argv[1:] == ["--self-test"]:
        assert complete(1, 1)
        assert not complete(0, 0)
        assert not complete(99999, 100000)
        return 0
    if not (BUILD / "cjsh").is_file():
        sys.exit("Build the coverage preset before running this script.")
    PROFILES.mkdir(exist_ok=True)
    for profile in PROFILES.glob("*.profraw"):
        profile.unlink()
    # The terminal tests check ANSI colors inside their own pseudoterminals.
    env = os.environ.copy()
    env.pop("NO_COLOR", None)
    tests = subprocess.run(["ctest", "--preset", "coverage", "--parallel", "4"], cwd=ROOT, env=env)
    if not any(PROFILES.glob("*.profraw")):
        sys.exit("CTest produced no profiles.")
    passed = report()
    return tests.returncode or int(not passed)


if __name__ == "__main__":
    sys.exit(main())
