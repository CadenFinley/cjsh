<!--
  scripting.md

  This file is part of cjsh, CJ's Shell

  MIT License

  Copyright (c) 2026 Caden Finley

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
-->

# Scripting

cjsh is a shell first. Scripts use the `sh` language, and the interactive layer stays out of the
way when stdin is not a terminal. If a script runs in `dash` or `bash` today, the same constructs
generally run in cjsh.

## Running a script

```bash
#!/usr/bin/env cjsh
echo "hello from cjsh"
```

```bash
chmod +x hello.sh
./hello.sh

cjsh hello.sh                 # explicit interpreter
cjsh -c 'echo "$1"' _ value   # command string
cjsh -s < hello.sh            # read from standard input
cjsh -n hello.sh              # syntax check only
```

`-n` parses without executing or loading startup files. It returns 0 for valid syntax and nonzero
for an error, reporting the first problem with its line number. Interactive shells warn and ignore
`-n`.

POSIX scripts can ask for strict mode directly:

```bash
cjsh --posix script.sh
cjsh --posix -eu -c 'printf "%s\n" "$1"' name value
```

Invoking the binary as `sh` also selects POSIX mode.

## The basics

Nothing here is cjsh-specific, which is the point:

```bash
name="world"
printf 'hello %s\n' "$name"

if [ -f "$file" ]; then
    echo "found"
elif [ -d "$file" ]; then
    echo "directory"
else
    echo "missing"
fi

case "$1" in
    start|up)   echo "starting" ;;
    stop|down)  echo "stopping" ;;
    *)          echo "usage: $0 start|stop" >&2; exit 2 ;;
esac

for file in *.txt; do
    echo "$file"
done

count=0
while [ "$count" -lt 3 ]; do
    count=$((count + 1))
done

greet() {
    printf 'hello %s\n' "$1"
}
greet world
```

Positional parameters, `$@`, `$#`, `$?`, and the usual parameter operators
(`${name:-default}`, `${name%pattern}`, `${name#pattern}`, `${name/old/new}`) work as expected.

## POSIX+ syntax

cjsh adds common bash-style extensions. They are available in scripts and interactive sessions
unless you select `--posix`.

### `[[ … ]]` and arithmetic

```bash
if [[ $name == a* && -f $path ]]; then
    echo "match"
fi

if (( count > 3 )); then
    echo "large"
fi

for ((i = 0; i < 5; i++)); do
    echo "$i"
done
```

Note that inside `[[ $name == "a*" ]]` the quoted `a*` is literal; an unquoted `a*` is a pattern.

### Arrays and associative arrays

```bash
declare -a files=(one.txt two.txt)
files+=(three.txt)

echo "${files[0]}"
echo "${files[@]}"
echo "${#files[@]}"

declare -A colors=([red]='#ff0000' [blue]='#0000ff')
echo "${colors[red]}"
echo "${!colors[@]}"
```

### Namerefs

```bash
value=hello
declare -n ref=value
ref=world
echo "$value"     # world
```

### Brace expansion

```bash
echo {alpha,beta}          # alpha beta
echo {01..10..3}           # 01 04 07 10
echo pre{a,b}post          # preapost prebpost
```

### Extended globs

Extended globs are opt-in:

```bash
shopt -s extglob
ls !(*.txt)                # everything except .txt files
```

`?()`, `*()`, `+()`, `@()`, and `!()` work in pathname expansion, `[[ … ]]`, `case`, and parameter
patterns.

### Here-strings and process substitution

```bash
grep foo <<< "foo bar"

diff <(sort a.txt) <(sort b.txt)
while read -r line; do
    echo "$line"
done < <(generate-output)
```

With `exec`, a process substitution runs until its input ends. This line also copies all later output
to a file:

```bash
exec > >(tee build.log)
```

The command receives a path such as `/dev/fd/63`. A program that closes inherited descriptors, such as
`sudo`, cannot open that path. Pass a temporary file to such a program.

### Coprocesses

```bash
coproc WORKER { while read -r line; do echo "got: $line"; done; }

echo "hello" >&"${WORKER[1]}"
read -r reply <&"${WORKER[0]}"
echo "$reply"

wait "$WORKER_PID"
```

Only one coprocess connection is retained by the parent shell at a time. Starting another closes the
previous descriptors.

### Case fall-through

```bash
case "$1" in
    all)    echo "all" ;&
    most)   echo "most" ;;
    some)   echo "some" ;;&
    *)      echo "always tested" ;;
esac
```

