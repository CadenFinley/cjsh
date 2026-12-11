#!/usr/bin/env python3

# test_generate_completions.py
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

import errno
import fcntl
import os
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import time


FAKE_MAN = """#!/bin/sh

while [ "$#" -gt 0 ]; do
    if [ "$1" = "-P" ]; then
        shift 2
        continue
    fi
    target=$1
    break
done

case "$target" in
    parallel-root)
        [ "$CJSH_TEST_MAN_FAIL" = 1 ] && exit 1
        printf 'NAME\\n    parallel-root - root command\\n\\nCOMMANDS\\n    alpha  Alpha command\\n    beta   Beta command\\n'
        ;;
    parallel-root-alpha|parallel-root-beta)
        name=${target##*-}
        other=alpha
        if [ "$name" = "alpha" ]; then
            other=beta
        fi
        : >"$CJSH_TEST_MAN_STATE/$name"
        count=0
        while [ ! -f "$CJSH_TEST_MAN_STATE/$other" ] && [ "$count" -lt 100 ]; do
            sleep 0.01
            count=$((count + 1))
        done
        [ -f "$CJSH_TEST_MAN_STATE/$other" ] || exit 1
        printf 'NAME\\n    %s - %s command\\n' "$target" "$name"
        ;;
    slow-root)
        : >"$CJSH_TEST_MAN_STATE/waiting"
        count=0
        while [ ! -f "$CJSH_TEST_MAN_STATE/release" ] && [ "$count" -lt 500 ]; do
            sleep 0.01
            count=$((count + 1))
        done
        exit 1
        ;;
    *)
        exit 1
        ;;
esac
"""


def run_in_pty(arguments: list[str], environment: dict[str, str],
               columns: int = 100) -> tuple[int, bytes]:
    master_fd, slave_fd = os.openpty()
    fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, columns, 0, 0))
    # The caller supplies the test binary and a fixture command.
    process = subprocess.Popen(
        arguments,  # nosemgrep: dangerous-subprocess-use-tainted-env-args
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=slave_fd,
        env=environment,
        close_fds=True,
        start_new_session=True,
    )
    flags = fcntl.fcntl(master_fd, fcntl.F_GETFL)
    fcntl.fcntl(master_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)
    output = bytearray()
    deadline = time.monotonic() + 8.0

    try:
        while time.monotonic() < deadline:
            exited = process.poll() is not None
            try:
                chunk = os.read(master_fd, 4096)
            except BlockingIOError:
                if exited:
                    break
                time.sleep(0.01)
                continue
            except OSError as exc:
                if exc.errno == errno.EIO:
                    break
                raise

            if not chunk:
                break
            output.extend(chunk)
        else:
            process.kill()
            raise AssertionError("generate-completions did not finish within 8 seconds")

        return process.wait(timeout=2.0), bytes(output)
    finally:
        # macOS can discard unread output when the last slave descriptor closes.
        os.close(slave_fd)
        os.close(master_fd)
        if process.poll() is None:
            process.kill()
            process.wait(timeout=2.0)


def read_cache(home: str, target: str) -> str:
    with open(cache_path(home, target), encoding="utf-8") as cache_file:
        return cache_file.read()


def cache_path(home: str, target: str) -> str:
    return os.path.join(
        home, ".cache", "cjsh", "generated_completions", f"{target}.txt"
    )


def read_cache_bytes(home: str, target: str) -> bytes:
    with open(cache_path(home, target), "rb") as cache_file:
        return cache_file.read()


def run_generation(
    binary: str, environment: dict[str, str], options: str = ""
) -> tuple[int, bytes]:
    command = "generate-completions " + options + " parallel-root"
    return run_in_pty([binary, "-c", command], environment)


def run_with_pipes(
    binary: str, environment: dict[str, str], command: str, *flags: str
) -> subprocess.CompletedProcess[bytes]:
    # CTest supplies the executable. The test supplies the flags and command.
    return subprocess.run(
        [binary, "--no-config", *flags, "-c", command],  # nosemgrep: dangerous-subprocess-use-tainted-env-args
        env=environment, capture_output=True, timeout=10,
    )


