#!/usr/bin/env python3
# time_test_binaries.py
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


import argparse
import csv
import math
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import os
import shlex
import shutil
import statistics
import subprocess
import sys
import time
from typing import List, Tuple, Optional

RUNS = 50

SHELL_COMMANDS = {
    "posix": {
        "arithmetic": "-c 'total=0; i=1; while [ $i -le 1000 ]; do total=$((total+i)); i=$((i+1)); done; echo $total'",
        "parameter_expansion": """-c 'i=1; while [ $i -le 500 ]; do file=/tmp/src/name$i.txt; base=${file##*/}; echo "${base%.txt}"; i=$((i+1)); done'""",
        "command_substitution": """-c 'i=1; while [ $i -le 50 ]; do value=$(echo "$i"); echo "$value"; i=$((i+1)); done'""",
        "loop": "-c 'i=1; while [ $i -le 5000 ]; do echo $i; i=$((i+1)); done'",
        "loop_even": "-c 'i=1; while [ $i -le 5000 ]; do if [ $((i % 2)) -eq 0 ]; then echo $i; fi; i=$((i+1)); done'",
        "prime_sieve": '-c \'MAX=1000; primes=""; i=2; while [ $i -le $MAX ]; do is_prime=1; for p in $primes; do if [ $((p*p)) -gt $i ]; then break; fi; if [ $((i % p)) -eq 0 ]; then is_prime=0; break; fi; done; if [ $is_prime -eq 1 ]; then echo $i; primes="$primes $i"; fi; i=$((i+1)); done\'',
        "branching": "-c 'count=0; i=1; while [ $i -le 2000 ]; do if [ $((i % 15)) -eq 0 ]; then count=$((count+1)); elif [ $((i % 3)) -eq 0 ]; then :; elif [ $((i % 5)) -eq 0 ]; then :; fi; i=$((i+1)); done; echo $count'",
        "function_calls": '-c \'sum(){ out=0; for n in "$@"; do out=$((out+n)); done; echo "$out"; }; i=1; while [ $i -le 400 ]; do sum 1 2 3 4 5 >/dev/null; i=$((i+1)); done\'',
        "subshell_traversal": '-c \'for dir in /bin /usr/bin /usr/sbin; do if [ -d "$dir" ]; then (cd "$dir" && ls >/dev/null); fi; done\'',
    },
    "fish": {
        "arithmetic": '-c \'set total 0; for i in (seq 1000); set total (math "$total + $i"); end; echo $total\'',
        "parameter_expansion": "-c 'for i in (seq 500); path basename -E /tmp/src/name$i.txt; end'",
        "command_substitution": "-c 'for i in (seq 50); set value (echo $i); echo $value; end'",
        "loop": "-c 'for i in (seq 5000); echo $i; end'",
        "loop_even": "-c 'for i in (seq 5000); if test (math \"$i % 2\") -eq 0; echo $i; end; end'",
        "prime_sieve": '-c \'set MAX 1000; set primes; set i 2; while test $i -le $MAX; set is_prime 1; for p in $primes; if test (math "$p * $p") -gt $i; break; end; if test (math "$i % $p") -eq 0; set is_prime 0; break; end; end; if test $is_prime -eq 1; echo $i; set primes $primes $i; end; set i (math "$i + 1"); end\'',
        "branching": '-c \'set count 0; for i in (seq 1 2000); if test (math "$i % 15") -eq 0; set count (math "$count + 1"); else if test (math "$i % 3") -eq 0; math "$i + 0" >/dev/null; else if test (math "$i % 5") -eq 0; math "$i + 0" >/dev/null; end; end; echo $count\'',
        "function_calls": "-c 'function sum; set out 0; for n in $argv; set out (math \"$out + $n\"); end; echo $out; end; for i in (seq 1 400); sum 1 2 3 4 5 >/dev/null; end'",
        "subshell_traversal": "-c 'for dir in /bin /usr/bin /usr/sbin; if test -d $dir; pushd $dir >/dev/null; ls >/dev/null; popd >/dev/null; end; end'",
    },
    "nu": {
        "arithmetic": "-c 'mut total = 0; for i in 1..1000 { $total += $i }; print $total'",
        "parameter_expansion": """-c 'for i in 1..500 { print ($"/tmp/src/name($i).txt" | path parse | get stem) }'""",
        "command_substitution": "-c 'for i in 1..50 { let value = (echo $i); print $value }'",
        "loop": "-c 'for i in 1..5000 { print $i }'",
        "loop_even": "-c 'for i in 1..5000 { if ($i mod 2 == 0) { print $i } }'",
        "prime_sieve": "-c 'let MAX = 1000; mut primes = []; mut i = 2; while $i <= $MAX { mut is_prime = true; for p in $primes { if ($p * $p) > $i { break }; if ($i mod $p) == 0 { $is_prime = false; break } }; if $is_prime { print $i; $primes = ($primes | append $i) }; $i = $i + 1 }'",
        "branching": "-c 'mut count = 0; for i in 1..2000 { if (($i mod 15) == 0) { $count += 1 } else if (($i mod 3) == 0) { } else if (($i mod 5) == 0) { } }; echo $count'",
        "function_calls": "-c 'def sum [values: list<int>] { mut out = 0; for v in $values { $out += $v }; $out }; for _ in 1..400 { sum [1 2 3 4 5] | ignore }'",
        "subshell_traversal": "-c 'for dir in [/bin /usr/bin /usr/sbin] { if ($dir | path exists) { cd $dir; ls | ignore } }'",
    },
    "elvish": {
        "parameter_expansion": "-c 'use path; use str; for i [(range 1 501)] { echo (str:trim-suffix (path:base /tmp/src/name$i.txt) .txt) }'",
        "prime_sieve": "-c 'var primes = []; for i [(range 2 1001)] { var prime = 1; for p $primes { if (> (* $p $p) $i) { break }; if (== (% $i $p) 0) { set prime = 0; break } }; if (== $prime 1) { echo $i; set primes = [$@primes $i] } }'",
        "subshell_traversal": "-c 'var old = $pwd; for dir [/bin /usr/bin /usr/sbin] { cd $dir; ls >/dev/null; cd $old }'",
        "arithmetic": "-c 'var sum = 0; for i [(range 1 1001)] { set sum = (+ $sum $i) }; echo $sum'",
        "command_substitution": "-c 'for i [(range 1 51)] { var value = (echo $i); echo $value }'",
        "loop": "-c 'for i [(range 1 5001)] { echo $i }'",
        "loop_even": "-c 'for i [(range 1 5001)] { if (== (% $i 2) 0) { echo $i } }'",
        "branching": "-c 'var count = 0; for i [(range 1 2001)] { if (== (% $i 15) 0) { set count = (+ $count 1) } elif (== (% $i 3) 0) { } elif (== (% $i 5) 0) { } }; echo $count'",
        "function_calls": "-c 'fn sum {|a b c d e| var total = 0; for n [$a $b $c $d $e] { set total = (+ $total $n) }; echo $total }; for i [(range 1 401)] { sum 1 2 3 4 5 >/dev/null }'",
    },
    "ion": {
        "parameter_expansion": """-c 'for i in 1..501; let file = /tmp/src/name${i}.txt; echo $replace($basename($file) .txt ""); end'""",
        "prime_sieve": "-c 'let primes = []; for i in 2..1001; let is_prime = 1; for p in @primes; if test $((p*p)) -gt $i; break; end; if test $((i % p)) -eq 0; let is_prime = 0; break; end; end; if test $is_prime -eq 1; echo $i; let primes ++= [$i]; end; end; test @primes[-1] -eq 997'",
        "subshell_traversal": "-c 'for dir in /bin /usr/bin /usr/sbin; pushd $dir >/dev/null; ls >/dev/null; popd >/dev/null; end'",
        "arithmetic": "-c 'let total = 0; for i in 1..1001; let total += $i; end; echo $total'",
        "command_substitution": "-c 'for i in 1..51; let value = $(echo $i); echo $value; end'",
        "loop": "-c 'for i in 1..5001; echo $i; end'",
        "loop_even": "-c 'for i in 1..5001; if test $((i % 2)) -eq 0; echo $i; end; end'",
        "branching": "-c 'let count = 0; for i in 1..2001; if test $((i % 15)) -eq 0; let count += 1; else if test $((i % 3)) -eq 0; true; else if test $((i % 5)) -eq 0; true; end; end; echo $count'",
        "function_calls": "-c 'fn sum a b c d e; let total = 0; for n in $a $b $c $d $e; let total += $n; end; echo $total; end; for i in 1..401; sum 1 2 3 4 5 >/dev/null; end'",
    },
}

