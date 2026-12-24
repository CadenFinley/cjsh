#!/usr/bin/env sh

# test_script_extension_dispatch.sh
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

echo "Test: script extension dispatch..."

TESTS_PASSED=0
TESTS_FAILED=0
TESTS_SKIPPED=0

pass_case() {
    echo "PASS: $1"
    TESTS_PASSED=$((TESTS_PASSED + 1))
}

skip_case() {
    echo "SKIP: $1"
    TESTS_SKIPPED=$((TESTS_SKIPPED + 1))
}

TMP_DIR="$(mktemp -d)"
cleanup() {
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT INT TERM

SCRIPT_SH="$TMP_DIR/test_no_shebang.sh"
cat <<'EOF' > "$SCRIPT_SH"
echo "sh extension ok"
EOF
chmod +x "$SCRIPT_SH"

SCRIPT_SH_NOEXEC="$TMP_DIR/test_no_shebang_noexec.sh"
cat <<'EOF' > "$SCRIPT_SH_NOEXEC"
echo "sh extension noexec ok"
EOF

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_SH\"")
    if [ "$OUT" != "sh extension ok" ]; then
        echo "FAIL: .sh without shebang uses sh (got '$OUT')"
        exit 1
    else
        pass_case ".sh without shebang uses sh"
    fi

SCRIPT_SH_UPPER="$TMP_DIR/test_upper_no_shebang.SH"
cat <<'EOF' > "$SCRIPT_SH_UPPER"
echo "upper sh extension ok"
EOF
chmod +x "$SCRIPT_SH_UPPER"

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_SH_UPPER\"")
    if [ "$OUT" != "upper sh extension ok" ]; then
        echo "FAIL: uppercase .SH without shebang uses sh (got '$OUT')"
        exit 1
    else
        pass_case "uppercase .SH without shebang uses sh"
    fi

for OPTIONS in "" "--script-extension-interpreter" "--no-script-extension-interpreter"; do
    for EXEC in "" "exec "; do
        # shellcheck disable=SC2086
        OUT=$("$CJSH_PATH" --no-config $OPTIONS -c "${EXEC}\"$SCRIPT_SH_NOEXEC\"" 2>&1)
        EXIT_CODE=$?
        if [ "$EXIT_CODE" -ne 126 ]; then
            echo "FAIL: expected status 126 without execute permission (got $EXIT_CODE)"
            exit 1
        fi
    done
done
pass_case "script dispatch requires execute permission"

PATH_BIN="$TMP_DIR/pathbin"
PATH_HOME="$TMP_DIR/path_home"
mkdir -p "$PATH_BIN" "$PATH_HOME"
PATH_SCRIPT="$PATH_BIN/path_dispatch.SH"
cat <<'EOF' > "$PATH_SCRIPT"
echo "path dispatch ok"
EOF
chmod +x "$PATH_SCRIPT"

OUT=$(HOME="$PATH_HOME" CJSH_ENV= PATH="$PATH_BIN:$PATH" "$CJSH_PATH" --no-config --script-extension-interpreter -c "path_dispatch.SH")
if [ "$OUT" != "path dispatch ok" ]; then
    echo "FAIL: PATH lookup uses extension dispatch (got '$OUT')"
    exit 1
else
    pass_case "PATH lookup uses extension dispatch"
fi

cat > "$PATH_BIN/sh" <<'EOF'
#!/bin/sh
printf 'extension runner\n'
exec /bin/sh "$@"
EOF
chmod +x "$PATH_BIN/sh"
for EXEC in "" "exec "; do
    OUT=$(PATH="$PATH_BIN:$PATH" "$CJSH_PATH" --no-config -c "${EXEC}\"$SCRIPT_SH\"")
    if [ "$OUT" != "sh extension ok" ]; then
        echo "FAIL: extension runner ran by default (got '$OUT')"
        exit 1
    fi
    OUT=$(PATH="$PATH_BIN:$PATH" "$CJSH_PATH" --no-config --script-extension-interpreter -c "${EXEC}path_dispatch.SH")
    if [ "$OUT" != "$(printf 'extension runner\npath dispatch ok')" ]; then
        echo "FAIL: opt-in extension runner did not run (got '$OUT')"
        exit 1
    fi
done
pass_case "extension dispatch is opt-in for normal commands and exec"

