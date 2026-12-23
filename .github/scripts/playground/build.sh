#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
src=cjsh-core/src
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Only these two helpers in parser_utils.cpp are independent of the POSIX runtime.
{
    echo '#include <cctype>'
    sed -n '/^bool is_hex_digit(/,/^}/p; /^int from_hex_digit(/,/^}/p' "$src/parsing/parser_utils.cpp"
} > "$tmp/hex.cpp"

zig c++ -std=c++17 -target wasm32-wasi -Oz -fno-exceptions -fno-rtti -s \
    -I"$src" -I"$src"/{builtin,expansion,shell,parsing,utils,interpreter,execution} \
    .github/scripts/playground/main.cpp "$src"/builtin/{boolean_commands,echo_command,builtin_help}.cpp \
    "$tmp/hex.cpp" -o "$tmp/playground.wasm"
install -m 644 "$tmp/playground.wasm" docs/assets/playground.wasm
