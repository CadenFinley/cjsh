#!/usr/bin/env sh

# test_alias.sh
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
echo "Test: alias/unalias..."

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

OUT=$("$CJSH_PATH" -c "alias hi='echo hello'; hi")
if [ "$OUT" != "hello" ]; then
  fail_test "alias expansion simple (got '$OUT')"
  exit 1
else
  pass_test "alias expansion simple"
fi

OUT2=$("$CJSH_PATH" -c "alias say='echo'; say world")
if [ "$OUT2" != "world" ]; then
  fail_test "alias with args (got '$OUT2')"
  exit 1
else
  pass_test "alias with args"
fi

OUT_PRINT=$("$CJSH_PATH" --no-config -c 'alias hi="echo hello"; alias -p hi; unalias -a; alias -p')
if [ "$OUT_PRINT" = "alias hi='echo hello'" ]; then
  pass_test "alias -p prints reusable definitions and unalias -a clears aliases"
else
  fail_test "alias print or clear behavior (got '$OUT_PRINT')"
fi

OUT_TRAILING=$("$CJSH_PATH" --no-config -c 'alias a="echo "
alias b="world"
a b')
if [ "$OUT_TRAILING" != "world" ]; then
  fail_test "alias trailing space did not expand the next word (got '$OUT_TRAILING')"
  exit 1
else
  pass_test "alias trailing space expands the next word"
fi

OUT3=$("$CJSH_PATH" -c "alias hi='echo hello'; unalias hi; command -v hi >/dev/null 2>&1; echo \$?" 2>/dev/null)
if [ "$OUT3" = "0" ]; then
  fail_test "unalias did not remove alias"
  exit 1
else
  pass_test "unalias removes alias"
fi

OUT_PIPE=$("$CJSH_PATH" -c "alias shout='echo hello'; shout | tr 'a-z' 'A-Z'")
if [ "$OUT_PIPE" != "HELLO" ]; then
  fail_test "alias not expanded in pipeline (got '$OUT_PIPE')"
  exit 1
else
  pass_test "alias expands inside pipeline"
fi

OUT_TEST=$("$CJSH_PATH" --no-config -c 'alias check="[["; check x == x ]] && echo yes
echo hello | check x == x ]] && echo pipe
' 2>&1)
if [ "$OUT_TEST" = "yes
pipe" ]; then
  pass_test "an alias can introduce a conditional command"
else
  fail_test "conditional alias produced <$OUT_TEST>"
  exit 1
fi

OUT_QUOTED=$("$CJSH_PATH" --no-config -c 'alias check="[["; pattern="a*"; check abc == "$pattern" ]]; echo $?; check abc == $pattern ]]; echo $?')
if [ "$OUT_QUOTED" = "1
0" ]; then
  pass_test "a conditional alias preserves pattern quotes"
else
  fail_test "a conditional alias changed its pattern quotes"
fi

TMP_FILE=$(mktemp)
"$CJSH_PATH" -c "alias saver='echo hello'; saver > \"$TMP_FILE\""
OUT_RED=$(cat "$TMP_FILE")
rm -f "$TMP_FILE"
if [ "$OUT_RED" != "hello" ]; then
  fail_test "alias not expanded with redirection (got '$OUT_RED')"
  exit 1
else
  pass_test "alias expands with redirection"
fi

OUT_HEREDOC=$("$CJSH_PATH" --no-config --posix -c 'alias mark="echo expanded" END="echo delimiter" reader=cat
{
    <<END reader
mark
END
    { reader <<FIRST <<-"END"
ignored
FIRST
	mark
	END
    mark
    }
}' 2>&1)
if [ "$?" -eq 0 ] && [ "$OUT_HEREDOC" = "mark
mark
expanded" ]; then
  pass_test "POSIX aliases preserve here-document text"
else
  fail_test "POSIX aliases changed here-document text or command output (got '$OUT_HEREDOC')"
fi

if OUT=$("$CJSH_PATH" --no-config -c '
alias reader=cat
reader <<DOC; echo after
fixture
DOC
alias background="echo running"
background &
wait
' 2>&1) && [ "$OUT" = 'fixture
after
running' ]; then
    pass_test "aliases preserve pending here-documents and background execution"
else
    fail_test "alias changed redirection or background execution (got '$OUT')"
fi

if OUT=$("$CJSH_PATH" --no-config --posix -c '
alias selected="echo picked"
case needle in
    needle) selected ;;
esac
' 2>&1) && [ "$OUT" = "picked" ]; then
    pass_test "POSIX aliases expand inside a case arm"
else
    fail_test "POSIX case alias produced '$OUT'"
fi

if OUT=$("$CJSH_PATH" --no-config -c '
    abbreviate short="echo first" keep="echo second" &&
    abbreviate short &&
    unabbreviate short &&
    abbr &&
    unabbr keep &&
    abbr
') && [ "$OUT" = "abbreviate short='echo first'
abbr keep='echo second'
No abbreviations defined." ]; then
    pass_test "abbreviation listing reflects named removals"
else
    fail_test "abbreviation listing produced '$OUT'"
fi

while IFS='|' read -r command expected_status diagnostic; do
    OUT=$("$CJSH_PATH" --no-config -c "$command" 2>&1)
    if [ "$?" -eq "$expected_status" ] && printf '%s\n' "$OUT" | grep -Fq -- "$diagnostic"; then
        pass_test "$command reports $diagnostic"
    else
        fail_test "$command reported '$OUT'"
    fi
done <<'EOF'
alias --help|0|List or define aliases
unalias --help|0|Remove one or more aliases
abbreviate --help|0|List or define abbreviations
unabbreviate --help|0|Remove one or more abbreviations
alias missing|1|missing: not found
abbr missing|1|missing: not found
abbreviate missing|1|missing: not found
alias -z|2|invalid option
unalias -z|2|invalid option
unalias -a name|1|does not accept additional operands
alias "two words=echo"|1|invalid alias name
alias 'dollar$name=echo'|1|invalid alias name
alias "open(name=echo"|1|invalid alias name
abbr "two words=echo invalid"|1|abbreviation name cannot contain whitespace
unabbr|1|not enough arguments
unabbr missing|1|missing: not found
EOF

# alias -p prints all aliases in reusable form, ignores operands, and returns 0.
for mode in "" --posix "--dialect bash"; do
    OUT=$("$CJSH_PATH" --no-config $mode -c '
        alias a=1 b=2
        alias -p zz=1
        printf "rc1=%d\n" "$?"
        alias zz >/dev/null 2>&1
        printf "zz=%d\n" "$?"
        alias -p nope
        printf "rc2=%d\n" "$?"
        alias -p a
        printf "rc3=%d\n" "$?"
        alias -p -- zz=2
        printf "rc4=%d\n" "$?"
    ' 2>&1)
    EXPECTED="alias a='1'
alias b='2'
rc1=0
zz=1
alias a='1'
alias b='2'
rc2=0
alias a='1'
alias b='2'
rc3=0
alias a='1'
alias b='2'
rc4=0"
    if [ "$OUT" = "$EXPECTED" ]; then
        pass_test "alias -p prints all aliases and ignores operands (${mode:-native})"
    else
        fail_test "alias -p with operands (${mode:-native}) produced '$OUT'"
    fi
done

# Aliases follow the grammar position of each word, as in bash and dash.
# alias_check NAME EXPECTED SCRIPT [DIALECTS]
alias_check() {
    for dialect in ${4:-posix bash native}; do
        prefix=
        case $dialect in
            posix) flags=--posix ;;
            bash)
                flags="--dialect bash"
                prefix="shopt -s expand_aliases
"
                ;;
            native) flags= ;;
        esac
        for route in command stdin; do
            if [ "$route" = command ]; then
                OUT=$("$CJSH_PATH" --no-config $flags -c "$prefix$3" 2>&1)
            else
                OUT=$(printf '%s\n' "$prefix$3" | "$CJSH_PATH" --no-config $flags 2>&1)
            fi
            if [ "$OUT" = "$2" ]; then
                pass_test "$1 ($dialect, $route)"
            else
                fail_test "$1 ($dialect, $route): got '$OUT'"
            fi
        done
    done
}

alias_check "an alias does not replace a case pattern" "yes" "alias a='echo no'
case a in a) echo yes;; esac"
alias_check "an alias does not replace a pattern after a parenthesis" "yes" "alias a='echo no'
case a in (b) ;; (x|a) echo yes;; esac"
alias_check "a blank at the end of an alias checks one case pattern" "second" "alias c='case a in ' a=b
c a) echo first;; a) echo second;; esac"
alias_check "an alias gives the name of a for loop" "1" "alias f=' for ' w=' in ' in=' x '
f w in 1; do echo \"\$x\"; done"
alias_check "an alias follows the operand of a close redirection" "end" "alias e=' >&- c >/dev/null ' c=' echo '
</dev/null e not_printed
echo end"
alias_check "a number before a redirection is not an alias" "out" "alias 3=:
3>/dev/null echo out"
alias_check "an alias value opens a quote" " a; l b" "alias q='echo \"' l='echo no'
q a; l b\""
alias_check "an alias gives the end of a case item" "A" "alias s=';;'
case a in
 (b) s
 (a) echo A
esac"
# Native mode expands an alias when its command runs, so the value cannot start a
# here-document there.
alias_check "an alias gives the delimiter of a here-document" "here-document" "alias c=' cat << ' e=' \\END '
c e
here-document
END" "posix bash"
alias_check "a here-document from an alias keeps its lines" "l" "alias l='echo no' c='cat <<END'
c
l
END" "posix bash"
alias_check "an alias does not replace a word of an array, an arithmetic command, or a condition" "x
5
cond
a}ll" "alias x='echo no' b='echo no' ll='echo no'
arr=(x y); echo \"\${arr[0]}\"
(( x = 5 )); echo \"\$x\"
[[ a == a && b == b ]] && echo cond
echo a}ll" "bash native"

