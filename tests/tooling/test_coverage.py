#!/usr/bin/env python3

# test_coverage.py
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

"""Check the line counts that the coverage preset produces across a fork."""

import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SOURCE = """\
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>

__attribute__((noinline)) static int classify(int n) {
    if (n < 1) {
        return -2;
    }
    assert(n < 10);
    return n + 1;  // hit
}

int main(void) {
    pid_t child = fork();
    if (child < 0) {
        return 2;  // miss
    }
    if (child == 0) {
        for (int i = 1; i <= 4; ++i) {
            if (classify(i) != i + 1) {  // hit
                _exit(1);
            }
        }
        _exit(0);  // hit
    }
    int status;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return 3;
    }
    return classify(0) != -2;  // hit
}
"""


@unittest.skipUnless(sys.platform == "darwin", "requires the macOS coverage toolchain")
class CoverageAccountingTests(unittest.TestCase):
    def check_line_counts(self, language, suffix):
        presets = json.loads((ROOT / "CMakePresets.json").read_text())["configurePresets"]
        preset = next(p for p in presets if p["name"] == "coverage")["cacheVariables"]
        compiler = shutil.which(preset[f"CMAKE_{language}_COMPILER"])
        version = subprocess.check_output([compiler, "--version"], text=True) if compiler else ""
        major = re.search(r"clang version (\d+)\.", version)
        if "Apple clang" in version or not major or int(major[1]) < 23:
            self.skipTest("requires upstream Clang 23 or later on PATH")
        llvm_bin = Path(compiler).parent
        flags = shlex.split(preset[f"CMAKE_{language}_FLAGS"])
        with tempfile.TemporaryDirectory(prefix="cjsh coverage ") as tmp:
            root = Path(tmp)
            profiles = root / "build/coverage/profiles"
            profiles.mkdir(parents=True)
            source = root / f"probe.{suffix}"
            source.write_text(SOURCE)
            binary = root / "probe"
            compile_flags = [flag.replace("${sourceDir}", tmp) for flag in flags]
            subprocess.run([compiler, *compile_flags, source, "-o", binary], check=True)
            env = os.environ.copy()
            env.pop("LLVM_PROFILE_FILE", None)
            subprocess.run([binary], check=True, env=env)
            profile = root / "probe.profdata"
            subprocess.run(
                [llvm_bin / "llvm-profdata", "merge", "-sparse", profiles, "-o", profile], check=True
            )
            report = subprocess.check_output(
                [llvm_bin / "llvm-cov", "export", "-format=lcov", f"-instr-profile={profile}", binary],
                text=True,
            )
        counts = {int(n): int(c) for n, c in re.findall(r"^DA:(\d+),(\d+)", report, re.M)}
        self.assertRegex(report, r"(?m)^BRF:[1-9]\d*$")
        for number, line in enumerate(SOURCE.splitlines(), 1):
            if line.endswith(("// hit", "// miss")):
                self.assertEqual(counts[number], int(line.endswith("// hit")), line)

    def test_c_line_counts(self):
        self.check_line_counts("C", "c")

    def test_cpp_line_counts(self):
        self.check_line_counts("CXX", "cpp")


if __name__ == "__main__":
    unittest.main()
