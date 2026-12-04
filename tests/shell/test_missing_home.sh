#!/usr/bin/env sh

# test_missing_home.sh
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

echo "Test: an unset or empty HOME..."

TESTS_PASSED=0
TESTS_FAILED=0

pass_test() {
    echo "PASS: $1"
    TESTS_PASSED=$((TESTS_PASSED + 1))
}

fail_test() {
    echo "FAIL: $1"
    TESTS_FAILED=$((TESTS_FAILED + 1))
}

# A scratch configuration directory keeps the real startup files out of the test.
TEST_DIR=$(mktemp -d)
cleanup() {
    rm -rf "$TEST_DIR"
}
trap cleanup EXIT INT TERM

check_home() {
    label=$1
    shift
    OUT=$(env "$@" CJSH_CONFIG_HOME="$TEST_DIR" "$CJSH_PATH" -c 'echo ok' 2>"$TEST_DIR/stderr")
    STATUS=$?
    ERR=$(cat "$TEST_DIR/stderr")
    if [ "$OUT" = "ok" ] && [ -z "$ERR" ] && [ "$STATUS" -eq 0 ]; then
        pass_test "$label"
    else
        fail_test "$label (status $STATUS, stdout '$OUT', stderr '$ERR')"
    fi
}

check_home "unset HOME gives no warning" -u HOME
check_home "empty HOME gives no warning" HOME=

# Without HOME and without an account entry, the home path is empty. Paths under it
# would then be relative to the working directory. A preloaded library makes
# getpwuid() return NULL. Skip when the library cannot be built or loaded.
TESTS_SKIPPED=0
cat >"$TEST_DIR/nopw.c" <<'EOF_C'
#include <pwd.h>
#include <stddef.h>
#include <sys/types.h>
static struct passwd* no_getpwuid(uid_t uid) { (void)uid; return NULL; }
#ifdef __APPLE__
__attribute__((used)) static struct { const void* replacement; const void* original; }
    interposers[] __attribute__((section("__DATA,__interpose"))) = {
        {(const void*)no_getpwuid, (const void*)getpwuid}};
#else
struct passwd* getpwuid(uid_t uid) { return no_getpwuid(uid); }
#endif
EOF_C
NOPW="$TEST_DIR/nopw.so"
if ${CC:-cc} -shared -fPIC -o "$NOPW" "$TEST_DIR/nopw.c" 2>/dev/null; then
    no_account() {
        env -u HOME -u CJSH_CONFIG_HOME LD_PRELOAD="$NOPW" DYLD_INSERT_LIBRARIES="$NOPW" \
            "$CJSH_PATH" "$@"
    }
    WORK="$TEST_DIR/work"
    mkdir "$WORK"
    if [ "$(cd "$WORK" && no_account -c 'echo ~' 2>/dev/null)" != "~" ]; then
        echo "SKIP: the getpwuid() library did not load"
        TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
    else
        (cd "$WORK" && no_account -c 'firstboot' >/dev/null 2>&1)
        FIRSTBOOT_STATUS=$?
        (cd "$WORK" && no_account -c 'history' >/dev/null 2>&1)
        LEFT=
        for generate in generate-rc generate-profile generate-env generate-logout; do
            (cd "$WORK" && no_account -c "cjshopt $generate" >/dev/null 2>&1)
        done
        # "~" in an override has no home to expand to.
        (cd "$WORK" && env -u HOME CJSH_CONFIG_HOME='~/x' LD_PRELOAD="$NOPW" \
            DYLD_INSERT_LIBRARIES="$NOPW" "$CJSH_PATH" -c 'cjshopt generate-rc' >/dev/null 2>&1)
        # fc -c needs no history. The editor records the path of the file that it gets.
        # It is a C program from the same compiler as the library: a script would run
        # /bin/sh, which can have another architecture (arm64e) and fail to load it.
        cat >"$TEST_DIR/editor.c" <<'EOF_C'
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char** argv) {
    FILE* log = fopen(getenv("EDITOR_LOG"), "a");
    if (log == NULL) return 1;
    fprintf(log, "%s\n", argc > 1 ? argv[1] : "");
    return fclose(log) == 0 ? 0 : 1;
}
EOF_C
        ${CC:-cc} -o "$TEST_DIR/editor" "$TEST_DIR/editor.c"
        EDITOR_LOG="$TEST_DIR/editor.log"
        export EDITOR_LOG
        FC_ERR=$( (cd "$WORK" && no_account -c "fc -e '$TEST_DIR/editor' -c ':'") 2>&1 >/dev/null)
        FC_STATUS=$?
        case $(cat "$TEST_DIR/editor.log" 2>/dev/null) in
            /*) ;;
            *)
                LEFT="fc-file:$(cat "$TEST_DIR/editor.log" 2>/dev/null) (fc status $FC_STATUS: $FC_ERR) "
                ;;
        esac
        LEFT="$LEFT$(cd "$WORK" && find . -mindepth 1 | head -5 | tr '\n' ' ')"
        if [ "$FIRSTBOOT_STATUS" -eq 1 ] && [ -z "$LEFT" ]; then
            pass_test "no home directory writes no files in the working directory"
        else
            fail_test "no home directory (firstboot status $FIRSTBOOT_STATUS, files: $LEFT)"
        fi
    fi
else
    echo "SKIP: no C compiler for the getpwuid() library"
    TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
fi

echo ""
echo "=== Test Summary ==="
TOTAL_TESTS=$((TESTS_PASSED + TESTS_FAILED))
echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=$TESTS_SKIPPED"

if [ $TESTS_FAILED -eq 0 ]; then
    echo "All tests passed! ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 0
else
    echo "Some tests failed. ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 1
fi
