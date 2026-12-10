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

"""Check line coverage and function timings in the macOS build of cjsh."""

from collections.abc import Iterable
import json
import math
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build" / "coverage"
PROFILES = BUILD / "profiles"
TIMING_LIMITS = Path("tests/coverage-timing-limits.csv")
TIMING_HEADER = "function,workload,ns_per_call"
METRIC_PREFIX = "CJSH_METRIC,"


def coverage_error(covered: int, count: int, floor: int) -> str:
    if not 1 <= floor <= 100:
        return "Set tests/coverage-floor.txt to a whole percentage from 1 to 100."
    if not 0 <= covered <= count or count == 0:
        return "LLVM reported invalid line counts."
    measured = 100 * covered // count
    if measured < floor:
        return f"Runtime coverage fell below the {floor}% floor."
    if measured > floor:
        return f"Raise tests/coverage-floor.txt to {measured}."
    return ""


def parse_timings(rows: Iterable[str]) -> dict[tuple[str, str], float]:
    timings = {}
    for row in rows:
        function, workload, value = row.split(",")
        key = (function, workload)
        ns = float(value)
        if not function or not workload or key in timings or not math.isfinite(ns) or ns <= 0:
            raise ValueError(f"Invalid or duplicate timing row ({row}).")
        timings[key] = ns
    if not timings:
        raise ValueError("Expected at least one function timing.")
    return timings


def parse_limits(contents: str) -> dict[tuple[str, str], float]:
    header, *rows = contents.splitlines()
    if header != TIMING_HEADER:
        raise ValueError(f"Invalid header in {TIMING_LIMITS}.")
    return parse_timings(rows)


def timing_errors(
    measured: dict[tuple[str, str], float],
    limits: dict[tuple[str, str], float],
    base_limits: dict[tuple[str, str], float],
) -> list[str]:
    errors = []
    for key, previous in sorted(base_limits.items()):
        label = " / ".join(key)
        if key not in limits:
            errors.append(f"{label} lost its timing limit.")
        elif limits[key] > previous:
            errors.append(f"{label} limit increased from {previous:g} to {limits[key]:g} ns.")
    for key, limit in sorted(limits.items()):
        label = " / ".join(key)
        if key not in measured:
            errors.append(f"{label} has no measurement.")
        elif measured[key] > limit:
            errors.append(f"{label} took {measured[key]:g} ns (limit {limit:g} ns).")
    for key in sorted(measured.keys() - limits.keys()):
        errors.append(f"{' / '.join(key)} needs a limit in {TIMING_LIMITS}.")
    return errors


def check_timings() -> bool:
    test_log = BUILD / "Testing/Temporary/LastTest.log"
    with test_log.open(encoding="utf-8", errors="replace") as log:
        rows = [
            line.removeprefix(METRIC_PREFIX).rstrip("\n")
            for line in log
            if line.startswith(METRIC_PREFIX)
        ]
    (BUILD / "function-timings.csv").write_text("\n".join([TIMING_HEADER, *sorted(rows)]) + "\n")
    measured = parse_timings(rows)
    limits = parse_limits((ROOT / TIMING_LIMITS).read_text())
    base_limits = {}
    if base := os.getenv("BASE_SHA"):
        if not base.strip("0"):
            base = "origin/master"
        if subprocess.check_output(["git", "ls-tree", base, "--", TIMING_LIMITS], cwd=ROOT):
            contents = subprocess.check_output(
                ["git", "show", f"{base}:{TIMING_LIMITS}"], cwd=ROOT, text=True
            )
            base_limits = parse_limits(contents)

    errors = timing_errors(measured, limits, base_limits)
    result = [f"Function timing workloads measured: {len(measured)}.", *errors]
    print("\n".join(result), flush=True)
    if summary_path := os.getenv("GITHUB_STEP_SUMMARY"):
        with Path(summary_path).open("a", encoding="utf-8") as step_summary:
            print("### Function timing ratchet\n", file=step_summary)
            for line in result:
                print(f"- {line}", file=step_summary)
    return not errors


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
    floor = int((ROOT / "tests/coverage-floor.txt").read_text().strip())
    error = coverage_error(covered, count, floor)
    result = (f"Runtime line coverage: {covered:,}/{count:,} ({lines['percent']:.4f}%). "
              f"{count - covered:,} lines missed. Floor: {floor}%.")
    if error:
        result += f" {error}"
    print(result, flush=True)
    if summary_path := os.getenv("GITHUB_STEP_SUMMARY"):
        with Path(summary_path).open("a", encoding="utf-8") as step_summary:
            print("### Measured runtime coverage\n", file=step_summary)
            print(result, file=step_summary)
    subprocess.run(
        [llvm_bin / "llvm-cov", "show", "-format=html", f"-output-dir={BUILD}/html", *sources],
        check=True,
    )
    return not error


def main() -> int:
    if sys.argv[1:] == ["--self-test"]:
        assert coverage_error(0, 0, 90)
        assert coverage_error(89999, 100000, 90)
        assert not coverage_error(90000, 100000, 90)
        assert not coverage_error(90999, 100000, 90)
        assert coverage_error(91000, 100000, 90) == "Raise tests/coverage-floor.txt to 91."
        assert not coverage_error(91000, 100000, 91)
        assert not coverage_error(1, 1, 100)
        limits = parse_limits(f"{TIMING_HEADER}\nparse,short,100\nscan,short,50\n")
        assert not timing_errors(limits, limits, limits)
        measured = parse_timings(["parse,short,101", "new,short,12"])
        assert timing_errors(measured, limits, {}) == [
            "parse / short took 101 ns (limit 100 ns).",
            "scan / short has no measurement.",
            f"new / short needs a limit in {TIMING_LIMITS}.",
        ]
        relaxed = parse_timings(["parse,short,101"])
        assert timing_errors(relaxed, relaxed, limits) == [
            "parse / short limit increased from 100 to 101 ns.",
            "scan / short lost its timing limit.",
        ]
        for rows in ([], ["parse,short,nan"], ["parse,short,1", "parse,short,2"]):
            try:
                parse_timings(rows)
            except ValueError:
                continue
            raise AssertionError(f"Accepted invalid timing rows ({rows}).")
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
    coverage_passed = report()
    try:
        timings_passed = check_timings()
    except (OSError, ValueError) as error:
        print(f"Cannot check function timings. {error}", file=sys.stderr)
        timings_passed = False
    return tests.returncode or int(not (coverage_passed and timings_passed))


if __name__ == "__main__":
    sys.exit(main())
