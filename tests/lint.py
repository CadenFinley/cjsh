#!/usr/bin/env python3

# lint.py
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

"""Check C/C++ formatting and static analysis without modifying source files."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE_ROOTS = ("cjsh-core", "cjsh-isocline", "tests")
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx"}
HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx"}
# These implementation fragments require their owner's private types and macros.
# Analyze them through that translation unit, not as independent C programs.
INCLUDED_SOURCES = {
    "cjsh-isocline/src/edit/editline_help.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_menu.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_history.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_command_palette.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_custom_menu.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_completion.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_layout.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_spell.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_prompt.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_refresh.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_ops.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_vi.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_mouse.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_loop.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/editline_api.c": "cjsh-isocline/src/edit/editline.c",
    "cjsh-isocline/src/edit/history_search.c": "cjsh-isocline/src/edit/history.c",
    "cjsh-isocline/src/edit/history_file.c": "cjsh-isocline/src/edit/history.c",
    "cjsh-isocline/src/terminal/bbcode_colors.c": "cjsh-isocline/src/terminal/bbcode.c",
    "cjsh-isocline/src/terminal/term_color.c": "cjsh-isocline/src/terminal/term.c",
}
INCLUDE = re.compile(r"^[ \t]*#[ \t]*(?:include|include_next|import)\b[ \t]*(.?)(.*)$", re.MULTILINE)
HAS_INCLUDE = re.compile(r"__has_include(?:_next)?\s*\(\s*[\"<]([^\">]+)[\">]")
SEARCH_FLAGS = ("-iquote", "-isystem", "-idirafter", "-I")
FORCED_FLAGS = ("-include", "-imacros")
CONFIG_NAMES = (".clang-format", "_clang-format")
# These variables change how the tools find headers and SDKs.
TOOL_ENVIRONMENT = (
    "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH",
    "SDKROOT", "DEVELOPER_DIR", "MACOSX_DEPLOYMENT_TARGET",
)
# A deferral marker records a defect that the change did not correct.
DEFERRAL = re.compile(r"\b(?i:todo|fixme|shortcut|ponytail)\s*:|\b(?:TODO|FIXME)\b")
# A file-name header is a comment line near the start that contains only a file name.
# C and C++ headers put the name on the line after "/*".
NAME_HEADER_SUFFIXES = SOURCE_SUFFIXES | HEADER_SUFFIXES | {".py", ".sh"}
NAME_HEADER = re.compile(
    r"^(?:#|//|/\*|\*)?\s*([\w.+-]+(?:"
    + "|".join(re.escape(suffix) for suffix in sorted(NAME_HEADER_SUFFIXES))
    + r"))\s*$"
)


def discover_files(root: Path) -> list[Path]:
    return sorted(
        path.resolve()
        for directory in SOURCE_ROOTS
        for path in (root / directory).rglob("*")
        if path.is_file() and path.suffix in SOURCE_SUFFIXES | HEADER_SUFFIXES
    )


def load_database(build_dir: Path, files: list[Path]) -> dict[Path, dict]:
    database = build_dir / "compile_commands.json"
    if not database.is_file():
        raise ValueError(
            f"Missing {database}; run cmake --preset release first "
            "(CJSH_BUILD_TESTS and CJSH_GENERATE_COMPILE_COMMANDS must be ON)."
        )
    entries = json.loads(database.read_text(encoding="utf-8"))
    if not isinstance(entries, list) or not entries:
        raise ValueError(f"Empty or invalid compilation database: {database}")
    wanted = set(files)
    commands = {}
    for entry in entries:
        directory = Path(entry["directory"])
        if not directory.is_absolute():
            directory = build_dir / directory
        directory = directory.resolve()
        source = (directory / entry["file"]).resolve()
        if source not in wanted:
            continue
        arguments = entry.get("arguments")
        if arguments is None:
            arguments = shlex.split(entry["command"])
        if not isinstance(arguments, list) or not arguments or not all(
            isinstance(arg, str) for arg in arguments
        ):
            raise ValueError(f"Invalid compile arguments for {source}")
        normalized = {
            "directory": str(directory),
            "file": str(source),
            "arguments": list(arguments),
        }
        if source in commands and commands[source] != normalized:
            raise ValueError(f"Multiple compile commands for {source}; use a single-config build.")
        commands[source] = normalized
    return commands


def verify_source_coverage(root: Path, files: list[Path], commands: dict[Path, dict]) -> None:
    missing = []
    for source in files:
        if source.suffix not in SOURCE_SUFFIXES or source in commands:
            continue
        owner_name = INCLUDED_SOURCES.get(source.relative_to(root).as_posix())
        owner = (root / owner_name).resolve() if owner_name else None
        if owner in commands:
            includes = re.findall(r'^\s*#\s*include\s+"([^"]+)"', owner.read_text(), re.MULTILINE)
            if any((owner.parent / name).resolve() == source for name in includes):
                continue
        missing.append(str(source.relative_to(root)))
    if missing:
        raise ValueError(
            "Sources missing from compilation database (reconfigure with tests enabled):\n  "
            + "\n  ".join(missing)
        )


def header_command(header: Path, commands: dict[Path, dict], root: Path) -> dict:
    # Isocline headers and their test headers use the C build; other headers use C++.
    use_c = any(header.is_relative_to(root / directory)
                for directory in ("cjsh-isocline", "tests/isocline"))
    candidates = [
        source for source in commands
        if (source.suffix == ".c") == use_c and source.suffix in SOURCE_SUFFIXES
    ]
    if not candidates:
        raise ValueError(f"No {'C' if use_c else 'C++'} compile command for {header}")
    source = max(
        sorted(candidates),
        key=lambda path: (
            path.with_suffix("") == header.with_suffix(""),
            len(Path(os.path.commonpath([path.parent, header.parent])).parts),
        ),
    )
    entry = commands[source]
    arguments = [entry["arguments"][0]]
    skip_next = False
    for arg in entry["arguments"][1:]:
        if skip_next:
            skip_next = False
            continue
        if arg in {"-o", "-MF", "-MT", "-MQ", "-x"}:
            skip_next = True
        elif arg in {"-c", "-MD", "-MMD", "-MP"}:
            continue
        elif not arg.startswith("-") and (Path(entry["directory"]) / arg).resolve() == source:
            continue
        else:
            arguments.append(arg)
    arguments.extend(["-x", "c-header" if use_c else "c++-header", str(header)])
    return {"directory": entry["directory"], "file": str(header), "arguments": arguments}


def add_macos_sdk(commands: dict[Path, dict]) -> None:
    if platform.system() != "Darwin":
        return
    result = subprocess.run(
        ["xcrun", "--sdk", "macosx", "--show-sdk-path"],
        check=True, capture_output=True, text=True, timeout=30,
    )
    default_sdk = result.stdout.strip()
    for source, entry in commands.items():
        args = entry["arguments"]
        sdk = default_sdk
        for index, arg in enumerate(args):
            if arg in {"-isysroot", "--sysroot"}:
                sdk = args[index + 1]
                break
            if arg.startswith("--sysroot="):
                sdk = arg.split("=", 1)[1]
                break
        else:
            args.extend(["-isysroot", sdk])
        # Homebrew LLVM does not always discover Apple's libc++ headers when
        # CMake's compiler is AppleClang. Keep the configured SDK authoritative.
        cxx = source.suffix in {".cc", ".cpp", ".cxx"} or "c++-header" in args
        if cxx:
            include_dir = Path(sdk) / "usr/include/c++/v1"
            if not include_dir.is_dir():
                raise ValueError(f"Cannot find libc++ headers in SDK: {include_dir}")
            args.extend(["-isystem", str(include_dir)])


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def flag_values(arguments: list[str], flags: tuple[str, ...]) -> list[str]:
    values = []
    for index, arg in enumerate(arguments):
        for flag in flags:
            if arg == flag and index + 1 < len(arguments):
                values.append(arguments[index + 1])
            elif arg.startswith(flag) and arg != flag:
                values.append(arg[len(flag):])
    return values


class Dependencies:
    """Find the project files that a translation unit can read.

    The scan follows every include line, including lines in inactive
    preprocessor branches. It tries each search directory, not only the first
    match. Thus it can find more files than the compiler reads, but never fewer.
    """

    def __init__(self, roots: list[Path]):
        self.roots = roots
        self.scanned: dict[Path, tuple[str, list[str]] | None] = {}
        self.found: dict[Path, bool] = {}
        self.neighbors: dict[tuple[Path, tuple[Path, ...]], list[Path]] = {}

    def scan(self, path: Path) -> tuple[str, list[str]] | None:
        if path not in self.scanned:
            data = path.read_bytes()
            text = data.decode("utf-8", errors="replace")
            names = []
            result: tuple[str, list[str]] | None = (digest(data), names)
            for opener, rest in INCLUDE.findall(text):
                closer = {'"': '"', "<": ">"}.get(opener)
                if closer is None or closer not in rest:
                    # A macro names this include. Text alone cannot show the file.
                    result = None
                    break
                names.append(rest.split(closer, 1)[0])
            if result is not None:
                names.extend(HAS_INCLUDE.findall(text))
            self.scanned[path] = result
        return self.scanned[path]

    def is_project_file(self, path: Path) -> bool:
        if path not in self.found:
            self.found[path] = path.is_file() and any(path.is_relative_to(root) for root in self.roots)
        return self.found[path]

    def files(self, entry: dict) -> dict[str, str] | None:
        """Return a content digest for each project file, or None if the scan is incomplete."""
        directory = Path(entry["directory"])
        arguments = entry["arguments"]
        search = [(directory / value).resolve() for value in flag_values(arguments, SEARCH_FLAGS)]
        pending = [Path(entry["file"])]
        pending += [(directory / value).resolve() for value in flag_values(arguments, FORCED_FLAGS)]
        result = {}
        while pending:
            path = pending.pop()
            if str(path) in result:
                continue
            if not path.is_file():
                result[str(path)] = "missing"
                continue
            scanned = self.scan(path)
            if scanned is None:
                return None
            result[str(path)] = scanned[0]
            pending.extend(self.includes(path, tuple(search)))
        return result

    def includes(self, path: Path, search: tuple[Path, ...]) -> list[Path]:
        key = (path, search)
        if key not in self.neighbors:
            names = self.scan(path)[1]
            self.neighbors[key] = [
                candidate for name in names for base in (path.parent, *search)
                if self.is_project_file(candidate := Path(os.path.normpath(base / name)))
            ]
        return self.neighbors[key]


def config_files(path: Path, names: tuple[str, ...]) -> dict[str, str]:
    found = {}
    for directory in (path.parent, *path.parent.parents):
        for name in names:
            config = directory / name
            if config.is_file():
                found[str(config)] = digest(config.read_bytes())
    return found


def tool_version(tool: str) -> str | None:
    try:
        result = subprocess.run([tool, "--version"], capture_output=True, text=True,
                                errors="replace", timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    return result.stdout + result.stderr if result.returncode == 0 else None


def sdk_versions(arguments: list[str]) -> dict[str, str]:
    versions = {}
    for value in flag_values(arguments, ("-isysroot", "--sysroot")):
        sdk = value.removeprefix("=")
        settings = Path(sdk) / "SDKSettings.json"
        versions[os.path.realpath(sdk)] = (
            digest(settings.read_bytes()) if settings.is_file() else "unknown"
        )
    return versions


def cache_key(label: str, command: list[str], files: dict[str, str] | None,
              configs: dict[str, str], extra: object = None) -> str | None:
    """Hash every input that can change the result of one check, or return None."""
    if files is None:
        return None
    return digest(json.dumps({
        "label": label,
        "script": digest(Path(__file__).read_bytes()),
        "command": command,
        "files": files,
        "configs": configs,
        "environment": {name: os.environ.get(name) for name in TOOL_ENVIRONMENT},
        "extra": extra,
    }, sort_keys=True).encode())


def load_cache(cache_file: Path) -> dict[str, str]:
    try:
        stored = json.loads(cache_file.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return stored if isinstance(stored, dict) else {}


def save_cache(cache_file: Path, passed: dict[str, str]) -> None:
    cache_file.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile("w", dir=cache_file.parent, delete=False,
                                     encoding="utf-8") as temporary:
        json.dump(passed, temporary, sort_keys=True)
    os.replace(temporary.name, cache_file)


def check_deferrals(files: list[Path]) -> bool:
    found = [
        f"{path.relative_to(ROOT)}:{number}: {line.strip()}"
        for path in files
        for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1)
        if DEFERRAL.search(line)
    ]
    if found:
        print("\nFAIL deferral markers:\n" + "\n".join(found) +
              "\nDo not defer work in a comment. Implement the complete behavior. Then delete the marker.",
              flush=True)
    return not found


def check_name_headers(root: Path) -> bool:
    found = []
    for directory in SOURCE_ROOTS:
        for path in sorted((root / directory).rglob("*")):
            if not path.is_file() or path.suffix not in NAME_HEADER_SUFFIXES:
                continue
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()[:5]
            names = [match.group(1) for match in map(NAME_HEADER.match, lines) if match]
            if names and names[0] != path.name:
                found.append(f"{path.relative_to(root)}: header names {names[0]}")
    if found:
        print("\nFAIL file-name headers:\n" + "\n".join(found) +
              "\nMake the header comment name its own file.", flush=True)
    return not found


def check_one(command: list[str], timeout: int) -> tuple[bool, str]:
    try:
        result = subprocess.run(
            command, cwd=ROOT, capture_output=True, text=True, errors="replace", timeout=timeout,
        )
        return result.returncode == 0, result.stdout + result.stderr
    except (OSError, subprocess.TimeoutExpired) as error:
        return False, str(error)


def run_checks(label: str, tasks: list[tuple[Path, list[str]]], jobs: int, timeout: int,
               cache_file: Path | None = None, keys: dict[Path, str | None] | None = None) -> bool:
    """Run each task. Skip a task if the cache holds a pass for its key.

    The cache stores only passes. A failed or uncached task always runs again.
    """
    keys = keys or {}
    stored = load_cache(cache_file) if cache_file else {}
    passed = {
        str(path): keys[path] for path, _ in tasks
        if keys.get(path) is not None and stored.get(str(path)) == keys[path]
    }
    pending_tasks = [(path, command) for path, command in tasks if str(path) not in passed]
    failures = 0
    cached = f", {len(passed)} passed before with the same inputs" if passed else ""
    print(f"{label}: checking {len(pending_tasks)} files with {jobs} workers{cached}", flush=True)
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        pending = {pool.submit(check_one, command, timeout): path for path, command in pending_tasks}
        for index, future in enumerate(as_completed(pending), 1):
            path = pending[future]
            ok, output = future.result()
            if not ok:
                failures += 1
                print(f"\nFAIL {label}: {path.relative_to(ROOT)}\n{output}", flush=True)
            elif keys.get(path) is not None:
                passed[str(path)] = keys[path]
            if index % 50 == 0:
                print(f"{label}: {index}/{len(pending_tasks)} complete", flush=True)
    if cache_file:
        save_cache(cache_file, passed)
    print(f"{label}: {len(tasks)} checked, {failures} failed", flush=True)
    return failures == 0


def positive_int(value: str) -> int:
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/release")
    parser.add_argument("--jobs", type=positive_int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--timeout", type=positive_int, default=300, help="seconds per file")
    parser.add_argument("--clang-format", default="clang-format")
    parser.add_argument("--clang-tidy", default="clang-tidy")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--format-only", action="store_true")
    mode.add_argument("--tidy-only", action="store_true")
    parser.add_argument("--no-cache", action="store_true",
                        help="check every file again and do not store passes")
    args = parser.parse_args(argv)
    use_cache = not args.no_cache and not os.environ.get("CJSH_LINT_NO_CACHE")
    cache_dir = args.build_dir.resolve() / "lint-cache"
    try:
        files = discover_files(ROOT)
        if not files:
            raise ValueError("No C/C++ files found")
        tools = {}
        for name, executable, enabled in (
            ("format", args.clang_format, not args.tidy_only),
            ("tidy", args.clang_tidy, not args.format_only),
        ):
            if enabled:
                tools[name] = shutil.which(executable)
                if tools[name] is None:
                    raise ValueError(f"Cannot find {executable}; install LLVM or use --clang-{name}.")
        commands = {}
        if "tidy" in tools:
            commands = load_database(args.build_dir.resolve(), files)
            verify_source_coverage(ROOT, files, commands)
            headers = {
                header: header_command(header, commands, ROOT)
                for header in files if header.suffix in HEADER_SUFFIXES
            }
            commands.update(headers)
            add_macos_sdk(commands)
        passed = check_deferrals(files) & check_name_headers(ROOT)
        if "format" in tools:
            tasks = [
                (path, [tools["format"], "--dry-run", "--Werror", "--style=file", str(path)])
                for path in files
            ]
            cache = {}
            version = tool_version(tools["format"]) if use_cache else None
            if version is not None:
                cache = {
                    "cache_file": cache_dir / "clang-format.json",
                    "keys": {
                        path: cache_key("clang-format", command, {str(path): digest(path.read_bytes())},
                                        config_files(path, CONFIG_NAMES), version)
                        for path, command in tasks
                    },
                }
            passed = run_checks("clang-format", tasks, args.jobs, args.timeout, **cache) and passed
        if "tidy" in tools:
            # Do not modify the real compilation database. Headers need their own
            # language/flags; included .c fragments are checked through owners.
            with tempfile.TemporaryDirectory(prefix="cjsh-lint-") as temporary:
                database = Path(temporary) / "compile_commands.json"
                database.write_text(json.dumps(list(commands.values())), encoding="utf-8")
                tasks = [
                    (path, [tools["tidy"], "-p", temporary, "--warnings-as-errors=*",
                            f"--config-file={ROOT / '.clang-tidy'}", str(path)])
                    for path in sorted(commands)
                ]
                cache = {}
                version = tool_version(tools["tidy"]) if use_cache else None
                if version is not None:
                    dependencies = Dependencies([ROOT, args.build_dir.resolve()])
                    tidy_config = {str(ROOT / ".clang-tidy"): digest(
                        (ROOT / ".clang-tidy").read_bytes()) if (ROOT / ".clang-tidy").is_file() else "missing"}
                    cache = {
                        "cache_file": cache_dir / "clang-tidy.json",
                        "keys": {
                            path: cache_key(
                                "clang-tidy",
                                ["<database>" if arg == temporary else arg for arg in command],
                                dependencies.files(commands[path]),
                                tidy_config | config_files(path, CONFIG_NAMES),
                                [version, commands[path], sdk_versions(commands[path]["arguments"])],
                            )
                            for path, command in tasks
                        },
                    }
                passed = run_checks("clang-tidy", tasks, args.jobs, args.timeout, **cache) and passed
        return 0 if passed else 1
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        print(f"lint: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
