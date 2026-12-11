#!/usr/bin/env python3

# record.py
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

"""Record the README demo SVGs.

Each scene in scenes.py types into cjsh inside a private tmux server. The recorder samples the
screen every 40 ms and renders the frames to an animated SVG. Every scene gets a new temporary
HOME, so your own history and startup files are not used or changed.

Requires tmux and git. Run from the repository root after a release build:

    .github/scripts/demos/record.py              # record every scene
    .github/scripts/demos/record.py completions  # record one scene
"""

import argparse
import os
import random
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import quote

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import render  # noqa: E402
import scenes  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
SOCKET = f"cjsh-demo-{os.getpid()}"
BASE_RC = """cjshopt history-tag-expansion off
abbr gs='git status --short --branch'
abbr gl='git log --oneline --decorate'
"""


def tmux(*args):
    return subprocess.run(["tmux", "-L", SOCKET, *args], capture_output=True, text=True).stdout


def git(cwd, *args):
    subprocess.run(["git", "-c", "user.name=demo", "-c", "user.email=demo@example.com", *args],
                   cwd=cwd, check=True, capture_output=True)


def make_home(tmp, scene, cjsh, env):
    """Create the demo HOME with a git project, startup files, history, and completion cache."""
    home = os.path.join(tmp, "home")
    project = os.path.join(home, "projects", "demo")
    for sub in ("src", "docs"):
        os.makedirs(os.path.join(project, sub))
    files = {
        "main.c": "int main(void) { return 0; }\n",
        "Makefile": "all:\n\tcc -o demo main.c\n",
        "README.md": "# demo\n",
        "src/util.c": "int add(int a, int b) { return a + b; }\n",
        "docs/guide.md": "# guide\n",
    }
    for name, text in files.items():
        with open(os.path.join(project, name), "w") as f:
            f.write(text)
    git(project, "init", "-q", "-b", "master")
    git(project, "add", "-A")
    git(project, "commit", "-qm", "init")

    cache = os.path.join(home, ".cache", "cjsh")
    os.makedirs(cache)
    open(os.path.join(cache, ".first_boot"), "w").close()
    rc = BASE_RC + scene.get("rc", "")
    real = scene.get("real_login", [])
    if real:
        # these commands need the recording user's own login, which the demo HOME does not have.
        # A wrapper on PATH keeps the real HOME and username off the screen.
        bin_dir = os.path.join(home, ".local", "bin")
        os.makedirs(bin_dir)
        for name in real:
            target = shutil.which(name)
            if not target:
                sys.exit(f"{name} is required for this scene but is not on PATH")
            wrapper = os.path.join(bin_dir, name)
            with open(wrapper, "w") as f:
                f.write(f'#!/bin/sh\nHOME={shlex.quote(os.environ["HOME"])} '
                        f'USER={shlex.quote(os.environ["USER"])} exec {shlex.quote(target)} "$@"\n')
            os.chmod(wrapper, 0o755)
        # a login shell reorders PATH from /etc/paths, so prepend the wrappers in the rc file
        rc = 'export PATH="$HOME/.local/bin:$PATH"\n' + rc
    with open(os.path.join(home, ".cjshrc"), "w") as f:
        f.write(rc)
    history = scene.get("history", [])
    if history:
        now = int(time.time())
        with open(os.path.join(cache, "history.txt"), "w") as f:
            for i, (command, code) in enumerate(history):
                stamp = now - (len(history) - i) * 97
                f.write(f"# timestamp={stamp} frequency=1 code={code} ms=0 "
                        f"cwd={quote(project, safe='')}\n{command}\n")
    # a new HOME has no completion cache, so build it now instead of during the first Tab
    subprocess.run(["env", "-i", *[f"{k}={v}" for k, v in {**env, "HOME": home}.items()], cjsh,
                    "-c", "generate-completions -q -s git cat ls grep"],
                   cwd=project, check=True, capture_output=True)
    return home, project


