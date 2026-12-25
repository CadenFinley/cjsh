#!/usr/bin/env sh

# test_expansion_performance.sh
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

echo "Test: expansion performance and stress..."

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

OUT=$("$CJSH_PATH" -c "echo {1..100}" 2>&1)
if echo "$OUT" | wc -w | grep -q "100"; then
    pass_test "large integer range {1..100}"
else
    fail_test "large integer range {1..100} (got word count: $(echo "$OUT" | wc -w))"
fi

OUT=$("$CJSH_PATH" -c "echo {a..z}" 2>&1)
if echo "$OUT" | wc -w | grep -q "26"; then
    pass_test "full alphabet range {a..z}"
else
    fail_test "full alphabet range {a..z} (got word count: $(echo "$OUT" | wc -w))"
fi

OUT=$("$CJSH_PATH" -c "echo {1..50000}" 2>&1)
WORD_COUNT=$(echo "$OUT" | wc -w)
if [ "$WORD_COUNT" -eq 1 ] && [ "$OUT" = "{1..50000}" ]; then
    pass_test "very large range bounded (returned literal)"
elif [ "$WORD_COUNT" -eq 50000 ]; then
    pass_test "very large range expanded fully"
else
    fail_test "very large range {1..50000} (got word count: $WORD_COUNT)"
fi

OUT=$("$CJSH_PATH" -c "echo {a,b}{1,2}{x,y}" 2>&1)
EXPECTED_COUNT=8  # 2 * 2 * 2 = 8 combinations
ACTUAL_COUNT=$(echo "$OUT" | wc -w)
if [ "$ACTUAL_COUNT" -eq "$EXPECTED_COUNT" ]; then
    pass_test "triple nested braces {a,b}{1,2}{x,y}"
else
    fail_test "triple nested braces {a,b}{1,2}{x,y} (got: $ACTUAL_COUNT, expected: $EXPECTED_COUNT)"
fi

OUT=$("$CJSH_PATH" -c "echo {1..3}{a..c}" 2>&1)
EXPECTED_COUNT=9  # 3 * 3 = 9 combinations
ACTUAL_COUNT=$(echo "$OUT" | wc -w)
if [ "$ACTUAL_COUNT" -eq "$EXPECTED_COUNT" ]; then
    pass_test "nested range expansion {1..3}{a..c}"
else
    fail_test "nested range expansion {1..3}{a..c} (got: $ACTUAL_COUNT, expected: $EXPECTED_COUNT)"
fi

OUT=$("$CJSH_PATH" -c "echo {a,{b,c},d}" 2>&1)
if echo "$OUT" | grep -q "a" && echo "$OUT" | grep -q "b" && echo "$OUT" | grep -q "c" && echo "$OUT" | grep -q "d"; then
    pass_test "complex nested comma expansion {a,{b,c},d}"
else
    fail_test "complex nested comma expansion {a,{b,c},d} (got: '$OUT')"
fi

START_TIME=$(date +%s)
"$CJSH_PATH" -c "echo {1..1000}" >/dev/null 2>&1
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$DURATION" -le 5 ]; then
    pass_test "expansion performance {1..1000} completed in ${DURATION}s"
else
    fail_test "expansion performance {1..1000} too slow (${DURATION}s)"
fi

OUT=$("$CJSH_PATH" -c "echo {1..500}" 2>&1)
WORD_COUNT=$(echo "$OUT" | wc -w)
if [ "$WORD_COUNT" -eq 500 ]; then
    pass_test "memory stress test {1..500}"
else
    fail_test "memory stress test {1..500} (got word count: $WORD_COUNT)"
fi

OUT=$("$CJSH_PATH" -c "echo {a,b}{1..3}" 2>&1)
EXPECTED_COUNT=6  # 2 * 3 = 6 combinations
ACTUAL_COUNT=$(echo "$OUT" | wc -w)
if [ "$ACTUAL_COUNT" -eq "$EXPECTED_COUNT" ]; then
    pass_test "mixed expansion types {a,b}{1..3}"
else
    fail_test "mixed expansion types {a,b}{1..3} (got: $ACTUAL_COUNT, expected: $EXPECTED_COUNT)"
fi

OUT=$("$CJSH_PATH" -c "echo very_long_prefix_{1..3}_very_long_suffix" 2>&1)
if echo "$OUT" | grep -q "very_long_prefix_1_very_long_suffix"; then
    pass_test "expansion with long prefix/suffix"
