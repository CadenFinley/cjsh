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
bin=$1; out=$2; shift 2
home=${WORK:-/tmp/cjsh-yash}/home
mkdir -p "$home"
printf '#!/bin/sh\nHOME=%s exec %s %s "$@"\n' "$home" "$bin" "$*" > "$out"
chmod +x "$out"