COMMON_COMMANDS = {
    "exit": "-c 'exit 0'",
    "pipeline": "-c 'printf cjsh | tr cjsh CJSH | cat'",
    "external_commands": "-c '" + "; ".join(["basename /tmp/cjsh"] * 10) + "'",
}

COMMAND_PLAN = [
    {"key": "exit", "description": "Start a noninteractive shell and exit"},
    {"key": "arithmetic", "description": "Sum the integers from 1 to 1000"},
    {"key": "parameter_expansion", "description": "Remove a directory and suffix from 500 paths"},
    {"key": "command_substitution", "description": "Capture command output 50 times"},
    {"key": "pipeline", "description": "Run a three-stage pipeline"},
    {"key": "external_commands", "description": "Launch basename 10 times"},
    {"key": "loop", "description": "High-iteration loop with stdout output"},
    {"key": "loop_even", "description": "Loop with conditional filtering"},
    {
        "key": "prime_sieve",
        "description": "Generate primes up to 1000 using incremental divisibility checks",
    },
    {
        "key": "vampire_numbers",
        "description": "Find vampire numbers up to 125460",
    },
    {"key": "branching", "description": "Nested conditionals with arithmetic checks"},
    {"key": "function_calls", "description": "Define and repeatedly invoke a function"},
    {
        "key": "subshell_traversal",
        "description": "Traverse directories using subshells or directory stack",
    },
]
BASELINE_SHELLS = ["cjsh", "bash", "zsh", "ksh", "fish", "nu", "osh", "yash", "dash", "elvish", "ion", "shed"]
CJSH_BINARY = "./build/release/cjsh"
CJSH_DIALECTS = ["cjsh", "posix", "bash"]

