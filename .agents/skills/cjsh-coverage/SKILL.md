---
name: cjsh-coverage
description: Measure line coverage, add tests for uncovered branches, and ratchet tests/coverage-floor.txt. Use for /cjsh-coverage or coverage improvement tasks.
argument-hint: "[optional source file or subsystem, e.g. cjsh-core/src/builtin]"
---

# Improve line coverage

Target scope: `$ARGUMENTS` (default: lowest-coverage high-risk files in `cjsh-core/src` or `cjsh-isocline/src`).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Never lower `tests/coverage-floor.txt`.
3. Add tests that assert real observable behavior, not dummy calls that only execute lines.
4. Keep `tests/coverage-timing-limits.csv` passing.

## Procedure

1. Inspect the current coverage floor in `tests/coverage-floor.txt` and coverage driver in `tests/coverage.py`.
2. Prepare pinned conformance suites and run a coverage build (or inspect the latest `macos-line-coverage` CI artifact):

   ```sh
   sh .github/scripts/setup-conformance.sh
   cmake --preset coverage
   cmake --build --preset coverage --parallel 2
   python3 tests/coverage.py
   ```

3. Inspect `build/coverage/coverage.json` and `build/coverage/html/` to rank uncovered lines and branches inside the target scope.
4. Pick a coherent group of uncovered error paths, edge cases, or branches.
5. Add focused regression tests in the matching suite from `tests/README.md` (`tests/shell/`, `tests/core/`, `tests/posix/`, or `tests/isocline/`).
6. Reconfigure CMake if you added a new `tests/shell/test_*.sh` file.
7. Re-run `python3 tests/coverage.py` and `python3 tests/tooling/test_coverage.py -v`.
8. If whole-percentage runtime coverage increased, update `tests/coverage-floor.txt` to the new measured whole percentage.
9. Run the new tests under `debug` (ASan) and `release` presets, then open a pull request against `master`.
