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

for name in break cd command continue eval exit fc generate-completions getopts hash \
        history hook local pwd read readonly return source . type umask version which; do
    if OUT=$("$CJSH_PATH" --no-config -c 'builtin "$1" --help' cjsh "$name"); then
        case $OUT in
            "Usage: $name"|"Usage: $name"[[:space:]]*) pass_test "$name --help" ;;
            *) fail_test "$name --help printed unexpected usage: $OUT" ;;
        esac
    else
        fail_test "$name --help returned an error"
    fi
done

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

OUT=$("$CJSH_PATH" -c 'echo -ne "$1" "$2"' cjsh 'ab\x43de\' 'fg')
if [ "$OUT" = 'abCde\ fg' ]; then
    pass_test "echo preserves literal text after a hex escape and a trailing backslash"
else
    fail_test "echo produced '$OUT' after a hex escape"
fi

OUT=$("$CJSH_PATH" -c "echo -h")
if [ "$OUT" != "-h" ]; then
    fail_test "echo treats undocumented -h as an operand (got '$OUT')"
    exit 1
else
    pass_test "echo treats undocumented -h as an operand"
fi

OUT=$("$CJSH_PATH" -c 'pwd --physical')
if [ "$OUT" = "$(pwd -P)" ]; then
    pass_test "pwd --physical selects the physical directory"
else
    fail_test "pwd --physical (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c 'pwd --')
if [ "$OUT" = "$(pwd)" ]; then
    pass_test "pwd -- ends option parsing"
else
    fail_test "pwd -- (got '$OUT')"
    exit 1
fi

OUT=$("$CJSH_PATH" -c 'eval --')
if [ $? -eq 0 ] && [ -z "$OUT" ]; then
    pass_test "eval -- with no operands succeeds"
else
    fail_test "eval -- with no operands (got '$OUT')"
    exit 1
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

OUT=$("$CJSH_PATH" -c 'source' 2>&1)
STATUS=$?
if [ "$STATUS" -ne 0 ] && echo "$OUT" | grep -q 'missing file operand'; then
    pass_test "source requires a file operand"
else
    fail_test "source without operand (status=$STATUS, out='$OUT')"
    rm -f "$SOURCE_RETURN_FILE"
    exit 1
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

if SHORT=$("$CJSH_PATH" --no-config -c 'version -a') && [ "$SHORT" = "$OUT" ]; then
    pass_test "version -a matches --all"
else
    fail_test "version -a reported '$SHORT'"
fi

if FIELDS=$("$CJSH_PATH" --no-config -c \
    'version --platform --arch --build-type --git-hash-full --git-hash --cxx-standard --compiler --build-time --tag'); then
    EXPECTED=$(printf '%s\n' "$OUT" | awk '
        NR == 1 {
            tag = $2
            line = $0
            sub(/^.*[(]git /, "", line)
            split(line, parts, "[)] [(]")
            short_hash = parts[1]
            sub(/[)]$/, "", parts[2])
            separator = index(parts[2], "-")
            arch = substr(parts[2], 1, separator - 1)
            platform = substr(parts[2], separator + 1)
        }
        /^  Build time: / { timestamp = substr($0, 15) }
        /^  Compiler: / { compiler = substr($0, 13) }
        /^  C[+][+] standard: / { standard = substr($0, 17) }
        /^  Git hash: / { full_hash = substr($0, 13) }
        /^  Build type: / { build_type = substr($0, 15) }
        END {
            print tag "\n" timestamp "\n" compiler "\n" standard "\n" short_hash "\n" \
                full_hash "\n" build_type "\n" arch "\n" platform
        }
    ')
    if [ "$FIELDS" = "$EXPECTED" ]; then
        pass_test "version field flags report metadata in the documented order"
    else
        fail_test "version field flags reported '$FIELDS'"
    fi
else
    fail_test "version field selection failed"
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
if [ "$(id -u)" -ne 0 ]; then
    cat > "$FC_EDITOR" <<'EOF'
#!/bin/sh
dirname "$1" > "$FC_PATH_RECORD"
chmod 500 "$(dirname "$1")"
exit 7
EOF
    OUT=$(FCEDIT="$FC_EDITOR" FC_PATH_RECORD="$FC_PATH_RECORD" HOME="$FC_TEST_DIR/home" \
        "$CJSH_PATH" --no-source --no-history -c "fc -c 'printf unused'" 2>&1)
    FC_STATUS=$?
    chmod 700 "$(cat "$FC_PATH_RECORD")"
    if [ "$FC_STATUS" -eq 7 ] && [ -z "$OUT" ]; then
        pass_test "fc keeps the editor status when it cannot remove its temporary file"
    else
        fail_test "fc with an unremovable temporary file (status=$FC_STATUS, out='$OUT')"
    fi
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

# Native history -w FILE writes the listed history, and history -a FILE appends only
# the entries that this session added since the last -a. The saved history stays.
HIST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-history-file.XXXXXX")
mkdir "$HIST_DIR/home"
printf 'old one\nold two\n' >"$HIST_DIR/saved"
if OUT=$(HOME="$HIST_DIR/home" CJSH_HISTORY_FILE="$HIST_DIR/saved" "$CJSH_PATH" --no-config -c \
    'history -w "$1/w" && history -s new entry && history -a "$1/a" && history -a "$1/a" &&
     history -s second && history -a "$1/a" && history -a && history -w' cjsh "$HIST_DIR" 2>&1) &&
    [ -z "$OUT" ] && [ "$(cat "$HIST_DIR/w")" = "$(printf 'old one\nold two')" ] &&
    [ "$(cat "$HIST_DIR/a")" = "$(printf 'new entry\nsecond')" ] &&
    [ "$(cat "$HIST_DIR/saved")" = "$(printf 'old one\nold two')" ]; then
    pass_test "history -w FILE and history -a FILE write the history"
else
    fail_test "history -w/-a FILE (out='$OUT', w='$(cat "$HIST_DIR/w" 2>&1)', a='$(cat "$HIST_DIR/a" 2>&1)')"
fi
OUT=$(HOME="$HIST_DIR/home" CJSH_HISTORY_FILE="$HIST_DIR/saved" "$CJSH_PATH" --no-config -c \
    'history -w "$1/missing/w"' cjsh "$HIST_DIR" 2>&1)
if [ "$?" -eq 1 ] && printf '%s' "$OUT" | grep -q "cannot write history file"; then
    pass_test "history -w reports a file that it cannot write"
else
    fail_test "history -w to a missing directory (got '$OUT')"
fi
rm -rf "$HIST_DIR"

OUT=$("$CJSH_PATH" -c "help" 2>/dev/null)
if [ -z "$OUT" ]; then
    fail_test "help command should return help text"
    exit 1
else
    pass_test "help command"
fi

for output in "$OUT" "$("$CJSH_PATH" --help)"; do
    for url in https://github.com/cjshell/cjsh https://cjshell.github.io/cjsh/; do
        case "$output" in
            *"$url"*) pass_test "help links to $url" ;;
            *) fail_test "help lacks $url" ;;
        esac
    done
done

# help NAME prints the usage of each builtin and does not run it, in every dialect
# that has help. help exit must not exit, and help cd must not change directory.
HELP_DIR=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/cjsh-help.XXXXXX")" && pwd)
for dialect in cjsh bash; do
    for name in $("$CJSH_PATH" --no-config -c 'compgen -b'); do
        OUT=$(cd "$HELP_DIR" && "$CJSH_PATH" --no-config --dialect "$dialect" \
            -c 'help "$1" </dev/null; echo "alive=$? $PWD"' cjsh "$name" 2>&1)
        case $OUT in
            Usage:*"alive=0 $HELP_DIR") ;;
            *) fail_test "$dialect help $name printed '$(printf '%s' "$OUT" | tail -n 3)'" ;;
        esac
    done
