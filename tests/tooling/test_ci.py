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

"""Check the CI decision for documentation changes."""

from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
