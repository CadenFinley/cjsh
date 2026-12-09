#!/usr/bin/env sh

# test_cjsh_env_startup.sh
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

echo "Test: cjsh env startup files..."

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

TEST_HOME=$(mktemp -d)
unset XDG_CONFIG_HOME XDG_CACHE_HOME CJSH_CONFIG_HOME
export HOME="$TEST_HOME"
mkdir -p "$TEST_HOME/.config/cjsh"

cleanup() {
    rm -rf "$TEST_HOME"
}
trap cleanup EXIT INT TERM

unset CJSH_ENV

echo "export CJSH_ENV_MARK=env_home" > "$TEST_HOME/.cjshenv"
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
if [ "$OUT" = "env_home" ]; then
    pass_test ".cjshenv sourced from home"
else
    fail_test ".cjshenv sourced from home (got '$OUT')"
fi

rm -f "$TEST_HOME/.cjshenv"
echo "export CJSH_ENV_MARK=env_alt" > "$TEST_HOME/.config/cjsh/.cjshenv"
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
if [ "$OUT" = "env_alt" ]; then
    pass_test ".cjshenv sourced from config alt path"
else
    fail_test ".cjshenv sourced from config alt path (got '$OUT')"
fi

echo "export CJSH_ENV_MARK=env_home" > "$TEST_HOME/.cjshenv"
override_env="$TEST_HOME/override_env.cjsh"
echo "export CJSH_ENV_MARK=env_override" > "$override_env"
export CJSH_ENV="$override_env"
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
if [ "$OUT" = "env_override" ]; then
    pass_test "CJSH_ENV overrides default search paths"
else
    fail_test "CJSH_ENV overrides default search paths (got '$OUT')"
fi

tilde_override_env="$TEST_HOME/tilde_override_env.cjsh"
echo "export CJSH_ENV_MARK=env_tilde_override" > "$tilde_override_env"
export CJSH_ENV='~/tilde_override_env.cjsh'
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
if [ "$OUT" = "env_tilde_override" ]; then
    pass_test "CJSH_ENV expands leading tilde"
else
    fail_test "CJSH_ENV expands leading tilde (got '$OUT')"
fi

echo "export CJSH_ENV_MARK=env_empty_override" > "$TEST_HOME/.cjshenv"
export CJSH_ENV=""
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
if [ "$OUT" = "env_empty_override" ]; then
    pass_test "Empty CJSH_ENV falls back to default search paths"
else
    fail_test "Empty CJSH_ENV fallback (got '$OUT')"
fi

unreadable_override="$TEST_HOME/unreadable_env.cjsh"
echo "export CJSH_ENV_MARK=env_unreadable_override" > "$unreadable_override"
chmod 000 "$unreadable_override"
export CJSH_ENV="$unreadable_override"
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
STATUS=$?
chmod 600 "$unreadable_override"
if [ $STATUS -eq 0 ] && [ -z "$OUT" ]; then
    pass_test "Unreadable CJSH_ENV override is ignored"
else
    fail_test "Unreadable CJSH_ENV override handling (status=$STATUS, got '$OUT')"
fi

export CJSH_ENV="$TEST_HOME/does_not_exist.cjsh"
unset CJSH_ENV_MARK
OUT=$("$CJSH_PATH" -c "echo \$CJSH_ENV_MARK" 2>/dev/null)
if [ -z "$OUT" ]; then
    pass_test "Invalid CJSH_ENV skips sourcing"
else
    fail_test "Invalid CJSH_ENV skips sourcing (got '$OUT')"
fi

unset CJSH_ENV
echo "export CJSH_ORDER=env" > "$TEST_HOME/.cjshenv"
echo "export CJSH_ORDER=\"\${CJSH_ORDER}-profile\"" > "$TEST_HOME/.cjprofile"
OUT=$("$CJSH_PATH" --login -c "echo \$CJSH_ORDER" 2>/dev/null)
if [ "$OUT" = "env-profile" ]; then
    pass_test "cjshenv sourced before cjprofile"
else
    fail_test "cjshenv sourced before cjprofile (got '$OUT')"
fi

INTERACTIVE_COMMAND_HOME="$TEST_HOME/interactive_command_home"
mkdir -p "$INTERACTIVE_COMMAND_HOME"
echo "echo rc-ran" > "$INTERACTIVE_COMMAND_HOME/.cjshrc"
OUT=$(HOME="$INTERACTIVE_COMMAND_HOME" CJSH_ENV= "$CJSH_PATH" -i -c "echo command-ran" 2>/dev/null)
EXPECTED="rc-ran
command-ran"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test ".cjshrc runs before a forced-interactive command"
else
    fail_test ".cjshrc forced-interactive command order (got '$OUT')"
fi

KEYBIND_HOME="$TEST_HOME/keybind_home"
mkdir -p "$KEYBIND_HOME"
echo "cjshopt keybind ext set ctrl-r ':'" > "$KEYBIND_HOME/.cjshrc"
OUT=$(HOME="$KEYBIND_HOME" CJSH_ENV= "$CJSH_PATH" -i -c "echo command-ran" 2>&1)
if [ "$OUT" = "command-ran" ]; then
    pass_test "startup files can replace default key bindings quietly"
else
    fail_test "startup key binding override emitted output (got '$OUT')"
fi

