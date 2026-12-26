#!/usr/bin/env sh

# create-source-archive.sh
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

tag=${1:?Specify a stable release tag.}
output_directory=${2:?Specify the output directory.}
commit=$(git rev-parse HEAD)
version=$(CJSH_RELEASE_TAG="$tag" cmake -P cmake/CJSHVersion.cmake)
if [ "$tag" != "v$version" ] || [ "$(git rev-parse "refs/tags/$tag^{commit}")" != "$commit" ]; then
    echo "The release tag must match the source commit and version." >&2
    exit 1
fi

mkdir -p "$output_directory"
git -c tar.umask=0002 archive --format=tar.gz \
    --output="$output_directory/cjsh-$tag-source.tar.gz" \
    --add-virtual-file="cjsh-$version/VERSION:$version" \
    --prefix="cjsh-$version/" "$commit"
