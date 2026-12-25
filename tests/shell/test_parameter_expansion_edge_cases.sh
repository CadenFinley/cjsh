#!/usr/bin/env sh

# test_parameter_expansion_edge_cases.sh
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

echo "Test: parameter expansion edge cases..."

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

expect_output() {
    name=$1
    actual=$("$CJSH_PATH" --no-config -c "$2")
    if [ "$?" -eq 0 ] && [ "$actual" = "$3" ]; then
        pass_test "$name"
    else
        fail_test "$name (expected '$3', got '$actual')"
    fi
}

for invalid in '${}' '${1a}'; do
    OUT=$("$CJSH_PATH" --secure -c "echo \"$invalid\"" 2>&1)
    STATUS=$?
    if [ "$STATUS" -eq 1 ] && printf '%s\n' "$OUT" | grep -q 'bad substitution'; then
        pass_test "invalid parameter name $invalid reports bad substitution"
    else
        fail_test "invalid parameter name $invalid (status=$STATUS, output='$OUT')"
    fi
done

expect_output "Plain parameter reads follow the active local binding" \
    'x=outer; f() { local x=inner; printf "%s " "${x}"; }; f; printf "%s" "$x"' \
    'inner outer'

expect_output "pattern replacement without a replacement deletes the match" \
    'x=abcabc; printf "%s" "${x/abc}"' \
    'abc'

expect_output "quoted slash stays inside the pattern" \
    'x=a/bc/a/b; printf "%s" "${x/a'"'"'/'"'"'b/X}"' \
    'Xc/a/b'

expect_output "case conversion honors character classes" \
    'x=abc; printf "%s" "${x^^[ac]}"' \
    'AbC'

expect_output "quote transform quotes a scalar" \
    'x="one two"; printf "%s" "${x@Q}"' \
    "'one two'"

expect_output "prefix enumeration lists matching variable names" \
    'prefix_b=2; prefix_a=1; printf "%s" "${!prefix_*}"' \
    'prefix_a prefix_b'

OUT=$("$CJSH_PATH" --no-config -c 'x=1; echo "${x@Z}"' 2>&1)
if [ "$?" -ne 0 ] && printf '%s\n' "$OUT" | grep -q 'bad substitution'; then
    pass_test "unsupported parameter transform reports an error"
else
    fail_test "unsupported parameter transform (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'unset x; echo ${x:-$(echo hi)}' 2>&1)
if [ "$OUT" = "hi" ]; then
    pass_test "command substitution in default word"
else
    fail_test "command substitution in default word (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'unset x; echo ${x:-$((1 + 2))}' 2>&1)
if [ "$OUT" = "3" ]; then
    pass_test "arithmetic expansion in default word"
else
    fail_test "arithmetic expansion in default word (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'HOME=/tmp; unset x; echo ${x:-~}' 2>&1)
if [ "$OUT" = "/tmp" ]; then
    pass_test "tilde expansion in default word"
else
    fail_test "tilde expansion in default word (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'x=; echo ${x:=fallback}; echo $x' 2>&1)
EXPECTED="fallback
fallback"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test "colon assignment treats null as unset"
else
    fail_test "colon assignment treats null as unset (got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'x=; echo ${x:?bad}; echo after' 2>&1)
STATUS=$?
if [ $STATUS -ne 0 ] && ! printf '%s\n' "$OUT" | grep -q '^after$'; then
    pass_test "colon error aborts non-interactive command"
else
    fail_test "colon error should abort (status=$STATUS, got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'if true; then echo ${x:?bad}; fi; echo after' 2>&1)
STATUS=$?
if [ $STATUS -ne 0 ] && ! printf '%s\n' "$OUT" | grep -q '^after$'; then
    pass_test "colon error aborts one-line if body"
else
    fail_test "colon error in if should abort trailing command (status=$STATUS, got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'for i in 1; do echo ${x:?bad}; done; echo after' 2>&1)
STATUS=$?
if [ $STATUS -ne 0 ] && ! printf '%s\n' "$OUT" | grep -q '^after$'; then
    pass_test "colon error aborts one-line for body"
else
    fail_test "colon error in for should abort trailing command (status=$STATUS, got '$OUT')"
fi

OUT=$("$CJSH_PATH" -c 'i=0; while [ $i -lt 1 ]; do i=$((i + 1)); echo ${x:?bad}; done; echo after' 2>&1)
STATUS=$?
if [ $STATUS -ne 0 ] && ! printf '%s\n' "$OUT" | grep -q '^after$'; then
    pass_test "colon error aborts one-line while body"
else
    fail_test "colon error in while should abort trailing command (status=$STATUS, got '$OUT')"
fi

