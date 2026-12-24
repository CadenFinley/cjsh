#!/usr/bin/env python3

# test_bash_plugins.py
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

"""Exercise Bash prompt hooks with an isolated interactive shell."""

import os
from pathlib import Path
import shutil
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "core"))
from pty_support import normalize_terminal_output
from test_agent_mode_interactive import COMMAND_OUTPUT_END, PROMPT_INPUT_START, Session


def exercise(binary, tools, home):
    tool = tools[0]
    env = {
        "PATH": os.environ["PATH"],
        "XDG_CACHE_HOME": str(home / "cache"),
        "XDG_DATA_HOME": str(home / "data"),
        "STARSHIP_CONFIG": str(home / "starship.toml"),
        "_ZO_DATA_DIR": str(home / "zoxide"),
        "LC_ALL": "C",
        "PS0": "$(touch inherited-code)",
    }
    (home / "zoxide").mkdir()
    (home / "dir with spaces").mkdir()
    (home / "starship.toml").write_text('add_newline = false\nformat = "STARMARK"\n')
    (home / "test.omp.json").write_text(
        '{"version":3,"blocks":[{"type":"prompt","alignment":"left","segments":'
        '[{"type":"text","style":"plain","template":"POSHMARK"}]}]}'
    )
    init = {
        "hooks": """render() { printf 'CALLBACK'; }
PS1='$(render)'
PROMPT_COMMAND=('printf "first=%s;" "$?"' '' 'printf "second=%s;" "$?"')
""",
        "starship": 'eval "$(starship init bash)"',
        "oh-my-posh": 'eval "$(oh-my-posh init bash --config "$HOME/test.omp.json")"',
        "zoxide": 'eval "$(zoxide init bash)"',
    }
    (home / ".cjshrc").write_text("PS1='PLAINMARK'\n" + "\n".join(init[name] for name in tools) + "\n")
    with patch.dict(os.environ, env, clear=True):
        session = Session(binary, str(home), cwd=str(home), prompt_vars=True,
                          shell_args=("--dialect", "bash"))
    checks = 0
    try:
        session.wait_for(PROMPT_INPUT_START, timeout=10)
        marker = {"starship": b"STARMARK", "oh-my-posh": b"POSHMARK",
                  "hooks": b"CALLBACK", "zoxide": b"PLAINMARK"}[tool]

        def check(output, expected):
            nonlocal checks
            text = normalize_terminal_output(bytes(output))
            if expected not in text or b"cjsh:" in text or b"configuration issue" in text:
                raise AssertionError(f"{tool} expected {expected!r} in {text[-1400:]!r}")
            checks += 1

        def run(command, expected, prompt=marker):
            start = len(session.output)
            session.run_command(command)
            end = session.output.index(COMMAND_OUTPUT_END, start)
            check(session.output[end:], prompt)
            check(session.output[start:], expected)

        check(session.output, marker)
        if tool == "hooks":
            run(b"false", b"first=1;second=1;")
            run(b'printf "rc=%s" "$?"', b"rc=1")
            run(b"shopt -u promptvars", b"$(render)", prompt=b"$(render)")
            run(b"shopt -s promptvars", marker)
            run(b"PROMPT_COMMAND=()", marker)
            run(b"PS0='$(printf BEFORE)'", marker)
            run(b"true", b"BEFORE")
        if "zoxide" in tools:
            run(b"cd 'dir with spaces'", marker)
            run(b"cd ..", marker)
            run(b"z spaces", marker)
            run(b'printf "jump=%s" "${PWD##*/}"', b"jump=dir with spaces")
            run(b"z -", marker)
            run(b'printf "back=%s" "$PWD"', b"back=" + os.fsencode(home))
        if tool in ("starship", "oh-my-posh"):
            run(b"true | false", marker)
            if tool == "starship":
                run(b'printf "probe=%s:%s" "$STARSHIP_CMD_STATUS" "${STARSHIP_PIPE_STATUS[*]}"', b"probe=1:0 1")
                run(b'printf "key=%s" "${#STARSHIP_SESSION_KEY}"; [[ $STARSHIP_SESSION_KEY != 0000000000000000 ]] && echo valid', b"key=16valid")
            else:
                run(b'printf "probe=%s:%s" "$_omp_status" "${_omp_pipestatus[*]}"', b"probe=1:0 1")
                run(b'printf "timed=%s" "$_omp_no_status"', b"timed=false")
        if any(home.rglob("inherited-code")):
            raise AssertionError("The shell executed PS0 from the environment.")
    finally:
        session.close()
    print(f"CJSH_TEST_COUNTS passed={checks + 1} failed=0 skipped=0")


if __name__ == "__main__":
    binary, group = sys.argv[1:]
    tools = group.split("+")
    for name in tools:
        if name != "hooks" and not shutil.which(name):
            print(f"SKIP: Install {name} to test its Bash integration.")
            sys.exit(77)
    with tempfile.TemporaryDirectory(prefix="cjsh-plugin-") as tmp:
        exercise(str(Path(binary).resolve()), tools, Path(tmp).resolve())
