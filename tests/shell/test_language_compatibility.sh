#!/usr/bin/env sh

# test_language_compatibility.sh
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

echo "Test: language compatibility extensions..."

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

run_expect_output() {
    desc=$1
    command=$2
    expected=$3

    output=$("$CJSH_PATH" -c "$command" 2>/dev/null)
    status=$?
    if [ "$status" -eq 0 ] && [ "$output" = "$expected" ]; then
        pass_test "$desc"
    else
        fail_test "$desc (status=$status, output='$output', expected='$expected')"
    fi
}

run_expect_output "brace ranges support numeric strides" \
    'echo {1..10..2}; echo {10..1..3}; echo {01..10..3}' \
    '1 3 5 7 9
10 7 4 1
01 04 07 10'

run_expect_output "brace ranges support character strides" \
    'echo {a..g..2}; echo {G..A..2}' \
    'a c e g
G E C A'

run_expect_output "brace ranges preserve signed padding and treat a zero stride as one" \
    'echo {-02..02}; echo {1..3..0}; echo {a..c..0}' \
    '-02 -01 000 001 002
1 2 3
a b c'

run_expect_output "invalid brace endpoints and strides remain literal" \
    'echo {1..2..bad} {1..9999999999} {a..B}' \
    '{1..2..bad} {1..9999999999} {a..B}'

run_expect_output "a letter range takes a stride past the last letter" \
    'echo {a..c..9999999999}' \
    'a'

run_expect_output "brace ranges expand before unquoted parameter suffixes" \
    'v=x; echo {1..3}$v' \
    '1x 2x 3x'

run_expect_output "mixed brace choices and descending ranges preserve ordering" \
    'v=x; echo {a,$v}-{3..1}' \
    'a-3 a-2 a-1 x-3 x-2 x-1'

run_expect_output "escaped brace delimiters stay literal beside expansions" \
    'v=x; echo \{1..3\}$v' \
    '{1..3}x'

run_expect_output "unquoted brace range expands beside a quoted suffix" \
    'v=x; echo {1..3}"$v"' \
    '1x 2x 3x'

run_expect_output "quoted brace range stays literal beside a quoted suffix" \
    'v=x; echo "{1..3}""$v"' \
    '{1..3}x'

run_expect_output "wildcard parameter replacement uses leftmost-longest matches" \
    'value=abcabc; printf "%s|%s|%s" "${value/?b/X}" "${value//?b/X}" "${value/a*c/X}"' \
    'Xcabc|XcXc|X'

run_expect_output "parameter replacement supports anchored patterns" \
    'value=abcabc; printf "%s|%s|%s" "${value/#a*/X}" "${value/%*c/X}" "${value//#a*/X}"' \
    'X|X|abcabc'

run_expect_output "parameter replacement handles literal pipes and POSIX character classes" \
    'value="a|b"; printf "%s|%s" "${value/a|b/X}" "${value//[[:alpha:]]/X}"' \
    'X|X|X'

run_expect_output "case ;& falls through to the next clause body" \
    'case x in x) echo first ;& y) echo second ;; z) echo third ;; esac' \
    'first
second'

run_expect_output "case ;;& resumes pattern testing" \
    'case x in x) echo first ;;& y) echo skipped ;; x) echo second ;; esac' \
    'first
second'

run_expect_output "associative arrays support keys, values, and cardinality" \
    'declare -A colors=([red]=ff0000 ["light blue"]="00 aaff"); colors[green]=00ff00; printf "%s|%s|%s" "${colors[red]}" "${colors[light blue]}" "${#colors[@]}"' \
    'ff0000|00 aaff|3'

run_expect_output "declare -p emits reusable associative declarations" \
    'declare -A data=([key]="two words"); saved=$(declare -p data); unset data; eval "$saved"; printf "%s" "${data[key]}"' \
    'two words'

run_expect_output "associative subscripts preserve literal key bytes" \
    'key=\$opaque; opaque=other; declare -A data; data[$key]=literal; data[other]=different; declare -n ref="data[\$key]"; printf "%s|%s|" "${data[$key]}" "$ref"; unset "data[$key]"; printf "%s|%s" "${data[$key]-missing}" "${data[other]}"' \
    'literal|literal|missing|different'

run_expect_output "namerefs read, write, and expose their target" \
    'target=before; declare -n ref=target; ref=after; printf "%s|%s|%s" "$ref" "$target" "${!ref}"' \
    'after|after|target'