done
pass_test "help NAME prints usage without running the builtin"
rm -rf "$HELP_DIR"

OUT=$("$CJSH_PATH" -c "CMD='echo hello'; eval \$CMD")
if [ "$OUT" != "hello" ]; then
    fail_test "eval builtin (got '$OUT')"
    exit 1
else
    pass_test "eval builtin"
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

# A builtin writes its output before the next command starts, also when stdout is a pipe.
for dialect in "" --posix; do
    for case in 'umask; /bin/echo x|0022 x' 'umask; (/bin/echo x)|0022 x' 'umask; (:)|0022' \
        'umask; exec /bin/echo x|0022 x' 'umask; kill -KILL $$|0022' \
        'command umask; /bin/echo x|0022 x' 'umask; /bin/echo x & wait|0022 x'; do
        script=${case%|*}
        OUT=$(umask 022; "$CJSH_PATH" $dialect -c "$script" 2>/dev/null | tr '\n' ' ')
        if [ "$OUT" = "${case##*|} " ]; then
            pass_test "builtin output order of '$script' $dialect"
        else
            fail_test "builtin output order of '$script' $dialect (got '$OUT')"
        fi
    done
    OUT=$("$CJSH_PATH" $dialect -c 'umask; echo "rc=$?" >&2' 2>&1 >&-)
    case $OUT in
        *umask*"write error"*"rc=1") pass_test "a builtin reports a failed write $dialect" ;;
        *) fail_test "a builtin reports a failed write $dialect (got '$OUT')" ;;
    esac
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

