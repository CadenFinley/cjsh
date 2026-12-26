#!/bin/sh

# test_dollar_single_quotes.sh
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

# $'...' text in both dialects, as completion writes it for names with control bytes.
CJSH=${1:-./build/release/cjsh}
passed=0
failed=0
check() {
    name=$1 expected=$2 script=$3
    shift 3
    actual=$("$CJSH" --no-config --no-system-paths "$@" -c "$script")
    status=$?
    if [ "$status" -eq 0 ] && [ "$actual" = "$expected" ]; then
        passed=$((passed + 1))
    else
        printf 'FAIL: %s (status %s)\nexpected: <%s>\nactual: <%s>\n' "$name" "$status" "$expected" "$actual"
        failed=$((failed + 1))
    fi
}
tab=$(printf '\t')
for dialect in "" --posix; do
    label=${dialect:-native}
    check "$label: escapes" "a${tab}b" "printf '%s' \$'a\\tb'" $dialect
    check "$label: quote and bang as hex" "it's!" "printf '%s' \$'it\\x27s\\x21'" $dialect
    check "$label: escaped quote" "it's" "printf '%s' \$'it\\'s'" $dialect
    check "$label: joined with other quotes" 'pre"x"post' "printf '%s' 'pre'\$'\"x\"'post" $dialect
    check "$label: ANSI-C quoted suffix pattern" "$(printf 'a\na')" \
        "x=abc; printf '%s\\n' \${x%\$'b'*}; printf '%s\\n' \"\${x%\$'b'*}\"" $dialect
    check "$label: ANSI-C quoted prefix pattern" bc \
        "x=abc; printf '%s' \"\${x#\$'a'*}\"" $dialect
    check "$label: literal and active wildcards in a pattern" a \
        "x='ab*c'; printf '%s' \"\${x%%\$'b*'*}\"" $dialect
    check "$label: pattern on a numbered parameter" a \
        "set -- a b c d e f g h i abc; printf '%s' \"\${10%\$'b'*}\"" $dialect
    check "$label: control escape" "$(printf '\001z')" "printf '%s' \$'\\cAz'" $dialect
    check "$label: uppercase ESC escape" "$(printf '\033')" "printf '%s' \$'\\E'" $dialect
    check "$label: control backslash escape" "$(printf '\034')" "printf '%s' \$'\\c\\\\'" $dialect
    check "$label: control backslash followed by text" "$(printf '\034a')" "printf '%s' \$'\\c\\\\a'" $dialect
    check "$label: double quotes stay literal" "\$'x'" "printf '%s' \"\$'x'\"" $dialect
done
check "native: suffix patterns in array assignments and subscripts" a \
    "x=abc; arr=(\"\${x%\$'b'*}\"); other=(abc); printf '%s' \"\${other[0]%\$'b'*}\"; [ \"\${arr[0]}\" = a ] || echo failed"
for dialect in "" --posix; do
    check "${dialect:-native}: \$\$ before a quote" same "x=\$\$'y'; [ \"\$x\" = \"\$\$y\" ] && echo same" $dialect
done
printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$passed" "$failed"
[ "$failed" -eq 0 ]