run_expect_output "unset -n removes a nameref without removing its target" \
    'target=value; declare -n ref=target; unset -n ref; printf "%s|%s" "${ref-unset}" "$target"' \
    'unset|value'

run_expect_output "shopt extglob enables extended pattern operators" \
    'shopt -s extglob >/dev/null; [[ foo == @(foo|bar) ]] && [[ foobar == +(foo|bar) ]] && [[ baz == !(foo|bar) ]]; printf "%s" "$?"' \
    '0'

run_expect_output "[[ -v recognizes set empty variables" \
    'empty=; [[ -v empty ]] && echo set' \
    'set'

run_expect_output "[[ regex matching fills BASH_REMATCH" \
    'regex="([a-z]+)([0-9]+)"; [[ abc123 =~ $regex ]]; printf "%s|%s|%s" "${BASH_REMATCH[0]}" "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}"' \
    'abc123|abc|123'

run_expect_output "[[ a failed regex match clears BASH_REMATCH" \
    'regex="a"; [[ abc =~ $regex ]]; regex="z"; [[ abc =~ $regex ]] || true; printf "%s" "${BASH_REMATCH[0]-unset}"' \
    'unset'

"$CJSH_PATH" -c 'regex="["; [[ abc =~ $regex ]]' >/dev/null 2>&1
INVALID_REGEX_STATUS=$?
if [ "$INVALID_REGEX_STATUS" -eq 2 ]; then
    pass_test "[[ invalid regex returns status 2"
else
    fail_test "[[ invalid regex status (got '$INVALID_REGEX_STATUS')"
fi

run_expect_output "[[ numeric comparisons evaluate arithmetic operands" \
    'a=1; b=2; [[ a+1 -eq b ]] && echo equal' \
    'equal'

FILE_TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-conditional-files.XXXXXX")
touch -t 200001010000 "$FILE_TEST_DIR/old"
touch -t 200001020000 "$FILE_TEST_DIR/new"
ln "$FILE_TEST_DIR/old" "$FILE_TEST_DIR/hardlink"
ln -s "$FILE_TEST_DIR/old" "$FILE_TEST_DIR/symlink"
mkfifo "$FILE_TEST_DIR/fifo"
run_expect_output "[[ file predicates share test file checks" \
    "[[ '$FILE_TEST_DIR/new' -nt '$FILE_TEST_DIR/old' && '$FILE_TEST_DIR/old' -ot '$FILE_TEST_DIR/new' && '$FILE_TEST_DIR/old' -ef '$FILE_TEST_DIR/hardlink' && -L '$FILE_TEST_DIR/symlink' && -p '$FILE_TEST_DIR/fifo' && -c /dev/null && -O '$FILE_TEST_DIR/old' ]] && echo yes" \
    'yes'
rm -rf "$FILE_TEST_DIR"

run_expect_output "extglob works in case patterns" \
    'shopt -s extglob >/dev/null; case foobar in +(foo|bar)) echo matched ;; *) echo missed ;; esac' \
    'matched'

run_expect_output "extglob works in parameter replacement" \
    'shopt -s extglob >/dev/null; value=foobar; printf "%s|%s" "${value/@(foo|bar)/X}" "${value//+(foo|bar)/X}"' \
    'Xbar|X'

run_expect_output "overlapping and empty extglob alternatives retain suffix matching" \
    'shopt -s extglob >/dev/null; for value in b aab aaab aaac; do case "$value" in *(a|aa|)b) printf "yes " ;; *) printf "no " ;; esac; done' \
    'yes yes yes no '

run_expect_output "extglob frontiers preserve leftmost-longest replacement and trimming" \
    'shopt -s extglob >/dev/null; value=aaabaa; printf "%s|%s|%s|%s" "${value//+(a|aa)/X}" "${value##*(a|aa)}" "${value%%+(a|aa)}" "${value/@(*a*a)b/X}"' \
    'XbX|baa|aaab|Xaa'

EXTGLOB_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-extglob.XXXXXX")
touch "$EXTGLOB_DIR/one.txt" "$EXTGLOB_DIR/two.txt" "$EXTGLOB_DIR/three.log" \
    "$EXTGLOB_DIR/.hidden.txt"
run_expect_output "extglob expands pathnames without implicitly matching dotfiles" \
    "cd '$EXTGLOB_DIR'; shopt -s extglob >/dev/null; echo @(*.txt)" \
    'one.txt two.txt'
touch "$EXTGLOB_DIR/foo"
run_expect_output "quoted extglob alternatives do not match wildcard files" \
    "cd '$EXTGLOB_DIR'; shopt -s extglob >/dev/null; echo @(__nope__*|__nope__?|'*'|'?'|'[:alpha:]'|'|')" \
    '@(__nope__*|__nope__?|*|?|[:alpha:]||)'
