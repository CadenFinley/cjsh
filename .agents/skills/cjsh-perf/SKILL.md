---
name: cjsh-perf
description: Profile and accelerate cjsh runtime, parser, expansion, or startup performance with measured before and after timings. Use for /cjsh-perf or performance optimization tasks.
argument-hint: "[optional subsystem, function, or workload]"
---

# Improve cjsh performance

Target scope: `$ARGUMENTS` (default: slowest measured hot path in `cjsh-core` or `cjsh-isocline`).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Preserve native, POSIX, and Bash semantics in `docs/src/reference/language-compatibility.md`.
3. Never weaken correctness checks, timeouts, or `tests/coverage-timing-limits.csv` ceilings.
4. Use `agent-slot` around heavy builds and CTest runs when available.

## Procedure

1. Read `cjsh-core/README.md` to map the target subsystem.
2. Build the release binary and unit suites:

   ```sh
   cmake --preset release-unit
   cmake --build --preset release-unit --parallel 2
   ```

3. Record baseline measurements before editing code:
   - Run `ctest --preset release-unit --output-on-failure` and save `CJSH_METRIC` rows to a CSV file.
   - For startup work, run `python3 tests/time_startup_binaries.py --external`.
   - For shell workloads, run `python3 tests/time_test_binaries.py`.
   - Inspect `tests/coverage-timing-limits.csv` and recent `function-timings-linux-gnu-x86_64` CI artifacts.
4. Select one measurable bottleneck and write a focused unit benchmark or regression test if none exists.
5. Implement the optimization in `cjsh-core/` or `cjsh-isocline/`.
6. Measure the same workload on the same preset and machine after the change.
7. Check correctness on both presets:

   ```sh
   ctest --preset release-unit --output-on-failure
   cmake --preset debug
   cmake --build --preset debug --target cjsh --parallel 2
   ctest --preset debug -L '^unit$' --output-on-failure
   ```

8. Run `python3 tests/lint.py` and the affected shell or conformance suites.
9. Tighten `tests/coverage-timing-limits.csv` only when CI hardware headroom supports the new limit.
10. Push the branch, open a pull request against `master`, wait for all required checks, and report before and after numbers.