else
    fail_test "expansion with long prefix/suffix (got: '$OUT')"
fi

OUT=$("$CJSH_PATH" -c "echo {a,b,c,d,e,f,g,h,i,j}" 2>&1)
EXPECTED_COUNT=10
ACTUAL_COUNT=$(echo "$OUT" | wc -w)
if [ "$ACTUAL_COUNT" -eq "$EXPECTED_COUNT" ]; then
    pass_test "many comma-separated options"
else
    fail_test "many comma-separated options (got: $ACTUAL_COUNT, expected: $EXPECTED_COUNT)"
fi

OUT=$("$CJSH_PATH" -c "echo {{{{a,b}}}}" 2>&1)
if echo "$OUT" | grep -q "a" && echo "$OUT" | grep -q "b"; then
    pass_test "pathological nesting {{{{a,b}}}}"
else
    if [ "$OUT" = "{{{{a,b}}}}" ]; then
        pass_test "pathological nesting {{{{a,b}}}} (returned literal)"
    else
        fail_test "pathological nesting {{{{a,b}}}} (got: '$OUT')"
    fi
fi

OUT=$("$CJSH_PATH" -c "echo {1..100000}" 2>&1)
if [ "$OUT" = "{1..100000}" ]; then
    pass_test "huge range protection (returned literal)"
elif echo "$OUT" | wc -w | grep -q "100000"; then
    pass_test "huge range expansion (allowed)"
else
    fail_test "huge range {1..100000} (got: '$OUT')"
fi

START_TIME=$(date +%s)
for i in 1 2 3 4 5; do
    "$CJSH_PATH" -c "echo {a..z}" >/dev/null 2>&1
done
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$DURATION" -le 3 ]; then
    pass_test "rapid successive expansions completed in ${DURATION}s"
else
    fail_test "rapid successive expansions too slow (${DURATION}s)"
fi

OUT=$("$CJSH_PATH" -c "echo {5..5}" 2>&1)
if [ "$OUT" = "5" ]; then
    pass_test "single element range {5..5}"
else
    fail_test "single element range {5..5} (got: '$OUT')"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    s=$(printf "a%.0s" $(seq 1 4000))
    if [[ $s == *a*a*a*a*a*b ]]; then echo matched; else echo nomatch; fi
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "nomatch" ] && [ "$DURATION" -le 5 ]; then
    pass_test "multi-wildcard glob mismatch avoided backtracking in ${DURATION}s"
