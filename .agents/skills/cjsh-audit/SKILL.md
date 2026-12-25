---
name: cjsh-audit
description: Audit CJsShell for bugs, security risks, dead code, doc drift, test gaps, and host issues without editing files. Use for /cjsh-audit or codebase review requests.
argument-hint: "[optional path or subsystem, e.g. parser, builtins, isocline, tests]"
---

# Audit the CJsShell codebase

Target scope: `$ARGUMENTS` (default: entire repository).

## Rules

1. Keep this run read-only unless the user explicitly asks to fix findings.
2. Inspect `.codegraph/` first. If it exists, run `codegraph_explore` before reading large files.
3. Back every finding with exact file paths, line numbers, and reproducible evidence.
4. Rank findings by severity: critical, high, medium, and low.

## Procedure

1. Run the deterministic repository audit:

   ```sh
   python3 tests/tooling/maintenance_audit.py --all --format markdown
   ```

2. Check existing baselines and known issues:
   - Read `tests/conformance/baseline/known-crashes.txt`.
   - Read `tests/coverage-floor.txt` and `tests/coverage-timing-limits.csv`.
   - Check recent CI failures with `gh run list --workflow ci.yml --status failure --limit 10`.
3. Inspect the target scope for five defect classes:
   - Correctness and memory safety (use-after-free, lifetime, signal safety, integer overflow, descriptor leaks).
   - Security and process isolation (quoting, path traversal, command injection, privilege handling).
   - Conformance and dialect drift against `docs/src/reference/language-compatibility.md`.
   - Test quality (fixed sleeps, shared `/tmp` paths, missing ASan coverage, silent skips).
   - Maintenance bloat (unreachable code, orphan headers, stale docs, redundant helpers).
4. Optional compiler scan when auditing C or C++ code:

   ```sh
   cmake -S . -B build/audit-warnings -G Ninja \
     -DCMAKE_BUILD_TYPE=Release -DCJSH_BUILD_TESTS=OFF \
     -DCMAKE_C_FLAGS="-Wunused-function -Wunused-const-variable -Wunreachable-code" \
     -DCMAKE_CXX_FLAGS="-Wunused-function -Wunused-const-variable -Wunreachable-code"
   cmake --build build/audit-warnings --target cjsh --parallel 2
   ```

5. Present a ranked report with file links, root causes, concrete fixes, and the next `/cjsh-*` command for each item.
