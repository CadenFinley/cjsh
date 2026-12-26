#!/usr/bin/env python3

# test_ci.py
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

"""Check CI jobs and triggers."""

from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class WorkflowTests(unittest.TestCase):
    def test_linux_lint(self):
        workflow = (ROOT / ".github/workflows/ci.yml").read_text()
        lint = workflow.split("\n  lint:\n")[1].split("\n  build-sanitizers:")[0]
        self.assertIn("runs-on: ubuntu-24.04", lint)
        for tool in ("clang-format-23", "clang-tidy-23"):
            self.assertIn(tool, lint)

    def test_platform_schedule(self):
        ci = (ROOT / ".github/workflows/ci.yml").read_text()
        self.assertNotIn("\n  push:", ci)
        self.assertIn("    - cron: '37 6 * * *'", ci)
        self.assertIn("  workflow_dispatch:", ci)
        self.assertIn("if: github.event_name == 'pull_request'", ci)
        self.assertIn("if: &platform ${{ !cancelled() && !inputs.source_ref && needs.changes.outputs.docs_only != 'true' }}", ci)
        self.assertIn("if: &extra ${{ !cancelled() && !inputs.source_ref && github.event_name != 'pull_request' }}", ci)
        self.assertIn("github.event_name == 'pull_request' && '120' || '600'", ci)
        for target, condition in (
            ("macos-x86_64", "&platform"),
            ("macos-arm64", "*platform"),
            ("linux-gnu-x86_64", "*platform"),
            ("linux-musl-x86_64", "*platform"),
            ("macos-universal2", "&extra"),
            ("linux-gnu-arm64", "*extra"),
            ("linux-musl-arm64", "*extra"),
            ("windows-wsl2-ubuntu-24.04-x86_64", "github.event_name != 'pull_request'"),
        ):
            job = ci.split(f"    name: Test {target}\n")[1].split("    runs-on:")[0]
            self.assertIn(f"    if: {condition}", job)

    def test_release_checks(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        self.assertIn("uses: ./.github/workflows/ci.yml", release)
        self.assertIn("source_ref: ${{ needs.prepare.outputs.source_ref }}", release)
        self.assertIn("      - checks", release.split("  assemble:\n")[1].split("    runs-on:")[0])

    def test_master_smoke(self):
        smoke = (ROOT / ".github/workflows/smoke.yml").read_text()
        self.assertIn("  push:\n    branches: [master]", smoke)
        self.assertIn("--target cjsh cjsh_test_runner", smoke)
        self.assertIn("ctest --preset release-artifact --no-tests=error", smoke)

    def test_docs_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)

            def git(*args):
                return subprocess.check_output(["git", *args], cwd=root, text=True).strip()

            def docs_only(base):
                return subprocess.check_output(
                    ["sh", ROOT / ".github/scripts/ci-changes.sh", base], cwd=root, text=True
                ).strip()

            git("init", "-q")
            for name in ("README.md", "source.c"):
                (root / name).touch()
            git("add", ".")
            base = git("write-tree")
            (root / "README.md").write_text("Docs")
            (root / "docs").mkdir()
            (root / "docs/guide.md").touch()
            git("add", ".")
            self.assertEqual(docs_only(base), "docs_only=true")
            self.assertEqual(docs_only(""), "")
            self.assertEqual(docs_only("0" * 40), "")
            git("rm", "-q", "-f", "README.md")
            self.assertEqual(docs_only(base), "")
            git("restore", "--source", base, "--staged", "--worktree", "README.md")
            git("mv", "source.c", "docs/source.md")
            self.assertEqual(docs_only(base), "")
            (root / "source.c").write_text("int main(void) {}")
            git("add", ".")
            self.assertEqual(docs_only(base), "")

    def test_external_actions_are_pinned_to_commit_shas(self):
        uses_pattern = re.compile(r"^\s*(?:-\s+)?uses:\s*(\S+)(.*)$")
        pinned_pattern = re.compile(
            r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_./-]+)?@[0-9a-f]{40}$"
        )
        version_comment_pattern = re.compile(r"^\s*#\s*v\d+\.\d+\.\d+\b")

        yaml_files = sorted((ROOT / ".github/workflows").glob("*.yml")) + sorted(
            (ROOT / ".github/actions").rglob("action.yml")
        )
        self.assertGreaterEqual(len(yaml_files), 6)

        external_count = 0
        for path in yaml_files:
            rel = path.relative_to(ROOT).as_posix()
            for line_number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                match = uses_pattern.match(line)
                if not match:
                    continue
                ref, trailing = match.groups()
                if ref.startswith("./"):
                    continue
                external_count += 1
                self.assertRegex(
                    ref,
                    pinned_pattern,
                    f"{rel}:{line_number}: external action must pin a full commit SHA: {ref}",
                )
                self.assertRegex(
                    trailing,
                    version_comment_pattern,
                    f"{rel}:{line_number}: pinned action must include a version comment: {line.strip()}",
                )

        self.assertGreater(external_count, 0)


if __name__ == "__main__":
    unittest.main()
