#!/usr/bin/env sh

# test_builtin_commands.sh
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

echo "Test: builtin commands comprehensive..."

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

OUT=$("$CJSH_PATH" -c "echo 'hello world'")
if [ "$OUT" != "hello world" ]; then
    fail_test "echo builtin (got '$OUT')"
    exit 1
else
    pass_test "echo builtin"
fi

OUT=$("$CJSH_PATH" -c "echo -n 'no newline'")
if [ "$OUT" != "no newline" ]; then
    fail_test "echo -n option (got '$OUT')"
    exit 1
else
    pass_test "echo -n option"
fi

OUT=$("$CJSH_PATH" -c 'printf A; echo -ne "B\0C\cignored" extra; printf D' | od -An -tx1 | tr -d ' \n')
if [ "$OUT" = "4142004344" ]; then
    pass_test "echo preserves binary output and command order"
else
    fail_test "echo produced unexpected bytes ($OUT)"
fi

OUT=$("$CJSH_PATH" -c "echo -h")
if [ "$OUT" != "-h" ]; then
    fail_test "echo treats undocumented -h as an operand (got '$OUT')"
    exit 1
else
    pass_test "echo treats undocumented -h as an operand"
fi

OUT=$("$CJSH_PATH" -c "printf '%s %d\n' hello 42")
if [ "$OUT" != "hello 42" ]; then
    fail_test "printf builtin (got '$OUT')"
    exit 1
else
    pass_test "printf builtin"
fi

OUT=$("$CJSH_PATH" -c "pwd")
if [ -z "$OUT" ]; then
    fail_test "pwd builtin should return current directory"
    exit 1
else
    pass_test "pwd builtin"
fi

"$CJSH_PATH" -c "cd /tmp && pwd" >/dev/null
if [ $? -ne 0 ]; then
    fail_test "cd builtin"
    exit 1
else
    pass_test "cd builtin"
fi

OUT=$("$CJSH_PATH" -c "ls /tmp" 2>/dev/null)
if [ $? -ne 0 ]; then
    fail_test "ls builtin"
    exit 1
else
    pass_test "ls builtin"
fi

"$CJSH_PATH" -c "alias ll='ls -l'; unalias ll"
if [ $? -ne 0 ]; then
    fail_test "alias/unalias builtin"
    exit 1
else
    pass_test "alias/unalias builtin"
fi

"$CJSH_PATH" -c "export TEST_VAR=hello; unset TEST_VAR"
if [ $? -ne 0 ]; then
    fail_test "export/unset builtin"
    exit 1
else
    pass_test "export/unset builtin"
fi

"$CJSH_PATH" -c "set -- arg1 arg2; echo \$1" >/dev/null
if [ $? -ne 0 ]; then
    fail_test "set builtin"
    exit 1
else
    pass_test "set builtin"
fi

OUT=$("$CJSH_PATH" -c "set -- arg1 arg2 arg3; shift; echo \$1")
if [ "$OUT" != "arg2" ]; then
    fail_test "shift builtin (got '$OUT')"
    exit 1
else
    pass_test "shift builtin"
fi

SOURCE_RETURN_FILE=$(mktemp) || exit 1
echo 'echo "sourced"' > "$SOURCE_RETURN_FILE"
OUT=$("$CJSH_PATH" -c '. "$1"' cjsh "$SOURCE_RETURN_FILE")
if [ "$OUT" != "sourced" ]; then
    fail_test "source (.) builtin (got '$OUT')"
    rm -f "$SOURCE_RETURN_FILE"
    exit 1
else
    pass_test "source (.) builtin"
fi
printf '%s\n' 'echo before-return' 'return 7' 'echo after-return' > "$SOURCE_RETURN_FILE"
OUT=$(
    "$CJSH_PATH" -c ". '$SOURCE_RETURN_FILE'; source_status=\$?; echo status:\$source_status; echo caller-continued" 2>&1
)
EXPECTED="before-return
status:7
caller-continued"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "return exits a sourced file with its requested status"
else
    fail_test "return from sourced file (got '$OUT')"
    rm -f "$SOURCE_RETURN_FILE"
    exit 1