TOGGLE_COMMAND='cjshopt script-extension-interpreter on >/dev/null
path_dispatch.SH
cjshopt script-extension-interpreter off >/dev/null
path_dispatch.SH'
OUT=$(PATH="$PATH_BIN:$PATH" "$CJSH_PATH" --no-config -c "$TOGGLE_COMMAND")
if [ "$OUT" != "$(printf 'extension runner\npath dispatch ok\npath dispatch ok')" ]; then
    echo "FAIL: the runtime option did not change script dispatch (got '$OUT')"
    exit 1
fi
OUT=$(PATH="$PATH_BIN:$PATH" "$CJSH_PATH" --no-config --posix --script-extension-interpreter -c "path_dispatch.SH")
if [ "$OUT" != "path dispatch ok" ]; then
    echo "FAIL: POSIX mode inferred an interpreter (got '$OUT')"
    exit 1
fi
pass_case "runtime configuration and POSIX mode control extension dispatch"

if command -v bash >/dev/null 2>&1; then
    SCRIPT_BASH="$TMP_DIR/test_no_shebang.bash"
    cat <<'EOF' > "$SCRIPT_BASH"
if [[ 1 -eq 1 ]]; then
    echo "bash extension ok"
fi
EOF
    chmod +x "$SCRIPT_BASH"

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_BASH\"")
    if [ "$OUT" != "bash extension ok" ]; then
        echo "FAIL: .bash without shebang uses bash (got '$OUT')"
        exit 1
    else
        pass_case ".bash without shebang uses bash"
    fi

    SCRIPT_SHEBANG="$TMP_DIR/test_shebang.sh"
    cat <<'EOF' > "$SCRIPT_SHEBANG"
#!/usr/bin/env bash
if [[ 2 -eq 2 ]] && [ -n "$BASH_VERSION" ]; then
    echo "shebang ok"
fi
EOF
    chmod +x "$SCRIPT_SHEBANG"

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_SHEBANG\"")
    if [ "$OUT" != "shebang ok" ]; then
        echo "FAIL: shebang takes precedence (got '$OUT')"
        exit 1
    else
        pass_case "shebang takes precedence"
    fi

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "exec \"$SCRIPT_SHEBANG\"")
    if [ "$OUT" != "shebang ok" ]; then
        echo "FAIL: exec uses the shebang interpreter (got '$OUT')"
        exit 1
    else
        pass_case "exec uses the shebang interpreter"
    fi

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_SHEBANG\" | cat")
    if [ "$OUT" != "shebang ok" ]; then
        echo "FAIL: pipeline uses the shebang interpreter (got '$OUT')"
        exit 1
    else
        pass_case "pipeline uses the shebang interpreter"
    fi
else
    skip_case "bash not found"
fi

if command -v zsh >/dev/null 2>&1; then
    SCRIPT_ZSH="$TMP_DIR/test_no_shebang.zsh"
    cat <<'EOF' > "$SCRIPT_ZSH"
print -r -- "zsh extension ok"
EOF
    chmod +x "$SCRIPT_ZSH"

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_ZSH\"")
    if [ "$OUT" != "zsh extension ok" ]; then
        echo "FAIL: .zsh without shebang uses zsh (got '$OUT')"
        exit 1
    else
        pass_case ".zsh without shebang uses zsh"
    fi
else
    skip_case "zsh not found"
fi

if command -v ksh >/dev/null 2>&1 && { ksh -c 'printf "%s\n" ok' >/dev/null 2>&1; } 2>/dev/null; then
    SCRIPT_KSH="$TMP_DIR/test_no_shebang.ksh"
    cat <<'EOF' > "$SCRIPT_KSH"
if [[ 1 -eq 1 ]]; then
    printf "%s\n" "ksh extension ok"
fi
EOF
    chmod +x "$SCRIPT_KSH"

    OUT=$("$CJSH_PATH" --no-config --script-extension-interpreter -c "\"$SCRIPT_KSH\"")
    if [ "$OUT" != "ksh extension ok" ]; then
        echo "FAIL: .ksh without shebang uses ksh (got '$OUT')"
        exit 1
    else
        pass_case ".ksh without shebang uses ksh"
    fi
else
    skip_case "ksh not found or unusable"
fi

echo "CJSH_TEST_COUNTS passed=$TESTS_PASSED failed=$TESTS_FAILED skipped=$TESTS_SKIPPED"
echo "PASS"
exit 0
