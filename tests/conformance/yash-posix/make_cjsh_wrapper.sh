#!/bin/sh

# make_cjsh_wrapper.sh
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

# Write a cjsh wrapper for the yash harness. The harness runs the testee with HOME unset,
# so the wrapper sets HOME. Paths are baked in because the harness may clear other variables.
# Usage: make_cjsh_wrapper.sh CJSH_BINARY OUTPUT_PATH [extra cjsh args, e.g. --posix]
exec python3 -I - "$@" <<'PY'
import os
from pathlib import Path
import shlex
import sys

binary, output, *args = sys.argv[1:]
home = Path(os.environ.get("WORK") or "/tmp/cjsh-yash") / "home"
home.mkdir(parents=True, exist_ok=True)
wrapper = Path(output)
command = shlex.join([binary, *args])
wrapper.write_text(f'#!/bin/sh\nHOME={shlex.quote(str(home))} exec {command} "$@"\n')
wrapper.chmod(0o700)
PY