def check_options(binary: str, environment: dict[str, str], state: str) -> None:
    for options, diagnostic in (
        ("--jobs", b"missing value for --jobs"),
        ("--jobs=", b"missing value for --jobs"),
        ("--jobs=0", b"invalid argument for --jobs"),
        ("-j", b"missing value for -j"),
        ("-j0", b"invalid argument for -j: 0"),
        ("--bogus", b"invalid option: --bogus"),
    ):
        result = run_with_pipes(binary, environment, f"generate-completions {options}")
        if result.returncode != 2 or diagnostic not in result.stderr:
            raise AssertionError(f"{options}: {result!r}")

    short_jobs = run_with_pipes(
        binary, environment, "generate-completions --quiet --force -j1 parallel-root",
    )
    if short_jobs.returncode != 0 or "summary: root command" not in read_cache(
        environment["HOME"], "parallel-root"
    ):
        raise AssertionError(f"attached -j count: {short_jobs!r}")

    disabled = run_with_pipes(binary, environment, "generate-completions", "--no-completions")
    if disabled.returncode != 1 or b"completions are disabled" not in disabled.stderr:
        raise AssertionError(f"disabled completion generation: {disabled!r}")

    empty_path = dict(environment, PATH=state)
    discovered = run_with_pipes(binary, empty_path, "generate-completions", "--no-system-paths")
    if discovered.returncode != 0 or b"no commands discovered" not in discovered.stdout:
        raise AssertionError(f"empty PATH discovery: {discovered!r}")

    command = [binary, "--no-config", "-c", "generate-completions --jobs=1 -- parallel-root"]
    for columns in (45, 71, 126):
        status, output = run_in_pty(command, environment, columns)
        frames = [part.split(b"\r", 1)[0] for part in output.split(b"\x1b[2K")
                  if part.startswith(b"generate-completions ") and b"%" in part]
        if (status != 0 or not frames or any(len(frame) >= columns for frame in frames)
                or not any(b"1/1 100%" in frame for frame in frames)):
            raise AssertionError(f"progress at width {columns}: {status}, {output!r}")
    status, output = run_in_pty(command, dict(environment, TERM="dumb"))
    if status != 0 or b"\x1b[2K" in output or b"1/1 updated" not in output:
        raise AssertionError(f"progress on a dumb terminal: {status}, {output!r}")


