#!/usr/bin/env sh

# test_tree_execution.sh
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

# Exercise parsed commands through each shell input mode.
if [ -n "$CJSH" ]; then CJSH_PATH="$CJSH"; else CJSH_PATH="$(cd "$(dirname "$0")/../../build/release" && pwd)/cjsh"; fi
work=$(mktemp -d "${TMPDIR:-/tmp}/cjsh-tree-execution.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
export HOME="$work" CJSH_HISTORY_FILE="$work/history"

# Run every cjsh in its own process group under a watchdog. A command that hangs
# (once for 53 minutes on a macOS runner) then fails its own check, naming the
# script, instead of stalling the suite until the CI job is cancelled. Killing
# the group also ends children that would hold a command substitution open.
CJSH_BIN=$CJSH_PATH
cat > "$work/cjsh-watchdog" <<'EOF'
#!/usr/bin/env perl
my $limit = $ENV{CJSH_TEST_COMMAND_TIMEOUT} || 120;
my $pid = fork();
die "fork: $!" unless defined $pid;
if ($pid == 0) { setpgrp(0, 0); exec { $ARGV[0] } @ARGV; exit 127; }
$SIG{ALRM} = sub {
    kill 'KILL', -$pid;
    print STDERR "watchdog: cjsh ran longer than ${limit}s: @ARGV[1..$#ARGV]\n";
    waitpid($pid, 0);
    exit 124;
};
alarm $limit;
waitpid($pid, 0);
exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
EOF
printf '#!/bin/sh\nexec perl "%s" "%s" "$@"\n' "$work/cjsh-watchdog" "$CJSH_BIN" > "$work/cjsh"
chmod +x "$work/cjsh"
CJSH_PATH="$work/cjsh"

PASSED=0
FAILED=0

# check NAME EXPECTED SCRIPT MODES: run SCRIPT in both dialects from each mode
# (file, stdin, command). Standard error goes to the output.
check() {
    name=$1 expected=$2 script=$3 modes=$4
    printf '%s\n' "$script" > "$work/script.sh"
    for dialect in "" --posix; do
        for mode in $modes; do
            case $mode in
                file) actual=$("$CJSH_PATH" --no-config $dialect "$work/script.sh" 2>&1) ;;
                stdin) actual=$("$CJSH_PATH" --no-config $dialect < "$work/script.sh" 2>&1) ;;
                command) actual=$("$CJSH_PATH" --no-config $dialect -c "$script" 2>&1) ;;
            esac
            if [ "$actual" = "$expected" ]; then
                PASSED=$((PASSED + 1))
            else
                printf 'FAIL: %s (%s %s)\nexpected: <%s>\nactual: <%s>\n' "$name" \
                    "${dialect:-native}" "$mode" "$expected" "$actual"
                FAILED=$((FAILED + 1))
            fi
        done
    done
}

# Assignments come only from words that the parser reads as assignments, never
# from the text that an expansion produces.
check "an expanded word is not an assignment" "127|unset" \
    'cmd="PWNED=yes"; "$cmd" 2>/dev/null; echo "$?|${PWNED-unset}"' "file stdin command"
check "an expanded array assignment is not an assignment" "127|unset" \
    'cmd="a=(1 2)"; $cmd 2>/dev/null; echo "$?|${a-unset}"' "file stdin command"
check "command does not expand an assignment operand again" "127|unset" \
    "SECRET=s; command FOO='\$SECRET' 2>/dev/null; echo \"\$?|\${FOO-unset}\"" "file stdin command"
printf '#!/bin/sh\necho ran\n' > "$work/run=me"
chmod +x "$work/run=me"
check "a command path that contains = runs" "ran" \
    "cd '$work' && ./run=me" "file stdin command"

mkdir -p "$work/tilde-home" && : > "$work/tilde-home/file"
check "a tilde from parameter data is not expanded" "~/* $work/tilde-home/file" \
    "HOME='$work/tilde-home'; p='~/*'; echo \$p ~/*" "file stdin command"

# Script dispatch: no current-directory lookup without '/', the shebang names the
# interpreter, and a leading '+' never reaches /bin/sh as an option.
mkdir -p "$work/dispatch/+dir"
printf 'echo planted\n' > "$work/dispatch/planted.cjsh"
printf '#!/bin/echo cjsh\necho wrong\n' > "$work/dispatch/echo-shebang"
printf 'echo plus\n' > "$work/dispatch/+dir/script"
chmod +x "$work/dispatch/echo-shebang" "$work/dispatch/+dir/script"
check "a bare .cjsh name does not run a file from the current directory" "127" \
    "cd '$work/dispatch' && planted.cjsh 2>/dev/null; echo \$?" "file stdin command"
check "a shebang that only mentions cjsh keeps its interpreter" "cjsh echo-shebang" \
    "cd '$work/dispatch' && set -- \$(./echo-shebang) && echo \"\$1 \${2##*/}\"" \
    "file stdin command"
check "a script path that starts with + runs" "plus" \
    "cd '$work/dispatch' && +dir/script" "file stdin command"

mkdir -p "$work/escape-glob" && : > "$work/escape-glob/a*b" && : > "$work/escape-glob/axb"
check "a backslash from an expansion escapes a glob character" "a\\*b|axb" \
    "cd '$work/escape-glob' && p='a\\*b'; q='a\\x*'; set -- \$p; r=\$1; set -- \$q; echo \"\$r|\$1\"" \
    "file stdin command"

check "set -u reports a positional index too large to parse" "127|unset" \
    "( set -u; : \"\${999999999999999999999999}\" ) 2>/dev/null; s=\$?; [ \$s -ne 0 ] && [ \$s -lt 128 ] && echo 127\"|unset\"" \
    "file stdin command"