if OUT=$("$CJSH_PATH" --no-config -c '
    hook list &&
    hook add chpwd first && hook add chpwd first && hook add chpwd second &&
    hook list && hook remove chpwd first && hook list chpwd &&
    hook clear chpwd && hook list chpwd
') && [ "$OUT" = 'No hooks registered.
chpwd:
  first
  second
chpwd:
  second
No chpwd hooks registered.' ]; then
    pass_test "hook lists, removes, and clears registered functions"
else
    fail_test "hook registration reported '$OUT'"
fi

while IFS='|' read -r command diagnostic; do
    if OUT=$("$CJSH_PATH" --no-config -c "$command" 2>&1); then
        fail_test "accepted '$command'"
    else
        case "$OUT" in
            *"$diagnostic"*) pass_test "'$command' reports $diagnostic" ;;
            *) fail_test "'$command' reported '$OUT'" ;;
        esac
    fi
done <<'EOF'
version --bogus|invalid option
version -- unexpected|unexpected argument
version -z|invalid option
hook|missing command
hook bogus|unknown command
hook list bogus|invalid hook type
hook clear|missing hook type
hook clear bogus|invalid hook type
hook add idle|missing arguments
hook remove bogus fixture|invalid hook type
EOF

for dialect in "" --posix; do
    OUT=$("$CJSH_PATH" $dialect -c "exec -- printf '%s|' a '1>' b" 2>&1)
    if [ "$OUT" = "a|1>|b|" ]; then
        pass_test "exec strips -- and keeps literal arguments $dialect"
    else
        fail_test "exec strips -- and keeps literal arguments $dialect (got '$OUT')"
    fi
done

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

"$CJSH_PATH" -c "getopts 'ab:' opt -a -b value" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "getopts builtin"
    exit 1
else
    pass_test "getopts builtin"
fi

"$CJSH_PATH" -c "hash" >/dev/null 2>&1
if [ $? -ne 0 ]; then
    fail_test "hash builtin"
    exit 1
else
    pass_test "hash builtin"
fi

OUT=$("$CJSH_PATH" -c "which cd" 2>&1)
if echo "$OUT" | grep -q "cjsh builtin"; then
    pass_test "which identifies builtins"
else
    fail_test "which identifies builtins (got '$OUT')"
    exit 1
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

"$CJSH_PATH" -c "wait" >/dev/null 2>&1
if [ $? -gt 1 ]; then
    fail_test "wait builtin"
    exit 1
else
    pass_test "wait builtin"
fi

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

if OUT=$(
    "$CJSH_PATH" --no-config -c 'cjshopt style_def --help' &&
    "$CJSH_PATH" --no-config -c 'cjshopt style_def preview'
); then
    case "$OUT" in
        *'Token types:'*'Syntax style preview:'*'heredoc-delimiter:'*'EOF'*'ic-whitespace-char:'*'space'*)
            pass_test "cjshopt style_def lists styles and previews samples" ;;
        *) fail_test "cjshopt style_def reported '$OUT'" ;;
    esac
