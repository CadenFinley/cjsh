#!/usr/bin/env sh

# test_globbing.sh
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
echo "Test: globbing..."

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

TMPDIR=$(mktemp -d)
trap 'rm -rf "$TMPDIR"' EXIT INT TERM
touch "$TMPDIR/a.txt" "$TMPDIR/ab.txt" "$TMPDIR/b.txt"

PROBE=$("$CJSH_PATH" -c "cd '$TMPDIR'; echo *.txt")
case "$(printf %s "$PROBE" | tr -d "'\"")" in
  *\**)
    fail_test "globbing not supported by cjsh"
    exit 1
    ;;
esac
pass_test "globbing support detected"

OUT=$("$CJSH_PATH" -c "cd '$TMPDIR'; printf '%s ' *.txt | sed 's/ *$//' | tr -d '\n'")
OUT_BASE=$(echo "$OUT" | xargs -n1 basename | tr '\n' ' ' | sed 's/ *$//')

EXPECTED="a.txt ab.txt b.txt"
if [ "$OUT_BASE" != "$EXPECTED" ] && [ "$OUT_BASE" != "a.txt b.txt ab.txt" ]; then
  fail_test "globbing result '$OUT_BASE'"
  exit 1
else
  pass_test "globbing expansion"
fi

echo ""
echo "Testing globstar expansion..."
GLOB_TMP=$(mktemp -d)
mkdir -p "$GLOB_TMP/root/a/b"
touch "$GLOB_TMP/root/a/b/deep.txt"
touch "$GLOB_TMP/root/root.txt"

OUT=$("$CJSH_PATH" -c "cd '$GLOB_TMP/root'; printf '%s' **/deep.txt" 2>/dev/null)
if [ "$OUT" = "**/deep.txt" ]; then
  pass_test "globstar disabled leaves pattern literal"
else
  fail_test "expected literal pattern when globstar disabled, got '$OUT'"
  rm -rf "$GLOB_TMP"
  exit 1
fi

OUT=$("$CJSH_PATH" -c "cd '$GLOB_TMP/root'; shopt -s globstar; printf '%s' **/deep.txt" 2>/dev/null)
if [ "$OUT" = "a/b/deep.txt" ]; then
  pass_test "globstar matches nested files"
else
  fail_test "globstar lookup mismatch (got '$OUT')"
  rm -rf "$GLOB_TMP"
  exit 1
fi

OUT=$("$CJSH_PATH" -c "cd '$GLOB_TMP/root'; shopt -s globstar; printf '%s' **/root.txt" 2>/dev/null)
if [ "$OUT" = "root.txt" ]; then
  pass_test "globstar zero-depth match"
else
  fail_test "globstar zero-depth match failed (got '$OUT')"
  rm -rf "$GLOB_TMP"
  exit 1
fi

DIRS=$("$CJSH_PATH" -c "cd '$GLOB_TMP/root'; shopt -s globstar; printf '%s ' **/" 2>/dev/null)
if printf '%s' "$DIRS" | tr ' ' '\n' | grep -q "a/b/"; then
  pass_test "globstar directory-only expansion"
else
  fail_test "globstar directory-only expansion missing nested path"
  rm -rf "$GLOB_TMP"
  exit 1
fi

GLOB_FIXTURE="$TMPDIR/glob-edges"
mkdir -p "$GLOB_FIXTURE/branch/alpha_dir/same" "$GLOB_FIXTURE/leaf/same" ||
    exit 1
touch "$GLOB_FIXTURE/branch/alpha_file" "$GLOB_FIXTURE/branch/alpha_dir/bit.txt" \
    "$GLOB_FIXTURE/branch/same" "$GLOB_FIXTURE/root.txt"
ln -s branch "$GLOB_FIXTURE/symlink"

check_glob() {
    if OUT=$(LC_ALL=C GLOB_FIXTURE="$GLOB_FIXTURE" "$CJSH_PATH" --no-config -c \
        "cd \"\$GLOB_FIXTURE\" && shopt -s globstar && printf '<%s>\n' $1" 2>&1) &&
        [ "$OUT" = "$2" ]; then
        pass_test "$3"
    else
        fail_test "$1 produced '$OUT'"
    fi
}

