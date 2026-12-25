#!/usr/bin/env python3

# maintenance_audit.py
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

"""Run deterministic dead-code, documentation, CI-profile, and host audits."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
HEADER_ROOTS = ("cjsh-core/src", "cjsh-isocline/src")
CODE_SCAN_ROOTS = ("cjsh-core", "cjsh-isocline", "tests")
CODE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"}
INCLUDE_PATTERN = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)
BUILTIN_REGISTRY_PATTERN = re.compile(
    r"array<BuiltinEntry,\s*(\d+)>\s+kBuiltins\s*=\s*\{\{(.*?)\}\};", re.DOTALL
)
BUILTIN_NAME_PATTERN = re.compile(r'^\s*\{"([^"]+)"', re.MULTILINE)
YAML_KEY_PATTERN = re.compile(r'^"([^"]+)":\s*\[', re.MULTILINE)
CHANGELOG_RELEASE_PATTERN = re.compile(
    r"^## \[([0-9][^\]]*)\] - (\d{4}-\d{2}-\d{2})$", re.MULTILINE
)
MARKDOWN_LINK_PATTERN = re.compile(r"!?\[[^\]]*\]\(([^)]+)\)")
LAST_TEST_TIMING_PATTERN = re.compile(
    r"^\s*\d+/\d+\s+Test\s+#\d+:\s+(\S+)\s+\.+\s+\S+\s+([0-9]+(?:\.[0-9]+)?)\s+sec"
)
DOC_FILES = (
    "README.md",
    "CONTRIBUTING.md",
    "tests/README.md",
    "cjsh-core/README.md",
    "cjsh-isocline/README.md",
    ".github/maintenance/ROUTINES.md",
)


def audit_dead_code(root: Path) -> dict[str, Any]:
    included_names: set[str] = set()
    included_paths: set[str] = set()
    for scan_dir in CODE_SCAN_ROOTS:
        base = root / scan_dir
        if not base.is_dir():
            continue
        for path in base.rglob("*"):
            if not path.is_file() or path.suffix not in CODE_SUFFIXES:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            for target in INCLUDE_PATTERN.findall(text):
                normalized = target.replace("\\", "/")
                included_paths.add(normalized)
                included_names.add(Path(normalized).name)

    orphan_headers: list[str] = []
    for header_root in HEADER_ROOTS:
        base = root / header_root
        if not base.is_dir():
            continue
        for header in sorted(base.rglob("*.h")):
            rel = header.relative_to(root).as_posix()
            if header.name not in included_names and not any(
                rel.endswith(inc) for inc in included_paths
            ):
                orphan_headers.append(rel)

    unreferenced_shell_helpers: list[str] = []
    shell_dir = root / "tests/shell"
    if shell_dir.is_dir():
        shell_texts = [
            p.read_text(encoding="utf-8", errors="replace")
            for p in shell_dir.glob("test_*.sh")
        ]
        all_shell_body = "\n".join(shell_texts)
        for helper in sorted(shell_dir.glob("*.sh")):
            if helper.name.startswith("test_"):
                continue
            if helper.name not in all_shell_body:
                unreferenced_shell_helpers.append(helper.relative_to(root).as_posix())

    known_crashes_path = root / "tests/conformance/baseline/known-crashes.txt"
    duplicate_known_crashes: list[str] = []
    known_crash_count = 0
    if known_crashes_path.is_file():
        seen: set[str] = set()
        for raw_line in known_crashes_path.read_text(
            encoding="utf-8", errors="replace"
        ).splitlines():
            entry = raw_line.strip()
            if not entry or entry.startswith("#"):
                continue
            known_crash_count += 1
            if entry in seen:
                duplicate_known_crashes.append(entry)
            seen.add(entry)

    findings = (
        [f"Orphan header: {item}" for item in orphan_headers]
        + [f"Unreferenced shell helper: {item}" for item in unreferenced_shell_helpers]
        + [f"Duplicate known-crash entry: {item}" for item in duplicate_known_crashes]
    )
    return {
        "orphan_headers": orphan_headers,
        "unreferenced_shell_helpers": unreferenced_shell_helpers,
        "known_crash_count": known_crash_count,
        "duplicate_known_crashes": duplicate_known_crashes,
        "findings": findings,
    }


def strip_fenced_code_blocks(text: str) -> list[tuple[int, str]]:
    kept: list[tuple[int, str]] = []
    in_fence = False
    for line_number, line in enumerate(text.splitlines(), 1):
        stripped = line.lstrip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            in_fence = not in_fence
            continue
        if not in_fence:
            kept.append((line_number, line))
    return kept


def audit_docs(root: Path) -> dict[str, Any]:
    missing_builtin_examples: list[str] = []
    extra_builtin_examples: list[str] = []
    builtin_cpp = root / "cjsh-core/src/builtin/builtin.cpp"
    examples_yml = root / "docs/hooks/builtin-examples.yml"
    if builtin_cpp.is_file() and examples_yml.is_file():
        source = builtin_cpp.read_text(encoding="utf-8", errors="replace")
        match = BUILTIN_REGISTRY_PATTERN.search(source)
        if match:
            registered = set(BUILTIN_NAME_PATTERN.findall(match.group(2)))
            documented = set(
                YAML_KEY_PATTERN.findall(
                    examples_yml.read_text(encoding="utf-8", errors="replace")
                )
            )
            missing_builtin_examples = sorted(registered - documented)
            extra_builtin_examples = sorted(documented - registered)

    markdown_paths: list[Path] = []
    for rel in DOC_FILES:
        candidate = root / rel
        if candidate.is_file():
            markdown_paths.append(candidate)
    docs_src = root / "docs/src"
    if docs_src.is_dir():
        markdown_paths.extend(sorted(docs_src.rglob("*.md")))

    broken_links: list[str] = []
    for md_path in markdown_paths:
        text = md_path.read_text(encoding="utf-8", errors="replace")
        for line_number, line in strip_fenced_code_blocks(text):
            for raw_target in MARKDOWN_LINK_PATTERN.findall(line):
                target = raw_target.strip().split()[0].strip("<>")
                if (
                    not target
                    or target.startswith("#")
                    or "://" in target
                    or target.startswith("mailto:")
                ):
                    continue
                path_part = target.split("#", 1)[0].split("?", 1)[0]
                if not path_part:
                    continue
                resolved = (md_path.parent / path_part).resolve()
                if not resolved.exists():
                    broken_links.append(
                        f"{md_path.relative_to(root).as_posix()}:{line_number}: {target}"
                    )

    changelog_ok = True
    changelog_path = root / "CHANGELOG.md"
    if changelog_path.is_file():
        changelog_ok = bool(
            CHANGELOG_RELEASE_PATTERN.search(
                changelog_path.read_text(encoding="utf-8", errors="replace")
            )
        )

    findings = (
        [f"Missing builtin example: {name}" for name in missing_builtin_examples]
        + [f"Extra builtin example: {name}" for name in extra_builtin_examples]
        + [f"Broken relative doc link: {item}" for item in broken_links]
    )
    if not changelog_ok:
        findings.append("CHANGELOG.md lacks a dated release heading.")

    return {
        "missing_builtin_examples": missing_builtin_examples,
        "extra_builtin_examples": extra_builtin_examples,
        "broken_links": broken_links,
        "changelog_has_release_heading": changelog_ok,
        "findings": findings,
    }


def parse_ctest_timings(build_dir: Path) -> list[tuple[str, float]]:
    cost_file = build_dir / "Testing/Temporary/CTestCostData.txt"
    timings: dict[str, float] = {}
    if cost_file.is_file():
        for raw_line in cost_file.read_text(
            encoding="utf-8", errors="replace"
        ).splitlines():
            parts = raw_line.split()
            if len(parts) >= 3 and parts[0] != "---":
                try:
                    timings[parts[0]] = float(parts[2])
                except ValueError:
                    continue
    last_log = build_dir / "Testing/Temporary/LastTest.log"
    if not timings and last_log.is_file():
        for raw_line in last_log.read_text(
            encoding="utf-8", errors="replace"
        ).splitlines():
            match = LAST_TEST_TIMING_PATTERN.match(raw_line)
            if match:
                timings[match.group(1)] = float(match.group(2))
    return sorted(timings.items(), key=lambda pair: (-pair[1], pair[0]))


def audit_ci_profile(build_dir: Path, top_n: int = 15) -> dict[str, Any]:
    timings = parse_ctest_timings(build_dir)
    total_seconds = round(sum(seconds for _, seconds in timings), 2)
    return {
        "build_dir": str(build_dir),
        "suite_count": len(timings),
        "total_suite_seconds": total_seconds,
        "slowest": [
            {"name": name, "seconds": round(seconds, 2)}
            for name, seconds in timings[:top_n]
        ],
        "findings": [],
    }


def audit_host(root: Path) -> dict[str, Any]:
    usage = shutil.disk_usage(root)
    free_percent = round(100.0 * usage.free / usage.total, 1) if usage.total else 0.0
    free_gib = round(usage.free / (1024**3), 2)

    worktree_count = 0
    if shutil.which("git"):
        proc = subprocess.run(
            ["git", "-C", str(root), "worktree", "list", "--porcelain"],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode == 0:
            worktree_count = sum(
                1 for line in proc.stdout.splitlines() if line.startswith("worktree ")
            )

    ccache_summary = "unavailable"
    if shutil.which("ccache"):
        proc = subprocess.run(
            ["ccache", "-s"], capture_output=True, text=True, check=False
        )
        if proc.returncode == 0:
            for line in proc.stdout.splitlines():
                if line.strip().startswith("Hits:"):
                    ccache_summary = line.strip()
                    break

    findings: list[str] = []
    if free_percent < 10.0:
        findings.append(f"Low disk headroom: {free_gib} GiB free ({free_percent}%).")
    if worktree_count > 12:
        findings.append(f"High worktree count: {worktree_count} Git worktrees active.")

    return {
        "disk_free_gib": free_gib,
        "disk_free_percent": free_percent,
        "worktree_count": worktree_count,
        "ccache_hits": ccache_summary,
        "findings": findings,
    }


def format_markdown(report: dict[str, Any]) -> str:
    lines = ["## Maintenance audit report", ""]
    if "dead_code" in report:
        dc = report["dead_code"]
        lines.append("### Dead code and baseline hygiene")
        lines.append(f"- Orphan headers: {len(dc['orphan_headers'])}")
        lines.append(
            f"- Unreferenced shell helpers: {len(dc['unreferenced_shell_helpers'])}"
        )
        lines.append(f"- Known crash-matrix entries: {dc['known_crash_count']}")
        for item in dc["findings"]:
            lines.append(f"- Finding: {item}")
        lines.append("")
    if "docs" in report:
        docs = report["docs"]
        lines.append("### Documentation sync")
        lines.append(
            f"- Missing builtin examples: {len(docs['missing_builtin_examples'])}"
        )
        lines.append(f"- Extra builtin examples: {len(docs['extra_builtin_examples'])}")
        lines.append(f"- Broken relative links: {len(docs['broken_links'])}")
        lines.append(
            f"- Dated changelog heading present: {docs['changelog_has_release_heading']}"
        )
        for item in docs["findings"]:
            lines.append(f"- Finding: {item}")
        lines.append("")
    if "ci_profile" in report:
        prof = report["ci_profile"]
        lines.append("### Slowest CTest suites")
        lines.append(
            f"- Suites profiled: {prof['suite_count']} "
            f"(total {prof['total_suite_seconds']}s across workers)"
        )
        if prof["slowest"]:
            lines.append("")
            lines.append("| Suite | Seconds |")
            lines.append("| --- | ---: |")
            for row in prof["slowest"]:
                lines.append(f"| `{row['name']}` | {row['seconds']:.2f} |")
        lines.append("")
    if "host" in report:
        host = report["host"]
        lines.append("### Host multi-agent health")
        lines.append(
            f"- Disk free: {host['disk_free_gib']} GiB ({host['disk_free_percent']}%)"
        )
        lines.append(f"- Git worktrees: {host['worktree_count']}")
        lines.append(f"- Compiler cache: {host['ccache_hits']}")
        for item in host["findings"]:
            lines.append(f"- Finding: {item}")
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--build-dir", type=Path, default=None)
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--dead-code", action="store_true")
    parser.add_argument("--docs", action="store_true")
    parser.add_argument("--ci-profile", action="store_true")
    parser.add_argument("--host", action="store_true")
    parser.add_argument("--top", type=int, default=15)
    parser.add_argument(
        "--format", choices=("text", "markdown", "json"), default="markdown"
    )
    parser.add_argument("--fail-on-findings", action="store_true")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    build_dir = (args.build_dir or (root / "build/release")).resolve()
    selected_any = args.dead_code or args.docs or args.ci_profile or args.host
    run_all = args.all or not selected_any

    report: dict[str, Any] = {}
    if run_all or args.dead_code:
        report["dead_code"] = audit_dead_code(root)
    if run_all or args.docs:
        report["docs"] = audit_docs(root)
    if run_all or args.ci_profile:
        report["ci_profile"] = audit_ci_profile(build_dir, top_n=args.top)
    if run_all or args.host:
        report["host"] = audit_host(root)

    if args.format == "json":
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(format_markdown(report), end="")

    if args.fail_on_findings:
        findings = [
            finding
            for section in report.values()
            if isinstance(section, dict)
            for finding in section.get("findings", [])
        ]
        if findings:
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
