#!/usr/bin/env python3

# test_agent_commands.py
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

"""Validate shared repository agent slash commands and harness symlinks."""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
AGENTS_SKILLS = ROOT / ".agents" / "skills"
CLAUDE_SKILLS = ROOT / ".claude" / "skills"
EXPECTED_COMMANDS = (
    "cjsh-audit",
    "cjsh-ci",
    "cjsh-cleanup",
    "cjsh-conformance",
    "cjsh-coverage",
    "cjsh-fuzz",
    "cjsh-perf",
    "cjsh-test-harness",
)
REPO_PATH_PREFIXES = (
    ".github/",
    "cjsh-core/",
    "cjsh-isocline/",
    "docs/",
    "tests/",
)
STANDALONE_REPO_FILES = (
    "CHANGELOG.md",
    "CMakeLists.txt",
    "CMakePresets.json",
    "CONTRIBUTING.md",
    "README.md",
)
BACKTICK_PATTERN = re.compile(r"`([^`\n]+)`")


def parse_frontmatter(text: str) -> dict[str, str]:
    lines = text.splitlines()
    if len(lines) < 3 or lines[0].strip() != "---":
        raise AssertionError("SKILL.md must start with YAML frontmatter '---'.")
    fields: dict[str, str] = {}
    end_index = None
    for idx in range(1, len(lines)):
        if lines[idx].strip() == "---":
            end_index = idx
            break
        if ":" not in lines[idx]:
            continue
        key, value = lines[idx].split(":", 1)
        fields[key.strip()] = value.strip().strip('"').strip("'")
    if end_index is None:
        raise AssertionError("SKILL.md YAML frontmatter is not terminated.")
    return fields


class AgentCommandTests(unittest.TestCase):
    def test_expected_skills_exist_with_valid_frontmatter(self) -> None:
        self.assertTrue(AGENTS_SKILLS.is_dir(), "Missing .agents/skills directory.")
        discovered = sorted(
            entry.name for entry in AGENTS_SKILLS.iterdir() if entry.is_dir()
        )
        self.assertEqual(discovered, list(EXPECTED_COMMANDS))

        for name in EXPECTED_COMMANDS:
            skill_md = AGENTS_SKILLS / name / "SKILL.md"
            self.assertTrue(skill_md.is_file(), f"Missing {skill_md}")
            text = skill_md.read_text(encoding="utf-8")
            frontmatter = parse_frontmatter(text)
            self.assertEqual(frontmatter.get("name"), name)
            self.assertTrue(frontmatter.get("description"), f"Empty description in {name}")
            self.assertIn(f"/{name}", frontmatter["description"])
            self.assertTrue(frontmatter.get("argument-hint"), f"Missing argument-hint in {name}")

    def test_claude_skills_mirrors_agents_skills(self) -> None:
        self.assertTrue(CLAUDE_SKILLS.exists(), "Missing .claude/skills link or directory.")
        if CLAUDE_SKILLS.is_symlink():
            self.assertEqual(os.readlink(CLAUDE_SKILLS), "../.agents/skills")
            self.assertEqual(CLAUDE_SKILLS.resolve(), AGENTS_SKILLS.resolve())
        for name in EXPECTED_COMMANDS:
            mirror_md = CLAUDE_SKILLS / name / "SKILL.md"
            self.assertTrue(mirror_md.is_file(), f"Missing Claude skill mirror {mirror_md}")
            self.assertEqual(
                mirror_md.read_text(encoding="utf-8"),
                (AGENTS_SKILLS / name / "SKILL.md").read_text(encoding="utf-8"),
            )

    def test_skill_repo_references_exist(self) -> None:
        missing: list[str] = []
        for name in EXPECTED_COMMANDS:
            skill_md = AGENTS_SKILLS / name / "SKILL.md"
            text = skill_md.read_text(encoding="utf-8")
            for token in BACKTICK_PATTERN.findall(text):
                candidate = token.strip()
                if " " in candidate or "*" in candidate or "<" in candidate:
                    continue
                if candidate.startswith(REPO_PATH_PREFIXES) or candidate in STANDALONE_REPO_FILES:
                    target = ROOT / candidate.rstrip("/")
                    if not target.exists():
                        missing.append(f"{name}: {candidate}")
        self.assertEqual(missing, [], f"Stale repository path references: {missing}")

    def test_gitignore_tracks_shared_skills_and_ignores_local_state(self) -> None:
        if not (ROOT / ".git").exists() or not shutil.which("git"):
            self.skipTest("Git checkout is required for .gitignore checks.")

        def is_ignored(rel_path: str) -> bool:
            proc = subprocess.run(
                ["git", "-C", str(ROOT), "check-ignore", "-q", "--no-index", rel_path],
                check=False,
            )
            return proc.returncode == 0

        self.assertFalse(is_ignored(".agents/skills/cjsh-perf/SKILL.md"))
        self.assertFalse(is_ignored(".claude/skills"))
        self.assertTrue(is_ignored(".claude/worktrees/agent-1"))
        self.assertTrue(is_ignored(".claude/settings.local.json"))
        self.assertTrue(is_ignored(".agents/local-notes.md"))
        self.assertTrue(is_ignored("AGENTS.md"))
        self.assertTrue(is_ignored("CLAUDE.md"))


if __name__ == "__main__":
    unittest.main()
