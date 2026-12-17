#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

has_llvm23() {
    clang-format --version 2>/dev/null | grep -Eq 'version 23\.' &&
        clang-tidy --version 2>/dev/null | grep -Eq 'version 23\.'
}

if ! has_llvm23; then
    if command -v brew >/dev/null; then
        llvm=$(brew --prefix llvm@23)
        export PATH="$llvm/bin:$PATH"
    fi
    if ! has_llvm23; then
        echo "Install clang-format and clang-tidy from LLVM 23." >&2
        exit 1
    fi
fi

configure_args=(--preset release)
common=$(git rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
add_checkout() {
    local option=$1 checkout="${common%/.git}/build/conformance/$2"
    if [[ -n ${!option:-} ]]; then
        configure_args+=("-D$option:PATH=${!option}")
    elif [[ -n $common && -d $checkout ]] &&
        ! grep -qs "^$option:[^=]*=." build/release/CMakeCache.txt; then
        configure_args+=("-D$option:PATH=$checkout")
    fi
}
add_checkout CJSH_OILS_SPEC_DIR oils
add_checkout CJSH_YASH_SRC_DIR yash

cmake "${configure_args[@]}"
cmake --build --preset release --parallel
python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
python3 tests/lint.py --jobs 4
ctest --preset release --parallel 4 --output-on-failure