NATIVE = "./cjsh --dialect cjsh"


@dataclass
class RunMetrics:
    elapsed_ms: float
    user_cpu_ms: float
    system_cpu_ms: float
    peak_rss_mib: float

    @property
    def cpu_percent(self) -> float:
        if self.elapsed_ms <= 0:
            return 0.0
        return (self.user_cpu_ms + self.system_cpu_ms) / self.elapsed_ms * 100


@dataclass
class ShellResult:
    shell: str
    runs: List[RunMetrics]

    @property
    def median_ms(self) -> float:
        return statistics.median(run.elapsed_ms for run in self.runs)


EXPECTED_OUTPUTS = {
    "exit": {"stdout": ""},
    "arithmetic": {"stdout": "500500\n"},
    "parameter_expansion": {"stdout": "".join(f"name{i}\n" for i in range(1, 501))},
    "command_substitution": {"stdout": "".join(f"{i}\n" for i in range(1, 51))},
    "pipeline": {"stdout": "CJSH"},
    "external_commands": {"stdout": "cjsh\n" * 10},
    "loop": {"stdout": "".join(f"{i}\n" for i in range(1, 5001))},
    "loop_even": {"stdout": "".join(f"{i}\n" for i in range(2, 5001, 2))},
    "prime_sieve": {"line_count": 168, "tolerance": 0, "contains": "997"},
    "vampire_numbers": {
        "line_count": 24,
        "contains": "125460 = 204 * 615 = 246 * 510",
    },
    "branching": {"stdout": "133\n"},
    "function_calls": {"stdout": ""},
    "subshell_traversal": {"stdout": ""},
}


def validate_command_output(
    shell_cmd: str, command: str, command_key: str
) -> Tuple[bool, str]:
    """
    Validate that a command produces expected output.
    Returns (is_valid, error_message)
    """
    expected = EXPECTED_OUTPUTS[command_key]

    try:
        result = subprocess.run(
            [shell_cmd, *shlex.split(command)],
            capture_output=True,
            text=True,
            timeout=30,
            check=False,
        )
    except subprocess.TimeoutExpired:
        return (False, "Command timed out (>30s)")
    except Exception as e:
        return (False, f"Command execution failed: {str(e)}")

    expected_returncode = expected.get("returncode", 0)
    if result.returncode != expected_returncode:
        return (
            False,
            f"Expected return code {expected_returncode}, got {result.returncode}: "
            f"{result.stderr.strip()[:200]}",
        )

    if "stdout" in expected and result.stdout != expected["stdout"]:
        return (
            False,
            f"Expected stdout {expected['stdout'][:100]!r}, got: {result.stdout[:100]!r}",
        )

    if "contains" in expected and expected["contains"] not in result.stdout:
        return (
            False,
            f"Expected output to contain '{expected['contains']}', got: {result.stdout[:100]}",
        )

    if "line_count" in expected:
        actual_lines = len(
            [line for line in result.stdout.splitlines() if line.strip()]
        )
        expected_lines = expected["line_count"]
        tolerance = expected.get("tolerance", 0)

        if abs(actual_lines - expected_lines) > tolerance:
            return (
                False,
                f"Expected {expected_lines} lines of output (±{tolerance}), got {actual_lines}",
            )

    return (True, "")


