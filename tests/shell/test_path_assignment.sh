#!/usr/bin/env sh

# test_path_assignment.sh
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

if [ -n "$CJSH" ]; then CJSH_PATH="$CJSH"; else CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"; fi
echo "Test: PATH variable assignment and inheritance..."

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

if "$CJSH_PATH" -c 'PATH="/custom/bin:$PATH"; echo $PATH' | grep -q "/custom/bin"; then
    pass_test "PATH assignment updates shell variable"
else
    fail_test "PATH assignment updates shell variable"
fi

if "$CJSH_PATH" -c 'PATH="/custom/bin:$PATH"; '"$CJSH_PATH"' -c "echo \$PATH"' | grep -q "/custom/bin"; then
    pass_test "PATH assignment inherited by child processes"
else
    fail_test "PATH assignment inherited by child processes"
fi

if "$CJSH_PATH" -c 'PATH="/test1:$PATH"; export PATH="/test2:$PATH"; echo $PATH' | grep -q "/test2:/test1"; then
    pass_test "PATH assignment works with subsequent export using \$PATH"
else
    fail_test "PATH assignment works with subsequent export using \$PATH"
fi

BASH_RESULT=$(bash -c 'PATH="/custom/bin:$PATH"; bash -c "echo \$PATH"' | grep -c "/custom/bin")
CJSH_RESULT=$("$CJSH_PATH" -c 'PATH="/custom/bin:$PATH"; '"$CJSH_PATH"' -c "echo \$PATH"' | grep -c "/custom/bin")

if [ "$BASH_RESULT" = "$CJSH_RESULT" ]; then
    pass_test "CJsh PATH behavior matches bash"
else
    fail_test "CJsh PATH behavior matches bash (bash: $BASH_RESULT, cjsh: $CJSH_RESULT)"
fi

if "$CJSH_PATH" -c 'MYVAR="test"; '"$CJSH_PATH"' -c "echo \$MYVAR"' | grep -q "test"; then
    fail_test "Regular variables should not be automatically exported"
else
    pass_test "Regular variables not automatically exported"
fi

TEMP_CARGO_DIR="/tmp/test_cargo_bin_$$"
mkdir -p "$TEMP_CARGO_DIR"
echo "#!/bin/sh" > "$TEMP_CARGO_DIR/testbin"
echo "echo 'test command found'" >> "$TEMP_CARGO_DIR/testbin"
chmod +x "$TEMP_CARGO_DIR/testbin"

if "$CJSH_PATH" -c "PATH=\"\$PATH:$TEMP_CARGO_DIR\"; which testbin" | grep -q "$TEMP_CARGO_DIR/testbin"; then
    pass_test "PATH assignment allows finding new commands"
else
    fail_test "PATH assignment allows finding new commands"
fi

LLVM_PATH="/usr/local/fake-llvm/bin"
if "$CJSH_PATH" -c "PATH=\"\$PATH:$TEMP_CARGO_DIR\"; export PATH=\"$LLVM_PATH:\$PATH\"; echo \$PATH" | grep -q "$TEMP_CARGO_DIR"; then
    pass_test "PATH assignment survives subsequent export with command substitution"
else
    fail_test "PATH assignment survives subsequent export with command substitution"
fi

rm -rf "$TEMP_CARGO_DIR"

# A shell that starts without PATH has the default path of the system as a shell variable, as in
# bash and dash. Commands do not inherit the value.
for dialect in "" --posix "--dialect bash"; do
    OUT=$(env -u PATH "$CJSH_PATH" --no-config $dialect -c '
        case ":$PATH:" in *:/bin:* | *:/usr/bin:*) echo default ;; *) echo "none [$PATH]" ;; esac
        env | grep -c "^PATH="
        command -v ls >/dev/null && echo found
        old=$PATH
        PATH=$PATH:/extra
        [ "$PATH" = "$old:/extra" ] && echo appended' 2>/dev/null)
    if [ "$OUT" = "default
0
found
appended" ]; then
        pass_test "a shell without PATH gets the default path (${dialect:-native})"
    else
        fail_test "a shell without PATH gets the default path (${dialect:-native}): got '$OUT'"
    fi
    OUT=$(PATH= "$CJSH_PATH" --no-config $dialect -c 'printf "[%s]\n" "$PATH"' 2>/dev/null)
    if [ "$OUT" = "[]" ]; then
        pass_test "an empty PATH from the environment stays empty (${dialect:-native})"
    else
        fail_test "an empty PATH from the environment stays empty (${dialect:-native}): got '$OUT'"
    fi
done

echo
echo "PATH Assignment Test Summary:"
echo "PASSED: $TESTS_PASSED"
echo "FAILED: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "All PATH assignment tests passed!"
    exit 0
else
    echo "Some PATH assignment tests failed!"
    exit 1
fi
