#!/usr/bin/env python3

# scenes.py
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

"""Demo scenes for record.py.

Each scene is a dict:
- size: terminal (columns, rows).
- output: SVG path relative to the repository root.
- rc: lines added to ~/.cjshrc after the shared setup in record.py.
- history: (command, exit code) pairs written to the history file before start.
- env, flags: extra environment variables and cjsh arguments.
- real_login: commands that run with the recording user's HOME and USER, for example an AI
  CLI that needs your login. The screen shows only the command name.
- run: a function that types the demo with typ(), key(), wait(), and wait_for().
"""


def overview(typ, key, wait, wait_for):
    wait(2.6)
    typ('echo "Hello, $USER! Today is $(date +%A)"')
    wait(1.4)
    key("Enter")
    wait(1.4)

    typ("git ch")
    wait(0.6)
    key("Tab")
    wait(1.6)
    key("Down", "Down", "Up", "Up", gap=0.45)
    wait(0.5)
    key("Enter")
    typ("-b feature/new-ui")
    wait(0.6)
    key("Enter")
    wait(1.6)

    typ("gs")
    wait(0.5)
    typ(" ")
    wait(1.3)
    key("Enter")
    wait(1.8)

    typ("gti log --oneline")
    wait(2.2)
    key("Enter")
    wait(1.8)

    key("C-l")
    wait(0.8)
    typ("for f in *.c Makefile; do")
    wait(0.4)
    key("Enter")
    typ('echo "found: $f"')
    wait(0.4)
    key("Enter")
    key("BSpace", "BSpace", gap=0.15)
    typ("done")
    wait(1.2)
    key("Enter")
    wait(1.8)

    typ("cat REA")
    wait(1.2)
    key("Right")
    wait(0.6)
    key("Enter")
    wait(1.6)

    key("C-r")
    wait(1.0)
    typ("hello", speed=0.12)
    wait(1.6)
    key("Enter")
    wait(3.5)


def completions(typ, key, wait, wait_for):
    wait(1.2)
    typ("git s")
    wait(0.5)
    key("Tab")
    wait(1.6)
    key("Down", "Down", "Down", "Down", gap=0.4)
    wait(0.6)
    key("Escape")
    wait(0.5)
    typ("w")
    wait(0.4)
    key("Tab")
    wait(1.0)
    key("C-u", gap=0.6)

    typ("cjshopt ")
    wait(0.5)
    key("Tab")
    wait(1.8)
    key("Down", "Down", gap=0.5)
    wait(0.4)
    key("Escape")
    key("C-u", gap=0.6)

    typ("git commit --")
    wait(0.5)
    key("Tab")
    wait(1.8)
    key("Down", "Down", gap=0.5)
    wait(0.4)
    key("Escape")
    key("C-u", gap=0.6)

    typ("cd ")
    key("Tab")
    wait(1.4)
    key("Down")
    wait(0.6)
    key("Enter")
    wait(0.5)
    key("Enter")
    wait(1.2)

    typ("cat ut")
    wait(0.5)
    key("Tab")
    wait(1.0)
    key("Enter")
    wait(1.4)

    key("Tab")
    wait(2.0)
    key("Escape")
    wait(2)


def highlighting(typ, key, wait, wait_for):
    wait(1.2)
    typ('grep -c "return" main.c src/*.c | sort > count.txt && echo "$((6 * 7))"')
    wait(1.6)
    key("Enter")
    wait(1.4)

    typ("if [ -f Makefile ]; then echo ok")
    wait(2.4)
    typ("; fi")
    wait(1.6)
    key("Enter")
    wait(1.4)

    typ("gti status")
    wait(2.4)
    key("Enter")
    wait(3)


def history(typ, key, wait, wait_for):
    wait(1.2)
    key("C-r")
    wait(1.2)
    typ("git", speed=0.14)
    wait(1.6)
    key("Down", "Down", gap=0.6)
    wait(0.6)
    key("M-s")
    wait(1.4)
    key("Escape")
    wait(0.8)

    typ("echo alpha beta gamma")
    key("Enter")
    wait(1.0)
    typ("^beta^BETA")
    wait(1.0)
    key("Enter")
    wait(1.2)
    typ("echo !$ !^")
    wait(1.0)
    key("Enter")
    wait(3)