else
    fail_test "cjshopt style_def failed (got '$OUT')"
fi

if OUT=$("$CJSH_PATH" --no-config -c '
    cjshopt set-completion-max status &&
    cjshopt set-completion-max 7 >/dev/null &&
    cjshopt set-completion-max status &&
    cjshopt set-completion-max default >/dev/null &&
    cjshopt set-completion-max status
' 2>&1); then
    DEFAULT_STATUS=$(printf '%s\n' "$OUT" | head -n 1)
    if [ "$OUT" = "$DEFAULT_STATUS
Completion menu currently shows up to 7 entries.
$DEFAULT_STATUS" ]; then
        pass_test "cjshopt set-completion-max changes and restores the limit"
    else
        fail_test "cjshopt set-completion-max reported '$OUT'"
    fi
else
    fail_test "cjshopt set-completion-max failed (got '$OUT')"
fi

if OUT=$("$CJSH_PATH" --no-config -c 'cjshopt set-completion-max --help') &&
    printf '%s\n' "$OUT" | grep -q 'Configure the maximum number of completion entries'; then
    pass_test "cjshopt set-completion-max --help describes the limit"
else
    fail_test "cjshopt set-completion-max --help reported '$OUT'"
fi

while IFS='|' read -r args diagnostic; do
    if OUT=$("$CJSH_PATH" --no-config -c "cjshopt $args" 2>&1); then
        fail_test "cjshopt accepted '$args'"
    else
        case "$OUT" in
            *"$diagnostic"*) pass_test "cjshopt reports $diagnostic for '$args'" ;;
            *) fail_test "cjshopt $args reported '$OUT'" ;;
        esac
    fi
done <<'EOF'
set-completion-max|expected 1 argument
set-completion-max 7 8|too many arguments
set-completion-max text|invalid number
set-completion-max 999999999999999999999999999|number out of range
set-completion-max 0|value must be greater than or equal to
style_def builtin|expected 2 arguments
style_def bogus red|unknown token type: bogus
EOF

for setting in hint title-line auto-tab history-search-case history-tag-expansion history-directory \
    history-directory-subdirs history-directory-parents completion-case completion-spell \
    completion-spell-enter completion-learning completion-auto-menu completion-click-accept \
    smart-cd script-extension-interpreter scrollbars line-numbers-continuation \
    line-numbers-replace-prompt current-line-number-highlight visible-whitespace word-wrap multiline-indent \
    multiline multiline-expand-on-submit inline-help menu-controls status-line status-line-under-menu \
    status-reporting mouse-clicking-status-line prompt-newline right-prompt-follow-cursor; do
    OUT=$("$CJSH_PATH" --no-config -c "
        cjshopt $setting off >/dev/null &&
        ! cjshopt $setting on extra 2>/dev/null &&
        cjshopt $setting --help && cjshopt $setting status &&
        cjshopt $setting on >/dev/null && cjshopt $setting status
    ") || { fail_test "cjshopt $setting returned an error"; continue; }
    case "$OUT" in
        "Usage: $setting <on|off|status>
"*"Current: disabled
"*"currently disabled.
"*"currently enabled.") pass_test "cjshopt $setting shows usage and reports both states" ;;
        *) fail_test "cjshopt $setting reported '$OUT'" ;;
    esac
done

