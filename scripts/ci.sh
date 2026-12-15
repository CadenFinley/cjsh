#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

if ! command -v clang-tidy >/dev/null && command -v brew >/dev/null; then
    llvm=$(brew --prefix llvm@23)
    export PATH="$llvm/bin:$PATH"
fi

if common=$(git rev-parse --path-format=absolute --git-common-dir 2>/dev/null); then
    suites="${common%/.git}/build/conformance"
    if [[ -d "$suites/oils" && -d "$suites/yash" ]]; then
        export CJSH_OILS_SPEC_DIR="${CJSH_OILS_SPEC_DIR:-$suites/oils}"
        export CJSH_YASH_SRC_DIR="${CJSH_YASH_SRC_DIR:-$suites/yash}"
    fi
fi

cmake --preset release
cmake --build --preset release --parallel
python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
python3 tests/lint.py --jobs 4
ctest --preset release --parallel 4 --output-on-failure
