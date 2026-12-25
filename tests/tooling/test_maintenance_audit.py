#!/usr/bin/env python3

# test_maintenance_audit.py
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

"""Unit tests for the repository maintenance audit tool."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "cjsh_maintenance_audit", ROOT / "tests/tooling/maintenance_audit.py"
)
audit = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(audit)


class MaintenanceAuditTests(unittest.TestCase):
    def test_detects_orphan_headers_and_unreferenced_shell_helpers(self) -> None:
        with tempfile.TemporaryDirectory(prefix="cjsh-maint-dead-") as tmp:
            root = Path(tmp)
            (root / "cjsh-core/src").mkdir(parents=True)
            (root / "cjsh-core/src/used.h").write_text("#pragma once\n", encoding="utf-8")
            (root / "cjsh-core/src/orphan.h").write_text("#pragma once\n", encoding="utf-8")
            (root / "cjsh-core/src/main.cpp").write_text(
                '#include "used.h"\nint main() { return 0; }\n', encoding="utf-8"
            )
            (root / "tests/shell").mkdir(parents=True)
            (root / "tests/shell/test_sample.sh").write_text(
                '. "$(dirname "$0")/used_helper.sh"\n', encoding="utf-8"
            )
            (root / "tests/shell/used_helper.sh").write_text("# helper\n", encoding="utf-8")
            (root / "tests/shell/unused_helper.sh").write_text("# dead\n", encoding="utf-8")

            result = audit.audit_dead_code(root)
            self.assertEqual(result["orphan_headers"], ["cjsh-core/src/orphan.h"])
            self.assertEqual(
                result["unreferenced_shell_helpers"], ["tests/shell/unused_helper.sh"]
            )
            self.assertEqual(len(result["findings"]), 2)

    def test_detects_doc_link_and_builtin_example_drift(self) -> None:
        with tempfile.TemporaryDirectory(prefix="cjsh-maint-docs-") as tmp:
            root = Path(tmp)
            (root / "cjsh-core/src/builtin").mkdir(parents=True)
            (root / "cjsh-core/src/builtin/builtin.cpp").write_text(
                """
constexpr std::array<BuiltinEntry, 2> kBuiltins = {{
    {"alpha", nullptr, 0},
    {"beta", nullptr, 0},
}};
""",
                encoding="utf-8",
            )
            (root / "docs/hooks").mkdir(parents=True)
            (root / "docs/hooks/builtin-examples.yml").write_text(
                '"alpha": ["alpha", "Returns 0."]\n"stale": ["stale", "Returns 0."]\n',
                encoding="utf-8",
            )
            (root / "CHANGELOG.md").write_text(
                "## [1.0.0] - 2026-01-01\n", encoding="utf-8"
            )
            (root / "README.md").write_text(
                "See [valid](CHANGELOG.md), [broken](docs/missing.md), and [url](https://example.com).\n"
                "```md\n[ignored](does/not/exist.md)\n```\n",
                encoding="utf-8",
            )

            result = audit.audit_docs(root)
            self.assertEqual(result["missing_builtin_examples"], ["beta"])
            self.assertEqual(result["extra_builtin_examples"], ["stale"])
            self.assertEqual(result["broken_links"], ["README.md:1: docs/missing.md"])
            self.assertTrue(result["changelog_has_release_heading"])

    def test_parses_ctest_cost_data_and_last_test_log(self) -> None:
        with tempfile.TemporaryDirectory(prefix="cjsh-maint-ci-") as tmp:
            build_dir = Path(tmp)
            temp_dir = build_dir / "Testing/Temporary"
            temp_dir.mkdir(parents=True)
            (temp_dir / "LastTest.log").write_text(
                " 1/2 Test #1: fast_suite ....   Passed    0.50 sec\n"
                " 2/2 Test #2: slow_suite ....   Passed   12.75 sec\n",
                encoding="utf-8",
            )
            prof = audit.audit_ci_profile(build_dir, top_n=5)
            self.assertEqual(prof["suite_count"], 2)
            self.assertEqual(prof["slowest"][0], {"name": "slow_suite", "seconds": 12.75})

            (temp_dir / "CTestCostData.txt").write_text(
                "alpha 1 4.25\nbeta 2 19.50\n---\n", encoding="utf-8"
            )
            prof_cost = audit.audit_ci_profile(build_dir, top_n=5)
            self.assertEqual(prof_cost["slowest"][0], {"name": "beta", "seconds": 19.5})

    def test_repository_passes_dead_code_and_docs_audit(self) -> None:
        dead_code = audit.audit_dead_code(ROOT)
        docs = audit.audit_docs(ROOT)
        self.assertEqual(dead_code["findings"], [])
        self.assertEqual(docs["findings"], [])


if __name__ == "__main__":
    unittest.main()