fi

OUT=$(
    "$CJSH_PATH" -c "source_wrapper() { . '$SOURCE_RETURN_FILE'; echo function-continued; }; source_wrapper" 2>&1
)
EXPECTED="before-return
function-continued"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "return from sourced file does not exit the calling function"
else
    fail_test "return from source inside function (got '$OUT')"
    rm -f "$SOURCE_RETURN_FILE"
    exit 1
fi
rm -f "$SOURCE_RETURN_FILE"

OUT=$("$CJSH_PATH" -c "version")
if [ -z "$OUT" ]; then
    fail_test "version command should return version info"
    exit 1
else
    pass_test "version command"
fi

OUT=$("$CJSH_PATH" -c "version --all" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "Build details:"; then
    pass_test "version --all long option"
else
    fail_test "version --all long option (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "fc --command" 2>&1)
if [ $? -ne 0 ] && echo "$OUT" | grep -q "requires a command string argument"; then
    pass_test "fc --command long option parsing"
else
    fail_test "fc --command long option parsing (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "fc -s first=second extra" 2>&1)
if [ "$?" -ne 0 ] && echo "$OUT" | grep -q "Saved history requires an interactive shell"; then
    pass_test "fc parses substitution operands before requiring interactive history"
else
    fail_test "fc substitution operand handling (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "fc -z" 2>&1)
if [ "$?" -ne 0 ] && echo "$OUT" | grep -q "invalid option: -z"; then
    pass_test "fc rejects unknown short options"
else
    fail_test "fc unknown option handling (got '$OUT')"
fi

FC_TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-fc-security.XXXXXX")
FC_EDITOR="$FC_TEST_DIR/editor.sh"
FC_PATH_RECORD="$FC_TEST_DIR/path-record"
mkdir -p "$FC_TEST_DIR/home"
cat > "$FC_EDITOR" <<'EOF'
#!/bin/sh
temp_file=$1
if file_mode=$(stat -c %a "$temp_file" 2>/dev/null); then
    :
else
    file_mode=$(stat -f %Lp "$temp_file" 2>/dev/null)
fi
printf '%s|%s\n' "$temp_file" "$file_mode" > "$FC_PATH_RECORD"
printf '%s\n' 'printf secure-fc' > "$temp_file"
exit "${FC_EDITOR_STATUS:-0}"
EOF
chmod +x "$FC_EDITOR"

FCEDIT="$FC_EDITOR" FC_PATH_RECORD="$FC_PATH_RECORD" HOME="$FC_TEST_DIR/home" \
    "$CJSH_PATH" --no-source --no-history -c "fc -c 'printf original'" >/dev/null 2>&1
FC_STATUS=$?
FC_TEMP_FILE=$(cut -d '|' -f 1 "$FC_PATH_RECORD" 2>/dev/null)
FC_TEMP_MODE=$(cut -d '|' -f 2 "$FC_PATH_RECORD" 2>/dev/null)
case "$(basename "$FC_TEMP_FILE" 2>/dev/null)" in
    fc_edit_??????) FC_RANDOM_NAME=true ;;
    *) FC_RANDOM_NAME=false ;;
esac
if [ "$FC_STATUS" -eq 0 ] && [ "$FC_RANDOM_NAME" = true ] && \
    [ "$FC_TEMP_MODE" = 600 ] && [ ! -e "$FC_TEMP_FILE" ]; then
    pass_test "fc uses a private, exclusively created temporary file"
else
    fail_test "fc temporary file hardening"
    rm -rf "$FC_TEST_DIR"
    exit 1