if OUT=$("$CJSH_PATH" --no-config -c '
    cjshopt hint status &&
    cjshopt hint --disable &&
    cjshopt hint 0 &&
    cjshopt hint --status &&
    cjshopt hint TRUE &&
    cjshopt hint 1 &&
    cjshopt completion-case --case-sensitive &&
    cjshopt completion-case --case-insensitive
' 2>&1) && [ "$OUT" = 'Inline hints are currently enabled.
Inline hints disabled.
Add `cjshopt hint off` to your ~/.cjshrc to persist this change.
Inline hints are currently disabled.
Inline hints enabled.
Add `cjshopt hint on` to your ~/.cjshrc to persist this change.
Completion case sensitivity enabled.
Completion case sensitivity disabled.' ]; then
    pass_test "cjshopt prints persistence hints only for applicable changes"
else
    fail_test "cjshopt printed unexpected toggle output '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c '
    cjshopt inline-help off &&
    cjshopt menu-controls status &&
    cjshopt menu-controls on &&
    cjshopt inline-help status
' 2>&1) && [ "$OUT" = 'Inline help messages disabled.
Add `cjshopt inline-help off` to your ~/.cjshrc to persist this change.
Menu controls are currently disabled.
Menu controls enabled.
Add `cjshopt menu-controls on` to your ~/.cjshrc to persist this change.
Inline help messages are currently enabled.' ]; then
    pass_test "cjshopt menu aliases share state and keep their names in persistence hints"
else
    fail_test "cjshopt menu aliases reported '$OUT'"
fi

while IFS='|' read -r args diagnostic; do
    if OUT=$("$CJSH_PATH" --no-config -c "cjsh-widget $args" 2>&1); then
        fail_test "cjsh-widget accepted '$args'"
    else
        case "$OUT" in
            *"$diagnostic"*) pass_test "cjsh-widget reports $diagnostic for '$args'" ;;
            *) fail_test "cjsh-widget $args reported '$OUT'" ;;
        esac
    fi
done <<'EOF'
|missing subcommand
bogus|unknown subcommand: bogus
set-buffer|set-buffer requires text argument
set-cursor|set-cursor requires position argument
set-cursor ''|invalid position:
set-cursor 999999999999999999999999999|invalid position:
insert|insert requires text argument
append|append requires text argument
action|action requires an editor action name
action bogus|unknown or non-executable editor action: bogus
get-buffer|no active readline session
get-cursor|no active readline session
set-buffer text|no active readline session
set-cursor 0|no active readline session
insert text|no active readline session
append text|no active readline session
clear|no active readline session
action cursor-left|no active readline session
accept|no active readline session
EOF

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
history-preview|2|history-preview is set to 2.
history-preview|on|history-preview is set to on.
history-preview|off|history-preview is set to off.
completion-preview|2|completion-preview is set to 2.
completion-case|case-sensitive|Completion case sensitivity is currently enabled.
completion-case|case-insensitive|Completion case sensitivity is currently disabled.
history-search-case|--case-insensitive|History search case sensitivity is currently disabled.
history-search-case|case-sensitive|History search case sensitivity is currently enabled.
completion-spell|--spell|Completion spell correction is currently enabled.
line-numbers|relative|enabled (relative numbering).
line-numbers|absolute|enabled (absolute numbering).
line-numbers|off|Line numbers are currently disabled.
menu-highlighting|none|Menu highlighting mode is currently none
menu-highlighting|single|Menu highlighting mode is currently single
menu-highlighting|all|Menu highlighting mode is currently all
menu-highlighting|reverse|Menu highlighting mode is currently reverse
status-hints|normal|Status hints are currently normal
status-hints|transient|Status hints are currently transient
status-hints|off|Status hints are currently hidden
mouse-clicking|all-off|Mouse clicking mode is currently all-off
mouse-clicking|off|Mouse clicking mode is currently off
mouse-clicking|simple|Mouse clicking mode is currently simple
mouse-clicking|smart|Mouse clicking mode is currently smart
hint-delay|50|Hint delay is currently 50 milliseconds.
hint-delay|999999|Hint delay is currently 5000 milliseconds.|exceeds the supported maximum
multiline-start-lines|1|Multiline prompts currently start with 1 line.
multiline-start-lines|2|Multiline prompts currently start with 2 lines.
multiline-start-lines|999999|Multiline prompts currently start with 256 lines.|exceeds the supported maximum
multiline-bottom-lines|1|cursor margin of up to 1 content line.
multiline-bottom-lines|999999|cursor margin of up to 256 content lines.|exceeds the supported maximum
exit-confirmation|smart|Exit confirmation mode is currently smart
exit-confirmation|never|Exit confirmation mode is currently never
exit-confirmation|always|Exit confirmation mode is currently always
auto-tab|on|Automatic tab completion is currently enabled.
auto-tab|off|Automatic tab completion is currently disabled.
idle-timeout|1|Idle hooks run after 1 second without terminal input.
idle-timeout|off|Idle hooks are disabled.
prompt-refresh|2|The prompt refreshes every 2 seconds.
prompt-refresh|off|Live prompt refresh is disabled.
EOF