def multiline(typ, key, wait, wait_for):
    wait(1.2)
    typ("greet() {")
    wait(0.4)
    key("Enter")
    typ('for name in "$@"; do')
    key("Enter")
    typ("printf 'hello, %s\\n' \"$name\"")
    key("Enter")
    key("BSpace", "BSpace", gap=0.15)
    typ("done")
    wait(1.2)
    key("Down")
    wait(0.6)
    key("Enter")
    wait(1.2)
    typ("greet alice bob")
    wait(0.8)
    key("Enter")
    wait(3)


def abbreviations(typ, key, wait, wait_for):
    wait(1.2)
    typ("abbr")
    key("Enter")
    wait(1.6)
    typ("gs")
    wait(0.5)
    typ(" ")
    wait(1.2)
    key("Enter")
    wait(1.4)
    typ("gl")
    wait(0.5)
    typ(" ")
    wait(1.0)
    key("Enter")
    wait(1.6)
    typ("cat docs/g")
    wait(1.2)
    key("Right")
    wait(0.6)
    key("Enter")
    wait(3)


def palette(typ, key, wait, wait_for):
    wait(1.2)
    typ("echo the command palette lists every editor action")
    wait(0.8)
    key("M-p")
    wait(2.0)
    key("Down", "Down", "Down", gap=0.4)
    wait(0.6)
    typ("clear", speed=0.12)
    wait(1.4)
    key("Enter")
    wait(1.6)
    key("F1")
    wait(4)
    key("Escape")
    wait(2)


def prompt(typ, key, wait, wait_for):
    wait(1.2)
    typ("PS1='[b color=hotpink]\\u[/] in [color=#87ceeb]\\w[/color] \\g\\n\\S '")
    wait(0.8)
    key("Enter")
    wait(1.6)
    typ("RPS1='[color=gray]\\A[/color]'")
    wait(0.8)
    key("Enter")
    wait(1.6)
    typ("false")
    key("Enter")
    wait(1.4)
    typ("true")
    key("Enter")
    wait(3)


def agent(typ, key, wait, wait_for):
    wait(1.2)
    typ("@@ count the lines in every .c file, largest first")
    wait(1.2)
    key("Enter")
    wait_for("agent command:")
    wait(2.0)
    key("Enter")
    wait(1.4)
    key("Enter")
    wait(2.0)

    typ("pack the src directory into src.tar.gz")
    wait(0.8)
    key("M-a")
    wait_for("agent command:")
    wait(2.0)
    key("Enter")
    wait(1.2)
    key("Enter")
    wait(1.4)

    typ("@@ what does git stash do? answer in one sentence")
    wait(0.8)
    key("Enter")
    wait_for("Running")
    wait_for("Running", gone=True)
    wait(4)


SCENES = {
    "overview": {"size": (110, 28), "output": "docs/src/cjsh_recording.svg", "run": overview,
                 "env": {"CJSH_SHOW_CREATED": "1"}, "flags": ["--show-startup-time"]},
    "completions": {"size": (100, 20), "output": "docs/src/demos/completions.svg",
                    "run": completions},
    "highlighting": {"size": (100, 16), "output": "docs/src/demos/highlighting.svg",
                     "run": highlighting},
    "history": {"size": (100, 20), "output": "docs/src/demos/history.svg", "run": history,
                "history": [("make", 0), ("git status --short", 0), ("git log --oneline -5", 0),
                            ("cc -Wall -o demo main.c", 1), ("git diff --stat", 0),
                            ("make clean && make", 0), ("git commit -am 'fix build'", 0),
                            ("./demo --version", 0)]},
    "multiline": {"size": (100, 18), "output": "docs/src/demos/multiline.svg", "run": multiline,
                  "rc": "cjshopt line-numbers-continuation on\n"},
    "abbreviations": {"size": (100, 18), "output": "docs/src/demos/abbreviations.svg",
                      "run": abbreviations},
    "palette": {"size": (100, 26), "output": "docs/src/demos/palette.svg", "run": palette},
    "prompt": {"size": (100, 14), "output": "docs/src/demos/prompt.svg", "run": prompt},
    "agent": {"size": (100, 24), "output": "docs/src/demos/agent.svg", "run": agent,
              "real_login": ["claude"],
              "rc": "cjshopt agent-mode set --trigger-prefix '@@ ' "
                    "--command 'claude -p --model haiku'\n"},
}