def peak_rss_to_mib(peak_rss: int) -> float:
    # macOS reports bytes; Linux and the other BSDs report KiB.
    return peak_rss / (1024 * 1024 if sys.platform == "darwin" else 1024)


def run_command_with_timing(shell_cmd: str, command: str) -> RunMetrics:
    """Measure one shell invocation using its own wait4 resource counters."""
    args = [shell_cmd, *shlex.split(command)]
    start_time = time.perf_counter()
    # Launch the target directly so an extra /bin/sh is not measured. Output
    # was checked during validation; discard it here to avoid full pipe buffers
    # blocking the child while wait4 waits for it to finish.
    with subprocess.Popen(
        args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    ) as process:
        _, status, usage = os.wait4(process.pid, 0)
        elapsed_ms = (time.perf_counter() - start_time) * 1000
        # wait4 already reaped the child; prevent Popen from waiting again.
        process.returncode = os.waitstatus_to_exitcode(status)
        if process.returncode != 0:
            raise subprocess.CalledProcessError(process.returncode, args)

    return RunMetrics(
        elapsed_ms=elapsed_ms,
        user_cpu_ms=usage.ru_utime * 1000,
        system_cpu_ms=usage.ru_stime * 1000,
        peak_rss_mib=peak_rss_to_mib(usage.ru_maxrss),
    )


def get_shell_command(shell: str, command_key: str) -> Optional[str]:
    if shell.startswith("./cjsh --dialect "):
        dialect_args = shell.removeprefix("./cjsh ")
        # POSIX mode rejects the [[ conditionals that the vampire script uses.
        if command_key == "vampire_numbers" and dialect_args == "--dialect posix":
            return None
        command = get_shell_command("./cjsh", command_key)
        return command and f"{dialect_args} {command}"
    if command_key == "vampire_numbers":
        if shell in {"cjsh", "bash", "zsh", "osh"} or shell.startswith("./cjsh"):
            return "tests/shell/resources/vampire_numbers.sh"
        return None
    if command_key in COMMON_COMMANDS:
        return COMMON_COMMANDS[command_key]
    if shell == "zsh" and command_key == "prime_sieve":
        # The POSIX loop splits the list of primes at spaces.
        return "-o SH_WORD_SPLIT " + SHELL_COMMANDS["posix"][command_key]
    return SHELL_COMMANDS.get(shell, SHELL_COMMANDS["posix"]).get(command_key)


def test_command(key, shells, runs, warmup, jobs) -> List[ShellResult]:
    print(f"Validating {key}")
    commands = {}
    for name, path in shells:
        command = get_shell_command(name, key)
        if command is None:
            print(f"  Skipping {name} (no native workload)")
            continue
        valid, error = validate_command_output(path, command, key)
        if not valid:
            print(f"  Validation failed for {name} ({error})")
            continue
        print(f"  {name} ({path}) {command}")
        commands[name] = (path, command)

    results = {name: ShellResult(name, []) for name in commands}
    print(f"Measuring {key} with {len(results)} shells", flush=True)
    with ThreadPoolExecutor(max_workers=jobs) as executor:
        for index in range(warmup + runs):
            if not results:
                break
            # Rotate the first shell so a change in machine load affects all shells.
            names = list(results)
            start = index % len(names)
            futures = {
                name: executor.submit(run_command_with_timing, *commands[name])
                for name in names[start:] + names[:start]
            }
            for name, future in futures.items():
                try:
                    sample = future.result()
                except (OSError, subprocess.CalledProcessError) as exc:
                    print(f"  Measurement failed for {name} ({exc})")
                    del results[name]
                    continue
                if index >= warmup:
                    results[name].runs.append(sample)

    return sorted(results.values(), key=lambda result: result.median_ms)


