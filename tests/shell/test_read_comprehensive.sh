#!/usr/bin/env sh

# test_read_comprehensive.sh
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

echo "Test: read command comprehensive..."
TEST_TMPDIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-read.XXXXXX")
export TEST_TMPDIR
trap 'rm -rf "$TEST_TMPDIR"' EXIT INT TERM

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

OUT=$(echo "hello" | "$CJSH_PATH" -c "read VAR; echo \$VAR")
if [ "$OUT" = "hello" ]; then
    pass_test "basic read from stdin"
else
    fail_test "basic read (got '$OUT')"
fi

OUT=$(echo "one two three" | "$CJSH_PATH" -c "read A B C; echo \$A-\$B-\$C")
if [ "$OUT" = "one-two-three" ]; then
    pass_test "read multiple variables"
else
    fail_test "read multiple (got '$OUT', expected 'one-two-three')"
fi

OUT=$(echo "one two three four" | "$CJSH_PATH" -c "read A B; echo \$A:\$B")
if [ "$OUT" = "one:two three four" ]; then
    pass_test "read extra words to last variable"
else
    fail_test "read extra words (got '$OUT', expected 'one:two three four')"
fi

OUT=$(echo "one" | "$CJSH_PATH" -c "read A B C; echo \$A-\$B-\$C")
if [ "$OUT" = "one--" ]; then
    pass_test "read with insufficient input"
else
    fail_test "read insufficient (got '$OUT', expected 'one--')"
fi

OUT=$(echo "" | "$CJSH_PATH" -c "read VAR; echo \"result:\$VAR\"")
if [ "$OUT" = "result:" ]; then
    pass_test "read empty line"
else
    fail_test "read empty (got '$OUT')"
fi

OUT=$(echo "a:b:c" | "$CJSH_PATH" -c "IFS=:; read A B C; echo \$A-\$B-\$C")
if [ "$OUT" = "a-b-c" ]; then
    pass_test "read with custom IFS"
else
    fail_test "read IFS (got '$OUT', expected 'a-b-c')"
fi

OUT=$(echo "  spaced  " | "$CJSH_PATH" -c "read VAR; echo \"<\$VAR>\"")
if echo "$OUT" | grep -q "spaced"; then
    pass_test "read handles spaces"
else
    fail_test "read spaces (got '$OUT')"
fi

OUT=$(echo "back\\slash" | "$CJSH_PATH" -c "read -r VAR; echo \"\$VAR\"")
if [ "$OUT" = "back\\slash" ]; then
    pass_test "read -r preserves backslashes"
else
    fail_test "read -r backslash (got '$OUT', expected 'back\\slash')"
fi

OUT=$(echo "hello world" | "$CJSH_PATH" -c "read -n 5 VAR 2>/dev/null; echo \$VAR")
if [ "$OUT" = "hello" ]; then
    pass_test "read -n characters"
else
    fail_test "read -n not supported (got '$OUT', expected 'hello')"
fi

OUT=$(printf '%s\n' 'abc\' 'de:f\gh\rest' |
    "$CJSH_PATH" -c 'read -n 4 && printf "<%s>" "$REPLY" &&
        read -n 5 -d : part && printf "<%s>" "$part" &&
        read -n 2 && printf "<%s>" "$REPLY" &&
        read -r -n 2 && printf "<%s>" "$REPLY" &&
        read tail && printf "<%s>" "$tail"')
if [ "$?" -eq 0 ] && [ "$OUT" = '<abcd><e><fg><h\><rest>' ]; then
    pass_test "read -n counts escaped input and stops at the delimiter"
else
    fail_test "read -n with escapes and a delimiter (got '$OUT')"
fi

OUT=$(echo "hello:world" | "$CJSH_PATH" -c "read -d ':' VAR 2>/dev/null; echo \$VAR")
if [ "$OUT" = "hello" ]; then
    pass_test "read -d custom delimiter"
else
    fail_test "read -d not supported (got '$OUT', expected 'hello')"
fi

OUT=$(printf "hello\n" | "$CJSH_PATH" -c "read -t 1 VAR; status=\$?; echo \$status:\$VAR" 2>/dev/null)
if [ "$OUT" = "0:hello" ]; then
    pass_test "read -t returns before timeout"
else
    fail_test "read -t success (got '$OUT', expected '0:hello')"
fi

OUT=$(sleep 0.2 | "$CJSH_PATH" -c "read -t 0.05 VAR; status=\$?; echo \$status:\$VAR" 2>/dev/null)
if [ "$OUT" = "142:" ]; then
    pass_test "read -t times out with no input"
else
    fail_test "read -t timeout (got '$OUT', expected '142:')"
fi

cat > "$TEST_TMPDIR/test_read_heredoc.sh" << 'EOF'
#!/bin/sh
read VAR << HEREDOC
hello from heredoc
HEREDOC
echo "$VAR"
EOF
chmod +x "$TEST_TMPDIR/test_read_heredoc.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_read_heredoc.sh")
if [ "$OUT" = "hello from heredoc" ]; then
    pass_test "read from here-document"
