---
name: cjsh-fuzz
description: Run libFuzzer targets, triage crash or timeout artifacts, minimize reproducers, and fix root causes with regression tests. Use for /cjsh-fuzz or crash hunting tasks.
argument-hint: "[optional target: parser_fuzzer, validation_fuzzer, exec_fuzzer, pattern_fuzzer, or crash_matrix]"
---

# Fuzz cjsh and fix crashes

Target scope: `$ARGUMENTS` (default: all four libFuzzer targets and `conformance.crash_matrix`).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Always add a minimized reproducer to `tests/fuzz/corpus/` or a focused regression test before fixing the root cause.
3. Never silence sanitizer findings or suppress timeouts by hiding inputs.
4. Check every fix with AddressSanitizer (`debug` preset) and `release`.

## Procedure

1. Check recent `Scheduled Maintenance` (`extended-fuzzing`) and `ci.yml` (`fuzz-parser`) failures:

   ```sh
   gh run list --workflow maintenance.yml --limit 5
   gh run list --workflow ci.yml --status failure --limit 10
   ```

2. Check `tests/conformance/baseline/known-crashes.txt` and run the crash matrix:

   ```sh
   ctest --preset release -R '^conformance\.crash_matrix$' --output-on-failure
   ```

3. Build the libFuzzer targets (`tests/fuzz/parser_fuzzer.cpp`, `validation_fuzzer.cpp`, `exec_fuzzer.cpp`, `pattern_fuzzer.cpp`):

   ```sh
   cmake --preset ci-linux-clang-debug -DCJSH_BUILD_FUZZERS=ON
   cmake --build --preset ci-linux-clang-debug \
     --target parser_fuzzer validation_fuzzer exec_fuzzer pattern_fuzzer --parallel 2
   ```

4. Run the target fuzzer with bounded time, length, and memory limits:

   ```sh
   build/ci-linux-clang-debug/tests/<TARGET> tests/fuzz/corpus \
     -max_total_time=180 -timeout=5 -rss_limit_mb=2048
   ```

5. Minimize any crash or timeout input with `-minimize_crash=1 -exact_artifact_path=<OUT_FILE>`.
6. Add the minimized reproducer to `tests/fuzz/corpus/` or a deterministic unit or shell regression test.
7. Check that the test fails before your fix, implement the fix, and check that the test passes under `debug` (ASan) and `release`.
8. Run `python3 tests/lint.py`, push the branch, open a pull request against `master`, and wait for all required checks.