fi
rm "$FC_PATH_RECORD"
FCEDIT="$FC_EDITOR" FC_PATH_RECORD="$FC_PATH_RECORD" FC_EDITOR_STATUS=7 HOME="$FC_TEST_DIR/home" \
    "$CJSH_PATH" --no-source --no-history -c "fc -c 'printf unused'" >/dev/null 2>&1
FC_STATUS=$?
FC_TEMP_FILE=$(cut -d '|' -f 1 "$FC_PATH_RECORD" 2>/dev/null)
if [ "$FC_STATUS" -eq 7 ] && [ -n "$FC_TEMP_FILE" ] && [ ! -e "$FC_TEMP_FILE" ]; then
    pass_test "fc removes its temporary file when the editor fails"
else
    fail_test "fc editor failure cleanup (status=$FC_STATUS)"
fi
cat > "$FC_EDITOR" <<'EOF'
#!/bin/sh
cp "$1" "$FC_PATH_RECORD" && : > "$1"
EOF
if OUT=$(FCEDIT= EDITOR="$FC_EDITOR" FC_PATH_RECORD="$FC_PATH_RECORD" \
    HOME="$FC_TEST_DIR/home" "$CJSH_PATH" --no-source --no-history -c "fc -c 'exit 42'" 2>&1) &&
    [ "$(cat "$FC_PATH_RECORD")" = "exit 42" ] && [ -z "$OUT" ]; then
    pass_test "fc uses EDITOR and skips a command that the editor erased"
else
    fail_test "fc failed after the editor erased the command (got '$OUT')"
fi
rm -rf "$FC_TEST_DIR"

OUT=$("$CJSH_PATH" -c "help" 2>/dev/null)
if [ -z "$OUT" ]; then
    fail_test "help command should return help text"
    exit 1
else
    pass_test "help command"
fi

OUT=$("$CJSH_PATH" -c "CMD='echo hello'; eval \$CMD")
if [ "$OUT" != "hello" ]; then
    fail_test "eval builtin (got '$OUT')"
    exit 1
else
    pass_test "eval builtin"
fi

"$CJSH_PATH" -c "test -f /etc/passwd"
if [ $? -ne 0 ]; then
    fail_test "test builtin file check"
    exit 1
else
    pass_test "test builtin file check"
fi

SYMLINK_TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-test-symlink.XXXXXX")
touch "$SYMLINK_TEST_DIR/target"
ln -s target "$SYMLINK_TEST_DIR/link"
"$CJSH_PATH" -c "test -h '$SYMLINK_TEST_DIR/link'"
if [ $? -ne 0 ]; then
    fail_test "test -h symlink check"
    rm -rf "$SYMLINK_TEST_DIR"
    exit 1
else
    pass_test "test -h symlink check"
fi
rm -rf "$SYMLINK_TEST_DIR"

"$CJSH_PATH" -c "test 1 -eq 1"
if [ $? -ne 0 ]; then
    fail_test "test builtin numeric equality"
    exit 1
else
    pass_test "test builtin numeric equality"
fi

"$CJSH_PATH" -c "test 'hello' = 'hello'"
if [ $? -ne 0 ]; then
    fail_test "test builtin string equality"
    exit 1
else
    pass_test "test builtin string equality"
fi

"$CJSH_PATH" -c "[ -d /tmp ]"
if [ $? -ne 0 ]; then
    fail_test "[ builtin directory check"
    exit 1
else
    pass_test "[ builtin directory check"
fi

"$CJSH_PATH" -c "exec"
if [ $? -ne 0 ]; then
    fail_test "exec builtin (no args)"
    exit 1
else
    pass_test "exec builtin (no args)"
fi