def record(name, scene, cjsh):
    w, h = scene["size"]
    random.seed(7)
    frames, stop = [], threading.Event()

    def sample(t0):
        last = None
        while not stop.is_set():
            out = tmux("capture-pane", "-e", "-p", "-t", "d", ";", "display", "-p", "-t", "d",
                       "#{cursor_x} #{cursor_y} #{cursor_flag}").split("\n")
            if len(out) > h and len(out[h].split()) == 3:
                cx, cy, flag = out[h].split()
                frame = (out[:h], int(cx), int(cy), flag == "1")
                if frame != last:
                    frames.append({"t": time.monotonic() - t0, "rows": frame[0],
                                   "cx": frame[1], "cy": frame[2], "cur": frame[3]})
                    last = frame
            time.sleep(0.04)

    def wait(seconds):
        time.sleep(seconds)

    def key(*names, gap=0.35):
        for n in names:
            tmux("send-keys", "-t", "d", n)
            time.sleep(gap)

    def wait_for(text, timeout=120, gone=False):
        """Wait until text is on the screen (or gone from it), for output with variable timing."""
        deadline = time.monotonic() + timeout
        while (text in tmux("capture-pane", "-p", "-t", "d")) == gone:
            if time.monotonic() > deadline:
                screen = tmux("capture-pane", "-p", "-t", "d").rstrip()
                raise TimeoutError(f"{name}: waited {timeout}s for {text!r}. Screen:\n{screen}")
            time.sleep(0.2)

    def typ(text, speed=0.075):
        # hex keys keep tmux from reading ";" as a command separator
        for ch in text:
            tmux("send-keys", "-t", "d", "-H", *[f"{b:02x}" for b in ch.encode()])
            time.sleep(speed * random.uniform(0.6, 1.5))

    tmp = os.path.realpath(tempfile.mkdtemp(prefix="cjsh-demo-"))
    try:
        env = {"TERM": "xterm-256color", "COLORTERM": "truecolor", "LANG": "en_US.UTF-8",
               "USER": "demo", "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
               **scene.get("env", {})}
        home, project = make_home(tmp, scene, cjsh, env)
        env["HOME"] = home
        command = ["env", "-i", *[f"{k}={v}" for k, v in env.items()], cjsh, "-l",
                   *scene.get("flags", [])]
        tmux("-f", "/dev/null", "new-session", "-d", "-s", "d", "-x", str(w), "-y", str(h),
             "-c", project, "sleep 0.6; exec " + " ".join(f"'{a}'" for a in command))
        tmux("set", "-g", "status", "off")
        t0 = time.monotonic()
        sampler = threading.Thread(target=sample, args=(t0,), daemon=True)
        sampler.start()
        scene["run"](typ=typ, key=key, wait=wait, wait_for=wait_for)
        stop.set()
        sampler.join()
        end = time.monotonic() - t0
    finally:
        tmux("kill-server")
        shutil.rmtree(tmp, ignore_errors=True)

    # the demo HOME hides the recording user, so a match here means a scene leaked it
    secrets = [os.environ["HOME"], os.environ["USER"]]
    for f in frames:
        for row in f["rows"]:
            leaked = [s for s in secrets if s in row]
            if leaked:
                sys.exit(f"{name}: a frame shows {leaked[0]!r}; change the scene and record again")

    out = os.path.join(ROOT, scene["output"])
    os.makedirs(os.path.dirname(out), exist_ok=True)
    print(f"{name}: ", end="")
    render.render({"w": w, "h": h, "end": end, "frames": frames}, out)


def main():
    parser = argparse.ArgumentParser(description="Record the README demo SVGs.")
    parser.add_argument("scenes", nargs="*", help=f"scenes to record (default: all of "
                        f"{', '.join(scenes.SCENES)})")
    parser.add_argument("--cjsh", default=os.path.join(ROOT, "build", "release", "cjsh"),
                        help="cjsh binary to record (default: build/release/cjsh)")
    args = parser.parse_args()
    unknown = [s for s in args.scenes if s not in scenes.SCENES]
    if unknown:
        parser.error(f"unknown scene: {', '.join(unknown)}")
    if not os.access(args.cjsh, os.X_OK):
        parser.error(f"cjsh binary not found: {args.cjsh}")
    for name in args.scenes or scenes.SCENES:
        record(name, scenes.SCENES[name], os.path.abspath(args.cjsh))


if __name__ == "__main__":
    main()
