<!--
  CONTRIBUTING.md

  This file is part of cjsh, CJ's Shell

  MIT License

  Copyright (c) 2026 Caden Finley

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
-->

# Contributing to CJ's Shell

Thanks for contributing to `cjsh`. The most useful pull requests are focused, tested locally, and accompanied by the documentation updates needed to explain behavior changes.

## Before You Start

- Search existing issues and pull requests before starting duplicate work.
- Open an issue before large behavioral changes, wide refactors, or compatibility-impacting work.
- Keep feature work, refactors, and formatting-only changes in separate pull requests when possible.
- Base pull requests on `master`.

## Tooling

You will need:

- C compiler
- C++ compiler
- CMake 3.25 or newer
- Ninja
- Python 3.10 or newer for lint tooling and parts of the test suite
- LLVM 23's `clang-format` and `clang-tidy` for the CI formatting and analysis baseline

## Build

From the repository root:

```bash
git clone https://github.com/CadenFinley/cjsh && cd cjsh
cmake --preset release
cmake --build --preset release --parallel
```

Useful presets:

- `release`: optimized default build
- `debug`: debug build with AddressSanitizer enabled
- `minimal`: size-focused release profile
- `relwithdebinfo`: optimized build with symbols
- `minsizerel`: CMake `MinSizeRel` profile

List presets with `cmake --list-presets`.

## Local Verification

Run `bash tests/ci.sh` from the repository root for the release build, tooling tests, lint, and CTest.
The script checks `PATH` for `clang-format` and `clang-tidy` from LLVM 23. If necessary, it checks Homebrew for `llvm@23`.
Set `CJSH_OILS_SPEC_DIR` or `CJSH_YASH_SRC_DIR` to override the corresponding CMake cache entry.
For each remaining empty path, the script checks the main worktree for the pinned checkout under `build/conformance/{oils,yash}`.