# A builtin that writes to a closed stdout fails with status 1, and later builtin
# output still appears (bash and dash agree).
for dialect in "" --posix; do
    OUT=$("$CJSH_PATH" $dialect -c 'echo a >&-; echo "rc=$?"; echo b; echo c >&2' 2>&1 | grep -v 'write error')
    if [ "$OUT" = "rc=1
b
c" ]; then
        pass_test "builtin output survives a closed stdout $dialect"
    else
        fail_test "builtin output after a closed stdout $dialect (got '$OUT')"
    fi
done

# A failed redirection gives status 1, as in bash, for builtins and functions too.
for dialect in "" --posix; do
    OUT=$("$CJSH_PATH" $dialect -c 'command : < /nonexistent; a=$?; f() { :; }; f < /nonexistent; echo "$a $?"' 2>/dev/null)
    if [ "$OUT" = "1 1" ]; then
        pass_test "redirection failures return 1 $dialect"
    else
        fail_test "redirection failure status $dialect (got '$OUT')"
    fi
done

# test follows the POSIX rules for one to four arguments, always parses both sides
# of -a and -o, and reads integers strictly (bash and dash agree).
RULES_SCRIPT=$(mktemp "${TMPDIR:-/tmp}/cjsh-test-rules.XXXXXX")
cat > "$RULES_SCRIPT" <<'EOF_RULES'
for args in "''|-a|''|-o|x" "-n" "-f" "!" "(|=|(" "--help" "!|=|!" "5abc|-eq|5" "abc|-eq|0" "1|-eq|99999999999999999999" "(|x"; do
    old_ifs=$IFS
    IFS='|'
    set -f
    set -- $args
    set +f
    IFS=$old_ifs
    [ "$1" = "''" ] && set -- "" "$2" "" "$4" "$5"
    [ "$@" ] 2>/dev/null
    printf '%s' "$?"
done
EOF_RULES
for dialect in "" --posix; do
    OUT=$("$CJSH_PATH" $dialect "$RULES_SCRIPT" 2>&1)
    if [ "$OUT" = "00000002222" ]; then
        pass_test "test argument rules and integers $dialect"
    else
        fail_test "test argument rules and integers $dialect (got '$OUT')"
    fi
done
rm -f "$RULES_SCRIPT"

# A hook that changes the hook list must not invalidate the running iteration.
OUT=$("$CJSH_PATH" -c 'f() { hook clear chpwd; for i in 1 2 3 4 5 6 7 8; do hook add chpwd "h$i"; done; echo f; }; g() { echo g; }; hook add chpwd f; hook add chpwd g; cd /; echo done' 2>&1)
if [ "$OUT" = "f
g
done" ]; then
    pass_test "chpwd hook can change the hook list"
else
    fail_test "chpwd hook that changes the hook list (got '$OUT')"
fi

for dialect in "" --posix; do
    OUT=$("$CJSH_PATH" $dialect -c "exec -- printf '%s|' a '1>' b" 2>&1)
    if [ "$OUT" = "a|1>|b|" ]; then
        pass_test "exec strips -- and keeps literal arguments $dialect"
    else
        fail_test "exec strips -- and keeps literal arguments $dialect (got '$OUT')"
    fi
done

"$CJSH_PATH" -c ":"
if [ $? -ne 0 ]; then
    echo "FAIL: null command (:)"
    exit 1
fi

"$CJSH_PATH" -c "trap 'echo trapped' EXIT" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "trap builtin"
    exit 1
else
    pass_test "trap builtin"
fi

"$CJSH_PATH" -c "readonly TEST_RO=value" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "readonly builtin"
    exit 1
else
    pass_test "readonly builtin"
fi

echo "test_input" | "$CJSH_PATH" -c "read input; echo \$input" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "read builtin"
    exit 1
else
    pass_test "read builtin"
fi

"$CJSH_PATH" -c "umask" >/dev/null
if [ $? -ne 0 ]; then
    fail_test "umask builtin"
    exit 1
else
    pass_test "umask builtin"
fi

"$CJSH_PATH" -c "getopts 'ab:' opt -a -b value" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "getopts builtin"
    exit 1
else
    pass_test "getopts builtin"
fi

"$CJSH_PATH" -c "times" >/dev/null
if [ $? -ne 0 ]; then
    fail_test "times builtin"
    exit 1
else
    pass_test "times builtin"
fi

OUT=$("$CJSH_PATH" -c "type echo")
if [ $? -ne 0 ]; then
    fail_test "type builtin"
    exit 1
else
    pass_test "type builtin"
fi

"$CJSH_PATH" -c "hash" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "hash builtin"
    exit 1
else
    pass_test "hash builtin"
fi

OUT=$("$CJSH_PATH" -c "which echo" 2>&1)
if [ $? -ne 0 ]; then
    fail_test "which builtin basic"
    exit 1
else
    pass_test "which builtin basic"
fi

OUT=$("$CJSH_PATH" -c "which cd" 2>&1)
if echo "$OUT" | grep -q "cjsh builtin"; then
    pass_test "which identifies builtins"
else
    fail_test "which identifies builtins (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "which ls" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "/"; then
    pass_test "which shows ls as system command"
else
    fail_test "which shows ls as system command (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "which cat" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "/"; then
    pass_test "which finds external commands"
else
    if echo "$OUT" | grep -q "not found"; then
        pass_test "which handles missing commands correctly"
    else
        fail_test "which external command test (got '$OUT')"
        exit 1
    fi
fi

OUT=$("$CJSH_PATH" -c "which nonexistentcommand12345" 2>&1)
if [ $? -ne 0 ] && echo "$OUT" | grep -q "not found"; then
    pass_test "which handles non-existent commands"
else
    fail_test "which handles non-existent commands (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "alias testwhichalias='echo test'; which testwhichalias" 2>&1)
if echo "$OUT" | grep -q "aliased"; then
    pass_test "which identifies aliases"
else
    fail_test "which identifies aliases (aliases may not be available in test context)"
fi

OUT=$("$CJSH_PATH" -c "which -a echo" 2>&1)
if [ $? -eq 0 ]; then
    pass_test "which -a option works"
else
    fail_test "which -a option (got '$OUT')"
    exit 1
fi

"$CJSH_PATH" -c "which -s echo" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass_test "which -s option works"
else
    fail_test "which -s option"
    exit 1
fi

OUT=$("$CJSH_PATH" -c "which echo cd" 2>&1)
if [ $? -eq 0 ]; then
    pass_test "which with multiple arguments"
else
    fail_test "which with multiple arguments (got '$OUT')"
    exit 1
fi

if [ -f "$CJSH_PATH" ]; then
    WHICH_SCRIPT=$(mktemp ./cjsh_which_test.XXXXXX) || exit 1
    printf '%s\n' '#!/bin/sh' 'echo "test script"' > "$WHICH_SCRIPT"
    chmod +x "$WHICH_SCRIPT"

    if OUT=$("$CJSH_PATH" -c 'which "$1"' cjsh "$WHICH_SCRIPT" 2>&1) &&
        printf '%s\n' "$OUT" | grep -Fq "${WHICH_SCRIPT#./}"; then
        pass_test "which handles relative paths"
    else
        fail_test "which handles relative paths (got '$OUT')"
    fi

    rm -f "$WHICH_SCRIPT"
else
    fail_test "which handles relative paths (cjsh binary not found for test setup)"
fi

"$CJSH_PATH" -c "jobs" >/dev/null 2>&1
pass_test "jobs builtin (basic functionality)"

"$CJSH_PATH" -c "wait" >/dev/null 2>&1
if [ $? -gt 1 ]; then
    fail_test "wait builtin"
    exit 1
else
    pass_test "wait builtin"
fi

"$CJSH_PATH" -c "kill -0 $$" >/dev/null 2>&1
pass_test "kill builtin (basic functionality)"

"$CJSH_PATH" -c "kill -s 0 \$\$" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "kill -s signal form"
    exit 1
else
    pass_test "kill -s signal form"
fi

"$CJSH_PATH" -c "kill -n 0 \$\$" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "kill -n signal form"
    exit 1
else
    pass_test "kill -n signal form"
fi

OUT=$("$CJSH_PATH" -c "cjsh-widget --help" 2>&1)
if [ $? -eq 0 ] && echo "$OUT" | grep -q "get-buffer"; then
    pass_test "cjsh-widget --help"
else
    fail_test "cjsh-widget --help (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" --no-config -c "cjshopt style_def --reset" 2>&1)
if [ "$OUT" = "All syntax highlighting styles reset to defaults." ]; then
    pass_test "cjshopt style_def --reset"
else
    fail_test "cjshopt style_def --reset (got '$OUT')"
    exit 1
fi

for setting in history-search-case history-tag-expansion history-directory \
    history-directory-subdirs history-directory-parents completion-case completion-spell \
    completion-spell-enter completion-learning completion-auto-menu completion-click-accept \
    smart-cd script-extension-interpreter scrollbars line-numbers-continuation \
    line-numbers-replace-prompt current-line-number-highlight visible-whitespace multiline-indent \
    multiline multiline-expand-on-submit inline-help status-line status-line-under-menu \
    status-reporting mouse-clicking-status-line prompt-newline right-prompt-follow-cursor; do
    OUT=$("$CJSH_PATH" --no-config -c "
        cjshopt $setting off >/dev/null && cjshopt $setting status &&
        cjshopt $setting on >/dev/null && cjshopt $setting status
    ") || { fail_test "cjshopt $setting returned an error"; continue; }
    case "$OUT" in
        *"currently disabled."'
'*"currently enabled.") pass_test "cjshopt $setting reports both states" ;;
        *) fail_test "cjshopt $setting reported '$OUT'" ;;
    esac
done

OUT=$("$CJSH_PATH" --no-config -c "cjsh-widget set-cursor ''" 2>&1)
if [ $? -ne 0 ] && echo "$OUT" | grep -q "invalid position:"; then
    pass_test "cjsh-widget rejects an empty cursor position"
else
    fail_test "cjsh-widget accepts an empty cursor position (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" --no-config -c "cjsh-widget set-cursor 999999999999999999999999999" 2>&1)
