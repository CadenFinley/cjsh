#!/bin/sh

# update_baseline.sh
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

# Rerun every conformance suite and add the new passes to the pass lists in baseline/.
# A regression stops the update. Check "git diff baseline/": it must contain only added lines.
# Omit YASH_DIR to update only the experimental Bash pass list.
# Environment: CJSH_CONFORMANCE_LOCALE (default en_US.UTF-8), JOBS (Oils parallelism, default 4),
# CJSH_YASH_HARNESS (yash binary for the yash tests; default is yash in YASH_DIR or in PATH)
set -eu
if [ $# -ne 2 ] && [ $# -ne 3 ]; then
    echo "usage: $0 BUILD_DIR OILS_DIR [YASH_DIR]" >&2
    exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
build=$(cd "$1" && pwd)
oils=$(cd "$2" && pwd)
locale=${CJSH_CONFORMANCE_LOCALE:-en_US.UTF-8}
work=${TMPDIR:-/tmp}/cjsh-conformance-update
python3 -I "$here/run_conformance.py" oils --cjsh "$build/cjsh" --dialect bash \
    --suite-dir "$oils" --work "$work/oils-bash" --locale "$locale" --update
if [ $# -eq 2 ]; then
    exit 0
fi
yash=$(cd "$3" && pwd)
for dialect in native posix; do
    python3 -I "$here/run_conformance.py" oils --cjsh "$build/cjsh" --dialect "$dialect" \
        --suite-dir "$oils" --work "$work/oils-$dialect" --locale "$locale" --update
    python3 -I "$here/run_conformance.py" yash --cjsh "$build/cjsh" --dialect "$dialect" \
        --suite-dir "$yash" --work "$work/yash-$dialect" --harness "${CJSH_YASH_HARNESS:-}" --update
done
python3 -I "$here/corpus_check.py" "$build/cjsh" "$oils" "$work/corpus" --update
