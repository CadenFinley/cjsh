---
name: cjsh-ci
description: Profile and accelerate GitHub Actions workflows, CMake builds, and CTest execution without weakening checks. Use for /cjsh-ci or CI speedup tasks.
argument-hint: "[optional workflow, job name, or preset]"
---

# Accelerate CI and local builds

Target scope: `$ARGUMENTS` (default: slowest critical-path job in `.github/workflows/ci.yml`).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Keep every required status check, sanitizer, fuzzer, platform target, and coverage gate intact.
3. Measure duration before and after the change on the same workflow or machine.
4. Keep `.github/workflows/ci.yml` job names identical to the branch ruleset required checks.

## Procedure

1. Measure recent CI runs and job durations:

   ```sh
   gh run list --workflow ci.yml --limit 10
   gh run view <RUN_ID>
   ```

2. Profile local CTest suite timings:

   ```sh
   python3 tests/tooling/maintenance_audit.py --ci-profile --build-dir build/release
   ```

3. Check compiler cache reuse with `ccache -s` and check `COST` weights in `tests/CMakeLists.txt`.
4. Select the top bottleneck:
   - Slowest single CTest suite that blocks parallel tail latency.
   - Serial workflow steps that can run concurrently.
   - Redundant compilation, missing cache reuse, or excessive rebuild scope.
   - High-cost suites missing `COST` entries in `tests/CMakeLists.txt`.
5. Implement the change and add or update a test in `tests/build_system/test_build_system.py` or `tests/tooling/`.
6. Check the build system and affected suites:

   ```sh
   python3 tests/build_system/test_build_system.py .
   python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
   ```

7. Push the branch, open a pull request against `master`, wait for all required checks, and compare before and after job times.