Use CTest for all automated tests. Before opening a pull request, run the checks that match the scope of your change.
For the full release tests, configure the pinned checkouts first. [Conformance test setup](tests/README.md#conformance-corpus-and-crash-matrix-tests)

```bash
ctest --preset release --parallel 4
```

If you touch parser, interpreter, job control, interactive input, or other memory-sensitive runtime code, also test the debug preset:

```bash
cmake --preset debug
cmake --build --preset debug --parallel
ctest --preset debug --parallel 4
```

CTest runs all shell files and the focused C, C++, and Python suites. `--parallel 4`
runs up to four independent suites at once; adjust the number for your machine or
use `--parallel 1` for a serial run. Timing and system-wide process-count checks
run alone, and tests sharing temporary files are locked against each other.
GitHub CI uses the same four-worker configuration for each build preset.
Each CTest worker runs in a separate process session with `/dev/null` on stdin,
so tests cannot read or change the invoking terminal through stdin or `/dev/tty`.
The launcher forwards cancellation signals to the worker's process group.
Interactive suites create their own pseudoterminals.

Use `ctest --preset release --parallel 4 -L shell` for just the shell files, or
`ctest --preset release --parallel 4 -LE shell` for just the focused suites.
`ctest --preset release --rerun-failed --output-on-failure` repeats failed suites.
To run one shell file, use `ctest --preset release -R '^shell\.test_alias$'`
(using the filename without `.sh`). CTest also prints combined individual-test
counts after its suite summary.

If you configured a custom build directory, use `ctest --test-dir build --parallel 4 --output-on-failure`
instead of a preset, replacing `build` with that directory. CTest selects its built
`cjsh` binary automatically.

## Code Style

See [cjsh-core/README.md](cjsh-core/README.md) for a source map, execution entry points,
and runtime constraints, and [cjsh-isocline/README.md](cjsh-isocline/README.md) for the
vendored editor's maintenance notes.

Check all C/C++ sources and headers, including tests, from the repository root:

```bash
cmake --preset release
python3 tests/lint.py
```

The script checks formatting and analyzes every compilation unit, its project
headers, and standalone headers, treating lint warnings as failures. Included isocline
C implementation fragments are analyzed through their owning compilation units.
Sources missing from the compilation database are errors, not silent skips; configure
with `CJSH_BUILD_TESTS=ON` and `CJSH_GENERATE_COMPILE_COMMANDS=ON` (the `release` defaults).
The script does not modify sources or the build's compilation database.
It also rejects deferral markers (`todo:`, `fixme:`, `shortcut:`, `ponytail:`, `TODO`, `FIXME`) in those files.
Implement the complete behavior and do not record a known limit in a comment.

It supplies the macOS SDK paths when using Homebrew LLVM. Use `--build-dir build/debug`
to analyze the debug configuration, and `--jobs 4` to limit parallel workers.
`--clang-format` and `--clang-tidy` select specific tool executables. For example:

```bash
brew install llvm
python3 tests/lint.py \
  --clang-format "$(brew --prefix llvm)/bin/clang-format" \
  --clang-tidy "$(brew --prefix llvm)/bin/clang-tidy"
```

Use LLVM 23 to match CI; a major toolchain upgrade requires reviewing formatting and
new diagnostics before updating the CI version guard. `--format-only` works without
a configured build; `--tidy-only` runs just static analysis. `--timeout 300` sets the
per-file timeout in seconds. Exit codes are 0 for success, 1 for failed checks, and 2
for setup errors. Other file types currently have no configured lint rules.

The script stores each passed check in `lint-cache/` under the build directory. A
later run skips a file if no input to its check changed. The inputs are the file, each
project header that it can include, the compile command, the tool configuration, the
tool version, and the script itself. The cache never stores a failure. Use `--no-cache`
or set `CJSH_LINT_NO_CACHE=1` to check every file again.

Tooling and release-notice regressions can also be run without building the shell:

```bash
python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
```

They are registered with CTest under the `tooling` label.

Keep exceptions specific and documented. C API tests deliberately exercise invalid
enum values. The Annex K replacement recommendation is disabled because the
supported POSIX libraries do not provide those optional APIs; buffer-bounds and
unbounded-copy checks remain enabled.
The include cleaner ignores private Apple SDK headers in favor of their public
C/POSIX counterparts; it still checks project and standard C++ includes.

- C sources must remain compatible with ISO C11.
- C++ sources must remain compatible with ISO C++17.
- Format touched C and C++ files with `clang-format` using the repository's `.clang-format` file.
- Use braces around `if`, `else`, `for`, `do`, and `while` bodies, including single statements. The formatter inserts missing braces automatically, except inside macro definitions or around preprocessor directives.
- Follow the existing naming, file layout, and style conventions in the area you are modifying.
- Keep changes as small as practical. Small, well-scoped patches are easier to review and safer to merge.

## Tests

Add or update tests when you change behavior. See [tests/README.md](tests/README.md)
for suite ownership, test registration, isolation requirements, and failure diagnosis.

- Use `tests/shell/` for end-to-end shell behavior and scripting regressions.
- Use the focused C, C++, and Python tests under `tests/` for subsystem-specific coverage.
- If you fix a bug, add a regression test whenever practical.

## Documentation

Update the docs when you change user-visible behavior, builtins, flags, completion behavior, or interactive features.

Edit pages and assets in `docs/src/`. MkDocs writes the generated site to `docs/site/`.

To preview the docs locally:

```bash
python3 -m pip install -r docs/requirements.txt
mkdocs serve --config-file docs/mkdocs.yml
```

MkDocs reads release headings from `CHANGELOG.md` and command help from `cjsh-core/src/builtin/`.
When you add a builtin, add its example and exit status to `docs/hooks/builtin-examples.yml`.
If a new setting omits its default from the help text, add the default to `docs/hooks/options.py`.

Run the [website tests](tests/docs/README.md) from the repository root.
The browser suite uses Node.js and Docker.

```bash
mkdocs build --strict --config-file docs/mkdocs.yml
python3 tests/docs/check.py
npm ci --prefix tests/docs --ignore-scripts
bash tests/docs/run-linux.sh
```

The playground runs the complete shell as a WebAssembly module. The repository does not contain the module.
The documentation workflow builds it before each test run and each deployment.
To preview or test the playground locally, build the module before you run `mkdocs`.
The script uses Emscripten 7.0.5 from your machine. Without Emscripten, it uses Docker.

```bash
bash .github/scripts/playground/build.sh
```

The files in `.github/scripts/playground/` connect the shell to the browser terminal. They replace Emscripten internals, so test the playground after you change the Emscripten version.

## Pull Requests

When opening a pull request:

- Explain the user-visible change and why it is needed.
- List the commands you ran locally.
- Note any platform-specific testing you performed.
- Include screenshots or terminal recordings for prompt, editing, highlighting, or other UI-facing changes when helpful.

## Continuous Integration

Pull requests and pushes to `master` run the GitHub Actions workflows in `.github/workflows/`. Keep local verification aligned with the parts of CI your change is expected to affect.

The **C/C++ Lint (LLVM 23)** job runs `tests/lint.py` on Ubuntu 24.04.
The job fails if a tool reports a warning or a formatting error. Tool failures and timeouts also fail the job.
To reproduce the job with LLVM 23 from apt.llvm.org, configure the release preset first.

```bash
python3 tests/lint.py --jobs 4 --clang-format clang-format-23 --clang-tidy clang-tidy-23
```

CI skips compilation, lint, and runtime tests when all changes affect only these paths.

- `docs/**`
- `README.md`
- `CHANGELOG.md`
- `CONTRIBUTING.md`
- `SECURITY.md`

GitHub still reports all required checks. Linux runners report the matrix results. These changes use no macOS or Windows runners.
The documentation workflow uses its own path filters.
Manual runs and changes that remove the regular `README.md` file run full CI.
CI also runs all checks if Git cannot compare the checkout with its base.

The branch ruleset accepts changes to `master` only through a pull request.
It requires the lint, build and test, coverage, sanitizer, and fuzzing jobs to pass, and the administrator role cannot bypass it. The branch must contain the latest `master`.
Use a squash merge. GitHub signs the squash commit, so the commits of the pull request do not need a signature.

The ruleset also requires signed commits. GitHub reports a pull request with unsigned commits as blocked, even after all required checks pass.
Because of this status, `gh pr merge --squash` refuses the merge. Use the GitHub merge API instead:

```bash
gh api -X PUT repos/CadenFinley/cjsh/pulls/<number>/merge -f merge_method=squash -f sha=<head commit>
```

GitHub applies every rule of the ruleset to this request. The `sha` value prevents a merge if the branch changed after the last check.
Do not use `gh pr merge --admin`.

Administrators must also enable **Private vulnerability reporting** in GitHub's
repository security settings so the reporting link in [SECURITY.md](SECURITY.md) works.
Do not use public issues for sensitive vulnerability details.

### CI schedule

- For code changes, pull requests test Intel and ARM64 macOS and x86-64 Linux with glibc and musl.
  CI also checks the minimal build, lint, coverage, sanitizers, conformance, and four fuzz targets.
  Each fuzzer runs for two minutes.
- After a merge, a Linux smoke test checks pipelines, POSIX arithmetic, and command substitution on `master`.
- Daily at 06:37 UTC and on manual runs, CI also tests ARM64 Linux with both libraries and Ubuntu 24.04 under WSL 2.
  It verifies both slices of the Universal2 binary. Each fuzzer runs for ten minutes.
- Before release, the release workflow tests the seven archive targets. It calls CI for the remaining checks on the same commit.

GitHub reports the four deferred platform checks as skipped on pull requests.
To test all platforms before a merge, run **CI Build and Test** manually on the branch.

WSL 2 tests use a regular Linux user and four test workers on Windows 2025.
To reproduce the tests, clone the repository under your Linux home directory in WSL.
Use the `release-artifact` preset.

## Releases

Stable releases use tags whose names match `vX.Y.Z`. CMake derives the project version from
Git when it configures the build.

- If a stable tag points to the current commit, the build uses its version and clears the
  prerelease label. If multiple stable tags point to the commit, local builds use the highest
  version and release CI uses the requested tag.
- If no stable tag points to the commit, the build increments the patch of the highest
  reachable stable tag and adds the prerelease label.
- If CMake cannot find a reachable stable tag, `cjsh --version` displays
  `dev (no version found)`. The `version --tag` command prints `dev`.

The version output includes the Git commit hash. Fetch the full tag history to derive the
version. For a shallow checkout, run `git fetch --unshallow --tags`. Configure again after
you change commits or tags.

Prepare the release entry in `CHANGELOG.md` before you create a stable tag. Keep upcoming changes
under `## [Unreleased]`, grouped into the applicable `Added`, `Changed`, `Deprecated`, `Removed`,
`Fixed`, or `Security` sections from
[Keep a Changelog](https://keepachangelog.com/en/1.0.0/). Omit empty change categories.

At release time, move those notes into a `## [X.Y.Z] - YYYY-MM-DD` section immediately below
`Unreleased`, using the release date. Add the version's comparison link at the bottom of the
file and advance the `Unreleased` link to compare the new tag with `HEAD`. Preview the release
notes with:

```bash
python3 .github/scripts/extract-release-notes.py v1.5.3
```

Commit the changelog and ensure the normal CI run passes. Then create and push an annotated tag:

```bash
git tag -a v1.4.5 -m "v1.4.5"
git push origin v1.4.5
```

The release workflow checks that the tag points to the current commit and matches the binary
version. Publishing requires a dated, nonempty changelog entry with a version link. The
workflow uses that entry as the GitHub release description, including when it resumes a draft.
The workflow tests and packages these builds.

- Intel, Apple Silicon, and Universal2 macOS
- glibc x86-64 and ARM64 Linux
- Static musl x86-64 and ARM64 Linux

For stable releases, the workflow creates seven binary archives and `cjsh-vX.Y.Z-source.tar.gz`.
It adds `cjsh-X.Y.Z/VERSION` to the source archive from the validated tag. CMake reads this file
only outside a Git checkout. Do not commit `VERSION`.

The workflow publishes the draft after it verifies the archives and creates their checksums
and provenance attestations.

Every archive includes `LICENSE` and `THIRD_PARTY_NOTICES`. CMake installs both to
`${CMAKE_INSTALL_DATADIR}/licenses/cjsh` (normally `share/licenses/cjsh` under the install
prefix), including for staged `DESTDIR` packaging. Preserve these notices in downstream
packages. When adding or updating vendored code, review its notices and update
`THIRD_PARTY_NOTICES`; see [the isocline fork notes](cjsh-isocline/README.md).

The **Release Binaries** workflow can also be dispatched manually. A dry run uses the version
derived from the selected branch. It ignores tag input and retains all seven binary archives as
workflow artifacts after it builds, tests, and attests them. It does not create a GitHub Release
or a source archive. Manual publishing requires a stable tag. The workflow validates the tag
before it publishes the release. The workflow preserves existing published releases.

### Update the packages

After the release workflow publishes a stable release, update each package that the project owns:

1. In [homebrew-tap](https://github.com/cjshell/homebrew-tap), run `ruby update_cjsh_formula.rb`. Open a pull request with the result.
2. In [packaging](https://github.com/cjshell/packaging), follow the release steps in the README for Linux, Arch Linux, and Nix.
3. Publish the Arch Linux recipe to the [AUR package](https://aur.archlinux.org/packages/cjsh).

[PACKAGING.md](PACKAGING.md) contains the instructions for people who maintain packages elsewhere.

## Security

Report suspected vulnerabilities privately using [SECURITY.md](SECURITY.md), rather than
opening a public bug report with reproduction or exploit details.

## License

By contributing to this repository, you agree that your contributions will be licensed under the project's MIT License.