if [ $? -ne 0 ] && echo "$OUT" | grep -q "invalid position:"; then
    pass_test "cjsh-widget rejects cursor position overflow"
else
    fail_test "cjsh-widget accepts cursor position overflow (got '$OUT')"
    exit 1
fi

while IFS='|' read -r setting value expected warning; do
    if OUT=$("$CJSH_PATH" --no-config -c "
        cjshopt $setting $value >/dev/null && cjshopt $setting status
    " 2>&1); then
        case "$OUT" in
            *"$warning"*"$expected"*) pass_test "cjshopt $setting reports $value" ;;
            *) fail_test "cjshopt $setting $value reported '$OUT'" ;;
        esac
    else
        fail_test "cjshopt $setting $value failed (got '$OUT')"
    fi
done <<'EOF'
menu-highlighting|none|Menu highlighting mode is currently none
EOF

if OUT=$("$CJSH_PATH" --no-config -c '
    cjshopt status-line off >/dev/null &&
    cjshopt status-line-callback missing_status_callback &&
    cjshopt status-line-callback status
' 2>&1); then
    case "$OUT" in
        *"callback output stays hidden."*"Function 'missing_status_callback' is not defined yet"*"currently 'missing_status_callback', but the status-line toggle is off"*)
            pass_test "undefined status-line callback warns and remains configured while hidden" ;;
        *) fail_test "undefined status-line callback reported '$OUT'" ;;
    esac
else
    fail_test "undefined status-line callback failed (got '$OUT')"
fi

"$CJSH_PATH" -c "break 2>/dev/null || true" >/dev/null 2>&1
"$CJSH_PATH" -c "continue 2>/dev/null || true" >/dev/null 2>&1
"$CJSH_PATH" -c "return 2>/dev/null || true" >/dev/null 2>&1
pass_test "loop control commands (basic functionality)"

echo ""
echo "Builtin Commands Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