# Descriptor wiring: a redirection may reuse a pipe's number, and a closed standard
# stream may give a new descriptor its number.
actual=$("$CJSH_PATH" --no-config -c 'for fd in 3 4 5 6 7 8; do f="$0.$fd"; eval "/bin/sh -c \"echo hi >&$fd\" $fd>\"\$f\" | cat | cat | cat"; printf "%s" "$(cat "$f")"; done' "$work/pipe-fd" 2>&1)
if [ "$actual" = "hihihihihihi" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: pipeline stage redirections produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$("$CJSH_PATH" --no-config -c '{ cat <(echo hi) > "$0"; } >&-; cat "$0"; exec <&-; coproc C { read l; echo "got $l"; }; echo hi >&${C[1]}; read -r r <&${C[0]}; echo "$r"' "$work/closed-stdout" 2>&1)
if [ "$actual" = "hi
got hi" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: closed standard streams produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# Recursion that would overflow the stack ends the command with an error instead,
# like zsh's FUNCNEST. Adjacent ** components do not multiply the directory walk.
for script in 'f() { f; echo in; }; f; echo after' 'e='"'"'eval "$e"'"'"'; eval "$e"; echo after' ". '$work/self-source.sh'; echo after"; do
    printf '. "%s"\n' "$work/self-source.sh" > "$work/self-source.sh"
    # Exercise the guard when ASan moves local variables to its fake stack.
    actual=$(ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}detect_stack_use_after_return=1" \
        perl -e 'alarm 120; exec @ARGV' "$CJSH_PATH" --no-config -c "$script" 2>&1)
    status=$?
    if [ "$status" -gt 0 ] && [ "$status" -lt 128 ] &&
        [ "$(printf '%s\n' "$actual" | wc -l)" -eq 1 ] &&
        printf '%s\n' "$actual" | grep -q 'maximum nesting depth exceeded$'; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: nesting guard for %s: <%s> %s\n' "$script" "$actual" "$status"
        FAILED=$((FAILED + 1))
    fi
done
mkdir -p "$work/globstar/a/b/c/d/e" && : > "$work/globstar/a/b/c/d/e/zz"
actual=$(cd "$work/globstar" && perl -e 'alarm 60; exec @ARGV' "$CJSH_PATH" --no-config -c 'shopt -s globstar; echo **/**/**/**/**/**/**/**/**/**/**/**/**/**/**/**/zz' 2>&1)
if [ "$actual" = "a/b/c/d/e/zz" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: repeated globstar produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# Pathname expansion supports POSIX bracket classes, a leading ] member, and ^ or !
# negation, in both dialects, as bash and dash do.
mkdir -p "$work/brackets" && (cd "$work/brackets" && : > a && : > b && : > 1 && : > 2 && : > ']' && : > '-')
for dialect in "" --posix; do
    actual=$(cd "$work/brackets" && LC_ALL=C "$CJSH_PATH" --no-config $dialect -c 'echo [[:digit:]] "|" []-] "|" [!a] "|" [[:alpha:]]' 2>&1)
    if [ "$actual" = "1 2 | - ] | - 1 2 ] b | a b" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: bracket expressions (%s) produced <%s>\n' "${dialect:-native}" "$actual"
        FAILED=$((FAILED + 1))
    fi
done
actual=$(cd "$work/brackets" && LC_ALL=C "$CJSH_PATH" --no-config -c 'echo [^a]' 2>&1)
if [ "$actual" = "- 1 2 ] b" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: caret negation produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

check "line numbers in nested loop conditions and bodies" "3 4 7
3 7" 'for outer in a b; do

  while printf "%s " "$LINENO" && test "$outer" = a; do
    printf "%s " "$LINENO"
    break
  done
  echo "$LINENO"
done' "file command stdin"

# LINENO follows the running command, OPTIND starts at 1, and times prints the
# shell's and its children's times on two lines (POSIX).
printf 'echo "$LINENO"\n\necho "$LINENO ${OPTIND-unset}"\nf() {\n  echo "$LINENO"\n}\nf\ntimes | wc -l | tr -d " "\n' > "$work/lineno.sh"
for dialect in "" --posix; do
    actual=$(OPTIND=9 "$CJSH_PATH" --no-config $dialect "$work/lineno.sh" 2>&1)
    if [ "$actual" = "1
3 1
5
2" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: LINENO, OPTIND, and times (%s) produced <%s>\n' "${dialect:-native}" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

# A nameref cycle longer than the resolver follows, and a subscript that names its
# own nameref, must end with a warning instead of a stack overflow (native only).
actual=$("$CJSH_PATH" --no-config -c 'i=0; while [ $i -lt 70 ]; do declare -n n$i=n$(( (i + 1) % 70 )); i=$((i + 1)); done; unset n0; n1=x; declare -A A; declare -n r='"'"'A[$r]'"'"'; printf "ok[%s]" "$r"' 2>/dev/null)
if [ "$actual" = "ok[]" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: nameref cycles produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

check "dollar-single-quote decodes \\u and \\U escapes" "AB|é|\\uZ|Az" \
    "printf '%s|%s|%s|%s' \$'\\u0041\\U00000042' \$'\\u00e9' \$'\\uZ' \$'\\u41z'" \
    "file stdin command"

check "quoted command word tilde prefixes" "[~][~][~]" \
    "printf '[%s][%s][%s]' \\~ '~' \"~\"" "file stdin command"
check "quoted username in command word tilde prefixes" \
    '[~sample][~$LOGNAME]' \
    "LOGNAME=sample; printf '[%s][%s]' ~\"\$LOGNAME\" ~'\$LOGNAME'" \
    "file stdin command"
check "tilde prefix continues before an unquoted slash" "$HOME/abc" \
    'printf "%s\n" ~\
/abc' "file stdin command"
cat > "$work/tilde-username-continuation.sh" <<'EOF'
unset missing
printf '<%s><%s>\n' ~r\
oot/abc ${missing:-~r\
oot}
EOF
root_home=$(/bin/sh -c 'printf %s ~root')
for dialect in "" --posix; do
    if [ -n "$dialect" ]; then
        expected="<$root_home/abc><$root_home>"
        label=POSIX
    else
        expected="<~root/abc><~root>"
        label=native
    fi
    for mode in file stdin command; do
        case $mode in
            file) actual=$("$CJSH_PATH" --no-config $dialect "$work/tilde-username-continuation.sh" 2>&1) ;;
            stdin) actual=$("$CJSH_PATH" --no-config $dialect < "$work/tilde-username-continuation.sh" 2>&1) ;;
            command) actual=$("$CJSH_PATH" --no-config $dialect -c "$(cat "$work/tilde-username-continuation.sh")" 2>&1) ;;
        esac
        if [ "$actual" = "$expected" ]; then
            PASSED=$((PASSED + 1))
        else
            printf 'FAIL: tilde username continuation (%s %s)\nexpected: <%s>\nactual: <%s>\n' \
                "$label" "$mode" "$expected" "$actual"
            FAILED=$((FAILED + 1))
        fi
    done
done
native_tilde_slash=$("$CJSH_PATH" --no-config -c 'printf "%s\n" ~\/abc')
posix_tilde_slash=$("$CJSH_PATH" --no-config --posix -c 'printf "%s\n" ~\/abc')
bash_tilde_slash=$("$CJSH_PATH" --no-config --dialect bash -c 'printf "%s\n" ~\/abc')
if [ "$native_tilde_slash" = "$HOME/abc" ] && [ "$posix_tilde_slash" = "~/abc" ] &&
    [ "$bash_tilde_slash" = "~/abc" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: escaped slash tilde prefixes (native=<%s>, POSIX=<%s>, bash=<%s>)\n' \
        "$native_tilde_slash" "$posix_tilde_slash" "$bash_tilde_slash"
    FAILED=$((FAILED + 1))
fi
cat > "$work/parameter-continuation.sh" <<'EOF'
f=foo
unset g
printf '%s\n' ${\
f} prefix ${f:\
+$(printf 'x')}
echo "quoted${g:-\
$(printf 'y')}"
v='a*bcd'
printf '<%s>\n' "${v#a\
\*b}" "${v%\
cd}"
EOF
expected='foo
prefix
x
quotedy
<cd>
<a*b>'
for dialect in "" --posix; do
    actual=$("$CJSH_PATH" --no-config $dialect "$work/parameter-continuation.sh" 2>&1)
    if [ "$actual" = "$expected" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: parameter continuations in %s mode: <%s>\n' \
            "${dialect:-native}" "$actual"
        FAILED=$((FAILED + 1))
    fi
done
# Short-lived children can report zero CPU time on WSL. Measure batches with a monotonic clock.
# With "file" as the second argument, cjsh reads FILE as a script instead.
fastest_stdin_run() {
    python3 -c '
import subprocess, sys, time

best = None
for _ in range(3):
    start = time.perf_counter()
    calls = 0
    while True:
        with open(sys.argv[2], "rb") as source:
            if sys.argv[3] == "file":
                subprocess.run([sys.argv[1], "--no-config", sys.argv[2]], stdout=subprocess.DEVNULL, check=True)
            else:
                subprocess.run([sys.argv[1], "--no-config"], stdin=source, stdout=subprocess.DEVNULL, check=True)
        calls += 1
        duration = time.perf_counter() - start
        if duration >= 0.05:
            break
    elapsed = duration / calls
    best = elapsed if best is None else min(best, elapsed)
print(best)' "$CJSH_PATH" "$1" "${2:-stdin}"
}

# Write a script to FILE that defines a function of LINES lines and calls it.
write_function_script() {
    {
        echo 'big() {'
        i=0
        while [ "$i" -lt "$2" ]; do
            echo "  x=$i"
            i=$((i + 1))
        done
        echo '}'
        echo 'big; echo "$x"'
    } > "$1"
}

# Standard input: the tree decides when the text holds a complete command.
check "a command reads the line after a here-document" "body
[next]" 'cat <<E; read y; echo "[$y]"
body
E
next' stdin
check "a line continuation joins the next line" "a b" 'echo a \
b' stdin
check "a continued body line before the delimiter" "Ax
after" 'cat <<A
A\
x
A
echo after' "stdin file"
# At the true end of the input, the joined line is the delimiter, as in bash 5.3.
# A -c string has no newline after the backslash, so there it is not a continuation.
check "a continued delimiter line at the end of the input" "after" 'cat <<A; echo after
A\' "stdin file"
check "a backslash at the end of a -c string" 'A\after' 'cat <<A; echo after
A\' command
check "a POSIX extension does not end a command" "a
b" 'case a in
a) echo a;&
b) echo b;;
esac' stdin

# The completeness check reads each line of an open function a constant number
# of times. A new parse of the whole text after each line takes about 16 times
# as long for 4 times the lines.
for lines in 250 1000; do
    write_function_script "$work/big$lines.sh" "$lines"
done
small=$(fastest_stdin_run "$work/big250.sh")
large=$(fastest_stdin_run "$work/big1000.sh")
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[2]) < 8 * float(sys.argv[1]) else 1)' \
    "$small" "$large"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a piped function of 1,000 lines took %s s, and 250 lines %s s (limit 8 times)\n' \
        "$large" "$small"
    FAILED=$((FAILED + 1))
fi

# -c runs one complete command at a time, as bash and dash do. The commands
# before a syntax error run, and the error names its line in the source.
for dialect in "" --posix; do
    actual=$("$CJSH_PATH" --no-config $dialect -c 'echo a

if' 2>&1)
    status=$?
    first=$(printf '%s\n' "$actual" | head -n 1)
    if [ "$status" -eq 2 ] && [ "$first" = a ] && printf '%s' "$actual" | grep -q 'syntax error: line 3:'; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: commands before a syntax error run (%s, status %s)\n%s\n' \
            "${dialect:-native}" "$status" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

# A backslash at the end of a comment leaves the next line executable.
check "a backslash at the end of a comment" "d" '# c \
echo d' "command file stdin"

actual=$("$CJSH_PATH" --no-config -c 'true &; wait; echo done' 2>&1)
if [ "$actual" = "done" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a background command accepts a trailing semicolon produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$("$CJSH_PATH" --no-config -c 'n=2; arr[n]="a b"; arr[n]+="$(printf c)"; v=z; v+=" a"; printf "<%s><%s>" "${arr[2]}" "$v"')
if [ "$actual" = "<a bc><z a>" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: native assignment targets produced <%s>\\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config -c 'x=1; x+=2; printf "%s" "$x"')
if [ "$actual" = "12" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: standalone append produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$("$CJSH_PATH" --no-config -c 'declare -A m; m["key with spaces"]=ok; m["key with spaces"]+=!; printf "%s" "${m[key with spaces]}"')
if [ "$actual" = "ok!" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: quoted associative target produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config -c 'a=(")" "" "two words"); a+=("("); printf "<%s>" "${a[0]}" "${a[1]}" "${a[2]}" "${a[3]}"')
if [ "$actual" = "<)><><two words><(>" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: native array elements produced <%s>\\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config -c 'i=2; arr[$i]=x; arr[$((i+1))]=y; declare -A m; k="a b"; m["$k"]=ok; echo "${arr[2]}|${arr[3]}|${m[a b]}|${!arr[@]}"')
if [ "$actual" = "x|y|ok|2 3" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: dynamic assignment targets produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config -c 'set -x; x=1; x+=2; printf "v=%s\n" "$x"' 2>&1)
if [ "$actual" = "$(printf "+ x=1\n+ x+=2\n+ printf 'v=%%s\\\\n' 12\nv=12")" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: traced assignments produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config --posix -c 'set -a; x=ok; sh -c "printf %s \\$x"' 2>&1)
if [ "$actual" = ok ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: allexport assignment produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# An assignment is a valid pipeline stage (POSIX, bash 5.3, dash, zsh).
actual=$("$CJSH_PATH" --no-config -c 'printf hi | x=1; echo "$? [$x]"; x=$(exit 3) | cat; echo "${PIPESTATUS[*]}"' 2>&1)
if [ "$actual" = "0 []
3 0" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: assignment-only pipeline stage: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config -c "printf hi | >'$work/empty-stage'" 2>&1)
status=$?
if [ "$status" -eq 1 ] && [ "$actual" = "cjsh: line 1: invalid argument: command 2 in pipeline is empty" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: redirection-only pipeline stage returned %s: <%s>\n' "$status" "$actual"
    FAILED=$((FAILED + 1))
fi

check "scalar special parameters preserve separators and process IDs" "a b::c
yes" 'set -- "a b" "" c; IFS=:; v="$*"; printf "%s\\n" "$v"; p=$$; : & j=$!; [ "$p" = "$$" ] && [ "$j" = "$!" ] && echo yes; wait "$j"' "command file stdin"
check "a compound pipeline keeps marker bytes and exit status" "3
1" 'set -o pipefail; { printf "\\036x\\037"; false; } | wc -c | tr -d " "; echo $?' 'command file stdin'
check "declarations preserve scalar operands of a computed name" "<a b><*>" 'v="a b"; cmd=export; "$cmd" first=$v second="*"; printf "<%s><%s>" "$first" "$second"' "command file stdin"
check "command and exec preserve expanded argument boundaries" "<a b><>" 'x="a b"; command printf "<%s>" "$x"; exec printf "<%s>" ""' "command file stdin"
check "computed command names expand into fields once" "<a b>
<>
ok" 'cmd="printf <%s>\\n"; $cmd "a b" ""; empty=; $empty printf ok' 'command file stdin'
# Simple commands, and-or lists, pipelines, and background items run from the
# tree. A $( ) that spans lines stays in one command.
check "the status of a substitution that spans lines" "s=7" 'x=$(
sh -c "exit 7"
); echo "s=$?"' "command file stdin"
check "a nested substitution that spans lines" "x=[a]" 'x=$(echo $(
echo a
)); echo "x=[$x]"' "command file stdin"
check "a parenthesis in a quoted string" "x=[)]" 'x=$(
echo ")"
); echo "x=[$x]"' "command file stdin"
check "and-or lists" "yes
no" 'false && echo no || echo yes
true || echo yes && echo no' command
check "a pipeline, negation, and a background command" "2
neg=0
bg" 'printf "%s\n" one two | wc -l | tr -d " "
! false; echo neg=$?
sleep 0 & wait; echo bg' command
check "\$'...' and a line continuation" "a	b \$'x' c" "echo \$'a\\tb' \"\$'x'\" \\
c" command

check "verbose input prints each substitution once" 'echo $(echo inner)
inner
echo outer
outer' 'set -v
echo $(echo inner)
echo outer' "command file stdin"

# set -v writes each input line when the shell reads the line, as in dash and Bash.
check "verbose input has the comments and the blank lines" '# comment

echo a; echo b
a
b
# last' 'set -v
# comment

echo a; echo b
# last' "file stdin"
check "verbose input has a function one time" 'f() {
  echo in
}
f
in
f
in' 'set -v
f() {
  echo in
}
f
f' "file stdin"
check "verbose input has the lines of a here-document" 'cat <<E; cat <<-F
one
E
	two
	F
one
two
echo after
after' 'set -v
cat <<E; cat <<-F
one
E
	two
	F
echo after' "file stdin"
check "verbose input has a compound command one time" 'for i in 1 2; do
  ( echo $i ) &&
    true
done
1
2' 'set -v
for i in 1 2; do
  ( echo $i ) &&
    true
done' "file stdin"
check "verbose input stops after set +v" 'set +v
quiet' 'set -v
set +v
echo quiet' "file stdin"
check "verbose input does not have the line that sets the option" 'same
echo next
next' 'set -v; echo same
echo next' "file stdin"
printf 'echo in-dot\n# dot comment\n' > "$work/verbose-dot.sh"
check "verbose input has the lines of a dot file" ". $work/verbose-dot.sh
echo in-dot
in-dot
# dot comment
echo back
back" "set -v
. $work/verbose-dot.sh
echo back" "file stdin"
check "verbose input does not have the text of eval or of a trap action" "trap 'echo trapped' EXIT
eval 'echo evaled'
evaled
trapped" "set -v
trap 'echo trapped' EXIT
eval 'echo evaled'" "file stdin"
check "verbose input has the line of an alias" "alias say=echo
say hi; say there
hi
there" 'set -v
alias say=echo
say hi; say there' "file stdin"
printf 'set -v\necho ok\n)\necho not reached\n' > "$work/verbose-error.sh"
for dialect in "" --posix; do
    actual=$("$CJSH_PATH" --no-config $dialect "$work/verbose-error.sh" 2>&1)
    case $actual in
        *'not reached'*)
            printf 'FAIL: verbose input stops at a syntax error (%s): <%s>\n' \
                "${dialect:-native}" "$actual"
            FAILED=$((FAILED + 1))
            ;;
        'echo ok
ok
)
'*) PASSED=$((PASSED + 1)) ;;
        *)
            printf 'FAIL: verbose input has the lines before a syntax error (%s): <%s>\n' \
                "${dialect:-native}" "$actual"
            FAILED=$((FAILED + 1))
            ;;
    esac