else
    fail_test "read heredoc (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_read_heredoc.sh"

OUT=$(echo "piped" | "$CJSH_PATH" -c "read VAR; echo \$VAR")
if [ "$OUT" = "piped" ]; then
    pass_test "read in pipeline"
else
    fail_test "read pipeline (got '$OUT')"
fi

cat > "$TEST_TMPDIR/test_read_loop.sh" << 'EOF'
#!/bin/sh
echo "line1
line2
line3" | while read LINE; do
    echo "read: $LINE"
done
EOF
chmod +x "$TEST_TMPDIR/test_read_loop.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_read_loop.sh")
EXPECTED="read: line1
read: line2
read: line3"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "read in while loop"
else
    fail_test "read loop (output mismatch)"
fi
rm -f "$TEST_TMPDIR/test_read_loop.sh"

echo "file content" > "$TEST_TMPDIR/read_file_test"
OUT=$("$CJSH_PATH" -c "read VAR < '$TEST_TMPDIR/read_file_test'; echo \$VAR")
rm -f "$TEST_TMPDIR/read_file_test"
if [ "$OUT" = "file content" ]; then
    pass_test "read from file"
else
    fail_test "read from file (got '$OUT')"
fi

OUT=$(printf '%s\n' '  a\ b  ' '  a\ b  ' '  a b  ' |
    "$CJSH_PATH" -c 'read && printf "<%s>" "$REPLY" &&
        read -r && printf "<%s>" "$REPLY" &&
        read REPLY && printf "<%s>" "$REPLY"')
if [ "$?" -eq 0 ] && [ "$OUT" = '<  a b  ><  a\ b  ><a b>' ]; then
    pass_test "read preserves whitespace in implicit REPLY"
else
    fail_test "read REPLY whitespace and escapes (got '$OUT')"
fi

OUT=$(printf '%s\n' '  a\' ' b  ' |
    "$CJSH_PATH" --posix -c 'read -d :; printf "%s:<%s>" "$?" "$REPLY"')
EXPECTED=$(printf '1:<  a b  \n>')
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "read preserves the partial record in implicit REPLY at EOF"
else
    fail_test "read REPLY at EOF (got '$OUT')"
fi

echo "test" | "$CJSH_PATH" -c "read VAR" >/dev/null 2>&1
if [ $? -eq 0 ]; then
    pass_test "read exit status on success"
else
    fail_test "read should return 0 on success"
fi

OUT=$("$CJSH_PATH" -c "read VAR < /dev/null; echo \$?")
if [ "$OUT" != "0" ]; then
    pass_test "read exit status on EOF is non-zero"
else
    fail_test "read should return non-zero on EOF"
fi

OUT=$(printf "tab\there" | "$CJSH_PATH" -c "read A B; echo \$A-\$B")
if [ "$OUT" = "tab-here" ]; then
    pass_test "read handles tabs as IFS"
else
    fail_test "read tabs (got '$OUT')"
fi

OUT=$(echo "word   " | "$CJSH_PATH" -c "read VAR; echo \"<\$VAR>\"")
if [ "$OUT" = "<word>" ]; then
    pass_test "read trims trailing whitespace"
else
    fail_test "read trailing space (got '$OUT')"
fi

LONG_LINE=$(seq 1 1000 | while read n; do printf 'a'; done)
OUT=$(echo "$LONG_LINE" | "$CJSH_PATH" -c "read VAR; echo \${#VAR}")
if [ "$OUT" = "1000" ]; then
    pass_test "read very long line"
else
    fail_test "read long line (got length '$OUT', expected 1000)"
fi

OUT=$(echo 'test$VAR`cmd`$(sub)' | "$CJSH_PATH" -c "read VAR; echo \"\$VAR\"")
if [ "$OUT" = 'test$VAR`cmd`$(sub)' ]; then
    pass_test "read preserves special characters"
else
    fail_test "read special chars (got '$OUT')"
fi

cat > "$TEST_TMPDIR/test_multi_read.sh" << 'EOF'
#!/bin/sh
echo "first
second
third" > "$TEST_TMPDIR/multi_input"
exec 3< "$TEST_TMPDIR/multi_input"
read LINE1 <&3
read LINE2 <&3
read LINE3 <&3
exec 3<&-
rm -f "$TEST_TMPDIR/multi_input"
echo "$LINE1-$LINE2-$LINE3"
EOF
chmod +x "$TEST_TMPDIR/test_multi_read.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_multi_read.sh")
if [ "$OUT" = "first-second-third" ]; then
    pass_test "multiple read operations from file descriptor"
