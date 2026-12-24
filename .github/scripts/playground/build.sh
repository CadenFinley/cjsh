#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."

# Without Emscripten on this machine, run this script in the pinned container.
if ! command -v emcmake > /dev/null; then
    exec docker run --rm -v "$PWD:/src" -w /src emscripten/emsdk:7.0.5 sh -c \
        'git config --global --add safe.directory /src && bash .github/scripts/playground/build.sh'
fi
glue=$PWD/.github/scripts/playground
out=docs/src/assets/playground

# Asyncify lets the line editor wait for input. C++ exceptions report shell syntax errors.
emcmake cmake -S . -B build/playground -DCMAKE_BUILD_TYPE=MinSizeRel -DCJSH_BUILD_TESTS=OFF -DCJSH_STRIP_BINARY=OFF \
    -DCMAKE_CXX_FLAGS=-fexceptions \
    -DCMAKE_EXE_LINKER_FLAGS="-fexceptions -sASYNCIFY -sASYNCIFY_STACK_SIZE=262144 \
        -sSTACK_SIZE=4MB -sALLOW_MEMORY_GROWTH -sEXIT_RUNTIME -sENVIRONMENT=worker \
        -sEXPORTED_FUNCTIONS=_main,_raise --js-library=$glue/library.js --pre-js=$glue/pre.js $glue/shim.cpp \
        --embed-file=$glue/home@/home/web_user"
cmake --build build/playground --target cjsh --parallel
install -m 644 build/playground/cjsh.js build/playground/cjsh.wasm "$out"
