#!/usr/bin/env sh

# test_noexec_parser.sh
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

# "cjsh -n" reads scripts with the syntax tree parser. Each verdict matches dash.
CJSH_PATH=${CJSH:-"$(cd "$(dirname "$0")/../../build/release" && pwd)/cjsh"}
TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-noexec-parser.XXXXXX") || exit 1
trap 'rm -f "$TEST_DIR/stdout" "$TEST_DIR/stderr" "$TEST_DIR/script.sh"; rmdir "$TEST_DIR"' EXIT
PASSED=0
FAILED=0

# Check the status and output of "cjsh -n" for a file, standard input, and -c.
# For status 2, standard error must contain the diagnostic.
check() {
    description=$1 expected=$2 diagnostic=$3 script=$4
    shift 4
    printf '%s\n' "$script" > "$TEST_DIR/script.sh"
    for source in file stdin command; do
        case $source in
            file) "$CJSH_PATH" --no-config -n "$@" "$TEST_DIR/script.sh" ;;
            stdin) "$CJSH_PATH" --no-config -n "$@" < "$TEST_DIR/script.sh" ;;
            command) "$CJSH_PATH" --no-config -n "$@" -c "$script" < /dev/null ;;
        esac > "$TEST_DIR/stdout" 2> "$TEST_DIR/stderr"
        result=$?
        if [ "$result" -eq "$expected" ] && [ ! -s "$TEST_DIR/stdout" ] &&
           { { [ "$expected" -eq 0 ] && [ ! -s "$TEST_DIR/stderr" ]; } ||
             { grep -Fq 'syntax error: line ' "$TEST_DIR/stderr" &&
               grep -Fq "$diagnostic" "$TEST_DIR/stderr"; }; }; then
            printf 'PASS: %s (%s)\n' "$description" "$source"
            PASSED=$((PASSED + 1))
        else
            printf 'FAIL: %s (%s, status=%s, stdout=%s, stderr=%s)\n' "$description" \
                "$source" "$result" "$(cat "$TEST_DIR/stdout")" "$(cat "$TEST_DIR/stderr")"
            FAILED=$((FAILED + 1))
        fi
    done
}

for dialect in "" --posix; do
    label=${dialect:-native}
    check "$label: group list from configure" 0 '' 'true && {
  false ||
    echo inner
}
echo ok' $dialect
    check "$label: here-document in a case arm" 0 '' 'case x in
  x)
	cat > d.c <<EOF
	int main() {
	  if (1) return 0;
	}
EOF
	if true
	then
		echo ok
	fi
	;;
esac' $dialect
    check "$label: case pattern in a multiline substitution" 0 '' 'x=$(
case a in a) echo yes;; esac
); echo "$x"' $dialect
    check "$label: two here-documents on one line" 0 '' '<<EOF1 cat <<EOF2
hello
EOF1
there
EOF2' $dialect
    check "$label: open substitution" 2 "unexpected end of file (expected ')')" 'x=$(
echo a' $dialect
    check "$label: keyword at the end" 2 "unexpected end of file (expected 'do')" \
        'echo hi; while' $dialect
    check "$label: open if" 2 "unexpected end of file (expected 'fi')" 'echo ok
if true; then' $dialect
    check "$label: then without if" 2 "line 2: 'then' without matching 'if'" ':
f [ 1 ]; then echo; fi' $dialect
    check "$label: open quote" 2 'line 1: unterminated single quote' "echo 'abc" $dialect
done

check 'native: [[ with parentheses' 0 '' '[[ ( -n x ) ]]'
check 'POSIX: [[ is not available' 2 "line 1: '[[' is not available in POSIX mode" \
    '[[ ( -n x ) ]]' --posix
check 'native: in as a loop variable is a likely typo' 2 \
    "line 1: unexpected 'in' where a loop variable was expected" 'for in in a; do :; done'
check 'POSIX: in can be a loop variable' 0 '' 'for in in a; do :; done' --posix

padding=$(awk 'BEGIN { for (i = 0; i < 5000; ++i) printf "x" }')
check 'syntax error after a long comment' 2 'line 3: unterminated single quote' \
    "echo unexpected
#$padding
echo '"

printf '\nNoexec parser: %s passed, %s failed\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