else
    fail_test "multiple reads (got '$OUT')"
fi
rm -f "$TEST_TMPDIR/test_multi_read.sh"

cat > "$TEST_TMPDIR/test_read_loop_redirection.sh" << 'EOF'
#!/bin/sh
set -eu
list=$(mktemp)
file_one=$(mktemp)
file_two=$(mktemp)
printf '%s\n' \
    "$file_one" \
    "$file_two" >"$list"
total_files_raw=$(wc -l <"$list")
total_files_trimmed=$(printf "%s" "$total_files_raw" | tr -d '[:space:]')
processed=0
while IFS= read -r file; do
    [ -f "$file" ] || continue
    processed=$((processed + 1))
    if [ $((processed % 1)) -eq 0 ] || [ "$processed" -eq "$total_files_raw" ]; then
        percent=$((processed * 100 / total_files_trimmed))
        : "$percent"
    fi
done <"$list"
rm -f "$list" "$file_one" "$file_two"
echo "$processed/$total_files_trimmed"
EOF
chmod +x "$TEST_TMPDIR/test_read_loop_redirection.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_read_loop_redirection.sh")
if [ "$OUT" = "2/2" ]; then
    pass_test "while read loop with redirected stdin"
else
    fail_test "while read loop redirection (got '$OUT', expected '2/2')"
fi
rm -f "$TEST_TMPDIR/test_read_loop_redirection.sh"

cat > "$TEST_TMPDIR/test_read_function_scope.sh" << 'EOF'
#!/bin/sh
set -eu
process_list() {
    list=$(mktemp)
    printf 'alpha\nbeta\n' >"$list"
    total=0
    while IFS= read -r entry; do
        total=$((total + 1))
    done <"$list"
    rm -f "$list"
    echo "$total"
}

process_list
EOF
chmod +x "$TEST_TMPDIR/test_read_function_scope.sh"

OUT=$("$CJSH_PATH" "$TEST_TMPDIR/test_read_function_scope.sh")
if [ "$OUT" = "2" ]; then
    pass_test "function-scoped read honors redirected stdin"
else
    fail_test "function read redirection (got '$OUT', expected '2')"
fi
rm -f "$TEST_TMPDIR/test_read_function_scope.sh"

# Only a decimal number with an optional fraction is a timeout, as in bash.
OUT=$("$CJSH_PATH" -c 'for t in nan inf 1abc 1e3 -1; do read -t "$t" v </dev/null 2>/dev/null; printf "%s" "$?"; done; echo hi | { read -t 1.5 v; printf "|%s" "$v"; }' 2>&1)
if [ "$OUT" = "11111|hi" ]; then
    pass_test "read -t rejects nan, inf, and other non-decimal timeouts"
else
    fail_test "read -t timeout validation (got '$OUT')"
fi

OUT=$(printf '%s\n' 'a\b' | "$CJSH_PATH" -c 'read value; printf "%s" "$value"')
if [ "$OUT" = "ab" ]; then
    pass_test "read removes the backslash before ordinary characters"
else
    fail_test "read backslash handling (got '$OUT')"
fi

OUT=$(printf '%s\n' 'one  two   three' | "$CJSH_PATH" -c 'read value; printf "<%s>" "$value"')
if [ "$OUT" = "<one  two   three>" ]; then
    pass_test "read preserves spaces in a single variable"
else
    fail_test "read single-variable spaces (got '$OUT')"
fi

OUT=$(printf '%s\n' 'one two  three   four' | "$CJSH_PATH" -c 'read first rest; printf "<%s><%s>" "$first" "$rest"')
if [ "$OUT" = "<one><two  three   four>" ]; then
    pass_test "read preserves spaces in the last variable"
else
    fail_test "read last-variable spaces (got '$OUT')"
fi

OUT=$(printf '%s' partial | "$CJSH_PATH" -c 'read value; status=$?; printf "%s:%s" "$status" "$value"')
if [ "$OUT" = "1:partial" ]; then
    pass_test "read returns failure after assigning data at EOF"
else
    fail_test "read partial EOF status (got '$OUT')"
fi