LOGIN_HOME="$TEST_HOME/login_home"
mkdir -p "$LOGIN_HOME"
echo "echo logout-ran" > "$LOGIN_HOME/.cjlogout"
OUT=$(HOME="$LOGIN_HOME" CJSH_ENV= "$CJSH_PATH" --login -i -c "echo command-ran" 2>/dev/null)
EXPECTED="command-ran
logout-ran"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test ".cjlogout runs for login shell shutdown"
else
    fail_test ".cjlogout execution/order (got '$OUT')"
fi

NONINTERACTIVE_LOGIN_HOME="$TEST_HOME/noninteractive_login_home"
mkdir -p "$NONINTERACTIVE_LOGIN_HOME"
echo "echo logout-ran" > "$NONINTERACTIVE_LOGIN_HOME/.cjlogout"
OUT=$(HOME="$NONINTERACTIVE_LOGIN_HOME" CJSH_ENV= "$CJSH_PATH" --login -c "echo command-ran" 2>/dev/null)
EXPECTED="command-ran
logout-ran"
if [ "$OUT" = "$EXPECTED" ]; then
    pass_test ".cjlogout runs when a non-interactive login shell exits"
else
    fail_test ".cjlogout non-interactive login execution/order (got '$OUT')"
fi

SECURE_HOME="$TEST_HOME/secure_home"
mkdir -p "$SECURE_HOME"
echo "echo env-ran" > "$SECURE_HOME/.cjshenv"
echo "echo profile-ran" > "$SECURE_HOME/.cjprofile"
echo "echo logout-ran" > "$SECURE_HOME/.cjlogout"
OUT=$(HOME="$SECURE_HOME" CJSH_ENV= "$CJSH_PATH" --secure --login -i -c "echo command-ran" 2>/dev/null)
if [ "$OUT" = "command-ran" ]; then
    pass_test "--secure skips env profile and logout files"
else
    fail_test "--secure startup file skipping (got '$OUT')"
fi

PROMPT_HOME="$TEST_HOME/prompt_home"
mkdir -p "$PROMPT_HOME/Documents/GitHub/CJsShell"
PROMPT_HOME=$(cd "$PROMPT_HOME" && pwd -P)
LEGACY_PS1='\S  [color=#5fd7ff]\W[/color] \g'
# Xtrace uses the same prompt escape expansion and lets us check the rendered path.
PROMPT_COMMAND_TEST='cd "$HOME/Documents/GitHub/CJsShell"; PS4="$PS1"; set -x; :'

OUT=$(unset PS1; HOME="$PROMPT_HOME" "$CJSH_PATH" --no-source -c "$PROMPT_COMMAND_TEST" 2>&1)
case "$OUT" in
    *'[color=#5fd7ff]~/D/G/CJsShell[/color]'*)
        pass_test "default prompt renders an abbreviated path" ;;
    *) fail_test "default prompt path (got '$OUT')" ;;
esac

OUT=$(HOME="$PROMPT_HOME" PS1="$LEGACY_PS1" "$CJSH_PATH" --no-source -c "$PROMPT_COMMAND_TEST" 2>&1)
case "$OUT" in
    *'[color=#5fd7ff]~/D/G/CJsShell[/color]'*)
        pass_test "inherited legacy default prompt upgrades to an abbreviated path" ;;
    *) fail_test "inherited legacy default prompt path (got '$OUT')" ;;
esac

OUT=$(HOME="$PROMPT_HOME" PS1='custom \W> ' "$CJSH_PATH" --no-source -c "$PROMPT_COMMAND_TEST" 2>&1)
if [ "$OUT" = 'custom CJsShell> :' ]; then
    pass_test "custom inherited prompt keeps its directory-name escape"
else
    fail_test "custom inherited prompt (got '$OUT')"
fi

OUT=$(HOME="$PROMPT_HOME" PS1='' "$CJSH_PATH" --no-source -c "$PROMPT_COMMAND_TEST" 2>&1)
if [ "$OUT" = ':' ]; then
    pass_test "explicitly empty inherited prompt stays empty"
else
    fail_test "empty inherited prompt (got '$OUT')"
fi

for PROMPT_MODE in --minimal --secure; do
    OUT=$(HOME="$PROMPT_HOME" PS1="$LEGACY_PS1" "$CJSH_PATH" "$PROMPT_MODE" --no-source -c "$PROMPT_COMMAND_TEST" 2>&1)
    if [ "$OUT" = 'cjsh> :' ]; then
        pass_test "$PROMPT_MODE replaces the legacy default with its fixed prompt"
    else
        fail_test "$PROMPT_MODE legacy default prompt (got '$OUT')"
    fi
done

printf "PS1='%s'\n" "$LEGACY_PS1" > "$PROMPT_HOME/.cjshrc"
OUT=$(HOME="$PROMPT_HOME" PS1="$LEGACY_PS1" "$CJSH_PATH" -i -c "$PROMPT_COMMAND_TEST" 2>&1)
case "$OUT" in
    *'[color=#5fd7ff]CJsShell[/color]'*)
        pass_test "explicit prompt in cjshrc overrides the upgraded default" ;;
    *) fail_test "configured prompt override (got '$OUT')" ;;
esac

echo ""
echo "=== Test Summary ==="
TOTAL_TESTS=$((TESTS_PASSED + TESTS_FAILED))

if [ $TESTS_FAILED -eq 0 ]; then
    echo "All tests passed! ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 0
else
    echo "Some tests failed. ($TESTS_PASSED/$TOTAL_TESTS)"
    exit 1
fi
