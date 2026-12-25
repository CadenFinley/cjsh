---
name: cjsh-cleanup
description: Remove dead code, orphan files, and documentation drift using maintenance_audit.py and compiler checks. Use for /cjsh-cleanup, dead-code removal, or doc sync tasks.
argument-hint: "[optional focus: dead-code, docs, or host]"
---

# Clean dead code and synchronize docs

Target scope: `$ARGUMENTS` (default: dead code and documentation checks).

## Rules

1. Create a fresh branch from `origin/master` in an isolated worktree under `~/worktrees/cjsh/<name>`.
2. Check that candidate dead symbols have zero callers across native, POSIX, Bash, minimal, Linux, and macOS builds.
3. Keep each pull request focused on either dead-code removal or documentation sync.
4. Remove merged worktrees only with `git worktree remove` followed by `git worktree prune`.

## Procedure

1. Run the repository maintenance audit:

   ```sh
   python3 tests/tooling/maintenance_audit.py --all --format markdown
   ```

2. For dead-code cleanup:
   - Fix every finding from `python3 tests/tooling/maintenance_audit.py --dead-code --fail-on-findings`.
   - Build `cjsh` with `-Wunused-function -Wunused-const-variable -Wunreachable-code` to locate unused internal symbols.
   - Remove dead code and run `python3 tests/lint.py` and affected CTest suites.
   - Update `tests/coverage-floor.txt` if whole-percentage runtime coverage increases.
3. For documentation sync:
   - Fix every finding from `python3 tests/tooling/maintenance_audit.py --docs --fail-on-findings`.
   - Compare `git log --oneline -30 origin/master` against `docs/src/reference/language-compatibility.md`, `docs/hooks/builtin-examples.yml`, `CONTRIBUTING.md`, and `tests/README.md`.
   - Build and check the MkDocs site:

     ```sh
     mkdocs build --strict --config-file docs/mkdocs.yml
     python3 tests/docs/check.py
     ```

4. For host maintenance:
   - Review `python3 tests/tooling/maintenance_audit.py --host` and `ccache -s`.
   - Remove merged worktrees after checking `gh pr list --state all --limit 50`.
5. Run `python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v`, push the branch, and open a pull request against `master`.