OUT=$(printf '%s' 'end\\\' | "$CJSH_PATH" -c 'read value; printf "%s:%s" "$?" "$value"')
if [ "$OUT" = '1:end\' ]; then
    pass_test "read discards an unpaired backslash at EOF"
else
    fail_test "read with an unpaired backslash at EOF (got '$OUT')"
fi

OUT=$(printf '%s' 'end\' | "$CJSH_PATH" -c 'read -r value; printf "%s:%s" "$?" "$value"')
if [ "$OUT" = '1:end\' ]; then
    pass_test "read -r preserves a trailing backslash at EOF"
else
    fail_test "read -r with a trailing backslash at EOF (got '$OUT')"
fi

OUT=$(printf 'a\000b\n' | "$CJSH_PATH" -c 'read -d "" first; read second; printf "%s:%s" "$first" "$second"')
if [ "$OUT" = "a:b" ]; then
    pass_test "read -d empty stops at NUL"
else
    fail_test "read -d empty (got '$OUT')"
fi

OUT=$(printf 'ab\n' | "$CJSH_PATH" -c 'read -d ab first; read second; printf "%s:%s" "$first" "$second"')
if [ "$OUT" = ":b" ]; then
    pass_test "read -d uses the first delimiter character"
else
    fail_test "read -d multi-character delimiter (got '$OUT')"
fi

OUT=$(printf 'remaining\n' | "$CJSH_PATH" -c 'read -n 0 value; status=$?; read next; printf "%s:%s:%s" "$status" "$value" "$next"')
if [ "$OUT" = "0::remaining" ]; then
    pass_test "read -n zero consumes no input"
else
    fail_test "read -n zero (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'exec 3<&-; read -u 3 value; echo $?' 2>/dev/null)
if [ "$OUT" = "1" ]; then
    pass_test "read returns failure for a closed descriptor"
else
    fail_test "read closed descriptor status (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'read value < /; echo $?' 2>/dev/null)
if [ "$OUT" = "1" ]; then
    pass_test "read returns failure for a directory descriptor"
else
    fail_test "read directory status (got '$OUT')"
fi

OUT=$(printf data | "$CJSH_PATH" -c "read '9BAD'; echo \$?" 2>&1)
if echo "$OUT" | grep -q "invalid identifier: 9BAD"; then
    pass_test "read rejects invalid variable names"
else
    fail_test "read invalid variable name (got '$OUT')"
fi

OUT=$(printf data | "$CJSH_PATH" -c 'read value --help' 2>&1)
if echo "$OUT" | grep -q "invalid identifier: --help" && ! echo "$OUT" | grep -q "Usage: read"; then
    pass_test "read scans help only as the first argument"
else
    fail_test "read help scan (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c '
    fields=(old unused retained)
    read -ra fields <<EOF
[5]=literal word
EOF
    printf "<%s>" "${fields[@]}"
')
if [ "$?" -eq 0 ] && [ "$OUT" = "<[5]=literal><word>" ]; then
    pass_test "read -a replaces the array with literal fields"
else
    fail_test "read -a changes field bytes (got '$OUT')"
fi

utf8_locale=$(locale -a | awk 'tolower($0) ~ /^(en_us|c)\.utf-?8$/ { print; exit }')
OUT=$(printf '  café § naïve§ a\\§b§§end  \n' | LC_ALL="${utf8_locale:-C.UTF-8}" "$CJSH_PATH" -c '
    IFS=" §" read -a fields && printf "<%s>" "${fields[@]}"
')
if [ "$OUT" = "<café><naïve><a§b><><end>" ]; then
    pass_test "read preserves escaped UTF-8 delimiters and empty fields"
else
    fail_test "read with a UTF-8 delimiter (got '$OUT')"
fi

OUT=$(printf 'first\nsecond\n' | "$CJSH_PATH" -c '
    exec 3<&0
    read -u 3 "values[1]" && read -u 3 "values[2]" && printf "<%s>" "${values[@]}"
')
if [ "$OUT" = "<first><second>" ]; then
    pass_test "read assigns successive records from a descriptor to array elements"
else
    fail_test "read into array elements (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c '
    declare -A map
    IFS= read "map[key]" <<< "two words" || exit 1
    readonly -a fixed=(original)
    read "fixed[0]" <<< replacement 2>/dev/null
    printf "%s:%s:%s" "${map[key]}" "$?" "${fixed[0]}"
')
if [ "$OUT" = "two words:1:original" ]; then
    pass_test "read assigns associative elements and protects readonly arrays"
else
    fail_test "read with associative and readonly elements (got '$OUT')"
fi

echo ""
echo "Read Command Comprehensive Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