else
    fail_test "multi-wildcard glob mismatch (out='$OUT', duration=${DURATION}s)"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    p="/usr/local/foo/share/foo/item.txt"
    total=0
    for i in {1..500}; do
        base=${p##*/}
        rep=${p//foo/bar}
        total=$((total + ${#base} + ${#rep}))
    done
    printf "%s|%s|%s\n" "$base" "$rep" "$total"
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "item.txt|/usr/local/bar/share/bar/item.txt|20500" ] && [ "$DURATION" -le 5 ]; then
    pass_test "500-iteration parameter strip and replace completed in ${DURATION}s"
else
    fail_test "500-iteration parameter strip and replace (out='$OUT', duration=${DURATION}s)"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    sum=0
    i=1
    while [ $i -le 1500 ]; do
        if [ $((i % 2)) -eq 0 ]; then
            i=$((i + 1))
            continue
        fi
        if [ $i -gt 1000 ]; then
            break
        fi
        sum=$((sum + i))
        i=$((i + 1))
    done
    [ 1 -eq 2 ]
    ps_fail=$PIPESTATUS
    [ 2 -eq 2 ]
    u1=$_
    ps_ok=$PIPESTATUS
    test 5 -gt 3
    u2=$_
    test 5 -eq $((2 + 3))
    u3=$_
    printf "%s|%s|%s|%s|%s|%s\n" "$sum" "$ps_fail" "$ps_ok" "$u1" "$u2" "$u3"
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "250000|1|0|]|3|5" ] && [ "$DURATION" -le 5 ]; then
    pass_test "standalone test/arithmetic loop preserved status and \$_ in ${DURATION}s"
else
    fail_test "standalone test/arithmetic loop (out='$OUT', duration=${DURATION}s)"
fi

OUT=$("$CJSH_PATH" --no-config -c '
    f() {
        local x="hello"
        if [ -n "$x" ] && [ -z "" ] && [ "$x" = "hello" ] && [ "$x" != "world" ] &&
           [ "$x" == "hello" ] && test -n "$x" && test "$x" = "hello"; then
            return 42
        fi
        return 1
    }
    f
    r1=$?
    g() { false; return; }
    g
    r2=$?
    [ abc -eq 1 ] 2>/dev/null
    r3=$?
    printf "%s|%s|%s\n" "$r1" "$r2" "$r3"
' 2>&1)
if [ "$OUT" = "42|1|2" ]; then
    pass_test "standalone test string/unary ops, return fast path, and invalid integer fallback"
else
    fail_test "standalone test edge cases (out='$OUT')"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    data=""
    for ((i = 1; i <= 1000; i++)); do
        data="${data}k${i}:${i}:tail
"
    done
    total=0
    while IFS=: read -r k v t; do
        total=$((total + v))
    done <<< "$data"
    printf "%s\n" "$total"
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "500500" ] && [ "$DURATION" -le 5 ]; then
    pass_test "1000-line IFS=: read loop completed in ${DURATION}s"
else
    fail_test "1000-line IFS=: read loop (out='$OUT', duration=${DURATION}s)"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    acc=0
    for ((i = 1; i <= 400; i++)); do
        a=$(echo "v$i")
        b=$(printf "%04d" "$i")
        if [ "$a" = "v$i" ] && [ ${#b} -eq 4 ]; then
            acc=$((acc + 1))
        fi
    done
    echo() { printf "fn:%s\n" "$1"; }
    overridden=$(echo hi)
    printf "%s|%s\n" "$acc" "$overridden"
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "400|fn:hi" ] && [ "$DURATION" -le 5 ]; then
    pass_test "400 inline echo/printf substitutions and function override in ${DURATION}s"
else
    fail_test "inline command substitutions (out='$OUT', duration=${DURATION}s)"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    c0=0; c5=0; cp=0; ce=0; co=0
    for ((i = 0; i < 1000; i++)); do
        case $i in
            999) ce=$((ce + 1)) ;;
            *0) c0=$((c0 + 1)) ;;
            *5) c5=$((c5 + 1)) ;;
            1*) cp=$((cp + 1)) ;;
            *) co=$((co + 1)) ;;
        esac
    done
    printf "%s|%s|%s|%s|%s\n" "$c0" "$c5" "$cp" "$ce" "$co"
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "100|100|89|1|710" ] && [ "$DURATION" -le 5 ]; then
    pass_test "1000-iteration case literal/prefix/suffix/wildcard loop in ${DURATION}s"
else
    fail_test "case pattern loop (out='$OUT', duration=${DURATION}s)"
fi