# An alias applies in each command substitution, at every depth.
alias_check "an alias applies in the substitutions of an alias command" "nested quoted backquote" "alias e=echo
e \$(e nested) \"\$(e quoted)\" \`e backquote\`"
alias_check "an alias applies in a nested substitution" "deep" "alias e=echo
e \"\$(e \"\$(e deep)\")\""
alias_check "an alias applies in the substitutions of a here-document" "dollar backquote" "alias e=echo c=cat
c <<END
\$(e dollar) \`e backquote\`
END"
alias_check "a quoted delimiter keeps the text of a here-document" "\$(e literal)" "alias e=echo c=cat
c <<'END'
\$(e literal)
END"
alias_check "an alias value starts with another alias" "long all" "alias ll='echo long' la='ll all'
la"

# The shell reads the body of a command substitution again when the body runs, so the aliases
# of that time apply. yash in POSIX mode and ksh do the same in POSIX mode, and Bash does it in
# its default mode. dash and Bash in POSIX mode expand the aliases of a body with its command.
alias_check "a substitution in a function has the aliases of its run" "first
second" "alias e='echo first'
f() { e; echo \"\$(e)\"; }
alias e='echo second'
f" "posix bash"
alias_check "an alias of the same line applies in a substitution" "s=0 x=hi" "alias e=echo; x=\$(e hi 2>/dev/null); echo \"s=\$? x=\$x\""
alias_check "a later alias applies in a substitution of a function" "[late]" "f() { echo \"[\$(e late 2>/dev/null)]\"; }
alias e=echo
f"
alias_check "a removed alias does not apply in a substitution of a function" "a b

s=0" "alias e=echo
f() { echo \$(e \"\$@\"); }
f a b
unalias e
f c d 2>/dev/null; echo \"s=\$?\""
alias_check "a substitution reads each line after the commands before the line" "[inner] []" "echo \"[\$(alias x=echo
x inner 2>/dev/null)] [\$(alias y=echo; y inner 2>/dev/null)]\"" "posix bash"
alias_check "a line of a substitution has the aliases that the lines before it left" "a s=127
after" "alias e=echo
echo \$(e a; unalias e
e b 2>/dev/null; echo \"s=\$?\")
e after" "posix bash"
alias_check "one command on two lines of a substitution has the aliases of its start" "one two" "alias e=echo
echo \$(
  e one &&
  e two
)"
alias_check "a substitution that an alias changes keeps its line numbers" "3 4" "alias e=echo
x=\$(e \"\$LINENO\"
e \"\$LINENO\"); echo \$x" "bash"
# POSIX finds the end of a substitution without alias replacement (XCU 2.2.3).
alias_check "an alias does not move the end of a quoted substitution" "[x]" "alias echo=')'
f() { printf '[%s]\\n' \"\$(echo x)\"; }
unalias echo
f"
alias_check "an alias does not move the end of a substitution" "[x]" "alias echo=')'
f() { printf '[%s]\\n' \$(echo x); }
unalias echo
f"

# An alias does not apply in its own value. In the native dialect that includes a substitution
# of the value. The counter n ends the commands when a shell applies the alias again.
alias_check "an alias does not apply in a substitution of its own value" "s=127" "alias selfref='echo \$(n=\$((n + 1)); [ \"\$n\" -gt 5 ] && exit 9; selfref 2>/dev/null; echo \"s=\$?\")'
selfref" "native"
alias_check "an alias does not apply in a backquote substitution of its own value" "s=127" "alias selfref='echo \`n=\$((n + 1)); [ \"\$n\" -gt 5 ] && exit 9; selfref 2>/dev/null; echo \"s=\$?\"\`'
selfref" "native"
alias_check "two aliases do not apply in the substitutions of their values" "inner" "alias self_a='echo \$(self_b)' self_b='echo \$(n=\$((n + 1)); [ \"\$n\" -gt 5 ] && exit 9; self_a 2>/dev/null; echo inner)'
self_a" "native"
# In POSIX mode and the bash dialect the alias applies again when the substitution runs, as in
# ksh, yash in POSIX mode, and Bash. Those shells start processes without end there. cjsh stops
# at a depth limit. The counter n ends the commands when the limit does not apply.
alias_check "an alias applies again in a substitution of its own value" "s=0 s=0 s=0 s=0 s=0" "alias selfref='echo \$(n=\$((n + 1)); [ \"\$n\" -gt 5 ] && exit 9; selfref 2>/dev/null; echo \"s=\$?\")'
selfref" "posix bash"
alias_check "an alias applies again in a backquote substitution of its own value" "s=0 s=0 s=0 s=0 s=0" "alias selfref='echo \`n=\$((n + 1)); [ \"\$n\" -gt 5 ] && exit 9; selfref 2>/dev/null; echo \"s=\$?\"\`'
selfref" "posix bash"
alias_check "the shell limits the depth of an alias that runs itself" "1" "alias selfref='echo \$(n=\$((n + 1)); [ \"\$n\" -gt 200 ] && exit 9; selfref)'
{ selfref; } 2>&1 | grep -c 'maximum nesting depth exceeded'" "posix bash"

# As in dash and Bash, unalias -a ignores its operands in POSIX mode and the bash dialect.
alias_check "unalias -a ignores its operands" "s=0" "alias e=echo
unalias -a e other
echo \"s=\$?\"
alias" "posix bash"

# Bash rejects a slash in an alias name. dash accepts it.
alias_check "the bash dialect rejects a slash in an alias name" "s=1" "alias a/b=echo 2>/dev/null; echo \"s=\$?\"" "bash"
alias_check "an alias name can have a slash" "s=0" "alias a/b=echo 2>/dev/null; echo \"s=\$?\"" "posix native"
# dash and Bash expand a NAME=value operand of alias as an assignment.
alias_check "an alias operand keeps the blanks of an expansion" "hi" "v='echo hi'; alias a4=\$v
a4"
alias_check "an alias operand expands a tilde after = and after a colon" "a9='/h/x:/h'" "HOME=/h; alias a9=~/x:~; alias a9 | sed 's/^alias //'"
alias_check "command alias keeps the operand rule" "hi" "v='echo hi'; command alias a5=\$v
a5" "posix native"
alias_check "an alias name that is not a variable name gets field splitting" "s=1 a.b='echo'" "v='echo hi'; alias a.b=\$v 2>/dev/null; echo \"s=\$?\" \$(alias a.b | sed 's/^alias //')"

echo ""
echo "Alias Tests Summary:"
echo "Passed: $TESTS_PASSED"
echo "Failed: $TESTS_FAILED"
if [ $TESTS_FAILED -eq 0 ]; then
    echo "PASS"
    exit 0
else
    echo "FAIL"
    exit 1
fi