mkdir "$EXTGLOB_DIR/a" "$EXTGLOB_DIR/b"
touch "$EXTGLOB_DIR/a/*" "$EXTGLOB_DIR/a/ordinary" "$EXTGLOB_DIR/b/ordinary"
run_expect_output "quoted extglob alternatives stay literal across wildcard path components" \
    "cd '$EXTGLOB_DIR'; shopt -s extglob >/dev/null; echo */@(__nope__*|'*')" \
    'a/*'
rm -rf "$EXTGLOB_DIR"

run_expect_output "coproc provides two-way descriptors and a waitable pid" \
    'coproc { read line; echo "$line"; }; echo ping >&${COPROC[1]}; read -u ${COPROC[0]} reply; wait $COPROC_PID; printf "%s|%s" "$reply" "$?"' \
    'ping|0'

run_expect_output "named compound coprocesses publish named descriptors" \
    'coproc WORKER { while read line; do echo reply:$line; break; done; }; echo ping >&${WORKER[1]}; read -u ${WORKER[0]} reply; wait $WORKER_PID; printf "%s|%s" "$reply" "$?"' \
    'reply:ping|0'

run_expect_output "named coprocesses execute nested conditional commands" \
    'coproc WORKER { read line; if [ "$line" = ping ]; then printf "reply:%s\n" "$line"; else exit 7; fi; }; echo ping >&${WORKER[1]}; read -u ${WORKER[0]} reply; wait "$WORKER_PID"; printf "%s|%s" "$reply" "$?"' \
    'reply:ping|0'

run_expect_output "a simple coprocess returns input and retains its exit status" \
    "coproc /bin/sh -c 'read -r request; printf \"%s\\n\" \"response:\$request\"; exit 7'
fd_read=\${COPROC[0]}; fd_write=\${COPROC[1]}; pid=\$COPROC_PID
printf 'ping\\n' >&\"\$fd_write\"
read -r -u \"\$fd_read\" reply
wait \"\$pid\"
printf '%s|%s' \"\$reply\" \"\$?\"" \
    'response:ping|7'

run_expect_output "the coproc builtin preserves argument boundaries" \
    '"coproc" printf "<%s>\n" "two words"; read -r -u "${COPROC[0]}" reply; wait "$COPROC_PID"; printf "%s|%s" "$reply" "$?"' \
    '<two words>|0'

run_expect_output "a replacement coprocess closes the previous descriptor" \
    'coproc { echo first; }
old_read=${COPROC[0]}
old_write=${COPROC[1]}
read -r -u "$old_read" first
wait "$COPROC_PID"
coproc { echo second; }
read -r -u "${COPROC[0]}" second
wait "$COPROC_PID"
if [ -d /dev/fd ] && [ ! -e "/dev/fd/$old_read" ] && [ ! -e "/dev/fd/$old_write" ]; then
    printf "%s|%s" "$first" "$second"
fi' \
    'first|second'

while IFS='|' read -r script expected_status diagnostic; do
    status=0
    output=$("$CJSH_PATH" --no-config -c "$script" 2>&1) || status=$?
    if [ "$status" -eq "$expected_status" ] && printf '%s\n' "$output" | grep -Fq "$diagnostic"; then
        pass_test "$script reports $diagnostic"
    else
        fail_test "$script returned $status with output '$output'"
    fi
done <<'EOF'
coproc --help|0|Usage: coproc
coproc|2|missing coprocess command
EOF

REDIR_FILE=$(mktemp "${TMPDIR:-/tmp}/cjsh-redirection.XXXXXX")
run_expect_output "expanded descriptor operands preserve left-to-right redirections" \
    "fd=3; sh -c 'printf out; printf err >&2' 3> '$REDIR_FILE' 2>&1 >&\$fd" \
    'err'
if [ "$(cat "$REDIR_FILE")" = "out" ]; then
    pass_test "expanded descriptor redirection order"
else
    fail_test "expanded descriptor redirection order"
fi
run_expect_output "expanded descriptor operands close the target" \
    'fd=-; sh -c "printf hidden" >&$fd; printf visible' \
    'visible'

run_expect_output "expanded output descriptor operands accept filenames" \
    "target='$REDIR_FILE'; sh -c 'printf out; printf err >&2' >&\$target" \
    ''
if [ "$(cat "$REDIR_FILE")" = "outerr" ]; then
    pass_test "expanded >& filename merges stdout and stderr"
