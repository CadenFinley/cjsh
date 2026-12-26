#!/usr/bin/env python3

# test_time_test_binaries.py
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

"""time_test_binaries.py runs every workload in every cjsh dialect."""

import os
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests"))
import time_test_binaries as timer  # noqa: E402

CJSH = str(Path(sys.argv.pop(1)).resolve())


class TimeTestDialectTests(unittest.TestCase):
    def test_every_dialect_runs_every_workload(self):
        os.chdir(ROOT)
        self.assertEqual(timer.CJSH_DIALECTS, ["cjsh", "posix", "bash"])
        for spec in timer.COMMAND_PLAN:
            for dialect in timer.CJSH_DIALECTS:
                key = spec["key"]
                with self.subTest(workload=key, dialect=dialect):
                    command = timer.get_shell_command(f"./cjsh --dialect {dialect}", key)
                    if key == "vampire_numbers" and dialect == "posix":
                        self.assertIsNone(command)
                        continue
                    self.assertTrue(command.startswith(f"--dialect {dialect} "))
                    valid, error = timer.validate_command_output(CJSH, command, key)
                    self.assertTrue(valid, error)


if __name__ == "__main__":
    unittest.main()