check_glob '*' '<branch>
<leaf>
<root.txt>
<symlink>' 'globs do not append trailing slashes to directories'
check_glob '**' '<branch>
<branch/alpha_dir>
<branch/alpha_dir/bit.txt>
<branch/alpha_dir/same>
<branch/alpha_file>
<branch/same>
<leaf>
<leaf/same>
<root.txt>
<symlink>' 'terminal globstar lists files and symlinks without visiting link targets'
check_glob 'branch/** symlink/**/' '<branch/>
<branch/alpha_dir>
<branch/alpha_dir/bit.txt>
<branch/alpha_dir/same>
<branch/alpha_file>
<branch/same>
<symlink/>
<symlink/alpha_dir/>
<symlink/alpha_dir/same/>' 'globstar after a directory name lists the directory with a slash'
check_glob 'leaf/**/** leaf/**' '<leaf>
<leaf/same>
<leaf/>
<leaf/same>' 'a repeated globstar lists the start directory without a slash'
check_glob '**/same/' '<branch/alpha_dir/same/>
<leaf/same/>' 'a trailing slash excludes a matching file'
check_glob '**/*/' '<branch/>
<branch/alpha_dir/>
<branch/alpha_dir/same/>
<leaf/>
<leaf/same/>
<symlink/>' 'a final wildcard followed by a slash matches directories only'
check_glob '**/alpha*/bit* missing/**/*' '<branch/alpha_dir/bit.txt>
<missing/**/*>' 'globstar skips file prefixes and leaves unmatched patterns literal'

touch "$GLOB_FIXTURE/é"
check_glob 'r*.txt [[:alpha:]]*.txt absent/*' '<root.txt>
<root.txt>
<absent/*>' 'globbing preserves matches with non-ASCII entries and bracket classes'

rm -rf "$GLOB_TMP"

# A range uses code points in each dialect, also when the locale collates B between a and z.
for dialect in "" --posix "--dialect bash"; do
    OUT=$(LC_ALL=en_US.UTF-8 "$CJSH_PATH" --no-config $dialect -c \
        'case B in [a-z]) echo collation;; *) echo codepoint;; esac')
    if [ "$OUT" = "codepoint" ]; then
        pass_test "range matches by code point (${dialect:-native})"
    else
        fail_test "range matches by code point (${dialect:-native}, got '$OUT')"
    fi
done

# A match keeps the text of the pattern. The last component needs no search permission for its
# directory, as in bash and dash.
PATH_TMP=$(mktemp -d)
mkdir -p "$PATH_TMP/foo/dir" "$PATH_TMP/foo/closed" "$PATH_TMP/sp ace" "$PATH_TMP/a/b/c"
touch "$PATH_TMP/foo/dir/file" "$PATH_TMP/foo/closed/file" "$PATH_TMP/sp ace/xy" \
    "$PATH_TMP/a/f" "$PATH_TMP/a/b/f" "$PATH_TMP/a/b/c/f"
ln -s nowhere "$PATH_TMP/foo/dangling"
ln -s b "$PATH_TMP/a/lb"

# check_path NAME EXPECTED SCRIPT [DIALECTS]
check_path() {
    for dialect in ${4:-posix bash native}; do
        case $dialect in
            posix) flags=--posix ;;
            bash) flags="--dialect bash" ;;
            native) flags= ;;
        esac
        for locale in C en_US.UTF-8; do
            OUT=$(cd "$PATH_TMP" && LC_ALL=$locale "$CJSH_PATH" --no-config $flags -c "$3" 2>&1)
            if [ "$OUT" = "$2" ]; then
                pass_test "$1 ($dialect, $locale)"
            else
                fail_test "$1 ($dialect, $locale): got '$OUT'"
            fi
        done
    done
}

chmod a-x "$PATH_TMP/foo/closed"
check_path "a pattern matches in a directory without search permission" \
    "foo/closed/file foo/closed/file foo/dir/file" 'echo foo/clo*/f* foo/*/f*'
chmod u+x "$PATH_TMP/foo/closed"
check_path "a quoted directory name precedes a bracket expression" "sp ace/xy" \
    'echo "sp ace"/[x]*'
check_path "a match keeps the slashes of the pattern" "foo//dir foo/dir//" \
    'echo foo//[d]i* foo/d*//'
check_path "a literal name matches a broken symbolic link" "foo/dangling foo/dangling" \
    'echo [f]oo/dangling fo*/dangling'
check_path "a slash after a broken symbolic link gives no match" "foo/dang*/ [f]oo/dangling/" \
    'echo foo/dang*/ [f]oo/dangling/'
check_path "globstar matches a linked directory only after a directory prefix" \
    "a/b/c/f a/b/f a/f a/lb/f | a/b/c/f a/b/f a/f" \
    'shopt -s globstar; echo a/**/f "|" **/f' "bash native"
rm -rf "$PATH_TMP"

echo ""
echo "Globbing Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