`;&` runs the next clause body without testing its pattern. `;;&` continues testing later patterns.

## Parameters and expansion

The standard forms are supported:

```bash
${name:-default}    # default if unset or empty
${name:=default}    # assign the default too
${name:?message}    # error if unset or empty
${name:+alternate}  # alternate if set and non-empty
${#name}            # length
${name#pattern}     # remove shortest prefix
${name##pattern}    # remove longest prefix
${name%pattern}     # remove shortest suffix
${name%%pattern}    # remove longest suffix
${name/old/new}     # replace first match
${name//old/new}    # replace all matches
${name:offset:length}
```

cjsh targets broad POSIX behavior here. The [language compatibility inventory](../reference/language-compatibility.md) records the exact edge cases and the places where native behavior differs from Bash 5.3 or dash.

## Job control

```bash
long-job &
jobs
fg %1
bg %1
wait
disown %1
```

Monitor mode is on for interactive shells and can be toggled with `set -m` / `set +m`. `shopt -s
huponexit` controls whether exiting the shell hangs up running jobs; it is on by default in
interactive shells and off in non-interactive ones.

Two cjsh-specific operators help with long-running commands:

```bash
build &^        # if you press Ctrl+Z, resume the job in the background
build &^!       # ...and discard its stdout/stderr after the suspend
```

## Errors and exit status

Native mode stops a non-interactive script on the same errors as Bash 5.3. `--posix` follows dash
rules. The common cases:

| Situation | Native | `--posix` |
| --- | --- | --- |
| Failure under `set -e` | Command status | Command status |
| Unset variable under `set -u` | 127 for `-c`, 1 for files/stdin | 2 |
| `${name?word}` with `name` unset | 127 for `-c`, 1 for files/stdin | 2 |
| Syntax error | 2 | 2 |

```bash
set -e          # exit on error
set -u          # error on unset variables
set -o pipefail # a pipeline fails if any stage fails

trap 'echo "failed with $?" >&2' ERR
```

The `ERR` trap runs where `set -e` would stop, and is inherited by functions and subshells only
with `set -E`. It does not run for `if`/`while`/`until` conditions, commands before the final one in
`&&`/`||` lists, or commands after `!`. `--posix` rejects `trap ... ERR` and `set -E`.

A command substitution or subshell stops only itself. The parent shell reports the failure and
continues, unless `errexit` applies.

## Debugging

```bash
set -x          # trace commands
set +x          # stop tracing
```

`PS4` controls the trace prefix. Because cjsh expands the usual prompt escapes there, this works:

```bash
PS4='+ ${PWD##*/}: '
set -x
```

`-n` checks syntax without running anything. `cjsh -v` prints input lines as they are read.

## Strict POSIX mode

`cjsh --posix` (or invoking as `sh`) targets POSIX.1-2024. It keeps the standard short options and
rejects the extensions:

```bash
cjsh --posix -eu -c 'printf "%s\n" "$1"' script-name argument
```

Features rejected in POSIX mode include arrays, append assignments, `((…))`, C-style `for`, `select`, the
`function` keyword, `[[…]]`, process substitution, here-strings, `|&`, `;;&`, and cjsh's
auto-background operators. Parameter slicing, replacement, indirect expansion, and case conversion
are rejected too. Brace expansion stays literal, and extglob and globstar are disabled.

- `local NAME` and `local NAME=VALUE` work in a function. POSIX mode rejects the options of `local`.
- `cmd &> file` has the POSIX meaning `cmd & > file`: the command runs in the background and the file
  is empty. Use `cmd > file 2>&1`. `cjsh --posix -n` reports `&>`.

Startup follows the POSIX profile and `ENV` rules instead of the native cjsh files. `--no-config`
disables automatic startup files for isolated scripts.

For maximum portability, write POSIX `sh` and test with `cjsh --posix`.

## Extension-based script dispatch

cjsh can run an executable script that has no shebang by inferring an interpreter from its
extension. This is off by default:

```bash
cjsh --script-extension-interpreter
cjshopt script-extension-interpreter on
```

Disable it again with `--no-script-extension-interpreter` or
`cjshopt script-extension-interpreter off`.

## Known boundaries

Use `cjsh --dialect bash script` to try the experimental dialect for GNU Bash 5.3 scripts.
The [language compatibility inventory](../reference/language-compatibility.md#experimental-bash-dialect)
describes the differences and limits. cjsh does not support Zsh-only parameter modifiers,
glob qualifiers, modules, or the Zsh completion language.
