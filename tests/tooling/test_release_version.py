#!/usr/bin/env python3

# test_release_version.py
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

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
VERSION_MODULE = ROOT / "cmake/CJSHVersion.cmake"


class ReleaseVersionTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="cjsh version tests ")
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        (self.directory / "cmake").mkdir()
        shutil.copyfile(VERSION_MODULE, self.directory / "cmake/CJSHVersion.cmake")
        self.probe = self.directory / "probe.cmake"
        self.probe.write_text(
            'include("${CMAKE_CURRENT_LIST_DIR}/cmake/CJSHVersion.cmake")\n'
            "cjsh_resolve_version()\n"
            'message("RESULT=${CJSH_VERSION};${CJSH_PRE_RELEASE}")\n',
            encoding="utf-8",
        )
        self.git("init", "-q", "-b", "main")
        self.git("config", "user.name", "Release Test")
        self.git("config", "user.email", "release-test@example.invalid")
        self.git("config", "commit.gpgsign", "false")
        self.git("config", "tag.gpgsign", "false")
        self.commit("initial")

    def git(self, *args):
        return subprocess.run(
            ["git", "-C", str(self.directory), *args],
            text=True, capture_output=True, check=True, timeout=30,
        )

    def commit(self, name):
        (self.directory / "history").write_text(name, encoding="utf-8")
        self.git("add", "history")
        self.git("commit", "-qm", name)

    def resolve(self, release_tag=None, no_git=False):
        env = dict(os.environ)
        env.pop("CJSH_RELEASE_TAG", None)
        if release_tag is not None:
            env["CJSH_RELEASE_TAG"] = release_tag
        if no_git:
            shutil.rmtree(self.directory / ".git")
        return subprocess.run(
            ["cmake", "-P", str(self.probe)], cwd=self.directory, env=env,
            text=True, capture_output=True, timeout=30,
        )

    def assert_version(self, result, version, prerelease):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f"RESULT={version};{prerelease}", result.stderr.splitlines())

    def test_no_git_uses_fallback_version(self):
        self.assert_version(self.resolve(no_git=True), "", "ON")
        result = subprocess.run(
            ["cmake", "-P", str(self.directory / "cmake/CJSHVersion.cmake")],
            cwd=self.directory, text=True, capture_output=True, timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.strip(), "dev")

    def test_archive_version(self):
        shutil.rmtree(self.directory / ".git")
        for content in ("9.8.7", "9.8.7\n"):
            with self.subTest(content=content):
                (self.directory / "VERSION").write_text(content, encoding="utf-8")
                self.assert_version(self.resolve(), "9.8.7", "OFF")
                version = subprocess.check_output(
                    ["cmake", "-P", "cmake/CJSHVersion.cmake"], cwd=self.directory, text=True,
                )
                self.assertEqual(version.strip(), "9.8.7")

    def test_invalid_archive_version(self):
        shutil.rmtree(self.directory / ".git")
        for content in ("", " ", "v1.2.3", "1.02.3", "1.2", "1.2.3-rc1",
                        "1.2.3\n4.5.6", "1.2.3\n\n", "1.2.3\0bad"):
            with self.subTest(content=content):
                (self.directory / "VERSION").write_text(content, encoding="utf-8")
                result = self.resolve()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("VERSION", result.stderr)

    def test_checkout_ignores_archive_version(self):
        (self.directory / "VERSION").write_text("9.8.7", encoding="utf-8")
        self.assert_version(self.resolve(), "", "ON")
        self.git("tag", "v1.2.3")
        self.assert_version(self.resolve(), "1.2.3", "OFF")
        self.commit("next")
        self.assert_version(self.resolve(), "1.2.4", "ON")
        self.assertNotEqual(self.resolve("v1.2.3").returncode, 0)

    def source_archive(self, tag, output):
        return subprocess.run(
            ["sh", str(ROOT / ".github/scripts/create-source-archive.sh"), tag, output],
            cwd=self.directory, text=True, capture_output=True, timeout=30,
        )

    def test_source_archive_uses_tagged_tree(self):
        with tempfile.TemporaryDirectory() as output:
            (self.directory / "link").symlink_to("history")
            self.probe.chmod(0o755)
            self.git("add", "link", "probe.cmake", "cmake")
            self.commit("tagged")
            self.git("tag", "-a", "v9.8.7", "-m", "test")
            (self.directory / "history").write_text("dirty", encoding="utf-8")
            status = self.git("status", "--porcelain").stdout
            archive = Path(output) / "cjsh-v9.8.7-source.tar.gz"
            result = self.source_archive("v9.8.7", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            data = archive.read_bytes()
            with tarfile.open(archive) as package:
                self.assertEqual(package.extractfile("cjsh-9.8.7/VERSION").read().strip(), b"9.8.7")
                self.assertEqual(package.extractfile("cjsh-9.8.7/history").read(), b"tagged")
                self.assertEqual(package.getmember("cjsh-9.8.7/link").linkname, "history")
                self.assertTrue(package.getmember("cjsh-9.8.7/probe.cmake").mode & 0o111)
            self.assertEqual(self.source_archive("v9.8.7", output).returncode, 0)
            self.assertEqual(archive.read_bytes(), data)
            self.assertEqual(self.git("status", "--porcelain").stdout, status)
            self.commit("next")
            self.assertNotEqual(self.source_archive("v9.8.7", output).returncode, 0)
            self.assertNotEqual(self.source_archive("", output).returncode, 0)

    def test_stable_tag_sets_numeric_version(self):
        self.git("tag", "-a", "v2.0.9", "-m", "v2.0.9")
        self.assert_version(self.resolve(), "2.0.9", "OFF")

    def test_untagged_build_increments_latest_stable_patch(self):
        self.git("tag", "v2.0.9")
        self.commit("next")
        self.git("tag", "v2.0.8")
        self.commit("latest")
        self.git("tag", "v9.0.0-rc1")
        self.assert_version(self.resolve(), "2.0.10", "ON")

    def test_explicit_tag_selects_one_of_multiple_exact_tags(self):
        self.git("tag", "v2.0.9")
        self.git("tag", "v2.1.0")
        self.assert_version(self.resolve(), "2.1.0", "OFF")
        self.assert_version(self.resolve("v2.0.9"), "2.0.9", "OFF")

    def test_explicit_tag_must_point_to_head(self):
        self.git("tag", "v2.0.9")
        self.commit("next")
        self.assertNotEqual(self.resolve("v2.0.9").returncode, 0)

    def test_explicit_unrelated_tag_is_rejected(self):
        self.git("checkout", "--orphan", "other")
        self.commit("unrelated")
        self.git("tag", "v2.0.9")
        self.git("checkout", "-q", "main")
        self.assert_version(self.resolve(), "", "ON")
        self.assertNotEqual(self.resolve("v2.0.9").returncode, 0)


if __name__ == "__main__":
    unittest.main()
