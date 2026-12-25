#!/usr/bin/env sh

# test_script_bytes_and_locale.sh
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

if [ -n "$CJSH" ]; then
    CJSH_PATH="$CJSH"
else
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

echo "Test: NUL bytes in scripts and locale variables..."

TESTS_PASSED=0
TESTS_FAILED=0
TESTS_SKIPPED=0

check() {
    if [ "$3" = "$2" ]; then
        echo "PASS: $1"
        TESTS_PASSED=$((TESTS_PASSED + 1))
    else
        echo "FAIL: $1: expected '$2', got '$3'"
        TESTS_FAILED=$((TESTS_FAILED + 1))
    fi
}

WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh_script_bytes.XXXXXX") || exit 1
trap 'rm -rf "$WORK_DIR"' EXIT
cd "$WORK_DIR" || exit 1

run() {
    HOME="$WORK_DIR" "$CJSH_PATH" --no-config "$@" 2>&1
}

# Command substitution removes NUL bytes, so show them as @.
show() {
    run "$@" | tr '\000' '@'
}

printf 'echo one \0two\n' >binary
printf 'echo a\necho one \0two\n' >text
for dialect in cjsh bash; do
    check "$dialect: a NUL byte in the first line makes a program" \
        "binary: binary: cannot execute binary file:126" \
        "$(run --dialect "$dialect" binary </dev/null):$(run --dialect "$dialect" binary >/dev/null; echo $?)"
done
check "posix: a script loses its NUL bytes" "one two" "$(show --posix binary </dev/null)"
for dialect in cjsh bash posix; do
    check "$dialect: a later line loses its NUL bytes" "a
one two" "$(show --dialect "$dialect" text </dev/null)"
    check "$dialect: standard input loses its NUL bytes" "one two" \
        "$(show --dialect "$dialect" <binary)"
    check "$dialect: a sourced file loses its NUL bytes" "one two" \
        "$(show --dialect "$dialect" -c '. ./binary' </dev/null)"
done

# Each change of a locale variable takes effect at once.
utf8=
for locale in en_US.UTF-8 C.UTF-8 en_US.utf8; do
    if [ "$(LC_ALL=$locale run -c 's=_μ_; echo ${#s}')" = 3 ]; then
        utf8=$locale
        break
    fi
done
if [ -n "$utf8" ]; then
    for dialect in cjsh bash; do
        check "$dialect: export, unset, and a prefix change the locale" "3 4 3 4 3" "$(
            env -u LC_ALL -u LC_CTYPE LANG="$utf8" HOME="$WORK_DIR" \
                "$CJSH_PATH" --no-config --dialect "$dialect" -c '
s=_μ_
length() { printf "%s " ${#s}; }
length
export LC_ALL=C
length
unset LC_ALL
length
LC_ALL=C length
echo ${#s}' 2>&1
        )"
    done
else
    echo "SKIP: no UTF-8 locale"
    TESTS_SKIPPED=1
fi

echo ""
echo "Script Byte and Locale Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=$TESTS_SKIPPED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