while IFS='|' read -r setting value expected; do
    if OUT=$("$CJSH_PATH" --no-config -c "cjshopt $setting $value >/dev/null && cjshopt $setting --help") &&
        printf '%s\n' "$OUT" | grep -Fq "$expected"; then
        pass_test "cjshopt $setting help shows the selected value"
    else
        fail_test "cjshopt $setting help omitted '$expected' (got '$OUT')"
    fi
done <<'EOF'
completion-case|case-sensitive|Current: enabled
exit-confirmation|never|Current: never (never confirm exit requests).
menu-highlighting|none|Current: none
status-hints|normal|Current: normal
status-line-callback|off|Status-line callback is currently disabled.
EOF

while IFS='|' read -r options diagnostic; do
    OUT=$("$CJSH_PATH" --no-config -c "cjshopt $options" 2>&1)
    if [ "$?" -eq 1 ] && printf '%s\n' "$OUT" | grep -Fq -- "$diagnostic"; then
        pass_test "cjshopt $options reports $diagnostic"
    else
        fail_test "cjshopt $options reported '$OUT'"
    fi
done <<'EOF'
history-preview|Missing preview setting
history-preview -1|Specify off or a supported positive line count
line-numbers|Missing option argument
line-numbers invalid|Unknown option
menu-highlighting invalid|Unknown option
status-hints invalid|Unknown option
mouse-clicking invalid|Unknown option
hint-delay -1|expected a non-negative integer
hint-delay|Missing delay value
multiline-start-lines 0|expected a positive integer
multiline-start-lines|Missing line count
multiline-bottom-lines -1|expected a non-negative integer
multiline-bottom-lines|Missing line count
exit-confirmation invalid|Unknown option
auto-tab|Missing option argument
auto-tab on extra|Too many arguments provided
auto-tab --spell|Unknown option '--spell'
completion-spell invalid|Usage: completion-spell <on|off|status>
idle-timeout -1|Timeout must be a positive whole number
idle-timeout|Missing timeout value
prompt-refresh -1|Interval must be a positive whole number
prompt-refresh|Missing interval value
mouse-clicking|Missing option argument
status-line-callback invalid-name|Invalid function name
EOF

if OUT=$("$CJSH_PATH" --no-config -c "
    status_fixture() { :; }
    cjshopt status-line on >/dev/null &&
    cjshopt status-line-callback status_fixture >/dev/null &&
    cjshopt status-line-callback status &&
    cjshopt status-line off >/dev/null &&
    cjshopt status-line-callback status &&
    cjshopt status-line-callback off >/dev/null &&
    cjshopt status-line-callback status &&
    cjshopt status-hints transient >/dev/null &&
    cjshopt status-hints transient &&
    cjshopt status-hints status
" 2>&1); then
    case "$OUT" in
        *"currently 'status_fixture'."*"callback output is hidden."*"callback is currently disabled."*"Status hints stay hidden"*"the banner stays hidden."*)
            pass_test "Status callbacks and hints respect the status-line setting" ;;
        *) fail_test "Status-line settings reported '$OUT'" ;;
    esac
else
    fail_test "Status-line settings failed (got '$OUT')"
fi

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