while IFS='|' read -r description script; do
    STATUS=0
    OUT=$("$CJSH_PATH" --no-config -c "unset tree_missing; $script; echo unexpected" 2>&1) || STATUS=$?
    if [ "$STATUS" -ne 0 ] && printf '%s\n' "$OUT" | grep -Fq 'required-value' &&
        ! printf '%s\n' "$OUT" | grep -qx 'unexpected'; then
        pass_test "$description aborts the script on expansion failure"
    else
        fail_test "$description returned $STATUS with output '$OUT'"
    fi
done <<'EOF'
for list|for item in "${tree_missing?required-value}"; do echo unexpected; done
case word|case "${tree_missing?required-value}" in *) echo unexpected ;; esac
arithmetic initializer|for ((i=${tree_missing?required-value}; 1; )); do echo unexpected; done
EOF

STATUS=0
OUT=$("$CJSH_PATH" --no-config -c '
unset tree_missing
cat <<DOC
${tree_missing?required-value}
DOC
echo unexpected
' 2>&1) || STATUS=$?
if [ "$STATUS" -ne 0 ] && printf '%s\n' "$OUT" | grep -Fq 'required-value' &&
    ! printf '%s\n' "$OUT" | grep -qx 'unexpected'; then
    pass_test "here-document expansion failure prevents command execution"
else
    fail_test "here-document expansion returned $STATUS with output '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c '
unset tree_missing
printf "<%s>\n" "${tree_\
missing:-"\$joined"}" "${tree_missing:-'"'"'two words'"'"'}"
' 2>&1) && [ "$OUT" = '<$joined>
<'"'"'two words'"'"'>' ]; then
    pass_test "quoted parameter defaults preserve escaped dollars and literal quotes"
else
    fail_test "parameter defaults lost quoting (got '$OUT')"
fi

if OUT=$("$CJSH_PATH" --no-config -c '
HOME=/fixture
printf "<%s>\n" ~\
/path ~\
literal ~\/path
' 2>&1) && [ "$OUT" = '</fixture/path>
<~literal>
</fixture/path>' ]; then
    pass_test "native tilde expansion recognizes continued and escaped slashes"
else
    fail_test "native tilde expansion produced '$OUT'"
fi

# An assignment value and a case pattern have fast paths. Each must give the result of the
# general expansion, also when the pattern holds - or + and when the operand holds a tilde.
for dialect in "" --posix "--dialect bash"; do
    OUT=$("$CJSH_PATH" --no-config $dialect -c 'HOME=/h; x=/a/b/c-d+e.txt; unset u
        y=${x##*/}; z=${x%.*}; a=${x%-*}; b=${x#*+}; n=${#x}; d=${u:-~/q}; e=${u-a+b}; f=${x:+set}
        echo "$y|$z|$a|$b|$n|$d|$e|$f"
        case /a/b/c in ${x%-*}) echo strip ;; esac
        case /h/q in ${u:-~/q}) echo home ;; esac
        case a+b in ${u-a+b}) echo operand ;; esac' 2>&1)
    EXPECTED="c-d+e.txt|/a/b/c-d+e|/a/b/c|e.txt|14|/h/q|a+b|set
strip
home
operand"
    if [ "$OUT" = "$EXPECTED" ]; then
        pass_test "expansions in an assignment value and in a case pattern (${dialect:-native})"
    else
        fail_test "expansions in an assignment value and in a case pattern (${dialect:-native}): got '$OUT'"
    fi
done

# The fast paths of the substitution and of the length must obey the nocasematch option, a name
# reference to an array, and the nounset option. Bash 5.3 gives these results.
for dialect in "" "--dialect bash"; do
    OUT=$("$CJSH_PATH" --no-config $dialect -c 'x=ABCabc; p=b
        shopt -s nocasematch; a=${x//b/_}; b=${x//$p/}; shopt -u nocasematch
        v=(one two); typeset -n ref="v[@]"; n=${#ref}; unset -n ref
        echo "$a|$b|$n"
        (set -u; unset u; c=${u//$p/}; echo "not reached") 2>/dev/null
        echo "status=$?"' 2>&1)
    EXPECTED="A_Ca_c|ACac|2
status=1"
    if [ "$OUT" = "$EXPECTED" ]; then
        pass_test "fast paths obey nocasematch, a name reference, and nounset (${dialect:-native})"
    else
        fail_test "fast paths obey nocasematch, a name reference, and nounset (${dialect:-native}): got '$OUT'"
    fi
done

# In the Bash dialect, & in a replacement is the matched text, also in an assignment value.
OUT=$("$CJSH_PATH" --no-config --dialect bash -c 'x=abcabc; a=${x/b/&&}; b=${x//b/[&]}
    echo "$a|$b|${x/b/&&}"' 2>&1)
if [ "$OUT" = "abbcabc|a[b]ca[b]c|abbcabc" ]; then
    pass_test "the matched text in a replacement of an assignment value"
else
    fail_test "the matched text in a replacement of an assignment value (got '$OUT')"
fi

echo ""
echo "Parameter Expansion Edge Cases Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
