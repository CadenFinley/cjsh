---
name: cjsh-test-harness
description: Improve the CJsShell test runner, CTest isolation, parallel stability, and flaky test suites. Use for /cjsh-test-harness or flaky test tasks.
argument-hint: "[optional test suite regex or runner component]"
---

# Improve the test harness and fix flaky tests

Target scope: `$ARGUMENTS` (default: most frequent flaky suite or isolation gap).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Read `tests/README.md` before changing test registration or runner behavior.
3. Never paper over a flake by adding longer fixed sleeps or removing assertions.
4. Use `TMPDIR` and per-test directories instead of hardcoded `/tmp` paths or global resource locks.

## Procedure

1. Identify failures and flakes from recent runs:

   ```sh
   gh run list --workflow ci.yml --status failure --limit 20
   gh run list --workflow maintenance.yml --limit 5
   ```

2. Inspect `tests/runner/run_test.c`, `tests/CMakeLists.txt`, `tests/shell/process_cleanup_helpers.sh`, and `tests/tooling/`.
3. Reproduce the target failure or race locally:

   ```sh
   ctest --preset release -R '<SUITE_REGEX>' --repeat until-fail:10 --output-on-failure
   ```

4. Fix the root cause:
   - Replace fixed sleeps with bounded polls for observable files, prompts, or process states.
   - Isolate temporary files under `${TMPDIR:-/tmp}` using `mktemp -d`.
   - Scope zombie and process assertions to the current test process tree.
   - Ensure custom suites report `CJSH_TEST_COUNTS passed=... failed=... skipped=...` cleanly.
5. Check stability under repeated parallel runs:

   ```sh
   ctest --preset release -R '<SUITE_REGEX>' --repeat until-fail:20 --parallel 2 --output-on-failure
   python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
   ```

6. Run `ctest --preset debug -R '<SUITE_REGEX>' --output-on-failure` if the change touches C or C++ code.
7. Push the branch, open a pull request against `master`, and wait for all required checks.