START_TIME=$(date +%s)
OUT=$("$CJSH_PATH" --no-config -c '
    declare -A m=()
    a=()
    for ((i = 0; i < 400; i++)); do
        m[k$i]=$((i * 2))
        a[i]=$i
    done
    s=0
    for ((i = 0; i < 400; i++)); do
        s=$((s + m[k$i] + a[i]))
    done
    printf "%s\n" "$s"
' 2>&1)
END_TIME=$(date +%s)
DURATION=$((END_TIME - START_TIME))
if [ "$OUT" = "239400" ] && [ "$DURATION" -le 5 ]; then
    pass_test "400-element associative and indexed array loop in ${DURATION}s"
else
    fail_test "array loop (out='$OUT', duration=${DURATION}s)"
fi

VAMPIRE_SCRIPT="$(cd "$(dirname "$0")" && pwd)/resources/vampire_numbers.sh"
if [ -f "$VAMPIRE_SCRIPT" ]; then
    START_TIME=$(date +%s)
    OUT=$("$CJSH_PATH" --no-config "$VAMPIRE_SCRIPT" 2>&1)
    END_TIME=$(date +%s)
    DURATION=$((END_TIME - START_TIME))
    LINE_COUNT=$(printf "%s\n" "$OUT" | wc -l | tr -d ' ')
    FIRST_LINE=$(printf "%s\n" "$OUT" | head -n 1)
    LAST_LINE=$(printf "%s\n" "$OUT" | tail -n 1)
    if [ "$LINE_COUNT" = "24" ] && [ "$FIRST_LINE" = "1260 = 21 * 60" ] &&
       [ "$LAST_LINE" = "125460 = 204 * 615 = 246 * 510" ] && [ "$DURATION" -le 5 ]; then
        pass_test "vampire_numbers workload matched 24 results in ${DURATION}s"
    else
        fail_test "vampire_numbers workload (count=$LINE_COUNT first='$FIRST_LINE' last='$LAST_LINE' duration=${DURATION}s)"
    fi
fi

# Index each character of a long ASCII string, and compare with the same loop on a
# one-character string. A scan with a libc call for each byte makes the long loop
# about 25 times slower at 10,000 characters. A scan with no libc calls keeps it
# near 2 times. Measure CPU time, because wall time varies on a loaded machine.
utf8_locale=$(locale -a | awk 'tolower($0) ~ /^(en_us|c)\.utf-?8$/ { print; exit }')
fastest_loop_cpu() {
    LC_ALL="${utf8_locale:-C.UTF-8}" python3 -c '
import resource, subprocess, sys

def children_cpu():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime

best = None
for _ in range(3):
    start = children_cpu()
    calls = 0
    while True:
        subprocess.run([sys.argv[1], "--no-config", "-c", sys.argv[2]], stdout=subprocess.DEVNULL, check=True)
        calls += 1
        duration = children_cpu() - start
        if duration >= 0.1:
            break
    elapsed = duration / calls
    best = elapsed if best is None else min(best, elapsed)
print(best)' "$CJSH_PATH" "s=\$(printf '%10000s' ''); t=x; i=0
while [ \$i -lt 10000 ]; do c=\${$1:\$i:1}; n=\${#$1}; i=\$((i + 1)); done"
}
short_loop=$(fastest_loop_cpu t)
long_loop=$(fastest_loop_cpu s)
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[2]) < 8 * float(sys.argv[1]) else 1)' \
    "$short_loop" "$long_loop"; then
    pass_test "character indexing of a 10,000-character ASCII string skips the per-byte scan"
else
    fail_test "character indexing of a 10,000-character string used ${long_loop}s of CPU, and of a one-character string ${short_loop}s (limit 8 times)"
fi

# Print the fastest of three runs of the script FILE, in seconds.
fastest_script_run() {
    python3 -c '
import subprocess, sys, time
best = None
for _ in range(3):
    start = time.perf_counter()
    subprocess.run([sys.argv[1], "--no-config", sys.argv[2]], stdout=subprocess.DEVNULL)
    elapsed = time.perf_counter() - start
    best = elapsed if best is None else min(best, elapsed)
print(best)' "$CJSH_PATH" "$1"
}

# A slice copies only the elements that it selects. Before, each slice copied the
# whole array, so slices of 50,000 elements took about 80 times as long as slices
# of 50 elements. Both scripts build the same arrays.
SLICE_DIR=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-slice.XXXXXX")
for target in big small; do
    if [ "$target" = big ]; then
        array=a
        params='"$@"'
    else
        array=b
        params='"${b[@]}"'
    fi
    cat > "$SLICE_DIR/$target.sh" <<EOF
a=(\$(seq 1 50000)); b=(\$(seq 1 50)); set -- "\${a[@]}"
f() {
    i=0
    while [ \$i -lt 200 ]; do
        x=\${$array[@]:i:1}; y=\${@:i+1:1}; z=\${$array[@]: -i-1:1}
        i=\$((i + 1))
    done
    echo "\$x|\$y|\$z"
}
f $params
EOF
done
SLICE_SMALL=$(fastest_script_run "$SLICE_DIR/small.sh")
SLICE_LARGE=$(fastest_script_run "$SLICE_DIR/big.sh")
SLICE_OUT=$("$CJSH_PATH" --no-config "$SLICE_DIR/big.sh" 2>&1)
rm -rf "$SLICE_DIR"
if [ "$SLICE_OUT" = "200|200|49801" ] &&
    python3 -c 'import sys; sys.exit(0 if float(sys.argv[2]) < 4 * float(sys.argv[1]) else 1)' \
        "$SLICE_SMALL" "$SLICE_LARGE"; then
    pass_test "array and positional slices do not copy the whole array"
else
    fail_test "slices of 50,000 elements took ${SLICE_LARGE}s, of 50 ${SLICE_SMALL}s (limit 4 times), output '$SLICE_OUT'"
fi

echo ""
echo "Expansion Performance Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED" 
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
