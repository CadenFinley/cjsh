#!/usr/bin/env python3

# test_oils_runner.py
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

"""Check the pass rule, the environment, and the tools of the Oils spec runner."""

from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "run_spec", ROOT / "tests/conformance/oils-spec/run_spec.py"
)
run_spec = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(run_spec)
TOOLS = ROOT / "tests/conformance/oils-spec/tools.py"


class RunCaseTests(unittest.TestCase):
    def verdict(self, code: str, expected: str, status: int = 0) -> str:
        case = {
            "code": code,
            "line": 1,
            "expect": {"stdout": expected, "status": status},
            "variants": {},
        }
        with tempfile.TemporaryDirectory(prefix="cjsh-oils-runner-") as work, mock.patch.dict(
            os.environ, {"OILS_ROOT": work}
        ):
            return run_spec.run_case(
                "cjsh", ["/bin/sh"], case, 0, "runner", work, work, "/usr/bin:/bin"
            )[0]

    def test_a_case_finds_only_its_own_files(self) -> None:
        self.assertEqual(self.verdict("echo *", "*\n"), "PASS")
        self.assertEqual(self.verdict("touch _tmp/a; echo *", "_tmp\n"), "PASS")
        self.assertEqual(self.verdict("mkdir _tmp/; echo $?", "0\n"), "PASS")

    def test_the_profile_runtime_line_is_not_output_of_the_shell(self) -> None:
        name = "__LLVM_PROFILE_RT_INIT_ONCE"
        for code in (
            f"echo __a=1; echo {name}={name}; echo __b=2",
            f"echo __a=1; echo __b=2; printf %s {name}={name}",
        ):
            with self.subTest(code=code):
                self.assertEqual(self.verdict(code, "__a=1\n__b=2\n"), "PASS")

    def test_each_other_line_stays_in_the_output(self) -> None:
        for line in (
            "__LLVM_PROFILE_FILE=x",
            "x__LLVM_PROFILE_RT_INIT_ONCE=1",
            "__LLVM_PROFILE_RT_INIT_ONCE",
            "__LLVM_PROFILE_RT_INIT_ONCE_2=1",
        ):
            with self.subTest(line=line):
                self.assertEqual(self.verdict(f"echo __a=1; echo {line}", "__a=1\n"), "FAIL")

    def test_a_signal_is_a_crash_only_when_the_case_does_not_expect_it(self) -> None:
        self.assertEqual(self.verdict("echo a; kill -TERM $$", "a\n", -15), "PASS")
        self.assertEqual(self.verdict("echo b; kill -TERM $$", "a\n", -15), "CRASH")
        self.assertEqual(self.verdict("echo a; kill -TERM $$", "a\n"), "CRASH")

    def test_a_signal_script_gets_longer_sleeps(self) -> None:
        case = {
            "code": "\n$REPO_ROOT/spec/testdata/signal.sh\n",
            "line": 1,
            "expect": {"stdout": "sleep 0.5\nsleep 2\n"},
            "variants": {},
        }
        with tempfile.TemporaryDirectory(prefix="cjsh-oils-runner-") as work, mock.patch.dict(
            os.environ, {"OILS_ROOT": work}
        ):
            script = Path(work, "spec/testdata/signal.sh")
            script.parent.mkdir(parents=True)
            script.write_text('sed -n "s/^: //p" "$0"\n: sleep 0.1\n: sleep 0.2\n')
            result = run_spec.run_case(
                "cjsh", ["/bin/sh"], case, 0, "builtin-trap", work, work, "/usr/bin:/bin"
            )
        self.assertEqual(result[0], "PASS", result[1])


