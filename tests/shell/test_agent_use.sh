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
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import unittest

CJSH = str(Path(sys.argv.pop()).resolve())


class AgentUse(unittest.TestCase):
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
        self.addCleanup(self.stop, child)
        return child, home

    def enter_home(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-agent-use-")
        self.addCleanup(directory.cleanup)
        return directory.name

    @staticmethod
    def stop(child):
        try:
            os.killpg(child.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        child.communicate(timeout=3)

    def run_case(self, args, **env):
        child, _ = self.start(args, **env)
        out, err = child.communicate(timeout=4)
        return child.returncode, out, err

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
    failed = len(result.failures) + len(result.errors)
    print(f"CJSH_TEST_COUNTS passed={result.testsRun - failed} failed={failed} skipped=0")
    sys.exit(not result.wasSuccessful())
PYTHON