else
    fail_test "expanded >& filename merges stdout and stderr"
fi
rm -f "$REDIR_FILE"

APPEND_FILE=$(mktemp "${TMPDIR:-/tmp}/cjsh-fd-append.XXXXXX")
run_expect_output "numbered append redirections write to the selected descriptor" \
    "printf first 3> '$APPEND_FILE'; printf second 3>> '$APPEND_FILE'; cat '$APPEND_FILE'" \
    'firstsecond'
rm -f "$APPEND_FILE"

FORCE_FILE=$(mktemp "${TMPDIR:-/tmp}/cjsh-fd-force.XXXXXX")
printf old >"$FORCE_FILE"
run_expect_output "numbered force-output redirections override noclobber" \
    "set -C; printf new 3>| '$FORCE_FILE'; cat '$FORCE_FILE'" \
    'new'
rm -f "$FORCE_FILE"

run_expect_output "numbered here strings target the selected descriptor" \
    'read -u 3 value 3<<<hello; printf "%s" "$value"' \
    'hello'
run_expect_output "numbered here documents target the selected descriptor" \
    'read -u 3 value 3<<EOF
hello
EOF
printf "%s" "$value"' \
    'hello'
if "$CJSH_PATH" -c 'ulimit -n 256 && read -u 99999 value 99999<<<hello' >/dev/null 2>&1; then
    fail_test "numbered here strings reject invalid descriptors"
else
    pass_test "numbered here strings reject invalid descriptors"
fi

if "$CJSH_PATH" -c 'fd=99999; echo invalid >&$fd' >/dev/null 2>&1; then
    fail_test "expanded descriptor operands reject invalid descriptors"
else
    pass_test "expanded descriptor operands reject invalid descriptors"
fi

if "$CJSH_PATH" --posix -c "target='$REDIR_FILE'; printf invalid >&\$target" >/dev/null 2>&1; then
    fail_test "POSIX mode rejects expanded nonnumeric descriptors"
else
    pass_test "POSIX mode rejects expanded nonnumeric descriptors"
fi

FD_ALLOC_FILE=$(mktemp "${TMPDIR:-/tmp}/cjsh-fd-allocation.XXXXXX")
rm -f "$FD_ALLOC_FILE"
if "$CJSH_PATH" -n -c "exec {fd}> '$FD_ALLOC_FILE'" >/dev/null 2>&1; then
    pass_test "syntax-only accepts named descriptor allocation syntax"
else
    fail_test "syntax-only accepts named descriptor allocation syntax"
fi
FD_ALLOC_OUT=$("$CJSH_PATH" -c "exec {fd}> '$FD_ALLOC_FILE'; echo text >&\$fd; exec {fd}>&-; cat '$FD_ALLOC_FILE'" 2>&1)
FD_ALLOC_STATUS=$?
if [ "$FD_ALLOC_STATUS" -eq 0 ] && [ "$FD_ALLOC_OUT" = "text" ]; then
    pass_test "named descriptor allocation opens, writes, and closes descriptors"
else
    fail_test "named descriptor allocation failed (status=$FD_ALLOC_STATUS, out='$FD_ALLOC_OUT')"
fi
rm -f "$FD_ALLOC_FILE"

ENABLE_BIN_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-enable-bin.XXXXXX")
printf '#!/bin/sh\nprintf "EXT_ECHO:%%s\\n" "$*"\n' >"$ENABLE_BIN_DIR/echo"
printf '#!/bin/sh\nprintf "EXT_PRINTF:%%s\\n" "$*"\n' >"$ENABLE_BIN_DIR/printf"
chmod +x "$ENABLE_BIN_DIR/echo" "$ENABLE_BIN_DIR/printf"
run_expect_output "enable -n bypasses standalone and inline substitution fast paths" \
    "enable -n echo; type -t echo; x=\$(type -t echo); echo \"\$x\"; old_path=\$PATH; PATH='$ENABLE_BIN_DIR':\$PATH; x=\$(echo hi); printf '<%s>\n' \"\$x\"; enable -n printf; x=\$(printf ok); PATH=\$old_path; printf '<%s>' \"\$x\"" \
    "$(printf 'file\nfile\n<EXT_ECHO:hi>\n<EXT_PRINTF:ok>')"
rm -rf "$ENABLE_BIN_DIR"

echo ""
echo "Language Compatibility Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ "$TESTS_FAILED" -eq 0 ]; then
    echo "PASS"
    exit 0
fi

echo "FAIL"
exit 1