class ReferenceRuleTests(unittest.TestCase):
    SPEC_TEXT = """#### one
printf '%s\\n' "$RESULT"
exit "$RESULT_STATUS"
## STDOUT:
default
## END
## BUG dash/mksh stdout: from-dash
## OK dash status: 2
## OK bash STDOUT:
from-bash
## END
## OK-2 bash stdout-json: "other-bash\\n"
## OK-2 bash status: 3
## N-I zsh stdout: from-zsh
"""

    def verdict(self, label: str, result: str, status: int, spec: str = "runner", line: int = 1) -> str:
        with tempfile.TemporaryDirectory(prefix="cjsh-oils-rule-") as work, mock.patch.dict(
            os.environ, {"OILS_ROOT": work}
        ):
            path = Path(work) / "case.test.sh"
            path.write_text(self.SPEC_TEXT)
            (case,) = run_spec.parse(path)
            case["line"] = line
            case["code"] = f"RESULT={result} RESULT_STATUS={status}\n" + case["code"]
            return run_spec.run_case(
                label, ["/bin/sh"], case, 0, spec, work, work, "/usr/bin:/bin"
            )[0]

    def test_a_case_passes_with_the_default_or_one_annotation_of_the_reference_shell(self) -> None:
        passes = {
            "cjsh": {("default", 0), ("from-bash", 0), ("other-bash", 3)},
            "cjsh_bash": {("default", 0), ("from-bash", 0), ("other-bash", 3)},
            "cjsh_posix": {("default", 0), ("from-dash", 0), ("default", 2)},
        }
        for label, accepted in passes.items():
            for result in ("default", "from-dash", "from-bash", "other-bash", "from-zsh"):
                for status in (0, 1, 2, 3):
                    with self.subTest(label=label, result=result, status=status):
                        self.assertEqual(
                            self.verdict(label, result, status),
                            "PASS" if (result, status) in accepted else "FAIL",
                        )

    def test_an_exception_replaces_each_accepted_result(self) -> None:
        spec, line = "runner", 7
        exceptions = {"cjsh": {(spec, line): {"stdout": "live\n", "status": 4}}}
        with mock.patch.object(run_spec, "EXCEPTIONS", exceptions):
            self.assertEqual(self.verdict("cjsh", "live", 4, spec, line), "PASS")
            for result, status in (("default", 0), ("from-bash", 0), ("live", 0)):
                with self.subTest(result=result, status=status):
                    self.assertEqual(self.verdict("cjsh", result, status, spec, line), "FAIL")


class ToolTests(unittest.TestCase):
    """Compare each tool with output that GNU coreutils 9.4, GNU sed 4.9, or Python 2 gives."""

    CASES = (
        ("od -A n -t x1", b"a b\n\xffzz0123456789", " 61 20 62 0a ff 7a 7a 30 31 32 33 34 35 36 37 38\n 39\n"),
        ("od -A n -c", b"a \t\0\x01\xff", "   a      \\t  \\0 001 377\n"),
        ("wc", b"one two\nthree\n", "      2       3      14\n"),
        ("wc -l", b"a\nb\n", "2\n"),
        ("wc --bytes", b"a\nb\n", "4\n"),
        ("wc two one", b"", " 1  2  8 two\n 1  1  4 one\n 2  3 12 total\n"),
        ("wc -l two one", b"", " 1 two\n 1 one\n 2 total\n"),
        ("stat -c %a one", b"", "640\n"),
        (r"sed 's/[ \t]\+/_/'", b"a \t b\n", "a_b\n"),
        (r"sed 's/\\+/_/'", b"a\\+b\n", "a_b\n"),
        (r"sed --regexp-extended 's/a\+b?/_/'", b"a+bc\n", "_c\n"),
        ("tac", b"1\n2\n3\n", "3\n2\n1\n"),
        ("tac two one", b"", "one two\none\n"),
        (r"""python2 -c 'print repr("a\xff")'""", b"", "'a\\xff'\n"),
        ("python2 -c 'import sys; print sys.argv[1]' é", b"", "é\n"),
    )

    def test_each_tool_gives_the_output_that_the_specs_expect(self) -> None:
        with tempfile.TemporaryDirectory(prefix="cjsh-oils-tools-") as work:
            root = Path(work)
            for name in ("od", "python2", "sed", "stat", "tac", "wc"):
                (root / name).symlink_to(TOOLS)
            (root / "one").write_text("one\n")
            (root / "one").chmod(0o640)
            (root / "two").write_text("one two\n")
            for command, data, expected in self.CASES:
                with self.subTest(command=command):
                    result = subprocess.run(
                        ["/bin/sh", "-c", command], cwd=root, input=data, capture_output=True,
                        env={**os.environ, "PATH": f"{root}:{os.environ['PATH']}"}, check=True,
                    )
                    self.assertEqual(result.stdout.decode(), expected)

    def test_an_unknown_option_is_an_error(self) -> None:
        for name, option in (("od", "-x"), ("wc", "-L"), ("stat", "-x"), ("python2", "-V")):
            with self.subTest(name=name), tempfile.TemporaryDirectory(prefix="cjsh-oils-tools-") as work:
                tool = Path(work) / name
                tool.symlink_to(TOOLS)
                result = subprocess.run([tool, option], input=b"", capture_output=True, check=False)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"unsupported option", result.stderr)


if __name__ == "__main__":
    unittest.main()