done

# unset removes the special meaning of LINENO, as in dash, Bash, ksh, and yash.
check "unset removes the special meaning of LINENO" 'unset
7
7
unbound' 'unset LINENO; echo "${LINENO-unset}"; LINENO=7; echo $LINENO
echo $LINENO
(set -u; unset LINENO; echo "$LINENO") 2>/dev/null || echo unbound' "command file stdin"

# In POSIX mode, an alias that an earlier part of the same command defines does
# not expand, as in dash and the legacy path.
actual=$("$CJSH_PATH" --no-config --posix -c 'alias x=echo; x hi' 2>&1)
case $actual in
    *hi*)
        printf 'FAIL: a POSIX alias from the same command expanded: <%s>\n' "$actual"
        FAILED=$((FAILED + 1))
        ;;
    *) PASSED=$((PASSED + 1)) ;;
esac

actual=$("$CJSH_PATH" --no-config -c 'x=parent; cat <(x=child; printf "%s" "$x" | cat); echo ":$x"')
if [ "$actual" = "child:parent" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: process substitution variable scope produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# A script and a process substitution can each contain a compound command.
printf '%s\n' 'if true; then echo child; fi' > "$work/nested.cjsh"
for script in '"$NESTED_SCRIPT"' 'cat <(if true; then echo child; fi)'; do

    actual=$(NESTED_SCRIPT="$work/nested.cjsh" "$CJSH_PATH" --no-config -c "$script" 2>&1)
    if [ "$actual" = child ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: nested command %s produced <%s>\n' "$script" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

actual=$("$CJSH_PATH" --no-config --posix -c 'alias say="echo "
alias word="expanded "
sa\
y word \
 word')
if [ "$actual" = 'expanded expanded' ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: aliases across continued lines produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

check "an alias before a background list" "hi" 'alias say=echo
say hi
true && sleep 0 &
wait' command

# Here-document bodies come from the tree. An unquoted body joins a line that ends
# with a line continuation to the next line, as in bash and dash.
check "here-documents" "ab x
q\\
r \$y
lit
after
x=[hi]" 'y=x
cat <<E
a\
b $y
E
cat <<-"F"
	q\
	r $y
	F
cat <<'"'E'"' && echo after
lit
E
x=$(
cat <<\END
hi
END
); echo "x=[$x]"' "command file stdin"

# A sourced file runs one complete command at a time, from the tree.
printf '%s\n' 'x=$(' 'sh -c "exit 7"' '); echo "s=$?"' 'cat <<E' 'a\' 'b' 'E' > "$work/sourced.sh"
check "a sourced file" "s=7
ab
after" ". '$work/sourced.sh'; echo after" "command file stdin"

printf 'echo "source-args:$#:$1:$2"\n' > "$work/source-args.sh"
check "source arguments are scoped positional parameters" \
    "source-args:2:first:second
caller:1:parent" \
    "set -- parent; . '$work/source-args.sh' first second; echo \"caller:\$#:\$1\"" \
    "command file stdin"

cp "$work/source-args.sh" "$work/--help"
check "dot accepts -- before a filename and preserves later operands" \
    "source-args:1:parent:
source-args:2:--:two words
caller:1:parent" \
    "PATH='$work':\$PATH; set -- parent; . -- --help; . -- --help -- 'two words'; echo \"caller:\$#:\$1\"" \
    "command file stdin"
check "dot requires a filename after --" "2" \
    "( . -- ) 2>/dev/null; echo \$?" "command"

mkdir -p "$work/source-path"
printf 'echo from-path\n' > "$work/source-path/path-source"
actual=$("$CJSH_PATH" --no-config -c \
    "PATH='$work/source-path':\$PATH; . path-source" 2>&1)
if [ "$actual" != "from-path" ]; then
    printf 'FAIL: native source searches PATH (got <%s>)\n' "$actual"
    FAILED=$((FAILED + 1))
else
    PASSED=$((PASSED + 1))
fi

printf 'echo from-cwd\n' > "$work/current-source"
actual=$("$CJSH_PATH" --no-config -c \
    "cd '$work' && PATH=/usr/bin:/bin; . current-source" 2>&1)
if [ "$actual" != "from-cwd" ]; then
    printf 'FAIL: native source falls back to the current directory (got <%s>)\n' "$actual"
    FAILED=$((FAILED + 1))
else
    PASSED=$((PASSED + 1))
fi

# eval runs its text one complete command at a time, from the tree.
check "eval" "s=7
ab" 'eval '"'"'x=$(
sh -c "exit 7"
); echo "s=$?"
cat <<E
a\
b
E'"'" "command file stdin"

# A substitution body with a newline runs one complete command at a time.
check "two commands in a substitution" "x=[a
b]
y=[)
c]" 'x="$(
echo a
echo b
)"; echo "x=[$x]"
y="$(
echo ")"
if true; then echo c; fi
)"; echo "y=[$y]"' "command file stdin"

# An empty array assignment is a valid operand between other assignments.
printf '%s\n' 'a=(x); a=(); echo "n=${#a[@]}"' > "$work/array.sh"
for mode in command file stdin; do
    case $mode in
        command) actual=$("$CJSH_PATH" --no-config -c "$(cat "$work/array.sh")" 2>&1) ;;
        file) actual=$("$CJSH_PATH" --no-config "$work/array.sh" 2>&1) ;;
        stdin) actual=$("$CJSH_PATH" --no-config < "$work/array.sh" 2>&1) ;;
    esac
    if [ "$actual" = "n=0" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: an empty array assignment (%s): <%s>\n' "$mode" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

# Reject a $(( substitution with unbalanced parentheses before executing the command.
printf '%s\n' 'echo $((cat <<EOF' '+(' 'EOF' '))' > "$work/ambiguous.sh"
"$CJSH_PATH" --no-config --posix "$work/ambiguous.sh" > "$work/out" 2>&1
status=$?
if [ "$status" -eq 2 ] && grep -q 'line 1: unexpected end of file' "$work/out"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an ambiguous $(( ran (status %s): %s\n' "$status" "$(cat "$work/out")"
    FAILED=$((FAILED + 1))
fi

# Line continuations inside an alias name do not hide the alias (yash alias-p.tst).
check "an alias name split by line continuations" "ok" 'alias eeee=echo
ee\
e\
e ok' "file stdin"

# The legacy path finds the end of a function definition with one scan. A scan
# after each added line took about 50 times as long for 8 times the lines.
write_function_script "$work/def1000.sh" 1000
write_function_script "$work/def8000.sh" 8000
small=$(fastest_stdin_run "$work/def1000.sh" file)
large=$(fastest_stdin_run "$work/def8000.sh" file)
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[2]) < 24 * float(sys.argv[1]) else 1)' \
    "$small" "$large"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a function file of 8,000 lines took %s s, and 1,000 lines %s s (limit 24 times)\n' \
        "$large" "$small"
    FAILED=$((FAILED + 1))
fi

# A syntax error inside eval, a sourced file, a trap, or a function stops only
# that text. The caller continues, as on the legacy path and in bash 5.3.
printf 'if\n' > "$work/bad.sh"
printf '%s\n' 'eval "if"; echo after1' 'eval "if" || echo handled; echo after2' \
    'trap "if" USR1; kill -USR1 $$; echo after3' ". '$work/bad.sh'; echo after4 \$?" \
    'f() { eval "if"; echo infunc; }' 'f' 'echo after5' > "$work/nested.sh"
for mode in command file stdin; do
    case $mode in
        command) actual=$("$CJSH_PATH" --no-config -c "$(cat "$work/nested.sh")" 2>/dev/null) ;;
        file) actual=$("$CJSH_PATH" --no-config "$work/nested.sh" 2>/dev/null) ;;
        stdin) actual=$("$CJSH_PATH" --no-config < "$work/nested.sh" 2>/dev/null) ;;
    esac
    expected=$(printf '%s\n' after1 handled after2 after3 'after4 2' infunc after5)
    if [ "$actual" = "$expected" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: nested syntax errors (%s)\nexpected: <%s>\nactual: <%s>\n' "$mode" \
            "$expected" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

# A syntax error in a sourced file or in eval ends a POSIX shell, as in dash and
# bash --posix. The command prefix removes the exit.
printf 'echo >\n' > "$work/redirection-error.sh"
actual=$("$CJSH_PATH" --no-config --posix -c ". '$work/redirection-error.sh'; echo source-status=\$?" 2>/dev/null)
status=$?
if [ -z "$actual" ] && [ "$status" -eq 2 ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a POSIX source redirection error ends the shell (status=%s, output=<%s>)\n' \
        "$status" "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$("$CJSH_PATH" --no-config --posix -c "eval 'echo >'; echo eval-status=\$?" 2>/dev/null)
status=$?
if [ -z "$actual" ] && [ "$status" -eq 2 ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a POSIX eval redirection error ends the shell (status=%s, output=<%s>)\n' \
        "$status" "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$("$CJSH_PATH" --no-config --posix -c "command eval \"eval 'echo >'; echo nested-after=\\\$?\"; echo caller-after=\$?" 2>/dev/null)
if [ "$actual" = "nested-after=2
caller-after=0" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: the command prefix keeps a POSIX shell after a nested eval error: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
printf 'if\n' > "$work/incomplete-if.sh"
actual=$("$CJSH_PATH" --no-config --posix -c 'eval "if"; echo after' 2>/dev/null)
status=$?
if [ -z "$actual" ] && [ "$status" -eq 2 ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an incomplete POSIX eval aborts its caller (status=%s, output=<%s>)\n' \
        "$status" "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$("$CJSH_PATH" --no-config --posix -c ". '$work/incomplete-if.sh'; echo after" \
    2>"$work/incomplete-if.stderr")
status=$?
if [ -z "$actual" ] && [ "$status" -eq 2 ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an incomplete POSIX sourced file aborts its caller (status=%s, output=<%s>)\n' \
        "$status" "$actual"
    FAILED=$((FAILED + 1))
fi
if grep -Fq "syntax error: [SYN004] 'if' statement missing condition and 'then' keyword (line 1, source $work/incomplete-if.sh)" \
    "$work/incomplete-if.stderr" &&
   [ "$(wc -l < "$work/incomplete-if.stderr")" -eq 1 ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an incomplete POSIX sourced if reports its grammar error: <%s>\n' \
        "$(cat "$work/incomplete-if.stderr")"
    FAILED=$((FAILED + 1))
fi

# $'...' inside an unquoted backquote is decoded, as the legacy path did.
check "\$'...' in a backquote" "q
[a	b]" "x=\`echo \$'q'\`; echo \"\$x\"
x=\`printf '[%s]' \$'a\\tb'\`; echo \"\$x\"" "command file stdin"
# A << that is not a here-document does not stop the decoding (bash 5.3).
check "\$'...' in a backquote with <<" "a b 4 x y <<" "echo \`echo \$'a\\tb' \$((1<<2)) \$'x\\ty' \"<<\"\`" "command file stdin"
# A here-document body in a backquote keeps its $'...', as in bash 5.3, also in a
# substitution inside the backquote.
check "\$'...' in a here-document in a substitution in a backquote" "[a\$'b'c]" "x=\`echo \$(cat <<E
a\$'b'c
E
)\`; echo \"[\$x]\"" "command file stdin"
# A here-document body in a backquote keeps its $'...', as in bash 5.3.
check "\$'...' in a here-document in a backquote" "[a\$'b'c]" "x=\`cat <<E
a\$'b'c
E
\`
echo \"[\$x]\"" "command file stdin"

# POSIX mode: ;& is in POSIX.1-2024, so the tree rules accept it.
printf '%s\n' 'case a in' 'a) echo a;&' 'b) echo b;;' 'esac' 'x=$(' 'echo two' '); echo "$x"' \
    > "$work/fallthrough.sh"

actual=$("$CJSH_PATH" --no-config --posix "$work/fallthrough.sh" 2>&1)

if [ "$actual" = "$(printf 'a\nb\ntwo')" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a POSIX case with ;& produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# A parser syntax error counts lines from the start of the script.
printf 'echo a\necho b\nif then\necho c\n' > "$work/lines.sh"
actual=$("$CJSH_PATH" --no-config "$work/lines.sh" 2>&1)
case $actual in
    *"syntax error: line 3:"*) PASSED=$((PASSED + 1)) ;;
    *)
        printf 'FAIL: syntax error line: <%s>\n' "$actual"
        FAILED=$((FAILED + 1))
        ;;
esac

# <<- keeps the tabs of a line that a line continuation joins (bash 5.3, dash).
printf 'cat <<-X\n\ttab \\\n\tX\n\tX\n' > "$work/striptabs.sh"
actual=$("$CJSH_PATH" --no-config "$work/striptabs.sh" 2>&1)
if [ "$actual" = "$(printf 'tab \tX')" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: <<- with a joined line: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# check_tree NAME EXPECTED SCRIPT [DIALECTS]: run SCRIPT with -c in each dialect,
# The default dialects are native and POSIX.
check_tree() {
    for dialect in ${4:-native posix}; do
        [ "$dialect" = posix ] && dialect=--posix || dialect=

        actual=$("$CJSH_PATH" --no-config $dialect -c "$3" 2>&1 < /dev/null)

        if [ "$actual" = "$2" ]; then
            PASSED=$((PASSED + 1))
        else
            printf 'FAIL: %s (%s)\nexpected: <%s>\nactual: <%s>\n' "$1" \
                "${dialect:-native}" "$2" "$actual"
            FAILED=$((FAILED + 1))
        fi
    done
}

mkdir "$work/timer" || exit 1
cat > "$work/timer/time" <<'TIMER'
#!/bin/sh
format=default
if [ "$1" = -p ]; then
    format=posix
    shift
fi
printf '%s\n' "$format" >> "$HOME/timer.log"
[ "$#" -gt 0 ] || exit 0
if [ "$1" = '!' ]; then
    printf 'literal !\n' >&2
    exit 127
fi
exec "$@"
TIMER
chmod +x "$work/timer/time" || exit 1

check_timed_tree() {
    name=$1 expected=$2 script=$3 format=$4 modes=$5
    for dialect in $modes; do
        [ "$dialect" = posix ] && dialect=--posix || dialect=
        : > "$work/timer.log"
        actual=$(PATH="$work/timer:$PATH" "$CJSH_PATH" --no-config $dialect -c "$script" 2>&1 < /dev/null)
        timing=$(cat "$work/timer.log")
        if [ "$actual" = "$expected" ] && [ "${timing:-none}" = "$format" ]; then
            PASSED=$((PASSED + 1))
        else
            printf 'FAIL: %s (%s, timer=%s)\nexpected: <%s>\nactual: <%s>\n' \
                "$name" "${dialect:-native}" "${timing:-none}" "$expected" "$actual"
            FAILED=$((FAILED + 1))
        fi
    done
}

check_missing_let() {
    actual=$("$CJSH_PATH" --no-config -c 'let "x = 1 + 2"; printf "%s\n" "$x"' 2>&1 < /dev/null)
    status=$?
    if [ "$status" -eq 0 ] && [ "$actual" = "3" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: native let builtin (status=%s): <%s>\n' "$status" "$actual"
        FAILED=$((FAILED + 1))
    fi

    actual=$("$CJSH_PATH" --no-config --posix -c 'let "x = 1 + 2"' 2>&1 < /dev/null)
    status=$?
    if [ "$status" -ne 0 ] && printf '%s\n' "$actual" | grep -qF 'POSIX'; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: posix rejects let builtin (status=%s): <%s>\n' "$status" "$actual"
        FAILED=$((FAILED + 1))
    fi
}

# C3b: groups and subshells run from the tree.
check_tree "a group runs in the current shell" "a
2" '{ echo a; x=2; }; echo $x'
check_tree "a subshell keeps its variables" "1
[]" '( x=1; echo $x ); echo "[$x]"'
check_tree "a group with a redirection" "b
a" '{ echo a; } > "$HOME/group.out"; echo b; cat "$HOME/group.out"'
check_tree "a group in a pipeline" "X
Y" '{ echo x; echo y; } | tr a-z A-Z'
check_tree "a subshell reads the pipe" "got q" 'echo q | ( read v; echo got $v )'
check_tree "a group with a here-document" "here" '{ cat; } <<E
here
E'
check_tree "a group in the background" "bg
done" '{ echo bg; } & wait; echo done'
check_tree "a negated group" "0" '! { false; }; echo $?'
check_tree "errexit ignores the status of a group" "x1" 'set -e; { false && true; }; echo x1'
check_tree "errexit applies to the status of a subshell" "" 'set -e; (false && true); echo x2'
check_tree "errexit stops in a group" "" 'set -e; { false; echo no; }; echo no2'
check_tree "errexit stops in a redirected group" "" 'set -e; { false; echo no; } 2>&1; echo no2'

# C3b: if runs from the tree.
check_tree "if, elif, and else" "b" 'if false; then echo a; elif true; then echo b; else echo c; fi'
check_tree "if without a taken branch gives 0" "0" 'if false; then :; fi; echo $?'
check_tree "if gives the status of its branch" "3" 'if false; then :; else (exit 3); fi; echo $?'
check_tree "errexit ignores an if condition" "x" 'set -e; if false; then :; fi; echo x'
check_tree "errexit stops in an if body" "" 'set -e; if true; then false; echo no; fi; echo no2'
check_tree "an if condition with two commands" "c
n" 'if echo c; false; then echo y; else echo n; fi'
check_tree "an if in a pipeline" "UP" 'if true; then echo up; fi | tr a-z A-Z'

# C3b: while and until run from the tree.
check_tree "a while loop" "0
1
2" 'i=0; while [ $i -lt 3 ]; do echo $i; i=$((i+1)); done'
check_tree "an until loop gives 0" "0
1
0" 'i=0; until [ $i -ge 2 ]; do echo $i; i=$((i+1)); done; echo $?'
check_tree "a loop that never runs gives 0" "0" 'false; while false; do :; done; echo $?'
check_tree "continue in a while loop" "3" 'i=0; while true; do i=$((i+1)); [ $i -lt 3 ] && continue; echo $i; break; done'
check_tree "break 2 leaves both loops" "out" 'while true; do while true; do break 2; done; echo no; done; echo out'
check_tree "continue 2 continues the outer loop" "2" 'i=0; while [ $i -lt 2 ]; do i=$((i+1)); while true; do continue 2; done; done; echo $i'
check_tree "errexit stops in a loop body" "" 'set -e; while true; do false; echo no; done; echo no2'
check_tree "a while loop reads a pipe" "<a>
<b>" 'printf "a\nb\n" | while read l; do echo "<$l>"; done'
check_tree "a while loop reads a here-document" "[x]
[y]" 'while read l; do echo "[$l]"; done <<E
x
y
E'
check_tree "break gives the loop status 0" "0" 'while true; do (exit 7); break; done; echo $?'

# C3b: for and select run from the tree. The arithmetic for loop is native only.
check_tree "a for loop expands its words" "<a b>
<c*nomatch>
<x>
<y>
<z>" 'for i in "a b" c*nomatch $(echo x y) `echo z`; do echo "<$i>"; done'
check_tree "a for loop without in reads the parameters" "p
q" 'set -- p q; for i; do echo $i; done'
check_tree "a for loop with no words gives 0" "0" 'false; for i in; do echo no; done; echo $?'
check_tree "break 2 in nested for loops" "1a
1" 'for i in 1 2; do for j in a b; do [ $j = b ] && break 2; echo $i$j; done; done; echo $i'
check_tree "a for loop in a pipeline" "A
B" 'for i in a b; do echo $i; done | tr a-z A-Z'
check_tree "errexit stops in a for loop" "" 'set -e; for i in 1 2; do false; echo no; done; echo no2'

actual=$("$CJSH_PATH" --no-config -c 'n=2; for ((i=0; i<$n; i++)); do echo $i; done; for ((;;)); do break; done; echo $?' 2>&1)
if [ "$actual" = "$(printf '0\n1\n0')" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an arithmetic for loop: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$(printf '2\n\n9\n' | "$CJSH_PATH" --no-config -c 'PS3="pick: "; select v in red green; do echo "v=$v r=$REPLY"; done; echo end=$?' 2>&1)
expected='1) red
2) green
pick: v=green r=2
pick: 1) red
2) green
pick: v= r=9
pick: 
end=1'
if [ "$actual" = "$expected" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a select loop: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$(printf " 2 \n" | "$CJSH_PATH" --no-config -c 'select v in red green; do echo "v=$v r=$REPLY"; break; done' 2>&1)
if [ "$actual" = "1) red
2) green
#? v=green r= 2 " ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: select accepts surrounding whitespace: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
actual=$(printf '00000000000000000002\n' | "$CJSH_PATH" --no-config -c 'select v in red green; do echo "v=$v r=$REPLY"; break; done' 2>&1)
if [ "$actual" = '1) red
2) green
#? v=green r=00000000000000000002' ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: select accepts long zero-padded numbers: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# C3b: case runs from the tree.
check_tree "case patterns from substitutions" "y
g
lit
ok" 'case b in $(echo b)) echo y;; esac; case ab in $(echo "a*")) echo g;; esac; case "a*" in "$(echo "a*")") echo lit;; esac; case ab in "$(echo "a*")") echo no;; *) echo ok;; esac'
check_tree "a quoted case pattern is literal" "glob
quoted" 'x="a*"; case abc in $x) echo glob;; esac; case abc in "$x") echo no;; *) echo quoted;; esac'
check_tree "case joins quoted and unquoted word parts" "space
star" 'case a" b" in "a "b) echo space;; esac
case x"*"y in x"*"*) echo star;; esac'
check_tree "case preserves quotes in a default pattern" "literal
escaped
glob" 'unset x; case abc in ${x:-"a*"}) echo wrong;; *) echo literal;; esac
case abc in ${x:-a\*}) echo wrong;; *) echo escaped;; esac
case abc in ${x:-a*}) echo glob;; esac'
check_tree "case without a match gives 0" "0" 'false; case z in a) echo 1;; esac; echo $?'
check_tree "case gives the status of its body" "4" 'case a in a) (exit 4);; esac; echo $?'
check_tree "errexit stops in a case body" "" 'set -e; case a in a) false; echo no;; esac; echo no2'
check_tree "continue in a case in a loop" "b" 'for w in a b; do case $w in a) continue;; esac; echo $w; done'
check_tree "a case on several lines" "multi" 'case a in
  a)
    echo multi
    ;;
esac'

actual=$("$CJSH_PATH" --no-config -c 'case a in a) echo 1;& b) echo 2;; c) echo 3;; esac; case a in a) false;;& *) echo 4;; esac; echo $?' 2>&1)
if [ "$actual" = "$(printf '1\n2\n4\n0')" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: case with ;& and ;;&: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
# The case subject is expanded one time. Later changes to the variable do not change it.
check_tree "unset in a ;;& body keeps the case subject" "2" \
    'x=abc; case $x in abc) unset x;;& abc) echo 2;; esac' native
check_tree "an assignment in a ;;& body keeps the case subject" "2" \
    'x=abc; case $x in abc) x=zzz;;& abc) echo 2;; esac' native
check_tree "an assignment in a pattern keeps the case subject" "yes" \
    'x=abc; case $x in $((x=99))) ;; abc) echo yes;; esac'

# C3b: function definitions and calls run from the tree.
check_tree "a function gets its arguments" "2:a
0" 'f() { echo "$#:$1"; }; f a b; echo "$#"'
check_tree "a function with a redirection" "out" 'f() { echo in; } > /dev/null; f; echo out'
check_tree "a function with a here-document" "hd
hd" 'f() { cat; } <<E
hd
E
f; f'
check_tree "a here-document in a function body" "arg body" 'f() { cat <<E
$1 body
E
}; f arg'
check_tree "a subshell function body" "1
[]" 'f() ( x=1; echo $x ); f; echo "[$x]"'
check_tree "return leaves a loop in a function" "5" 'f() { for i in 1 2; do [ $i = 2 ] && return 5; done; }; f; echo $?'
check_tree "a recursive function" "55" 'fib() { if [ $1 -le 1 ]; then echo $1; else echo $(( $(fib $(($1-1))) + $(fib $(($1-2))) )); fi; }; fib 10'
check_tree "a function defined in a function" "inner" 'f() { g() { echo inner; }; }; f; g'
check_tree "errexit applies to a function status" "" 'set -e; f() { false && true; }; f; echo x'

check "a here-document expands its original substitutions once" '$(echo wrong)
a
b' 'x="\$(echo wrong)"
cat <<E
$x
$(echo a; printf b)
E' "command file stdin"

check "a quoted here-document preserves its first bytes" '__EXPAND__$HOME' 'cat <<"E"
__EXPAND__$HOME
E' "command file stdin"

check "a quoted here-document keeps its bytes through an alias" '__EXPAND__$HOME' 'alias reader=cat
reader <<"E"
__EXPAND__$HOME
E' "command file stdin"

check "case parameter expansion" "value
pattern" 'x=yes
case "${x:+present}" in present) echo value;; esac
case present in "${x:+present}") echo pattern;; esac' "file stdin"
check "case stops after the first matching pattern" "yes" 'case hi in hi|$(echo extra >&2)) echo yes;; esac' "file stdin"

# An unset case pattern stops the command with the dialect's parameter error.
for dialect in native posix; do
    set -- --no-config
    expected=127
    if [ "$dialect" = posix ]; then set -- "$@" --posix; expected=2; fi
    "$CJSH_PATH" "$@" -c 'unset unset_pattern; set -u; case q in $unset_pattern) :;; esac; echo after' >"$work/out" 2>"$work/err"
    status=$?
    if [ "$status" -eq "$expected" ] && [ ! -s "$work/out" ] && grep -q unset_pattern "$work/err"; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: unset case pattern (%s) returned %s\n' "$dialect" "$status"
        FAILED=$((FAILED + 1))
    fi
done

actual=$("$CJSH_PATH" --no-config -c 'x=0; ((x=4)) >"$1"; printf "%s:%s\n" "$?" "$x"; printf x | (( 1 )); echo $?; [[ one == o* ]] >"$1"; echo $?' script "$work/result" 2>&1)
if [ "$actual" = "$(printf '0:4\n0\n0')" ] && [ -f "$work/result" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: redirected and piped expressions produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# C3b: [[ ]] and (( )) run on the tree path (native only).

actual=$("$CJSH_PATH" --no-config -c 'x=5; (( x > 3 )) && echo big; i=0; while (( i < 3 )); do (( i++ )); done; echo $i; if [[ ab == a* ]]; then echo glob; fi; set -e; [[ a == b ]] || echo or' 2>&1)
if [ "$actual" = "$(printf 'big\n3\nglob\nor')" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: [[ ]] and (( )) on the tree path: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# Runtime validation accepts this function name. POSIX mode permits the loop variable in.

actual=$("$CJSH_PATH" --no-config --posix -c 'foo_bar() { for in in d; do echo "$in"; done; }
foo_bar
echo a; [[ x == x ]] && echo no' 2>&1)
case $actual in
    "d
cjsh: syntax error: [POSIX001]"*)
        PASSED=$((PASSED + 1))

        ;;
    *)
        printf 'FAIL: POSIX extensions: <%s>\n' "$actual"
        FAILED=$((FAILED + 1))
        ;;
esac

# C3b: "a && b &" runs the whole and-or list in the background, as bash does.
check_tree "a background and-or list" "first
second" 'true && sleep 0.2 && echo second & echo first; wait'
check_tree "the status of a background and-or list" "3" 'true && (exit 3) & wait $!; echo $?'

check "a background and-or list preserves its exit status and parent variables" "before:7" \
    'v=before; false || { v=child; (exit 7); } & wait $!; printf "%s:%s\n" "$v" "$?"' \
    "command file stdin"

check "option flags in a braced scalar assignment" "set
clear" \
    'set -f; v=${-}; case "$v" in *f*) echo set;; esac
set +f; case "$-" in *f*) echo wrong;; *) echo clear;; esac' "command file stdin"

# Array elements, keys, and bash parameter operators expand from word parts.
check_tree "quoted array elements and keys are separate fields" "<a><b c><><0><1><2>[a:b c:]<3>" \
    'arr=(a "b c" ""); printf "<%s>" "${arr[@]}" "${!arr[@]}"; IFS=:; printf "[%s]" "${arr[*]}"; printf "<%s>" "${#arr[@]}"' native
check_tree "an empty array gives no quoted field" "<x>" 'arr=(); printf "<%s>" "${arr[@]}" x' native
check_tree "bash parameter operators" "<HELLO><ell><c><y>" \
    'v=hello; a=b; b=c; arr=(x y); printf "<%s>" "${v^^}" "${v:1:3}" "${!a}" "${arr[1]}"' native

# An export operand without a literal name before = is an ordinary word, as in bash.
check_tree "a literal export of a computed name splits its value" "<a><lefta>" \
    'x="a b"; i=2; export VAR$i=$x; printf "<%s>" "$VAR2"; export L$i=left${x}right; printf "<%s>" "$L2"'
check_tree "a computed export of a computed name splits its value" "<a><two words>" \
    'x="a b"; i=2; v=export; "$v" VAR$i=$x; printf "<%s>" "$VAR2"; export VAR$(printf 3)="two words"; printf "<%s>" "$VAR3"'

check "a computed command wrapper preserves scalar assignment operands" "a b:a b" \
    'x="a b"; c=command; "$c" readonly one=$x; \command export two=$x; printf "%s:%s" "$one" "$two"' \
    "command file stdin"

check "a failed group redirection stops the group and preserves the error status" "1" \
    '(set -e; { echo wrong; } > /; echo wrong) 2>/dev/null; echo $?' "command file stdin"

check "arithmetic expands nested words in source order" "8:1" \
    'n=0; value=$(( ${x:-$(printf 2)} + $((n+=1)) + `printf 5` )); printf "%s:%s" "$value" "$n"' \
    "command file stdin"

check "an arithmetic assignment preserves its nested substitution status" "7:7" \
    'v=$(( $(printf 6; exit 7) + 1 )); printf "%s:%s" "$?" "$v"' "command file stdin"

actual=$("$CJSH_PATH" --no-config -c \
    'shopt -s extglob; case foobar in +(foo|bar)) echo matched;; esac')
if [ "$actual" = matched ]; then
    PASSED=$((PASSED + 1))
else
    echo "FAIL: an extended pattern after shopt on the same line"
    FAILED=$((FAILED + 1))
fi

touch "$work/nested-foo.txt" "$work/nested-bar.txt"
actual=$("$CJSH_PATH" --no-config -c \
    "cd '$work'; shopt -s extglob; x=foo; printf '<%s>' nested-@(\$x|bar).txt")
if [ "$actual" = "<nested-bar.txt><nested-foo.txt>" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an extended glob with a parameter part produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

check "a command separator distinguishes a subshell from arithmetic" "nested:3" \
    'value=$(( printf nested; )); n=$(( $(printf 2; exit 0) + 1 )); printf "%s:%s" "$value" "$n"' \
    "command file stdin"

actual=$("$CJSH_PATH" --no-config -c 'false &^ || echo failed; true &^! && echo ran')
if [ "$actual" = "$(printf 'failed\nran')" ]; then
    PASSED=$((PASSED + 1))
else
    echo "FAIL: a logical operator tests an auto-background job"
    FAILED=$((FAILED + 1))
fi

# A line continuation can split || across lines in every input source.
check "|| split by line continuations" "1" 'false\
|\
|\
\
echo 1' "command file stdin"

check_tree "an EXIT trap runs in each subshell environment" 'a
b
c
d
e
inner' '{ trap "echo a" EXIT; } & wait $!; trap "echo b" EXIT & wait $!; x=$(trap "echo c" EXIT); echo "$x"
trap "echo d" EXIT | cat; echo x | trap "echo e" EXIT
trap "(trap \"echo inner\" EXIT)" EXIT'

# A background command with redirected output does not keep the pipe of a command
# substitution open. Each command blocks until the script opens a FIFO, so the result does
# not depend on the speed of the machine. A shell that keeps the pipe open does not get to
# that line. The alarm then ends the reader, and the time limit ends the shell.
mkdir "$work/gates" || exit 1
printf '%s\n' '#!/bin/sh' "exec perl -e 'alarm 10; exec @ARGV' cat \"\$1\"" > "$work/gates/hold"
chmod +x "$work/gates/hold"
CJSH_TEST_COMMAND_TIMEOUT=20
export CJSH_TEST_COMMAND_TIMEOUT
for background in '{ ./hold "$g"; }' '(./hold "$g"; :)' 'f' "eval './hold \"\$g\"; :'" \
    'while :; do ./hold "$g"; break; done'; do
    check_tree "the caller does not wait for: $background >/dev/null 2>&1 &" 'started' \
        "cd '$work/gates' || exit
g=gate.\$\$
mkfifo \"\$g\" || exit
f() { ./hold \"\$g\"; :; }
x=\$( $background >/dev/null 2>&1 & echo started )
echo \"\$x\"
: > \"\$g\""
done
# A foreground subshell does its redirections in its own process, as in dash, Bash, and zsh.
# A copy of the pipe in the shell would stay open in a background command of the subshell.
for background in '(./hold "$g"; :)' '{ ./hold "$g"; :; }' 'f'; do
    check_tree "the caller does not wait for: ( $background & ) >/dev/null 2>&1" 'started' \
        "cd '$work/gates' || exit
g=gate.\$\$
mkfifo \"\$g\" || exit
f() { ./hold \"\$g\"; :; }
x=\$( ( $background & ) >/dev/null 2>&1; echo started )
echo \"\$x\"
: > \"\$g\""
done
unset CJSH_TEST_COMMAND_TIMEOUT

# The redirections of a forked command stay in effect for its EXIT trap, as in Bash. A copy
# of the replaced descriptors would keep a pipe of the caller open.
check_tree "the EXIT trap of a forked command writes to the redirected output" 'end' \
    '{ trap "echo a" EXIT; :; } >/dev/null & wait $!
f() { trap "echo b" EXIT; }; f >/dev/null & wait $!
eval "trap \"echo c\" EXIT" >/dev/null & wait $!
{ trap "echo d" EXIT; :; } >/dev/null | cat
echo end'
check_tree "the EXIT trap that trap sets in a forked command writes to the redirected output" \
    'end' 'trap "echo f" EXIT >/dev/null & wait $!
trap "echo g" EXIT >/dev/null | cat
echo end' native
# POSIX: the redirections of trap end with the command, as in dash and yash.
check_tree "the redirections of trap end with the command in a forked command" 'f
g
h' 'trap "echo f" EXIT >/dev/null & wait $!
trap "echo g" EXIT >/dev/null | cat
command trap "echo h" EXIT >/dev/null & wait $!' posix

check_tree "a command substitution reports the signal that ended it" '143:
129:' 'x=$(sh -c "kill -s TERM \$PPID"; echo no); echo "$?:$x"
x=$( (sh -c "kill -s HUP \$PPID"; echo no) ); echo "$?:$x"'

# An alias value can start with another alias, as in each reference shell. An alias does not
# apply in its own value.
check_tree "chained and recursive native aliases" 'one
chain=0
two
status=127' 'alias a=b b="echo one"; a 2>/dev/null; printf "chain=%s\n" "$?"
alias echo="echo two"; echo
alias left=right right=left; left 2>/dev/null; printf "status=%s" "$?"' native

check "an escaped quote matches a literal suffix" "abc" \
    "v=\"abcd'\"; printf '%s' \"\${v%d\\'}\"" 'command file stdin'
check "single quotes in a quoted default retain nested expansions" "'a b'" \
    "v='a b'; unset missing; echo \"\${missing:-'\$v'}\"" 'command file stdin'
check_tree "a computed substring offset reads its parsed value" "bc" 'v=abc; i=1; printf "%s" "${v:$i}"' native

check "a group reports its redirection error once" 'foo' \
    '{ exec 4>&3; } 3>&2
echo foo >&4
{ exec >&3; } 2>/dev/null' 'command file stdin'

check_tree "a descriptor moves after duplication" 'msg
hello' 'sh -c "echo msg >&3" 3>&1-; : 3>&3-; echo hello'

check_tree "an alias reads its own pending here-documents" 'last $HOME
after' 'alias reader=cat
reader <<FIRST <<-"SECOND"; echo after
first
FIRST
	last $HOME
	SECOND' native

# A POSIX alias that expands to nothing can leave a pipeline open, in a file and on stdin.
printf 'alias a=\na\na echo foo | a\ncat\n' > "$work/open-alias.sh"
for source in file stdin; do
    if [ "$source" = file ]; then
        actual=$("$CJSH_PATH" --no-config --posix "$work/open-alias.sh" 2>&1)
    else
        actual=$("$CJSH_PATH" --no-config --posix < "$work/open-alias.sh" 2>&1)
    fi
    if [ "$actual" = foo ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: an empty POSIX alias before | (%s): <%s>\n' "$source" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

check "a quoted pipeline command keeps its literal name" "127" \
    'true | "if" 2>/dev/null; echo $?' 'command file stdin'
# Process substitutions run from the tree, also for builtins, functions, and stages.
check_tree "process substitutions" "a
fn
<x><y>
hi
same" 'cat <(echo a) | cat; f() { cat "$1"; }; f <(echo fn)
while read l; do printf "<%s>" "$l"; done < <(printf "x\ny\n"); echo
echo hi > >(cat); wait; diff <(seq 1 300) <(seq 1 300) && echo same' native
if python3 - "$CJSH_PATH" "$work" <<'PY'
import os
import pathlib
import signal
import stat
import subprocess
import sys

binary = sys.argv[1]
work = pathlib.Path(sys.argv[2])
fifo_root = work / "background-procsub-tmp"
fifo_root.mkdir()
env = os.environ.copy()
env["TMPDIR"] = str(fifo_root)
env["OUT"] = str(work / "background-procsub")
script = '''cat <(sleep 0.1; printf single) > "$OUT.single" &
single_pid=$!
case "$single_pid" in ''|*[!0-9]*) exit 7;; esac
wait "$single_pid"
single_status=$?
cat <(sleep 0.1; printf multi) | cat | cat > "$OUT.multi" &
multi_pid=$!
case "$multi_pid" in ''|*[!0-9]*) exit 7;; esac
wait "$multi_pid"
multi_status=$?
false | true
printf 'single=%s multi=%s pipeline=%s flow=' "$single_status" "$multi_status" "${PIPESTATUS[*]}"
if [ "$single_status" -eq 0 ] && [ "$multi_status" -eq 0 ]; then echo ok; fi
'''
try:
    process = subprocess.Popen([binary, "--no-config", "-c", script], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                               start_new_session=True)
    stdout, stderr = process.communicate(timeout=8)
except subprocess.TimeoutExpired:
    os.killpg(process.pid, signal.SIGKILL)
    process.communicate()
    print("FAIL: background process substitutions exceeded the 8-second deadline")
    sys.exit(1)
remaining_dirs = list(fifo_root.glob("cjsh_procsub_*"))
remaining_fifos = [path for path in fifo_root.rglob("*")
                   if stat.S_ISFIFO(path.lstat().st_mode)]
single_output = work / "background-procsub.single"
multi_output = work / "background-procsub.multi"
output_ok = single_output.exists() and multi_output.exists() and \
            single_output.read_text() == "single" and multi_output.read_text() == "multi"
expected = "single=0 multi=0 pipeline=1 0 flow=ok\n"
if process.returncode == 0 and stdout == expected and not stderr and output_ok and \
        not remaining_dirs and not remaining_fifos:
    sys.exit(0)
print("FAIL: background process substitution cleanup")
print("status:", process.returncode)
print("stdout:", repr(stdout))
print("stderr:", repr(stderr))
print("remaining directories:", [str(path) for path in remaining_dirs])
print("remaining FIFOs:", [str(path) for path in remaining_fifos])
print("outputs valid:", output_ok)
sys.exit(1)
PY
then
    PASSED=$((PASSED + 1))
else
    FAILED=$((FAILED + 1))
fi
check_tree "process-substitution FIFO opens survive completed helpers" "done" \
    'i=0; while [ "$i" -lt 300 ]; do while read line; do :; done < <(printf "x\\n"); i=$((i+1)); done; echo done' native
check_tree "an unread process substitution does not keep a builtin open" "done" \
    'printf "%s" <(printf x) >/dev/null; echo done' native
check_tree "an early process-substitution reader closes its producer" "xdone" \
    'head -c 1 <(while :; do printf xxxxxxxxxx; done); printf done' native
check_tree "unused output substitutions send EOF to their consumers" "2000" \
    'i=0; while [ "$i" -lt 2000 ]; do : >(read line; printf x >> "$HOME/after-eof"); i=$((i+1)); done; wc -c < "$HOME/after-eof" | tr -d " "' native
# macOS can lose the end-of-file of a FIFO. The second open waits for a new writer, as a
# consumer does after such a loss, so it ends only when the shell supplies the end again.
mkdir -p "$work/procsub-eof"
actual=$(TMPDIR="$work/procsub-eof" CJSH_TEST_COMMAND_TIMEOUT=20 "$CJSH_PATH" --no-config -c \
    ': >(read line; for fifo in "$TMPDIR"/cjsh_procsub_*/fifo_0; do read line < "$fifo"; done; echo woke); echo done' 2>&1)
if [ "$actual" = "woke
done" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a consumer that missed the end of its input produced <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi
check_tree "exec keeps an output substitution running" "P:out" \
    'exec > >(sed "s/^/P:/"); echo out' native
check_tree "an output substitution of exec outlives its shell" "P:out" \
    'exec > >(sleep 0.1; sed "s/^/P:/"); echo out' native
check_tree "a consumer ends when the script closes its descriptor" "z
closed" \
    'exec 4> >(cat; echo closed); echo z >&4; exec 4>&-; sleep 0.3' native
check_tree "exec keeps an input substitution readable" "12" \
    'exec 3< <(printf "1\n2\n"); read a <&3; read b <&3; echo $a$b' native
check_tree "exec does not stop a slow input substitution" "slow" \
    'exec 3< <(sleep 0.3; echo slow); cat <&3' native
check_tree "a compound command reads two substitution arguments" "1x
2y" \
    'f() { while read a; do read b <&3; echo $a$b; done < "$1" 3< "$2"; }; f <(printf "1\n2\n") <(printf "x\ny\n")' native
check_tree "a function passes a substitution to its commands" "deep" \
    'f() { sh -c '"'"'cat "$1"'"'"' _ "$1"; }; f <(echo deep)' native
check_tree "a background process does not delay an unused consumer" "eof
done" \
    'sh -c "sleep 3 >/dev/null 2>&1 &" _ >(read x; echo eof); test $SECONDS -lt 2 && echo done' native
# Only the command that uses a substitution inherits its descriptor.
check_tree "other pipeline stages do not inherit a substitution descriptor" "x same" \
    'n=$(ls /dev/fd | wc -l); m=$(cat <(echo x) | { cat >&2; ls /dev/fd | wc -l; } 2>/dev/null); [ $n -eq $m ] && echo x same || echo "$n $m"' native
check_tree "an input substitution uses a pipe" "pipe" \
    'f() { case $1 in /dev/fd/*) [ -p "$1" ] && echo pipe ;; *) echo "$1" ;; esac; }; f <(:)' native
check_tree "an opened process-substitution consumer can finish later" "finished" \
    'printf data > >(cat >/dev/null; exec 0<&-; sleep 0.5; echo finished)' native
check_tree "an unused output substitution connects to its first reader" "finished" \
    ': >(read line; echo finished)' native
check_tree "one pipeline process substitution closes inherited endpoints" "done" \
    'i=0; while [ "$i" -lt 50 ]; do printf x | tee >(cat >/dev/null) >/dev/null; i=$((i+1)); done; echo done' native
check_tree "two pipeline process substitutions close inherited endpoints" "done" \
    'i=0; while [ "$i" -lt 50 ]; do printf x | tee >(cat >/dev/null) >(cat >/dev/null) >/dev/null; i=$((i+1)); done; echo done' native
check_tree "an early pipeline stage releases process-substitution endpoints" "done" \
    'i=0; while [ "$i" -lt 50 ]; do printf x | tee >(cat >/dev/null) | cat >/dev/null; i=$((i+1)); done; echo done' native
# The text of an expansion never runs as a process substitution.
actual=$("$CJSH_PATH" --no-config -c 'x="<(touch $HOME/procsub-injected)"; cat "$x" 2>/dev/null; /bin/echo "$x"' 2>&1)
if [ "$actual" = "<(touch $HOME/procsub-injected)" ] && [ ! -e "$HOME/procsub-injected" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: an expanded <( ) ran: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# Only parsed process substitutions become FIFO paths. Equal literal text stays intact.
procsub_literal="<(printf x)"
printf literal > "$work/$procsub_literal"
for command in \
    "cat '$procsub_literal' <(printf x)" \
    "VALUE=1 cat '$procsub_literal' <(printf x)" \
    "TIMEFORMAT=; time cat '$procsub_literal' <(printf x)"; do
    actual=$("$CJSH_PATH" --no-config -c "cd '$work'; $command" 2>&1)
    if [ "$actual" = literalx ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: process substitution identity (%s): <%s>\n' "$command" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

actual=$("$CJSH_PATH" --no-config -c "cd '$work'; cat '$procsub_literal' - < <(printf x)" 2>&1)
if [ "$actual" = literalx ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: process substitution redirection identity: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

actual=$("$CJSH_PATH" --no-config -c 'IFS=:; value=first:second; printf "<%s>\\n" $value<(printf x)' 2>&1)
case $actual in
    '<first>
<second/'*) PASSED=$((PASSED + 1)) ;;
    *)
        printf 'FAIL: process substitution after field splitting: <%s>\n' "$actual"
        FAILED=$((FAILED + 1))
        ;;
esac

actual=$("$CJSH_PATH" --no-config -c 'printf "%s\\n" <(printf x)<(printf y)' 2>&1)
case $actual in
    *'<(printf'*) FAILED=$((FAILED + 1)) ;;
    /dev/fd/*/dev/fd/*) PASSED=$((PASSED + 1)) ;;
    *)
        printf 'FAIL: multiple substitutions in one argument: <%s>\n' "$actual"
        FAILED=$((FAILED + 1))
        ;;
esac
# set -v prints each input line once before its commands run, also through an alias.
check_tree "verbose execution on the tree" "say hi
hi
( echo sub )
sub" 'alias say=echo
set -v
say hi
( echo sub )' native

# Syntax errors: aliases can supply keywords, empty loop and if bodies run, and eval
# returns 2.
check_tree "an alias supplies a brace" "one
two" 'alias LEFT="{"
LEFT echo one; echo two; }'
check_tree "empty loop and if bodies" "empty" 'while false; do
done
if false; then
fi
echo empty' native
check_tree "eval returns 2 after a syntax error" "status=2" "eval 'echo >' 2>/dev/null
echo status=\$?" native
check_tree "command eval returns 2 after a syntax error" "status=2" "command eval 'echo >' 2>/dev/null
echo status=\$?"

# A redirection target expands its tilde prefix, and &>> appends both outputs.
check_tree "a tilde redirection target" "a
b" 'echo a > ~/tilde.out; echo b >> ~/tilde.out; cat < ~/tilde.out'
check_tree "an append of both outputs" "out
err
o2" '{ echo out; echo err >&2; } &>> "$HOME/both.out"; echo o2 &>> "$HOME/both.out"; cat "$HOME/both.out"' native

# A native declaration operand with a subscript or += assigns without splitting.
check_tree "subscripted and appended local operands keep their values" "<1a b><a b><a b>" \
    'x="a b"; f() { local y=1; local y+=$x; local a[1]=$x; i=2; local a[$i]=$x; echo "<$y><${a[1]}><${a[2]}>"; }; f' native
check_tree "declaration array operands" "a b|*nomatch|d|00 aaff" \
    'x="a b"; f() { local l=(l0 "$x" *nomatch); local l+=(c d); echo "${l[1]}|${l[2]}|${l[4]}"; }; declare -A m=(["k 1"]="00 aaff"); f | tr -d "\n"; echo "|${m[k 1]}"' native

# A line continuation in a loop variable or a function name is not part of it.
check "line continuations in loop and function names" "1
2
fn" 'f\
o\
r i\
 i\
n 1 2; do echo $i; done
f\
n() { echo fn; }
fn' "file stdin"

# C3b: a $(( that the parser reads as a command substitution runs on the tree path.
check_tree "a command substitution that starts with \$((" "a
hi there
i1
i2" 'echo $((echo a) ); x=$((echo hi); echo there); echo $x; for i in $((echo 1; echo 2) ); do echo i$i; done'

# C3b: POSIX mode expands aliases in the text of a complete command, as bash
# does, also in compound commands and function bodies.

actual=$("$CJSH_PATH" --no-config --posix -c 'alias x="echo hi" a="echo A; echo B" q=b b="echo bb" ls="ls -d" y="ls "
if true; then x; fi
f() { x; }; f
a
q
y /' 2>&1 < /dev/null)
expected='hi
hi
A
B
bb
/'
if [ "$actual" = "$expected" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: POSIX aliases on the tree path: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# A command separator or && in a backquote does not split it.
check_tree "; and && in a backquote" "a
p q
b" 'echo `true; echo a`; x=`echo p; echo q`; echo $x; echo `false && echo no; echo b`'

# C3b: a compound body with a waiting here-document and a continued line runs
# from the tree. The legacy executor ran the body as commands, or rejected it.
check "a group with a here-document and a continued line" "body
b" '{ cat <<E && \
echo b
body
E
}' "command file stdin"
check "an if with a here-document and a continued line" "body
b" 'if true; then cat <<E && \
echo b
body
E
fi' "command file stdin"
# The second here-document replaces the first on standard input (bash 5.3).
check "an if with two here-documents" "b" 'if true; then cat <<A <<B
a
A
b
B
fi' "command file stdin"

# C3b: the body of a backquote loses the backslash before $, `, and \, so a nested
# backquote with a here-document runs (bash 5.3).
check "a nested backquote with a here-document" "[inner] [$HOME] [a\\b]" 'x=`echo \`cat <<E
inner
E
\``; y=`echo \$HOME`; z=`printf %s a\\\\b`; printf "[%s] [%s] [%s]\\n" "$x" "$y" "$z"' "command file stdin"

# C3b: each substitution body runs from the tree. A process substitution in a
# backquote hung on the legacy path. Run it in its own process group with a limit.
actual=$(python3 -c '
import os, signal, subprocess, sys
p = subprocess.Popen([sys.argv[1], "--no-config", "-c", sys.argv[2]], stdin=subprocess.DEVNULL,
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
try:
    print(p.communicate(timeout=10)[0].decode(), end="")
except subprocess.TimeoutExpired:
    os.killpg(p.pid, signal.SIGKILL)
    p.wait()
    print("TIMEOUT")' "$CJSH_PATH" 'x=`cat <(echo hi); echo q`; echo "[$x]"')
if [ "$actual" = "[hi
q]" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: a process substitution in a backquote: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# C4: an assignment in a command body expands its value from the word parts.
check_tree "assignments from word parts" "xyz
0 1
1
ab xyzz
x1x2" '{ unset s; s="${s}x"; s="$s"y; s=${s}z; echo "$s"; }
{ x=$(false); x=$((1)); echo $? $x; x=$(false)$((1)); echo $?; }
{ a=a; b=b; c="$a$b"; s=xyz; s=$s"z"; echo $c $s; t=1; t="x${t}x$((t+1))"; echo $t; }'

# C4: each assignment takes effect before the next one expands (POSIX, bash 5.3).
check_tree "assignments take effect left to right" "[a b]
1 1 11
1 3 1" '{ x="a b" y=$x; echo "[$y]"; a=1 b=$a c=$b$a; echo $a $b $c; }
{ x=$(false) y=1; r1=$?; x=1 y=$(exit 3) z=2; r2=$?; x=$(false) y=$((2)); echo $r1 $r2 $?; }'

# C4: the words of a simple command expand from their parts. IFS splits only the
# results of unquoted expansions (POSIX, bash 5.3).
check_tree "field splitting with mixed quoting" "<a><b><c>
<a b><a><ba b><xa><b>
<a><><b>
<a><><b><c>
<a b>" 'x="a b  c"; printf "<%s>" $x; echo
x="a b"; printf "<%s>" "$x" $x"$x" x$x; echo
IFS=:; x="a::b:"; printf "<%s>" $x; echo
IFS=" ,"; x="a, ,b ,c"; printf "<%s>" $x; echo
IFS=; x="a b"; printf "<%s>" $x; echo'
check_tree "IFS splits arithmetic results only at delimiters" '<[><-12><1><3><><12><1>' \
    'i=0; printf "<%s>" [ $((-12)); IFS=2; printf "<%s>" $((123)); IFS=-; printf "<%s>" $((-(i+=12))) $((i/12))'
check_tree "literal arguments beside split and empty expansions" \
    '<a:b><a><b><><a:b><*><end>' \
    'IFS=:; x=a:b; set --; printf "<%s>" a:b $x "" "$@" "a:b" "*" end'
check_tree "positional parameters in fields" "<a b><c><>
<a><b><c>
<a b c >
<pp><q>
<><>x" 'set -- "a b" c ""; printf "<%s>" "$@"; echo; printf "<%s>" $@; echo; printf "<%s>" "$*"; echo
set -- p q; printf "<%s>" "p$@"; echo
set --; printf "<%s>" "$@"; printf "<>"; printf "%s\n" x"$@"'
check_tree "functions preserve quoted parameters across shift and return" '<a b><><*><><*><outer>' \
    'set -- outer; f() { printf "<%s>" "$1" "$2" "$3"; shift; printf "<%s>" "$@"; }; f "a b" "" "*"; printf "<%s>" "$1"'
check_tree "literal words, quotes, and globs" "<a b><cde><\$x><\\><it's>
<*.nomatch><*.nomatch>
<3x><9>
<a|b;c>d>
<\$HOME>" 'printf "<%s>" a\ b '"'"'c'"'"'"d"e "\$x" "\\" "it'"'"'s"; echo
x="*.nomatch"; printf "<%s>" $x "$x"; echo
printf "<%s>" $((1+2))x "$((3*3))"; echo
x="a|b;c>d"; printf "<%s>" $x; echo
x="\$HOME"; printf "<%s>" $x; echo'
if python3 - "$CJSH_PATH" <<'PYTHON'
import os
import signal
import subprocess
import sys

for mode in ([], ["--posix"]):
    child = subprocess.Popen([sys.argv[1], "--no-config", *mode, "-c", "time -p printf ok"],
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, start_new_session=True)
    try:
        out, err = child.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        os.killpg(child.pid, signal.SIGKILL)
        child.communicate()
        sys.exit("Host time exceeded five seconds")
    if child.returncode != 0 or out != b"ok" or not err.strip():
        sys.exit(f"Host time failed in {mode}: {child.returncode}, {out!r}, {err!r}")
PYTHON
then
    PASSED=$((PASSED + 1))
else
    FAILED=$((FAILED + 1))
fi

# In POSIX mode, time is a utility. The other dialects have the keyword, and
# test_time_keyword.sh has its checks.
check_timed_tree "timed command status" "1" 'time -p false; echo $?' posix posix
check_timed_tree "negated timed command status" "0" '! time -p false; echo $?' posix posix
check_timed_tree "default timed command status" "1" 'time false; echo $?' default posix
check_timed_tree "time followed by negation keeps C4 status" "literal !
127" 'time ! false; echo $?' default posix
check_timed_tree "timed pipeline output and status" "hi
0" 'time -p printf "hi\\n" | cat; echo $?' posix posix
check_timed_tree "timed pipeline final status" "1" 'time -p true | false; echo $?' posix posix
check_timed_tree "the time keyword does not run the utility" "T
1" 'TIMEFORMAT=T; time false; echo $?' none native
check_missing_let
check_tree "POSIX coproc reaches restricted-name dispatch" \
    "cjsh: line 1: coproc: invalid argument: 'coproc' is not available in POSIX mode" \
    'coproc echo hi' posix
XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache" \
    check_tree "tilde words without HOME" "<$HOME><$HOME/x>" 'unset HOME; printf "<%s>" ~ ~/x; echo' native
check_tree "tilde before a quoted suffix" "</tmp/home base/foo bar>" \
    'HOME="/tmp/home base"; printf "<%s>" ~/"foo bar"; echo' native
check_tree "brace words with parameter expansion" "<a><Y>" \
    'x=Y; printf "<%s>" {a,$x}; echo' native
check_tree "brace words with a quoted expansion expand unquoted braces" "<preaY><prebY>" \
    'x=Y; printf "<%s>" pre{a,b}"$x"; echo' native
check_tree "quoted brace words with an expansion stay literal" "<pre{a,b}Y>" \
    'x=Y; printf "<%s>" pre"{a,b}""$x"; echo' native
check_tree "a literal word is not split" "1" 'IFS=:; set -- a:b:c; echo $#'
check_tree "empty parameters in unquoted \$@" "<one><><two>|<one><two>" 'set -- one "" two; IFS=x; printf "<%s>" $@; printf "|"; IFS=" "; printf "<%s>" $@; echo'
check_tree "line continuation in a substitution opener" "<x>" 'v=$\
(printf x); echo "<$v>"'
check_tree "line continuations in substitutions" "3 a" 'echo $((1 \
+ 2)) $(echo \
a)'

# C4: a parameter in the value of ${u:-word} expands once. A quoted $ stays.
check_tree "the value of a default word expands once" "<\$HOME><q><xq>" 'y=q; printf "<%s>" ${u:-'"'"'$HOME'"'"'} ${u:-$y} "${u:-x$y}"; echo'

check "selected parameter operands keep their quotes" '<$HOME><a bc de><1><1>' 'unset u
n=0
printf "<%s>" "${u:-\$HOME}" ${u:-"a b"c" de"} "${u:=$((n+=1))}" "${u:-$((n+=1))}"
test "$n" = 1' "command file stdin"
check "a here-document in a parameter operand" "h\$'b'" 'x=${v:-$(cat <<E
h$'"'"'b'"'"'
E
)}
printf "%s" "$x"' "command file stdin"

# C4: with set -u, an unset parameter in a word or an assignment is an error that
# ends the script; with pipefail+errexit, a stage-0 nounset also ends the script.
for script in 'set -u; set -o pipefail; set -e; echo $y | cat; echo no' 'set -u; { v=$w; echo no; }' 'set -u; set -- a; echo $1; echo $2; echo no'; do
    for dialect in "" --posix; do
        out=$("$CJSH_PATH" --no-config $dialect -c "$script" 2>/dev/null < /dev/null)
        err=$("$CJSH_PATH" --no-config $dialect -c "$script" 2>&1 >/dev/null < /dev/null)
        case $out in
            "" | a)
                case $err in
                    *"parameter not set"*) PASSED=$((PASSED + 1)) ;;
                    *)
                        printf 'FAIL: set -u in <%s> (%s): no error\n' "$script" "${dialect:-native}"
                        FAILED=$((FAILED + 1))
                        ;;
                esac
                ;;
            *)
                printf 'FAIL: set -u in <%s> (%s): <%s>\n' "$script" "${dialect:-native}" "$out"
                FAILED=$((FAILED + 1))
                ;;
        esac
    done
done

# C4: for words expand from their parts. An expansion error is reported, and
# the loop gives status 1 as in bash, or status 2 as in dash in POSIX mode.
check_tree "for words from word parts" "<a><b><a b><><p><q r><p><q><r>" 'x="a b"; set -- p "q r"; for i in $x "$x" "" "$@" $@; do printf "<%s>" "$i"; done; echo'
for dialect in "" --posix; do
    actual=$("$CJSH_PATH" --no-config $dialect -c '( for i in $((1/0)); do :; done ); echo status $?' 2>&1 < /dev/null)
    case $dialect$actual in
        "cjsh"*"Division by zero"*"status 1" | --posix*"Division by zero"*"status 2") PASSED=$((PASSED + 1)) ;;
        *)
            printf 'FAIL: an error in a for word (%s): <%s>\n' "${dialect:-native}" "$actual"
            FAILED=$((FAILED + 1))
            ;;
    esac
done

# C4: an unquoted here-document body reduces \\ and \` to one character (POSIX).
check "backslashes in an unquoted here-document body" 'a\b $x `q` \y v \v bq
a\\b \$x' 'x=v; cat <<E
a\\b \$x \`q\` \y $x \\$x `echo bq`
E
cat <<'"'"'E'"'"'
a\\b \$x
E' "command file stdin"

# C4 review: in double quotes, \" in a backquote is a quote (POSIX, bash 5.3).
check_tree "a backquote in double quotes" "q
[a b]
q" 'echo "`echo \"q\"`"; for i in "`echo \"a b\"`"; do echo "[$i]"; done; x="`echo \"q\"`" sh -c '"'"'echo "$x"'"'"''

check_tree "self-append preserves expansion order and literal tilde" "foo~:old99:oldset" \
    'x=foo; x=$x~; printf "%s:" "$x"; x=old; x=$x$((x=99)); printf "%s:" "$x"; x=old; x=$x${y:=set}; printf "%s" "$x"' \
    native

# C4 review: set -u does not report POSIX dynamic variables that are always set.
check_tree "set -u with variables that bash always sets" "ok" 'set -u; echo $PPID $LINENO $OPTIND >/dev/null; echo ok'

# C4 review: set -u also checks the parameter that an append keeps.
for dialect in "" --posix; do
    out=$("$CJSH_PATH" --no-config $dialect -c 'set -u; { x="$x"a; echo after $x; }' 2>/dev/null < /dev/null)
    if [ -z "$out" ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: set -u on an append (%s): <%s>\n' "${dialect:-native}" "$out"
        FAILED=$((FAILED + 1))
    fi
done

# C4 review: an assignment value expands ~ at its start and after each unquoted
# colon (POSIX, bash 5.3, dash), also on the first line of a script.
check "tildes in assignment values" "$HOME/x|x:$HOME/y|$HOME|~/q|a~b" 'a=~/x
b=x:~/y; c=~; d="~"/q; f=a~b
printf "%s|%s|%s|%s|%s\n" "$a" "$b" "$c" "$d" "$f"' "command file stdin"

# C4 review: an expansion error in a command word runs ERR and stops with set -e.
actual=$("$CJSH_PATH" --no-config -c 'trap "echo ERR" ERR; set -e; echo $((1/0)); echo after' 2>/dev/null < /dev/null)
posix=$("$CJSH_PATH" --no-config --posix -c 'set -e; echo $((1/0)); echo after' 2>/dev/null < /dev/null)
if [ "$actual" = "ERR" ] && [ -z "$posix" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: errexit after an expansion error: <%s> <%s>\n' "$actual" "$posix"
    FAILED=$((FAILED + 1))
fi

# Each conditional operand expands once, including separate regular expressions.
actual=$("$CJSH_PATH" --no-config -c '
    probe() { echo x >> "$HOME/hits"; printf "%s" "$1"; }
    [[ $(probe alpha) =~ ^a && $(probe beta) =~ ta$ ]] || exit 1
    [[ yes == yes || $(probe skipped) =~ skipped ]] || exit 1
    wc -l < "$HOME/hits" | tr -d " "
')
if [ "$actual" = 2 ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: conditional expansions ran %s times\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# C4 review: a command substitution in a here-document body keeps its backslashes.
check "a substitution in a here-document body" 'x\\y a\b' "cat <<E
\$(printf '%s' 'x\\\\y') a\\\\b
E" "command file stdin"

# C4 review: the replacement of ${x/pattern/replacement} expands (native only).

actual=$("$CJSH_PATH" --no-config -c 'x=abc; y=Z; printf "<%s>" "${x/b/"$y"}" ${x/b/$y} "${x/b/$(echo Q)}"; echo' 2>&1 < /dev/null)
if [ "$actual" = "<aZc><aZc><aQc>" ]; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: the replacement of a pattern substitution: <%s>\n' "$actual"
    FAILED=$((FAILED + 1))
fi

# C4: appending to a long string takes a time in proportion to the suffix. The
# legacy expansion copied the whole value several times for each append. One copy
# for each append takes about 41 times as long for 8 times the appends. Without a
# copy it is at most 8 times. Other work can only add time to a run, so alternate
# the two sizes and compare the fastest runs.
ratio=$(python3 -c '
import resource, subprocess, sys
def child_cpu_seconds():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime
def run(count):
    script = "s=; i=0; while [ $i -lt %d ]; do s=\"${s}x\"; i=$((i+1)); done; echo ${#s}" % count
    start = child_cpu_seconds()
    out = subprocess.run([sys.argv[1], "--no-config", "-c", script], check=True, capture_output=True, text=True).stdout
    elapsed = child_cpu_seconds() - start
    if out.strip() != str(count):
        sys.exit("wrong length " + out)
    return elapsed
pairs = [(run(64000), run(8000)) for _ in range(5)]
print("%.2f" % (min(large for large, _ in pairs) / min(small for _, small in pairs)))' "$CJSH_BIN")
if python3 -c 'import sys; sys.exit(0 if float(sys.argv[1]) <= 16 else 1)' "$ratio"; then
    PASSED=$((PASSED + 1))
else
    printf 'FAIL: 64,000 appends take %s times as long as 8,000 (limit 16)\n' "$ratio"
    FAILED=$((FAILED + 1))
fi

# No part of a complete command that has a syntax error runs, as in bash and dash.
for dialect in "" --posix "--dialect bash"; do
    printf 'echo first; echo second\necho third; while\necho fourth\n' > "$work/script.sh"
    actual=$("$CJSH_PATH" --no-config $dialect "$work/script.sh" 2>/dev/null)
    status=$?
    expected='first
second'
    if [ "$actual" = "$expected" ] && [ "$status" -eq 2 ]; then
        PASSED=$((PASSED + 1))
    else
        printf 'FAIL: the commands before a syntax error (%s): status %s, <%s>\n' \
            "${dialect:-native}" "$status" "$actual"
        FAILED=$((FAILED + 1))
    fi
done

printf 'CJSH_TEST_COUNTS passed=%s failed=%s skipped=0\n' "$PASSED" "$FAILED"
[ "$FAILED" -eq 0 ]
