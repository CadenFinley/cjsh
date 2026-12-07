#!/usr/bin/env sh

# test_agent_use.sh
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

set -eu
cjsh=${CJSH:-"$(dirname "$0")/../../build/release/cjsh"}
exec python3 - "$cjsh" <<'PYTHON'
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

CJSH = str(Path(sys.argv.pop()).resolve())


class AgentUse(unittest.TestCase):
    @contextmanager
    def start(self, args, **env):
        home = Path(self.enter_home())
        history = home / "history"
        history.write_text('echo HISTORY_REPLAYED\n')
        child_env = dict(os.environ, HOME=str(home), CJSH_HISTORY_FILE=str(history),
                         XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
                         XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
                         FCEDIT="true", **env)
        child = subprocess.Popen([CJSH, "--no-config", *args], env=child_env, cwd=home,
                                 stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, start_new_session=True, text=True)
        try:
            yield child, home
        finally:
            child.poll()
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            child.communicate(timeout=3)

    def enter_home(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-agent-use-")
        self.addCleanup(directory.cleanup)
        return directory.name

    def run_case(self, args, **env):
        with self.start(args, **env) as (child, _):
            out, err = child.communicate(timeout=4)
            return child.returncode, out, err

    def test_substitution_signals(self):
        delay = 5
        sleeper = f"""sh -c 'echo "$$ $PPID" > starting; mv starting ready; exec sleep {delay}'"""
        for command in (f"x=$({sleeper})", f"x=`{sleeper}`", f"echo $({sleeper})",
                        f"cat <({sleeper})", f"x=$({sleeper} >&-)", f"x=$(x=$({sleeper}))",
                        f"x=$( ( {sleeper} ) )", f"x=$({sleeper} | cat)"):
            for sig in (signal.SIGTERM, signal.SIGHUP):
                run = self.start(["-c", command + "; echo unexpected"])
                with self.subTest(command=command, signal=sig), run as (child, home):
                    ready = home / "ready"
                    deadline = time.monotonic() + 3
                    while not ready.exists() and time.monotonic() < deadline:
                        time.sleep(.01)
                    self.assertTrue(ready.exists(), "Substitution missed its startup deadline")
                    pids = [int(pid) for pid in ready.read_text().split()]
                    start = time.monotonic()
                    child.send_signal(sig)
                    out, err = child.communicate(timeout=delay / 5)
                    self.assertLess(time.monotonic() - start, delay / 5)
                    self.assertEqual((child.returncode, out), (-sig, ""), err)
                    for pid in pids:
                        with self.assertRaises(ProcessLookupError, msg=f"PID {pid} survived"):
                            os.kill(pid, 0)

    def test_trapped_term(self):
        command = ('owner=$$; trap "echo caught" TERM; '
                   'x=$(kill -TERM "$owner"; echo result); echo "$x"')
        self.assertEqual(self.run_case(["-c", command]), (0, "caught\nresult\n", ""))

    def test_runtime_lines(self):
        source = ("echo start\nx=1\nehco typo\ncd /nope\ncat < /nope/file\n"
                  'if [ "$x" = 1 ]; then\n  echo $((1/0))\nfi\necho end\n')
        script = Path(self.enter_home()) / "err.sh"
        script.write_text(source)
        for name, args in (("script", [str(script)]), ("command", ["-c", source]),
                           ("source", ["-c", '. "$1"', "cjsh", str(script)]),
                           ("eval", ["-c", 'eval "$1"', "cjsh", source])):
            with self.subTest(entry=name):
                log = script.parent / (name + ".log")
                status, out, err = self.run_case(args, CJSH_ERROR_LOG=str(log))
                self.assertEqual((status, out), (0, "start\nend\n"))
                prefix = {"script": script.name, "source": str(script)}.get(name, "cjsh")
                for line, cause in ((3, "ehco: command not found"), (4, "/nope"),
                                    (5, "/nope/file"), (7, "Division by zero")):
                    for diagnostic in (err, log.read_text()):
                        self.assertTrue(any(text.startswith(f"{prefix}: line {line}: ")
                                            and cause in text for text in diagnostic.splitlines()),
                                        diagnostic)
        for stage in ("cat < /nope/file", "echo $((1/0))"):
            _, _, err = self.run_case(["-c", "echo start |\n" + stage])
            self.assertTrue(err.startswith("cjsh: line 2: "), err)
        _, _, err = self.run_case(["-c", "x=$(echo $((1/0)))\nehco typo"])
        self.assertIn("line 1: runtime error: Division by zero", err)
        self.assertIn("line 2: ehco: command not found", err)

    def test_redirection_diagnostic(self):
        for command, status in (("cat < missing/file", 1), ("echo v > missing/file", 71),
                                ("{ echo v; } > missing/file", 1), ("echo v | cat < missing/file", 1)):
            with self.subTest(command=command):
                self.assertEqual(self.run_case(["-c", command], LC_ALL="C"),
                                 (status, "", "cjsh: line 1: missing/file: No such file or directory\n"))

    def test_syntax_diagnostic(self):
        for args, output in ((["-c", "echo before\nif true; then echo x"], "before\n"),
                             (["-c", "echo before; done"], "")):
            status, out, err = self.run_case(args)
            self.assertEqual((status, out, len(err.splitlines())), (2, output, 1))
            self.assertIn("syntax error", err)
        script = Path(self.enter_home()) / "incomplete.sh"
        script.write_text("if\n")
        status, out, err = self.run_case(["--posix", "-c", '. "$1"; echo after', "cjsh", str(script)])
        self.assertEqual((status, out, len(err.splitlines())), (2, "", 1))
        self.assertIn("syntax error: [SYN004]", err)

    def test_cd_option(self):
        self.assertEqual(self.run_case(["-c", "cd --bogus"]),
                         (2, "", "cjsh: line 1: cd: invalid option: --bogus\n"))

    def test_expansion_diagnostics(self):
        for command, cause, status in (("unset NOPE; set -u; echo $NOPE", "NOPE: parameter not set", 127),
                                       ("echo $((1/0))", "Division by zero", 2)):
            with self.subTest(command=command):
                code, out, err = self.run_case(["-c", command])
                self.assertEqual((code, out, len(err.splitlines())), (status, "", 1))
                self.assertIn(cause, err)

    def test_command_suggestions(self):
        commands = Path(self.enter_home())
        for name in ("pico", "who", "shcomp"):
            command = commands / name
            command.touch(mode=0o755)
        for name in ("atos", "llvm-symbolizer"):
            symbolizer = shutil.which(name)
            if symbolizer:
                (commands / name).symlink_to(symbolizer)
        code, out, err = self.run_case(["-c", "ehco hi"], PATH=str(commands))
        self.assertEqual((code, out, err),
                         (127, "", "cjsh: line 1: ehco: command not found. Did you mean: echo?\n"))

    def test_cjshopt_usage(self):
        status, out, err = self.run_case(["-c", "cjshopt"])
        self.assertEqual((status, out, len(err.splitlines())), (1, "", 1))
        self.assertIn("Usage: cjshopt <subcommand> [options]", err)
        self.assertIn("cjshopt --help", err)
        status, out, err = self.run_case(["-c", "cjshopt --help"])
        self.assertEqual((status, err), (0, ""))
        self.assertIn("keybind", out)
        self.assertIn("agent-mode", out)

    def test_firstboot_banner_term_dumb(self):
        import pty
        import select

        def run(term):
            home = Path(self.enter_home())
            history = home / "history"
            prompt_ready = home / "prompt-ready"
            history.write_text("echo PRIVATE_HISTORY\n")
            (home / ".cjshrc").write_text(
                f"PROMPT_COMMAND='printf READY >> {prompt_ready}'\n"
                "PS1='PROMPT_TEST> '\n"
            )
            child_env = dict(os.environ, HOME=str(home), CJSH_HISTORY_FILE=str(history),
                             XDG_CONFIG_HOME=str(home / "config"),
                             XDG_CACHE_HOME=str(home / "cache"),
                             XDG_DATA_HOME=str(home / "data"),
                             XDG_STATE_HOME=str(home / "state"), TERM=term)
            master, slave = pty.openpty()
            child = subprocess.Popen([CJSH, "-i"], env=child_env, cwd=home,
                                     stdin=slave, stdout=slave, stderr=slave,
                                     start_new_session=True)
            os.close(slave)
            output = bytearray()

            def enter(command):
                paste = b"\x1b[200~" + command + b"\x1b[201~" if term != "dumb" else command
                os.write(master, paste)
                wait_for(lambda: command in output, 2)
                os.write(master, b"\r")

            def wait_for(check, timeout):
                deadline = time.monotonic() + timeout
                while time.monotonic() < deadline and not check():
                    if child.poll() is not None:
                        break
                    ready, _, _ = select.select([master], [], [], 0.05)
                    if ready:
                        try:
                            output.extend(os.read(master, 4096))
                        except OSError:
                            break
                self.assertTrue(check(), f"{term} shell missed its deadline: {bytes(output)!r}")

            def prompt_count(count):
                return (prompt_ready.exists()
                        and prompt_ready.read_text().count("READY") >= count)

            try:
                wait_for(lambda: prompt_count(1), 4)
                enter(b"printf 'EXECUTED:%s:END' suffix")
                wait_for(lambda: b"EXECUTED:suffix:END" in output, 4)
                wait_for(lambda: prompt_count(2), 4)
                enter(b"exit")
                self.assertEqual(child.wait(timeout=2), 0)
                return bytes(output)
            finally:
                if child.poll() is None:
                    try:
                        os.killpg(child.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    child.wait(timeout=2)
                os.close(master)

        with self.subTest(term="dumb"):
            dumb_output = run("dumb")
            self.assertNotIn(b"Be sure to give us a star on GitHub!", dumb_output)
        with self.subTest(term="xterm-256color"):
            normal_output = run("xterm-256color")
            self.assertIn(b"Be sure to give us a star on GitHub!", normal_output)
            self.assertIn(b"PROMPT_TEST> ", normal_output)

    def test_fc(self):
        for command in ("fc", "fc -e true", "fc -s", "fc -l"):
            with self.subTest(command=command):
                status, out, err = self.run_case(["-c", command])
                self.assertEqual((status, out), (1, ""))
                self.assertIn("Saved history requires an interactive shell", err)
        for option in ("-c", "--command"):
            status, out, err = self.run_case(["-c", f"fc {option} 'echo explicit'"])
            self.assertEqual(status, 0, err)
            self.assertIn("explicit", out.splitlines())
            self.assertNotIn("HISTORY_REPLAYED", out)


if __name__ == "__main__":
    result = unittest.main(exit=False).result
    failed = len({getattr(case, "test_case", case).id() for case, _ in result.failures + result.errors})
    print(f"CJSH_TEST_COUNTS passed={result.testsRun - failed} failed={failed} skipped=0")
    sys.exit(not result.wasSuccessful())
PYTHON
