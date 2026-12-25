<!--
  ROUTINES.md

  This file is part of cjsh, CJ's Shell

  MIT License

  Copyright (c) 2026 Caden Finley

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
-->

# Maintenance routines

This document defines repeatable maintenance routines for human contributors, scheduled GitHub Actions, Software Factory, and coding agents.

Execute each routine on a fresh branch from `origin/master` in an isolated worktree.
Send each fix through a pull request and wait for all required checks.
Keep each pull request limited to one routine so reviewers and CI can check the fix directly.

## Automated schedule

The [Scheduled Maintenance workflow](../workflows/maintenance.yml) runs every Sunday at 05:17 UTC and supports manual runs from GitHub Actions (`workflow_dispatch`).
It executes four read-only diagnostic jobs:

- `extended-fuzzing`: runs all four libFuzzer targets for 10 minutes each and saves crash or timeout inputs as artifacts.
- `flake-hunter`: repeats concurrency, PTY, signal, and job-control suites five times in parallel.
- `dead-code-and-docs`: runs `tests/tooling/maintenance_audit.py --dead-code --docs`, scans compiler unused and unreachable warnings, and builds the MkDocs site with `--strict`.
- `ci-profile`: runs CTest and publishes the 15 slowest suites to the job summary.

## Routine 1: Accelerate CI

**Goal:** Reduce wall time of the slowest required CI job without weakening coverage or checks.

1. Inspect recent CI job durations with `gh run list --workflow ci.yml --limit 10` and `gh run view <RUN_ID>`.
2. Profile local CTest timings with `python3 tests/tooling/maintenance_audit.py --ci-profile --build-dir build/release`.
3. Pick the top critical-path bottleneck (slowest single CTest suite, serial step, redundant job, or cache miss).
4. Record the before and after duration on the same machine or workflow.
5. Check that all affected suites and `python3 tests/build_system/test_build_system.py .` pass.

## Routine 2: Fix flaky tests

**Goal:** Eliminate nondeterministic failures caused by fixed sleeps, shared temporary paths, or host load.

1. List failed runs from the past 7 days with `gh run list --workflow ci.yml --status failure --limit 20` and inspect `maintenance.yml` `flake-hunter` results.
2. Reproduce the flake locally with `ctest --preset release -R '<SUITE_REGEX>' --repeat until-fail:10 --output-on-failure`.
3. Replace fixed sleeps with observable state waits, isolate temporary paths under `TMPDIR`, and scope process assertions to the test tree.
4. Check that the fixed suite passes `--repeat until-fail:20` under concurrent load.

## Routine 3: Remove dead code

**Goal:** Remove unreachable code, orphan headers, unused helpers, and obsolete test fixtures.

1. Run `python3 tests/tooling/maintenance_audit.py --dead-code --fail-on-findings`.
2. Build with `-Wunused-function -Wunused-const-variable -Wunreachable-code` or inspect zero-hit files in the latest `macos-line-coverage` HTML report.
3. Check that each candidate symbol has zero callers across native, POSIX, Bash, minimal, Linux, and macOS builds.
4. Remove the dead code and raise `tests/coverage-floor.txt` if whole-percentage coverage increases.
5. Run `python3 tests/lint.py` and the affected CTest suites.

## Routine 4: Keep documentation current

**Goal:** Match user docs, builtin help, option defaults, and contributor guides to current source code.

1. Run `python3 tests/tooling/maintenance_audit.py --docs --fail-on-findings`.
2. Build the site and check generated links and search entries:

   ```sh
   mkdocs build --strict --config-file docs/mkdocs.yml
   python3 tests/docs/check.py
   ```

3. Compare recent merged pull requests (`git log --oneline -30 origin/master`) against `docs/src/reference/language-compatibility.md`, `CONTRIBUTING.md`, and `tests/README.md`.
4. Fix broken links, missing builtin examples, outdated flags, or stale test commands in one focused pull request.

## Routine 5: Hunt fuzzer crashes and timeouts

**Goal:** Fix crashes, sanitizer violations, and exponential backtracking found by fuzzers or the crash matrix.

1. Check failed `Scheduled Maintenance` (`extended-fuzzing`) runs and download any `maintenance-fuzz-*` artifacts.
2. Run `ctest --preset release -R '^conformance\.crash_matrix$' --output-on-failure` and inspect `tests/conformance/baseline/known-crashes.txt`.
3. Minimize each reproducer with `-minimize_crash=1` under `ci-linux-clang-debug` (or local `debug` ASan build).
4. Add the minimized input to `tests/fuzz/corpus/` or a focused regression suite before fixing the root cause.
5. Check that the test fails before the fix and passes with `debug` (ASan) and `release` builds after the fix.

## Routine 6: Maintain host caches and worktrees

**Goal:** Keep multi-agent development hosts fast with healthy disk headroom and cache reuse.

1. Run `python3 tests/tooling/maintenance_audit.py --host`.
2. Inspect open pull requests (`gh pr list --state all --limit 50`) and remove merged worktrees with `git worktree remove <PATH>` followed by `git worktree prune`.
3. Run `ccache -s` and check for high direct hit rates across worktrees.
4. On hosts running Software Factory, request native cleanup with `factory supervisor <PROJECT> request "Remove inactive Factory worktrees and their merged local branches."`.

## Agent slash commands

Coding harnesses discover shared repository commands from `.agents/skills/` (Antigravity and Codex) and `.claude/skills/` (Claude Code):

| Command | Purpose |
| --- | --- |
| `/cjsh-perf` | Profile and accelerate runtime, parser, expansion, or startup hot paths |
| `/cjsh-audit` | Run a read-only audit for bugs, security risks, bloat, doc drift, and test gaps |
| `/cjsh-ci` | Profile and accelerate CI workflows, CMake builds, and CTest runs |
| `/cjsh-test-harness` | Improve the test runner, test isolation, and flaky suites |
| `/cjsh-coverage` | Close uncovered branches and raise `tests/coverage-floor.txt` |
| `/cjsh-conformance` | Fix Oils, yash POSIX, Bash, or crash-matrix gaps and update baselines |
| `/cjsh-fuzz` | Run libFuzzer targets, minimize reproducers, and fix crashes or timeouts |
| `/cjsh-cleanup` | Remove dead code, fix doc drift, and check host caches and worktrees |

## Software Factory task templates

Queue any routine as a low-priority background item when the queue is calm:

```sh
factory add cjsh -p P3 --category ci "Run Routine 1 (Accelerate CI) from .github/maintenance/ROUTINES.md. Measure the slowest CTest suite or CI job, fix the top bottleneck without weakening checks, and report before/after timings."
factory add cjsh -p P3 --category fix "Run Routine 2 (Fix flaky tests) from .github/maintenance/ROUTINES.md. Reproduce and fix the top flaky test with deterministic waits and --repeat until-fail:20 evidence."
factory add cjsh -p P3 --category maintenance "Run Routine 3 (Remove dead code) from .github/maintenance/ROUTINES.md. Remove dead code or orphan files that have zero callers and run lint and CTest."
factory add cjsh -p P3 --category maintenance "Run Routine 4 (Keep documentation current) from .github/maintenance/ROUTINES.md. Fix any audit findings, broken links, or drift from recent merges."
factory add cjsh -p P2 --category fix "Run Routine 5 (Hunt fuzzer crashes and timeouts) from .github/maintenance/ROUTINES.md. Reproduce, minimize, and fix the top crash or timeout with a regression test."
```