def print_summary(results, descriptions):
    print("\nWall and CPU times use milliseconds. RSS uses MiB.")
    print("Ratio divides each median by the native cjsh median. Lower values mean less time.")
    print("CPU includes children that the shell waits for. 100% represents one core.")
    print("RSS measures peak resident memory per run. The OS does not sum the process tree.")
    for key, group in results.items():
        print(f"\n{key} — {descriptions[key]}")
        if not group:
            print("No successful measurements for this command.")
            continue
        baseline = next((r.median_ms for r in group if r.shell == NATIVE), None)
        print(f"{'Shell':<23} {'Median':>9} {'Ratio':>7} {'P95':>9} {'Mean':>9} {'StdDev':>9}"
              f" {'Min':>9} {'Max':>9} {'User':>9} {'System':>9} {'CPU %':>7} {'Avg RSS':>8} {'Max RSS':>8}")
        for result in group:
            times = sorted(run.elapsed_ms for run in result.runs)
            p95 = times[math.ceil(0.95 * len(times)) - 1]
            ratio = f"{result.median_ms / baseline:.2f}x" if baseline else "n/a"
            user = statistics.mean(run.user_cpu_ms for run in result.runs)
            system = statistics.mean(run.system_cpu_ms for run in result.runs)
            cpu = statistics.mean(run.cpu_percent for run in result.runs)
            rss = [run.peak_rss_mib for run in result.runs]
            print(f"{result.shell:<23} {result.median_ms:9.3f} {ratio:>7} {p95:9.3f}"
                  f" {statistics.mean(times):9.3f} {statistics.pstdev(times):9.3f}"
                  f" {min(times):9.3f} {max(times):9.3f} {user:9.3f} {system:9.3f}"
                  f" {cpu:7.2f} {statistics.mean(rss):8.3f} {max(rss):8.3f}")


def write_csv(path, results):
    with open(path, "w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["workload", "shell", "run", "elapsed_ms", "user_cpu_ms",
                         "system_cpu_ms", "cpu_percent", "peak_rss_mib"])
        for key, group in results.items():
            for result in group:
                for number, run in enumerate(result.runs, 1):
                    writer.writerow([key, result.shell, number, run.elapsed_ms, run.user_cpu_ms,
                                     run.system_cpu_ms, run.cpu_percent, run.peak_rss_mib])


def main(argv: Optional[List[str]] = None) -> None:
    descriptions = {spec["key"]: spec["description"] for spec in COMMAND_PLAN}
    parser = argparse.ArgumentParser(description="Compare shell timing, CPU usage, and peak memory.")
    parser.add_argument("-j", "--jobs", type=int, default=1,
                        help="Measure up to this many shells concurrently (default: %(default)s)")
    parser.add_argument("--runs", type=int, default=RUNS,
                        help="Measure each shell this many times per workload (default: %(default)s)")
    parser.add_argument("--warmup", type=int, default=1,
                        help="Discard this many runs after validation (default: %(default)s)")
    parser.add_argument("--shell", action="append", choices=BASELINE_SHELLS,
                        help="Compare a shell with all three cjsh dialects. Repeat to select more shells.")
    parser.add_argument("--workload", action="append", choices=descriptions,
                        help="Select a workload. Repeat to select more workloads.")
    parser.add_argument("--csv", type=os.path.abspath, metavar="FILE",
                        help="Write individual measurements to a CSV file")
    args = parser.parse_args(argv)
    if args.jobs <= 0 or args.runs <= 0:
        parser.error("--jobs and --runs must exceed zero")
    if args.warmup < 0:
        parser.error("--warmup must be zero or more")
    if not hasattr(os, "wait4"):
        parser.error("Resource measurement requires os.wait4 (macOS, Linux, or BSD).")

    os.chdir(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    if not os.access(CJSH_BINARY, os.X_OK) or not os.path.isfile(CJSH_BINARY):
        parser.error(f"Build {CJSH_BINARY} before you run the benchmark.")
    shells = [(f"./cjsh --dialect {dialect}", CJSH_BINARY) for dialect in CJSH_DIALECTS]
    for name in dict.fromkeys(args.shell or BASELINE_SHELLS):
        path = shutil.which(name)
        if path:
            shells.append((name, path))
        elif args.shell:
            parser.error(f"Cannot find {name} on PATH.")
        else:
            print(f"Skipping {name} (missing from PATH)")

    print(subprocess.check_output([CJSH_BINARY, "--version"], text=True).strip())
    print(f"Runs per workload: {args.runs}. Warmup runs: {args.warmup}. Concurrent shells: {args.jobs}.")
    if args.jobs > 1:
        print("Concurrent workloads share resources and can affect timing comparisons.")
    results = {
        key: test_command(key, shells, args.runs, args.warmup, args.jobs)
        for key in dict.fromkeys(args.workload or descriptions)
    }
    print_summary(results, descriptions)
    if args.csv:
        write_csv(args.csv, results)
    if not all(any(r.shell == NATIVE for r in group) for group in results.values()):
        sys.exit("Native cjsh did not complete every workload.")


if __name__ == "__main__":
    main()
