<!--
  README.md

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

# Tests

CTest is the canonical entry point for automated tests. Run commands below from the
repository root after configuring and building a preset. See
[CONTRIBUTING.md](../CONTRIBUTING.md#local-verification) for setup and Debug/ASan verification.

## Where tests belong

| Path | Use for |
| --- | --- |
| [docs/](docs/README.md) | Check the generated website, browser interactions, accessibility, and screenshots in the documentation workflow. |
| `shell/` | End-to-end scripting, builtins, expansion, redirection, signals, and regression cases; fixtures live in `shell/resources/` |
| `core/` | Focused core/parser/runtime C++ tests and Python process, startup, lifecycle, and interactive tests |
| `bash/` | Compare five script sources with GNU Bash 5.3. Exercise Bash integrations in a PTY. |
| `posix/` | POSIX-mode behavior and extension restrictions; see its [test policy](posix/README.md) |
| `isocline/` | C line-editor tests, PTY interaction, terminal contracts, and concurrent history storage |
| `completions/` | Focused completion tests |
| `highlighter/` | Syntax-highlighting tests |
| `build_system/` | CMake configuration, build metadata, and preset behavior |
| `runner/` | Test process isolation and combined-result reporting |
| `conformance/` | Oils and yash conformance ratchets, corpus check, crash matrix, and their pass lists |
| `fuzz/` | libFuzzer drivers for parsing, validation, execution, and pattern matching |
| `tooling/` | Lint-driver behavior and release/archive/install license-notice checks |
| `lint.py` | C/C++ formatting and static-analysis driver; its own behavior is tested in `tooling/` |
| `coverage.py` | Line coverage and function timing checks for the `coverage` preset |
| `test_history_expansion.cpp` | Focused history-expansion tests |

### Compare shell performance

Run the manual timing scripts on an idle machine.
Run `python3 tests/time_startup_binaries.py --external` to measure elapsed time from launch to the first prompt input marker.
The timer sends `exit 42` at the marker and checks the exit status.

Run `python3 tests/time_test_binaries.py` to compare the release build in all three dialects with available shells on `PATH`.
Use `--help` to list the shell and workload names.
For example, compare noninteractive startup and pipelines with Bash and Dash.

```sh
python3 tests/time_test_binaries.py --shell bash --shell dash \
    --workload exit --workload pipeline --warmup 2 --runs 50 --csv samples.csv
```

Each workload includes shell startup.
The runner validates the output before timing.
It discards one warmup by default, then rotates the shell order between rounds.
Keep the default of one worker for comparisons.
Concurrent shells compete for resources.

The table sorts shells by median wall time.
A ratio of `2.00x` means the shell took twice as long as native cjsh for that workload.
P95 uses the nearest rank, so it equals the maximum for fewer than 20 runs.
StdDev shows the population standard deviation of wall time.
The CSV file contains one row per measured run for each shell that completed the workload.

The `vampire_numbers` workload uses CJsh, Bash 4 or later, Zsh, and OSH to find vampire numbers up to 125460.
It skips the cjsh `posix` dialect because that dialect rejects `[[` conditionals.

## Unit tests and function timings

Run `ctest --preset release-unit` to run the unit suites serially and print their timings.
The main CTest run also includes these suites. To select one suite, add `-R '^syntax_parser_tests$'`.
Use `ctest --preset debug -L '^unit$'` to run the unit suites with AddressSanitizer.
Each `CJSH_METRIC` line gives the function, workload, and CPU time per call in nanoseconds.
The timer reports the lowest average across three batches of at least 10 ms each.
The timer samples the clock after every 64 calls to reduce clock overhead.
The measurement includes result destruction and loop overhead. Correctness checks run outside the timer.

After a successful release run, save the current measurements before running CTest again.

```sh
{
    printf 'function,workload,ns_per_call\n'
    sed -n 's/^CJSH_METRIC,//p' build/release/Testing/Temporary/LastTest.log | LC_ALL=C sort
} > build/release/function-timings.csv
```

Download `function-timings-linux-gnu-x86_64` from a successful Linux x86-64 CI job to compare its CSV with another run.
Compare the same workload, timer version, and build configuration on similar hardware.
Runner load can affect the measurements.

For another function, check its result before timing it. Pass a stable function name, workload name, and callable to `test_support::report_function_time`.
Use names without commas. Prepare inputs outside the callable and consume the result inside it.
Give new unit suites the `unit` label. Register timing suites with CTest's `RUN_SERIAL` property.

## Common commands

```bash
ctest --preset release --parallel 4                   # full suite
ctest --preset release -N                             # list registered tests
ctest --preset release -L shell --parallel 4           # shell scripts
ctest --preset release -L posix --parallel 4           # strict POSIX-mode suites
CJSH_BASH_REFERENCE=/opt/homebrew/bin/bash ctest --preset release -L bash -V
ctest --preset release -L tooling                     # lint and packaging regressions
ctest --preset release -R '^shell\.test_alias$'        # one shell suite
ctest --preset release --rerun-failed --output-on-failure
```

For a custom build directory, use `ctest --test-dir <build-dir> --output-on-failure`.
CTest passes the binary from that build to each suite; do not rely on an installed
`cjsh` being the version under test.

Compiled test executables and helper libraries are in `<build-dir>/tests/`
(for example, `build/release/tests/`). The shell executable is at `<build-dir>/cjsh`.

### Reading individual results

CTest reports whether each suite met its acceptance criteria. The individual summary counts the checks each suite ran.
A conformance case can fail while its suite passes. The release gate fails when a previously passing case regresses
or the crash matrix finds an unexpected crash. `Conformance case failures` shows how many of the individual
failures came from these suites. `Conformance regressions` shows the baseline violations.

The yash count includes a failure for each case that started and never produced a verdict. The summary lists
those interruptions separately. If a suite stops before reporting counts or a yash result file is missing,
the summary flags incomplete results. A whole directory-history scenario counts once. Each endpoint assertion
counts individually.

A suite with its own counters can print a final line like this one.

```text
CJSH_TEST_COUNTS passed=11 failed=1 skipped=0
```

The summary uses these counts once, even when the suite also prints diagnostics for individual failures.

## Adding a regression

1. Prefer the existing suite that owns the behavior; use a small, deterministic reproducer.
2. Check exit status, stdout, and stderr where relevant. Include quoting, error, cleanup,
   and native/POSIX differences when those are affected.
3. New `shell/test_*.sh` files are discovered by CMake and registered as `shell.<filename>`
   without the `.sh` suffix. Reconfigure/rebuild after adding files. Other C/C++/Python
   suites require explicit targets and `cjsh_add_test()` entries in [CMakeLists.txt](CMakeLists.txt).
4. Use `cjsh_add_test()` rather than bypassing the isolation launcher. Put temporary data
   in a per-test directory, and clean up child processes even on failure or timeout.
5. Interactive tests should allocate their own PTY and wait for observable state rather
   than assuming a fixed delay is sufficient. Never manipulate the developer's terminal.
6. Report unavailable prerequisites as explicit skips with reasons; do not silently
   count an unexecuted case as passing. Record disabled/flaky cases and their re-enable criteria.
7. If a suite takes more than about 40 seconds on CI, add it to the `COST` list in
   [CMakeLists.txt](CMakeLists.txt). CI has no CTest timing history, so CTest starts high-cost suites first.

Use the [compatibility inventory](../docs/src/reference/language-compatibility.md) and the
POSIX specification to decide expected behavior. Bash is useful for comparison, but is
not the oracle for every native extension or POSIX.1-2024 requirement.

## Isolation and diagnosing failures

The `runner/run_test.c` launcher runs each CTest worker in a separate process session
with `/dev/null` on stdin. It forwards cancellation to the worker's process group;
interactive suites create their own pseudoterminals. Timing and system-wide process-count
checks run serially, and legacy tests sharing a temporary path use a resource lock.
New tests should avoid shared paths instead of adding more global serialization.

For failures:

- Re-run the named suite with `-R` and `--output-on-failure`; use `--parallel 1` when
  investigating timing or process-count interference.
- Inspect `<build-dir>/Testing/Temporary/LastTest.log` and any failure output from the suite.
- Repeat suspected flakes with `ctest --preset release -R '<pattern>' --repeat until-fail:10`.
- Keep platform/locale skips visible; a green run does not establish that skipped cases passed.

CTest reports registered suites, and the custom summary additionally combines individual
case counts where suites provide them. Check both failures and skipped counts; neither a
large total nor a passing summary is a substitute for relevant regression coverage.

## Runtime line coverage

CI measures executable lines under `cjsh-core/` and `cjsh-isocline/` with LLVM 23 on macOS.
Single-byte coverage records which lines run in both the parent and child after `fork()`.
CI compares the measured percentage with the whole percentage in [coverage-floor.txt](coverage-floor.txt).

- CI fails if LLVM reports no executable lines or coverage falls below the floor.
- When coverage reaches a higher whole percentage, raise the floor to that value in the same change.
- CI rejects a floor below the value in the base commit.

To reproduce the check on macOS, prepare the pinned Oils and yash checkouts as described below.
Run these commands from the repository root.

```sh
brew install llvm@23
export PATH="$(brew --prefix llvm@23)/bin:$PATH"
cmake --fresh --preset coverage \
  -DCJSH_OILS_SPEC_DIR="$PWD/build/conformance/oils" \
  -DCJSH_YASH_SRC_DIR="$PWD/build/conformance/yash"
cmake --build --preset coverage --parallel
python3 tests/coverage.py
```

Use the paths to your local checkouts in the configure command.
The script starts with fresh profiles and runs CTest.
The coverage test preset skips `build_system_configuration_tests`. Its builds are not instrumented, so it adds no line coverage.
Open `build/coverage/html/index.html` to find lines the tests missed.
The CI job saves the same report in the `macos-line-coverage` artifact.

### Function timing ratchet

The coverage job checks every `CJSH_METRIC` workload against its ceiling in
[coverage-timing-limits.csv](coverage-timing-limits.csv).
Each ceiling gives CPU nanoseconds per call in the macOS coverage build.
The job saves the measurements as `build/coverage/function-timings.csv` and includes them in the coverage artifact.
Use these measurements to compare runs with the same coverage toolchain and similar hardware.

- Add a ceiling when you add a timed workload.
- Use repeated measurements and allow for runner variation when you set a ceiling.
- Lower the ceiling after you confirm a sustained improvement.

CI rejects increases to ceilings and removals of ceilings from the base commit.
CI fails if a measurement or ceiling is missing.
When a workload exceeds an existing ceiling, CI compares both commits on the same runner.
CI times each commit five times and compares the fastest runs.
CI fails if the current workload takes more than 1.25 times the base time.
New workloads and workloads with tighter ceilings must meet their absolute ceilings.
Add any new timing suite to `TIMING_SUITES` in [coverage.py](coverage.py) to enable the comparison.

## Conformance, corpus, and crash-matrix tests

These tests measure how closely cjsh follows the POSIX and bash behavior that other shells
implement. Each test runs only the `cjsh` of the build under test.

| Test | Label | What it checks |
| --- | --- | --- |
| `conformance.oils.native`, `conformance.oils.posix`, `conformance.oils.bash` | `conformance` | Cases from the Oils spec files in `conformance/oils-spec/specs.txt` |
| `conformance.yash.native`, `conformance.yash.posix` | `conformance-slow` | The yash `*-p.tst` POSIX tests (about 10 minutes each) |
| `conformance.corpus` | `corpus` | `cjsh -n` on real and generated scripts, 2 seconds for each script |
| `conformance.real_corpus` | `corpus` | Executes the pinned yash `install-sh` and `configure` scripts with `cjsh --posix`. Checks exit status, output, and file effects. |
| `conformance.crash_matrix` | `corpus`, `crash-matrix` | A redirection prefix, a compound command, and an ending, in `-c`, file, and standard-input modes |

Two Oils `builtin-type-bash` cases create three executables for command lookup.
The harness creates them in each case directory with portable syntax.
All three dialects must report each executable's absolute path.

The Oils cases expect the environment of their own repository: GNU tools, Python 2, and a `_tmp` directory.
Every machine gets the same environment from the harness.

- `conformance/oils-spec/tools.py` supplies `od`, `python2`, `sed`, `stat`, `tac`, and `wc` with the GNU or Python 2 output.
  It stops with an error for an option that it does not support.
- A case that uses `_tmp/` and does not run `mkdir` starts with that directory.
- The script of a case is outside its directory, because some cases list all files.

The Oils and yash suites stay outside this repository because of their licenses (Apache-2.0 and
GPL-2.0-or-later). Check out each suite at the commit in `conformance/PINS`. A test fails with a
message when the checkout is at another commit. Then configure with the checkout directories:

```sh
cmake --preset release \
  -DCJSH_OILS_SPEC_DIR=$HOME/src/oils -DCJSH_YASH_SRC_DIR=$HOME/src/yash
ctest --preset release --parallel 4           # full release verification
ctest --preset release -R '^conformance\.(oils|corpus)'  # fast compatibility checks
ctest --preset release -L conformance-slow     # yash suites
ctest --preset release -L corpus               # corpus check and crash matrix
```

The yash tests need a yash binary to run their driver script, and another shell gives other results.
Build the pinned checkout (`./configure --disable-nls && make yash`), or set `CJSH_YASH_HARNESS` to a
yash binary. The runner uses `yash` in the checkout first, then `yash` in `PATH`.

CMake also reads `CJSH_OILS_SPEC_DIR` and `CJSH_YASH_SRC_DIR` from the environment when you first configure a build directory.
For an existing build directory, use the `-D` arguments above to update the cached paths.
The `release` preset requires both checkouts for a full test run. If a path is empty, each selected
suite that needs it fails and names the missing setting. You can still build cjsh and run unrelated tests.
For a custom build directory, configure with `-DCJSH_REQUIRE_CONFORMANCE=ON` to require the same suites.
The release workflow runs the external suites on macOS arm64. Debug and other packaging builds
with optional conformance tests disable each suite whose checkout path is empty.
`CJSH_CONFORMANCE_LOCALE` sets `LC_ALL` for the Oils runs (default `en_US.UTF-8`; use `C.UTF-8`
where `en_US.UTF-8` is not installed). The macOS coverage job checks the macOS pass lists.
Linux CI runs the same pinned suites and reports its own results for each dialect.

A pass list is a ratchet. A case on the list must keep passing, and the list only grows.
For `background#85` and `background#261`, the harness increases the sleep durations tenfold to reduce scheduling failures.
The harness also increases the sleep durations of the three `builtin-trap` cases that run a script from `spec/testdata`.
It checks the original output order and exit statuses.
A pass-list failure triggers one serial retry of its test file.
The harness prints `FLAKY` for a case it accepts after a retry.
A failure that remains prints `REGRESSION` and fails the suite.
A new pass prints `NEW_PASS`.

The crash matrix reads `conformance/baseline/known-crashes.txt`.
A case on that list that no longer crashes prints `NEW_PASS`. Remove it from the list.
A crash that is not on the list fails the test.

Two native yash cases once passed because an empty `PPID` prevented the child from sending SIGTERM.
Cases `sigterm5-p.tst:7001` and `sigterm7-p.tst:8001` require the interactive shell to survive.
Both still count toward each dialect's conformance score. The POSIX pass list retains both cases.
The native shutdown test checks that SIGTERM closes the native prompt.

Each Oils case has a default result. Some cases also have annotations for single shells.
`OK`, `BUG`, and `N-I` (not implemented) mark the result of a shell that differs from the default.
A case passes when cjsh gives the default result, or the default result with the values of one
annotation for the reference shell. An annotation can give the output, the status, or both.

| Dialect | Reference shell |
| --- | --- |
| `cjsh` (native) and `bash` | Bash |
| `posix` | dash |

`EXCEPTIONS` in `conformance/oils-spec/run_spec.py` holds the cases that follow a different result.
An exception replaces each other accepted result. A comment gives the evidence for each one.
Add an exception only when the live reference shell differs from the annotation, or when a cjsh
document describes the difference.

Run `tests/conformance/update_baseline.sh <build-dir> <oils-dir>` to update only the Bash pass list.
The `bash.differential` suite returns 77 if `CJSH_BASH_REFERENCE` does not name a GNU Bash 5.3 executable.
The `bash.recorded` suite compares cjsh with output that Bash 5.3 produced. It does not need Bash.
To add a case, write a block in `tests/bash/bash_cases.txt`, and then record the file again:
`python3 tests/bash/test_recorded_cases.py --record "$CJSH_BASH_REFERENCE" tests/bash/bash_cases.txt`.
The `bash.hooks` suite tests prompt functions and hook arrays without external plugins.
The other `bash.*` terminal tests run the installed tools in a temporary home directory.
They check each tool separately and each prompt with zoxide.
Install `starship`, `oh-my-posh`, and `zoxide` on `PATH` to run all combinations.
CTest reports a skip for each missing prerequisite.

The original native and POSIX pass lists come from the audit of commit `535b97aa` and hold only cases that pass on
every run. A run on another machine can pass a few more cases that depend on the file system or on the
user ID (for example `test -g`, `cd -L` with symlinks, and `[ -O ]`). Do not add such a case to a list
unless it passes on CI.

To raise the ratchet after a fix:

1. Build the preset and check out both suites at the pinned commits.
2. Run `tests/conformance/update_baseline.sh <build-dir> <oils-dir> <yash-dir>`. It stops on a regression.
3. Check `git diff tests/conformance/baseline/`. It must contain only added lines.
4. Commit the new lists with the change that made the cases pass.

## Parser rebuild acceptance tests

The rebuild uses the shell suites, the Oils and yash pass lists, and
`completion_round_trip_tests` as acceptance tests. The local gate also runs a
78-script corpus.

`cjsh-core/src/parsing/` holds the lexer, the syntax tree, and the parser.
`cjsh -n` and command dispatch use this parser.
`syntax_parser_tests` checks the tree, the word parts, here-documents, error
messages, the dialect rules, and the interrupt check.

`syntax_tree_input_tests` checks syntax tree parsing on shell scripts and
multiline command substitutions. The probe prints the verdict and the count of
complete commands.

```sh
ctest --preset release -R '^syntax_tree_input_tests$' -V
build/release/tests/parser_shadow_probe --posix < script.sh
build/release/tests/parser_shadow_probe tests/shell/test_alias.sh
```

The syntax tree input test reads five short inputs, each file in
`tests/shell/`, and seven multiline substitution inputs in both dialects. The
syntax tree parser must accept each shell suite. It must read each multiline
substitution input as one complete command.

`parser_multiline_acceptance_tests` runs all 28 multiline command-substitution
execution checks from files and standard input. Run the fixture directly to view
per-case output.
`parser_multiline_parse_tests` reads the same inputs with `cjsh -n`. `cjsh -n`
must accept each input. Without its last line, each input has an open `$(`,
and `cjsh -n` must reject it.

```sh
sh tests/rebuild/test_multiline_command_substitution.sh build/release/cjsh
sh tests/rebuild/test_multiline_command_substitution.sh build/release/cjsh --parse
```

## Sanitizers and fuzzing

CI runs the full suite with the `ci-linux-clang-debug` preset, which enables
AddressSanitizer and UndefinedBehaviorSanitizer. Reports fail the job and failure
logs are uploaded as artifacts. The ordinary `debug` preset retains ASan; add
`-DCJSH_ENABLE_UBSAN=ON` when configuring it to include UBSan.
CTest marks sanitizer builds with `CJSH_TEST_SANITIZERS=1` for the resource-usage
suite. That suite reports its release RSS budget as skipped under instrumentation;
its other checks still run. The 50 MB limit remains enforced in release builds.

The fuzzing job runs each target for up to 120 seconds with
[LLVM libFuzzer](https://llvm.org/docs/LibFuzzer.html), AddressSanitizer, and
UndefinedBehaviorSanitizer. CI retains inputs that cause failures.

- `parser_fuzzer` parses arbitrary bytes and checks generated nested arithmetic
  followed by logical operators.
- `validation_fuzzer` checks syntax, scanner offsets, and incremental input
  in both dialects.
- `exec_fuzzer` generates assignments, arithmetic, parameter expansion,
  conditionals, and case statements. It also exercises loop control, function
  returns, and status negation. It checks the final variable value and exit
  status in both dialects. Each input supplies up to 32 operations.
- `pattern_fuzzer` checks substring match offsets for arbitrary text and
  patterns. It also compares generated portable globs with libc's `fnmatch`.

The seeds in `fuzz/corpus/` use the project’s MIT license. Each seed contains the
exact bytes that the fuzzer reads. See [LICENSE](../LICENSE).

To build and run it locally with Clang on Linux:

```sh
cmake --preset ci-linux-clang-debug -DCJSH_BUILD_FUZZERS=ON
cmake --build --preset ci-linux-clang-debug --target parser_fuzzer validation_fuzzer exec_fuzzer pattern_fuzzer --parallel 4
mkdir -p build/fuzz-corpus build/fuzz-artifacts
cp tests/fuzz/corpus/* build/fuzz-corpus/
build/ci-linux-clang-debug/tests/parser_fuzzer build/fuzz-corpus \
  -max_total_time=120 -timeout=5 -max_len=4096 \
  -rss_limit_mb=2048 -artifact_prefix=build/fuzz-artifacts/
```

Run `validation_fuzzer` with its own copy of the seed corpus. Start
`exec_fuzzer` and `pattern_fuzzer` with separate empty corpus directories.
Set `-max_len=32` for execution and `-max_len=64` for pattern matching.

The drivers are compiled as objects in ordinary test builds so it remains covered
by static analysis. The libFuzzer executable requires `CJSH_BUILD_FUZZERS=ON` and
a Debug build. Keep generated corpus entries under the build directory; reduce
failures and add useful reproductions to `fuzz/corpus/` and the regression suites.