def check_interruption(binary: str, environment: dict[str, str], state: str) -> None:
    marker = os.path.join(state, "waiting")
    with subprocess.Popen(
        [binary, "--no-config", "-c", "generate-completions --force slow-root"],
        env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, start_new_session=True,
    ) as process:
        try:
            deadline = time.monotonic() + 5
            while not os.path.exists(marker) and process.poll() is None:
                if time.monotonic() >= deadline:
                    raise AssertionError("the manual process did not start")
                time.sleep(0.01)
            if process.poll() is not None:
                raise AssertionError("generation exited before the interrupt")
            process.send_signal(signal.SIGINT)
            with open(os.path.join(state, "release"), "wb"):
                pass
            stdout, stderr = process.communicate(timeout=5)
            if process.returncode not in (-signal.SIGINT, 128 + signal.SIGINT):
                raise AssertionError(f"interrupt: {process.returncode}, {stdout!r}, {stderr!r}")
        finally:
            if process.poll() is None:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <cjsh>", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="cjsh-generate-completions-") as temp_dir:
        home = os.path.join(temp_dir, "home")
        state = os.path.join(temp_dir, "state")
        os.mkdir(home)
        os.mkdir(state)

        fake_man = os.path.join(temp_dir, "fake-man")
        with open(fake_man, "w", encoding="utf-8") as script:
            script.write(FAKE_MAN)
        os.chmod(fake_man, stat.S_IRWXU)

        environment = os.environ.copy()
        environment.update(
            {
                "CJSH_MAN_PATH": fake_man,
                "CJSH_TEST_MAN_STATE": state,
                "HOME": home,
                "TERM": "xterm-256color",
            }
        )

        status, output = run_in_pty(
            [
                sys.argv[1],
                "-c",
                "generate-completions --subcommands --jobs 2 parallel-root",
            ],
            environment,
        )

        if status != 0:
            raise AssertionError(
                f"generate-completions exited with {status}: {output!r}"
            )
        if b"0/3 0%" not in output or b"3/3 100%" not in output:
            raise AssertionError(
                f"subcommands were not included in progress totals: {output!r}"
            )

        alpha_cache = read_cache(home, "parallel-root-alpha")
        beta_cache = read_cache(home, "parallel-root-beta")
        if "summary: alpha command" not in alpha_cache:
            raise AssertionError(
                f"alpha subcommand did not run in the shared pool: {alpha_cache!r}"
            )
        if "summary: beta command" not in beta_cache:
            raise AssertionError(
                f"beta subcommand did not run in the shared pool: {beta_cache!r}"
            )

        root_cache = cache_path(home, "parallel-root")
        os.makedirs(os.path.dirname(root_cache), exist_ok=True)
        header = b"generated by cjsh from man page for parallel-root\n"
        current = header + b"format: 3\nsummary: hand-written\n"
        outdated = header + b"format: 2\nsummary: hand-written\n"
        for options in ("", "--no-force"):
            with open(root_cache, "wb") as cache_file:
                cache_file.write(current)
            status, output = run_generation(sys.argv[1], environment, options)
            if status != 0 or read_cache_bytes(home, "parallel-root") != current:
                raise AssertionError(
                    f"{options or 'default'} changed a current cache or failed: {status}, {output!r}"
                )
            with open(root_cache, "wb") as cache_file:
                cache_file.write(outdated)
            status, output = run_generation(sys.argv[1], environment, options)
            if status != 0 or b"format: 3" not in read_cache_bytes(home, "parallel-root"):
                raise AssertionError(
                    f"{options or 'default'} kept an outdated cache or failed: {status}, {output!r}"
                )

        original = b"hand-written cache\x00bytes\n"
        with open(root_cache, "wb") as cache_file:
            cache_file.write(original)

        failing_environment = environment.copy()
        failing_environment["CJSH_TEST_MAN_FAIL"] = "1"
        failed_pipe = run_with_pipes(
            sys.argv[1], failing_environment, "generate-completions --force parallel-root",
        )
        if (failed_pipe.returncode != 1 or
                b"parallel-root (no manual entry or unable to generate)" not in
                failed_pipe.stderr or read_cache_bytes(home, "parallel-root") != original):
            raise AssertionError(
                f"non-terminal failed target reporting changed cache: {failed_pipe!r}"
            )

        status, output = run_generation(sys.argv[1], failing_environment, "--force")
        if status == 0 or read_cache_bytes(home, "parallel-root") != original:
            raise AssertionError(
                f"failed --force did not preserve the cache: {status}, {output!r}"
            )

        status, output = run_generation(sys.argv[1], environment, "--force")
        if status != 0 or read_cache_bytes(home, "parallel-root") == original:
            raise AssertionError(
                f"valid --force did not replace the cache: {status}, {output!r}"
            )

        os.unlink(root_cache)
        status, output = run_generation(sys.argv[1], environment)
        if status != 0 or not os.path.isfile(root_cache):
            raise AssertionError(
                f"missing cache was not generated: {status}, {output!r}"
            )

        # --subcommands has no target limit, so a huge --jobs value is capped.
        status, output = run_in_pty(
            [sys.argv[1], "-c", "generate-completions --subcommands --force --jobs 100000 parallel-root"],
            environment,
        )
        if status != 0 or b"using 64 jobs" not in output:
            raise AssertionError(f"--jobs was not capped: {status}, {output!r}")

        # --secure must not run the CJSH_MAN_PATH override.
        marker = os.path.join(temp_dir, "man-ran")
        marker_man = os.path.join(temp_dir, "marker-man")
        with open(marker_man, "w", encoding="utf-8") as script:
            script.write(f"#!/bin/sh\ntouch '{marker}'\n")
        os.chmod(marker_man, stat.S_IRWXU)
        secure_environment = dict(environment, CJSH_MAN_PATH=marker_man)
        run_in_pty(
            [sys.argv[1], "--secure", "-c", "generate-completions --force secure-target"],
            secure_environment,
        )
        if os.path.exists(marker):
            raise AssertionError("--secure ran the CJSH_MAN_PATH override")

        check_options(sys.argv[1], environment, state)
        check_interruption(sys.argv[1], environment, state)

    print("generate-completions behavior tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
