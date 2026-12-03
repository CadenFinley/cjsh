#!/usr/bin/env sh

# setup-conformance.sh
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

for name in oils yash; do
    commit=$(awk -v n="$name" '$1 == n { print $2 }' tests/conformance/PINS)
    case "$name" in
        oils) url=https://github.com/oils-for-unix/oils.git ;;
        yash) url=https://github.com/magicant/yash.git ;;
    esac
    checkout="$RUNNER_TEMP/$name"
    git init -q "$checkout"
    git -C "$checkout" fetch -q --depth 1 "$url" "$commit"
    git -C "$checkout" checkout -q --detach FETCH_HEAD
    test "$(git -C "$checkout" rev-parse HEAD)" = "$commit"
done

(cd "$RUNNER_TEMP/yash" && ./configure --disable-nls && make -j4 yash)
printf 'CJSH_OILS_SPEC_DIR=%s\n' "$RUNNER_TEMP/oils" >> "$GITHUB_ENV"
printf 'CJSH_YASH_SRC_DIR=%s\n' "$RUNNER_TEMP/yash" >> "$GITHUB_ENV"
