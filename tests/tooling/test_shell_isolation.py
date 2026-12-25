#!/usr/bin/env python3

# test_shell_isolation.py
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

"""Check that shell test suites isolate temporary files, zombie scans, and worker caps."""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SHELL_TESTS_DIR = ROOT / "tests/shell"
FIXED_TMP_PATH = re.compile(r"(?<![A-Za-z0-9_$\{])/tmp/[A-Za-z0-9_./-]+")
GLOBAL_PS_ZOMBIE = re.compile(r"\bps\s+(?:-?axo|aux)\b")
PURE_LITERAL_PREFIXES = (
    "/tmp/nonexistent",
    "/tmp/cjsh-pattern-home",
    "/tmp/cjsh_posix_home",
    "/tmp/home",
)


class ShellTestIsolationTests(unittest.TestCase):
    def test_no_fixed_tmp_paths_in_shell_suites(self) -> None:
        violations: list[str] = []
        for path in sorted(SHELL_TESTS_DIR.glob("test_*.sh")):
            for line_number, line in enumerate(
                path.read_text(encoding="utf-8", errors="replace").splitlines(), 1
            ):
                stripped = line.strip()
                if stripped.startswith("#"):
                    continue
                for match in FIXED_TMP_PATH.finditer(line):
                    token = match.group(0)
                    tail = line[match.end() : match.end() + 16]
                    if (
                        "$$" in token
                        or "$$" in tail
                        or "${" in tail
                        or "XXXXXX" in token
                        or "mktemp" in line
                        or "TMPDIR" in line
                        or any(token.startswith(prefix) for prefix in PURE_LITERAL_PREFIXES)
                    ):
                        continue
                    violations.append(
                        f"{path.relative_to(ROOT)}:{line_number}: {token}"
                    )
        self.assertEqual(
            violations,
            [],
            "Shell tests must not write fixed /tmp paths:\n  " + "\n  ".join(violations),
        )

    def test_no_global_ps_zombie_scans_in_shell_suites(self) -> None:
        violations: list[str] = []
        for path in sorted(SHELL_TESTS_DIR.glob("test_*.sh")):
            for line_number, line in enumerate(
                path.read_text(encoding="utf-8", errors="replace").splitlines(), 1
            ):
                if line.strip().startswith("#"):
                    continue
                if GLOBAL_PS_ZOMBIE.search(line):
                    violations.append(
                        f"{path.relative_to(ROOT)}:{line_number}: {line.strip()}"
                    )
        self.assertEqual(
            violations,
            [],
            "Shell tests must scope zombie checks to their own process tree:\n  "
            + "\n  ".join(violations),
        )

    @unittest.skipUnless(shutil.which("sh") and shutil.which("awk"), "Requires sh and awk")
    def test_scoped_zombie_helper_filters_unrelated_processes(self) -> None:
        helper = SHELL_TESTS_DIR / "process_cleanup_helpers.sh"
        with tempfile.TemporaryDirectory(prefix="cjsh-zombie-scope-") as temp_dir:
            fake_bin = Path(temp_dir)
            fake_ps = fake_bin / "ps"
            fake_ps.write_text(
                """#!/bin/sh
if [ "$1" = "-o" ] && [ "$2" = "pgid=" ]; then
    echo "100"
    exit 0
fi
cat <<'EOF'
  100    1  100 S    sh
  101  100  100 S    cjsh
  102  101  100 Z    descendant_zombie
  103    1  100 Z+   pgrp_zombie
  200    1  200 S    other_agent
  201  200  200 Z    unrelated_zombie
  202    1  200 Z    other_pgrp_zombie
EOF
""",
                encoding="utf-8",
            )
            fake_ps.chmod(0o755)
            env = dict(os.environ, PATH=f"{fake_bin}{os.pathsep}{os.environ.get('PATH', '')}")

            count_result = subprocess.run(
                ["sh", "-c", f'. "{helper}" && count_scoped_zombies 100'],
                env=env,
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertEqual(count_result.stdout.strip(), "2")

            list_result = subprocess.run(
                ["sh", "-c", f'. "{helper}" && list_scoped_zombies 100'],
                env=env,
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertIn("descendant_zombie", list_result.stdout)
            self.assertIn("pgrp_zombie", list_result.stdout)
            self.assertNotIn("unrelated_zombie", list_result.stdout)
            self.assertNotIn("other_pgrp_zombie", list_result.stdout)

    def test_scripts_support_worker_cap_environment_variables(self) -> None:
        ci_script = (ROOT / "tests/ci.sh").read_text(encoding="utf-8")
        self.assertIn("CJSH_BUILD_JOBS", ci_script)
        self.assertIn("CJSH_LINT_JOBS", ci_script)
        self.assertIn("CJSH_TEST_JOBS", ci_script)

        yash_script = (ROOT / "tests/conformance/yash-posix/run_all.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("CJSH_YASH_JOBS", yash_script)

        flow_script = (ROOT / "tests/shell/test_script_control_flow.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("CJSH_TEST_JOBS", flow_script)


if __name__ == "__main__":
    unittest.main()
