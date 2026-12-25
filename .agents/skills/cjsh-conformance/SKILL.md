---
name: cjsh-conformance
description: Fix Oils spec, yash POSIX, Bash comparison, or crash-matrix conformance gaps and update baselines cleanly. Use for /cjsh-conformance or shell compatibility tasks.
argument-hint: "[optional dialect or suite, e.g. posix, native, bash, yash, oils, crash]"
---

# Improve shell conformance

Target scope: `$ARGUMENTS` (default: next high-impact failure in `tests/conformance/`).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Read `docs/src/reference/language-compatibility.md` and `tests/posix/README.md` before changing shell semantics.
3. Never regress an existing pass list entry in `tests/conformance/baseline/`.
4. Keep native extensions distinct from strict POSIX mode (`--posix`) and Bash compatibility rules.

## Procedure

1. Configure pinned Oils and yash checkouts if they are not already present:

   ```sh
   sh .github/scripts/setup-conformance.sh
   ```

2. Build the release binary and run the conformance suites:

   ```sh
   cmake --preset release
   cmake --build --preset release --target cjsh --parallel 2
   ctest --preset release -L 'conformance|corpus' --output-on-failure
   ```

3. Inspect failing cases from `tests/conformance/run_conformance.py`, `tests/conformance/baseline/`, or `tests/conformance/baseline/known-crashes.txt`.
4. Add a minimal regression test in `tests/shell/`, `tests/posix/`, or `tests/bash/` that fails before your fix.
5. Implement the fix in `cjsh-core/` and check that the new regression test passes.
6. Update conformance pass lists with `tests/conformance/update_baseline.sh`:

   ```sh
   sh tests/conformance/update_baseline.sh build/release "$CJSH_OILS_SPEC_DIR" "$CJSH_YASH_SRC_DIR"
   git diff tests/conformance/baseline/
   ```

7. Check that `git diff tests/conformance/baseline/` adds new passing entries and removes zero passing entries.
8. Update `docs/src/reference/language-compatibility.md` if user-visible compatibility status changed.
9. Run `python3 tests/lint.py`, `ctest --preset debug` on the affected suites, and `ctest --preset release -L 'conformance|corpus' --output-on-failure`.
10. Push the branch, open a pull request against `master`, and wait for all required checks.
