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

build_args=(--preset release)
build_jobs=${CJSH_BUILD_JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-}}
if [[ -n $build_jobs ]]; then
    build_args+=(--parallel "$build_jobs")
else
    build_args+=(--parallel)
fi
lint_jobs=${CJSH_LINT_JOBS:-4}
test_jobs=${CJSH_TEST_JOBS:-${CTEST_PARALLEL_LEVEL:-4}}

cmake "${configure_args[@]}"
cmake --build "${build_args[@]}"
python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
python3 tests/lint.py --jobs "$lint_jobs"
ctest --preset release --parallel "$test_jobs" --output-on-failure