GEN_TMP=$(mktemp -d)
if OUT=$(HOME="$GEN_TMP" CJSH_CONFIG_HOME="$GEN_TMP/cfg" "$CJSH_PATH" --no-config -c '
    cjshopt generate-rc --help
' 2>&1) && printf '%s\n' "$OUT" | grep -Fq 'Usage: generate-rc'; then
    pass_test "cjshopt generate-rc --help displays usage"
else
    fail_test "cjshopt generate-rc --help reported '$OUT'"
fi

OUT=$(HOME="$GEN_TMP" CJSH_CONFIG_HOME="$GEN_TMP/cfg" "$CJSH_PATH" --no-config -c '
    cjshopt generate-rc --bogus
' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$OUT" | grep -Fq "Unknown option '--bogus'"; then
    pass_test "cjshopt generate-rc rejects unknown options"
else
    fail_test "cjshopt generate-rc --bogus reported '$OUT'"
fi

if OUT=$(HOME="$GEN_TMP" CJSH_CONFIG_HOME="$GEN_TMP/cfg" "$CJSH_PATH" --no-config -c '
    cjshopt generate-rc --alt
' 2>&1) && printf '%s\n' "$OUT" | grep -Fq 'Created' && [ -f "$GEN_TMP/cfg/.cjshrc" ]; then
    pass_test "cjshopt generate-rc --alt creates the alternate file"
else
    fail_test "cjshopt generate-rc --alt reported '$OUT'"
fi

OUT=$(HOME="$GEN_TMP" CJSH_CONFIG_HOME="$GEN_TMP/cfg" "$CJSH_PATH" --no-config -c '
    cjshopt generate-rc --alt
' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$OUT" | grep -Fq 'File already exists'; then
    pass_test "cjshopt generate-rc refuses to overwrite without --force"
else
    fail_test "cjshopt generate-rc existing-file check reported '$OUT'"
fi

if OUT=$(HOME="$GEN_TMP" CJSH_CONFIG_HOME="$GEN_TMP/cfg" "$CJSH_PATH" --no-config -c '
    cjshopt generate-rc --alt --force
' 2>&1) && printf '%s\n' "$OUT" | grep -Fq 'Updated'; then
    pass_test "cjshopt generate-rc --alt --force overwrites the existing file"
else
    fail_test "cjshopt generate-rc --alt --force reported '$OUT'"
fi

if [ "$(id -u)" -ne 0 ]; then
    mkdir "$GEN_TMP/locked"
    chmod 000 "$GEN_TMP/locked"
    OUT=$(HOME="$GEN_TMP" CJSH_CONFIG_HOME="$GEN_TMP/locked/cfg" "$CJSH_PATH" --no-config -c '
    cjshopt generate-rc --alt
    echo "status=$?"
' 2>&1)
    chmod 700 "$GEN_TMP/locked"
    if printf '%s\n' "$OUT" | grep -Fq 'locked/cfg/.cjshrc: Permission denied' &&
        printf '%s\n' "$OUT" | grep -Fxq 'status=1' &&
        ! printf '%s\n' "$OUT" | grep -Fq 'filesystem error'; then
        pass_test "cjshopt generate-rc reports a target it cannot inspect"
    else
        fail_test "cjshopt generate-rc with a locked target reported '$OUT'"
    fi
fi
rm -rf "$GEN_TMP"

if OUT=$("$CJSH_PATH" --no-config -c 'readonly unset_ro_var && readonly empty_ro_var="" && readonly -p' 2>&1) &&
    printf '%s\n' "$OUT" | grep -Fqx "readonly unset_ro_var" &&
    printf '%s\n' "$OUT" | grep -Fqx "readonly empty_ro_var=''"; then
    pass_test "readonly -p preserves unset readonly variables and quotes empty ones"
else
    fail_test "readonly -p empty variable reported '$OUT'"
fi

OUT=$("$CJSH_PATH" --no-config -c 'abbr "a b=val"' 2>&1)
if [ "$?" -eq 1 ] && printf '%s\n' "$OUT" | grep -Fq 'cannot contain whitespace'; then
    pass_test "abbr rejects whitespace in abbreviation names"
else
    fail_test "abbr whitespace name reported '$OUT'"
fi

OUT=$("$CJSH_PATH" --no-config -c '
    cjshopt keybind set cursor-line-start ctrl-a >/dev/null 2>&1
    cjshopt keybind ext set ctrl-a "echo hi"
' 2>&1)
if [ "$?" -eq 0 ] && printf '%s\n' "$OUT" | grep -Fq 'already bound'; then
    pass_test "cjshopt keybind ext set warns when overriding an existing key binding"
else
    fail_test "cjshopt keybind ext override warning reported '$OUT'"
fi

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
