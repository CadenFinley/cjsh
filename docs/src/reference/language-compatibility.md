<!--
  language-compatibility.md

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

# Language Compatibility Inventory

cjsh supports three dialects. All three use the same parser, executor, and builtins.

| Dialect | Run a script | When to use it |
| --- | --- | --- |
| Native (default) | `cjsh script.sh` | Use cjsh extensions such as arrays and `[[ … ]]`. |
| POSIX | `cjsh --posix script.sh` | Check portable `sh` scripts with native extensions such as `[[ … ]]` disabled. |
| [Bash (experimental)](#experimental-bash-dialect) | `cjsh --dialect bash script.sh` | Test scripts that use GNU Bash 5.3 features. |

cjsh does not claim POSIX certification or full Bash compatibility.
See [known boundaries](#known-boundaries) before you migrate a script.

## Conformance tests

Each conformance badge compares two pass rates on the same 2,469 Oils cases. The first rate belongs to cjsh. The second belongs to the reference shell.
The [test runner](https://github.com/cjshell/cjsh/blob/a3d85dd7e19c9de068c95537d83c8b7d7a07d772/tests/conformance/oils-spec/run_spec.py) applies the same expectations to both shells in each row.

| Dialect | cjsh on Oils | Reference shell on Oils | cjsh on yash POSIX tests |
| --- | ---: | ---: | ---: |
| Native | 2,284 / 2,469 (92.5%) | Bash · 2,302 / 2,469 (93.2%) | 10,446 / 11,071 (94.4%) |
| POSIX | 1,484 / 2,469 (60.1%) | dash · 1,475 / 2,469 (59.7%) | 11,054 / 11,071 (99.8%) |
| Bash (experimental) | 2,323 / 2,469 (94.1%) | Bash · 2,305 / 2,469 (93.4%) | No yash suite |

Oils includes extensions beyond POSIX. These percentages describe the test cases that passed. They do not measure how much of a language cjsh implements.
The runner accepts the default result or an annotated result for the reference shell, with [documented exceptions](https://github.com/cjshell/cjsh/blob/master/tests/README.md#conformance-corpus-and-crash-matrix-tests).
Bash mode and native mode expect different results for three cases. Bash passes those three cases under the Bash mode rules.

The Oils comparison used cjsh at [`a3d85dd7`](https://github.com/cjshell/cjsh/commit/a3d85dd7e19c9de068c95537d83c8b7d7a07d772), Bash 5.3.20, and dash 0.5.13.6 on macOS.
The [macOS test run for PR #105](https://github.com/cjshell/cjsh/actions/runs/51997529346/job/160769856912) supplies the yash results. Each yash rate excludes 14 skipped cases.

The release tests require each dialect to keep passing the cases on its [pass lists](https://github.com/cjshell/cjsh/tree/master/tests/conformance/baseline).
If a listed case fails, the test runner repeats its file once in isolation.
The suite fails if the same case fails again. A new pass can extend the list.
The [test guide](https://github.com/cjshell/cjsh/blob/master/tests/README.md#conformance-corpus-and-crash-matrix-tests) explains how to reproduce the checks.

## Performance checks

The [completion tests](https://github.com/cjshell/cjsh/blob/master/tests/core/test_completion_latency.py) measure how long the editor takes to respond to input.

- **Completion menu.** The test blocks the manual page reader. The menu must appear within 250 ms of a Tab press.
- **Typing.** The test measures the time from each keystroke to the last screen update after a warmup.
  For 50,000 entries, the limit is 1.2 times the median for an empty directory plus 0.5 ms.

These limits help detect regressions. Sanitizer builds skip the timing checks. Actual times depend on your system.

In native mode, `text=$(<file)` reads a file without a subshell or an external `cat` process.
Like `text=$(cat file)`, it removes trailing newlines. Use the latter form for portable scripts.

To measure startup on your machine, [build cjsh from source](../how-to/install.md#build-from-source).
Run this command from the repository root.

```sh
python3 tests/time_startup_binaries.py --external --warmup 5 --runs 30
```

The script measures the time from process start to the first prompt and verifies that the shell accepts a command.
It reports the average, standard deviation, and range for each cjsh binary it finds on `PATH` or in `build/release`.

## Current support

`+i` cancels an earlier `-i` at startup. The shell then detects interactive mode from its input and error streams.
All dialects enable `hashall` by default. Use `set +h` to disable automatic command caching.

| Area | Status | CJSH behavior |
| --- | --- | --- |
| Portable shell syntax | Broad support | Functions, pipelines, redirections, substitutions, control flow, traps, job control, and the standard parameter operators are covered by the shell test suite. `--posix` disables or rejects CJSH extensions where practical. |
| Indexed arrays | Supported extension | `declare -a`, indexed assignment, `${array[index]}`, `${array[@]}`, `${!array[@]}`, and `${#array[@]}` are supported. |
| Associative arrays | Supported extension | `declare -A map=([key]=value)`, element assignment/unset, key/value expansion, length expansion, local scope, and reusable `declare -p` output are supported. |
| Namerefs | Supported extension | `declare -n`/`typeset -n`/`local -n` can reference scalars or array elements. Reads, assignments, `${!ref}`, normal `unset`, and `unset -n` follow Bash-style reference behavior. |
| Coprocesses | Supported extension | Simple commands, pipelines, unnamed compound commands, and the recommended `coproc NAME { command; }` form run asynchronously. Descriptors are published in `NAME[0]`/`NAME[1]`, the PID in `NAME_PID`, dynamic descriptor redirection is supported, and `read -u` can consume the output. |
| Extended globs | Supported, opt-in | Run `shopt -s extglob` to enable `?()`, `*()`, `+()`, `@()`, and `!()` in pathname expansion, `case`, and parameter patterns. Pattern matching in `[[ … ]]` enables extended globs automatically. POSIX mode disables extended globs. |
| Extended test `[[ … ]]` | Supported extension | Supports `==`, `!=`, `=~` (`BASH_REMATCH`), `-v`, `-o`, tilde expansion, `&&`/`||`, and grouping without word splitting or pathname expansion. Disabled in POSIX mode. |
| Parameter extensions | Supported extension | Supports substrings `${var:off:len}`, case modification `${var^}`/`${var^^}`/`${var,}`/`${var,,}`/`${var~}`/`${var~~}`, transformations `${var@Q}`, `${var@P}`, `${var@a}`, `${var@u}`, `${var@U}`, `${var@L}`, `${var@E}`, `${var@A}`, `${var@K}`, and `${var@k}`, indirect expansion `${!var}` and `${!prefix@}`/`${!prefix*}`, and array-wide forms. Disabled in POSIX mode. |
| Named file descriptors | Supported extension | Supports `{fd}>file`, `{fd}<file`, and `{fd}>&-` to allocate and close descriptors `>= 10` dynamically. Disabled in POSIX mode. |
| No-fork command substitution | Supported extension | Supports `$(< file)`, `${ cmd; }`, and `${| cmd; }` without forking a subshell. As in Bash, the `}` closes the substitution where a reserved word can be, also before other text. Disabled in POSIX mode. |
| `shopt` options | Supported extension | Supports `assoc_expand_once`, `autocd`, `cdspell`, `checkwinsize`, `cmdhist`, `dotglob`, `expand_aliases`, `extdebug`, `extglob`, `failglob`, `globasciiranges`, `globskipdots`, `globstar`, `histappend`, `huponexit`, `inherit_errexit`, `interactive_comments`, `lastpipe`, `nocaseglob`, `nocasematch`, `nullglob`, `patsub_replacement`, `progcomp`, `promptvars`, and `sourcepath`, plus `shopt -o` for `set -o` options. Disabled in POSIX mode. |
| `DEBUG` and `RETURN` traps | Supported extension | `trap COMMAND DEBUG` runs before commands and `trap COMMAND RETURN` runs after functions or sourced files in native and `bash` modes. Functions inherit `DEBUG` and `RETURN` traps only when `set -T` (`functrace`) is active. `shopt -s extdebug` also enables `functrace` and `errtrace`. A nonzero `DEBUG` trap then skips the next command. Rejected in POSIX mode. |
| Case continuation | POSIX.1-2024 and extension | `;&` executes the next clause body without testing its pattern and is available in POSIX mode. `;;&` continues testing subsequent patterns and is rejected in POSIX mode. |
| ANSI-C and locale quoting | POSIX.1-2024 and extension | `$'…'` decodes escapes such as `\n`, `\t`, `\e`, `\x41`, `\101`, `\u00e9`, `\U0001F600`, `\'`, and `\cA` in all dialects. The `$` that ends `$$` does not start one, so `$$'x'` is the process ID followed by `x`. `$"…"` performs double-quoted expansion in non-POSIX modes. |
| Brace range strides | Supported extension | Numeric and character ranges accept `{start..end..stride}`. Direction is inferred, and numeric zero padding is preserved. |
| Pattern replacement | Supported extension | `${parameter/pattern/replacement}` uses the leftmost-longest wildcard match. `//` replaces all matches, and `/#` or `/%` anchors one replacement. When `patsub_replacement` is enabled, unquoted `&` expands to the matched text and `\&` emits a literal `&`. Respects `nocasematch`. |
| Programmable completion and bindings | Supported extension | Supports `bind` (including keymap-aware `-x` commands with `READLINE_LINE`, `READLINE_POINT`, and `READLINE_MARK`, Readline functions, multi-key chords, macros, and Readline variables), `complete`, `compgen`, and `compopt` with `COMPREPLY`, `COMP_WORDS`, `COMP_CWORD`, `COMP_LINE`, `COMP_POINT`, `COMP_WORDBREAKS`, `COMP_TYPE`, and `COMP_KEY`. A `-W` word list expands as in Bash, without pathname expansion. `bind -p` and `bind -q` show only the keys that `bind` set. Disabled in POSIX mode. |
| Symbolic `umask` permission copies | Supported in both modes | A source class of `u`, `g`, or `o` supplies the permissions for `=`, `+`, or `-`. For example, `umask g=u` copies the owner's allowed permissions to the group. Later operations use the results of earlier operations in the same operand. |

`for` and `select` require a literal variable name and an unquoted `in` keyword before
an explicit list. Malformed headers such as `for i n 1 2; do ...; done` report a syntax
error with status 2. Omitting the list (`for i; do ...; done`) uses positional parameters;
an explicit empty `for` list runs no iterations. Loop lists use normal word expansion,
including quoted literals and brace ranges with surrounding or following words.

One-line function bodies are recognized by interactive validation, including CJSH's
compact `function sayhello {echo hello}` form. For conventional shell syntax, use
`function sayhello { echo hello; }`; for POSIX scripts, use
`sayhello() { echo hello; }`.

Function headers may put the opening brace on the next line. Function bodies and
command groups support mixed inline and multiline layouts, with quoted and escaped
delimiters preserved as literal text. Syntax-only mode (`-n`) rejects unfinished
function bodies and control-flow blocks.

Interactive validation treats `then`, `do`, `fi`, `done`, and `esac` as control
keywords only where a command can begin. Using those words as arguments, in
quotes, or in comments does not complete an unfinished block.

A scalar parameter such as `${name:-word}` expands its operand only when the operator selects it.
Both dialects allow a line continuation in a scalar assignment name or before its equals sign.
Quoted parts of a default word stay together during field splitting.
In UTF-8 locales, both dialects split fields on whole `IFS` characters.
Quoted `"$*"` joins positional parameters with the first `IFS` character.
In prefix and suffix removal, ANSI-C quotes preserve literal pattern characters.
For example, `"${value%$'b'*}"` removes the shortest suffix that starts with `b`.
With `set -u`, both dialects report an error when prefix or suffix removal reads an unset variable.
Arithmetic expansion follows the same rule. A plain assignment such as `$((x = 3))` skips the previous value and can initialize an unset variable.
In a native string comparison, `[[ $name == "a*" ]]` compares against the two literal characters.
An unquoted `a*` matches a shell pattern.

Both dialects expand substitutions inside arithmetic expressions before calculating the result.
For example, `value=$(( $(printf 6; exit 7) + 1 ))` sets `value` to `7` and returns status 7.
Arithmetic follows the operators, precedence, and integer forms of bash, in both dialects:

- Integers can be decimal, octal with a leading `0`, hexadecimal with `0x`, or `base#digits`
  for bases 2 to 64.
- A variable's value is evaluated as an expression, so `x=1+2; echo $((x*2))` prints `6`.
- `&&`, `||`, and `?:` do not evaluate, or assign in, the operand that they do not use.
- After a number or a group in parentheses, `--` and `++` are a binary sign and a unary sign, so `$((7--3))` is `10`.
  Next to a variable, each is one operator.
- An invalid digit, operator, or operand is an error with status 1, or 2 in POSIX mode.

In a native array literal, `values=(")" "" "two words")` preserves all three elements.

In native and `bash` modes, `${!name}` uses the value of `name` as the name of another parameter.

- The value can be a name, an array element such as `values[i+1]`, a positional parameter, or a special parameter.
- Each parameter operator works on the result, as in `${!name^^}`, `${!name:1:2}`, and `${!name-default}`.
- If `name` does not exist, or its value is not a valid parameter, the expansion is an error.

An indexed array subscript is an arithmetic expression. An associative array subscript is a key.
A key can contain spaces, a tilde prefix, quoted text, and the value of a parameter.
`read`, `printf -v`, `unset`, `test -v`, `${!name}`, and namerefs accept a subscript that comes from a value.
Such a subscript can use parameters and arithmetic. For safety, it cannot run a command, although Bash allows it.

The integer, lowercase, and uppercase attributes apply to each assignment.
Examples are `read`, `printf -v`, `getopts`, and the variable of a `for` or `select` loop.

Both dialects set `PPID` to the parent process ID at shell startup. A subshell retains that value. In `bash` mode, `PPID` is read-only.
`$_` holds the last argument of the previous foreground simple command.
In native and `bash` modes, `~+` expands to `PWD` and `~-` expands to `OLDPWD` when those variables exist.
In `cjsh` and `posix` modes, `RANDOM` and `SECONDS` are ordinary variables.
In `bash` mode, cjsh provides dynamic and compatibility variables:

- `RANDOM` supplies values from 0 through 32767 until assigned.
- `SECONDS`, `EPOCHSECONDS`, and `EPOCHREALTIME` track elapsed and epoch time.
- `BASHPID`, `UID`, `EUID`, `OSTYPE`, `HOSTTYPE`, `MACHTYPE`, `SHELLOPTS`, `BASHOPTS`, `HISTCMD`, `DIRSTACK`, and `BASH_VERSINFO` report runtime state.
- `FUNCNAME`, `BASH_SOURCE`, and `BASH_LINENO` track the active call stack.

In non-POSIX modes, `declare`, `typeset`, and `local` support `-i` (integer), `-l` (lowercase), `-u` (uppercase), `-a`, `-A`, `-n`, `-r`, `-x`, `-g`, and `-p`.
Non-POSIX modes also provide `let`, `mapfile`, `readarray`, `caller`, `logout`, `enable`, `bind`, `complete`, `compgen`, and `compopt`.
`export` supports `-n`, `NAME+=value`, and `NAME=(...)`.
`readonly` supports `-a`, `-A`, `NAME+=value`, and `NAME=(...)`.
`dirs` supports `-c`, `-l`, `-p`, `-v`, `+N`, and `-N`. `pushd` and `popd` support `-n`, `+N`, and `-N`, and print the stack after each change.
`type` supports `-a`, `-f`, `-p`, `-P`, and `-t`.
For a command name with a slash, `command -v` prints an absolute path. In the `bash` dialect, it prints the name as given.
In non-POSIX modes, `declare -p`, `set`, the `@Q`, `@A`, and `@K` transforms, and the `set -x` trace print values in the Bash 5.3 formats.
In the `bash` dialect, `printf %q` escapes with backslashes. The `cjsh` dialect uses single quotes.
`history` supports `-c`, `-d OFFSET`, `-a`, `-w`, `-r`, `-n`, `-s`, and `-p`.
In `bash` mode, `history -d` also accepts a negative offset and a range, such as `-d -1` and `-d 2-4`.
An interactive shell saves each line at once. There, `-a` and `-n` do not accept a file.
`hash` supports `-r`, `-d`, `-l`, `-p PATHNAME`, and `-t`.
`printf` supports `%(fmt)T` date formatting in non-POSIX modes.
`read` supports `-N` and `-s` in non-POSIX modes.
`read` accepts `-e`, but the terminal supplies the line editing.
`read` ignores `-i` as Bash does without `-e` or without a terminal. With both, `read` reports an error.
`kill -L` prints a numbered signal table.
`help [BUILTIN ...]` displays usage for named builtins.
`set -o vi` and `set -o emacs` toggle Vi and Emacs line-editing modes.
`set -P` enables physical directory tracking for `cd` and `pwd`.
`set -T` enables `DEBUG` and `RETURN` trap inheritance in functions.
`set +o` prints reusable commands to restore shell options.
`GLOBIGNORE` filters pathname expansion matches in non-POSIX modes.
While `GLOBIGNORE` has a value, a pattern also matches hidden files. The removal of `GLOBIGNORE` turns `dotglob` off.
The `time` keyword measures a pipeline or a compound command, and `TIMEFORMAT` sets the format of its report.
In non-POSIX modes, cjsh sets the shell options from `SHELLOPTS` in the environment when it starts.
When a signal ends a foreground command, cjsh prints the name of the signal on standard error, as Bash and dash do.
`SIGINT` and `SIGPIPE` give no message.
cjsh ignores NUL bytes in a script, in standard input, and in a sourced file.
When the environment has no `PATH`, cjsh sets the shell variable `PATH` to the default path of the system, as bash and dash do.
cjsh does not export this value. An empty `PATH` from the environment stays empty.
`PROMPT_DIRTRIM` trims leading path segments in `\w` prompt escapes.
`shopt -s lastpipe` runs the last stage of a non-job-control pipeline in the current shell.

In both dialects, `eval` and `unset` succeed with no operands. They accept `--` before their operands.
The `shift`, `return`, and `exit` builtins accept `--` before an optional numeric operand.
Both dialects accept `. -- FILE [ARG ...]`. Native mode also accepts `source -- FILE [ARG ...]`.
Omitting the filename gives status 2.
Use `printf -- FORMAT` to end option parsing. The `%c` conversion writes the first byte of its operand, as POSIX requires. For a multibyte character, `%c` writes only the first byte, as dash, Bash, and zsh do. An empty or absent operand gives a null byte, as in dash, Bash, ksh, and zsh.
In a `printf` format, `\c` is text, as in Bash and dash. Only a `%b` operand stops the output with `\c`. A `%b` operand keeps `\"` as two characters.
`printf %b` accepts flags, field width, and precision. Width and precision apply to the decoded bytes, including embedded NUL bytes, and `\c` stops output after the padded field.
`printf` accepts one to four hex digits for `\u`, one to eight hex digits for `\U`, and `\E` as ESC.
`alias -p` prints all aliases in reusable form, ignores operands, and returns status 0.
In a deleted directory, `pwd -P` writes an error to standard error and returns status 1. Without `--posix`, `pwd` and `pwd -L` print the last known path and return status 0. In POSIX mode, `pwd`, `pwd -L`, and `pwd -P` all fail with status 1.
`mapfile -C` runs its callback before it assigns the array element.
`declare -fx` exports functions and returns status 0.
`type` without a name prints nothing and gives status 0, as in Bash and dash.
For `%s`, `printf` ignores the `0` flag and pads the field with spaces.
For numeric conversions, `printf` treats a lone single or double quote as zero.
Numbered arguments can supply both width and precision. For example, `printf '[%3$*1$.*2$s]' 6 2 abcdef` prints `[    ab]`.

In both dialects, `read -d` accepts a single-byte delimiter. An empty delimiter argument selects the NUL byte.
For example, `IFS= read -r -d '' path` reads one NUL-terminated pathname, including any embedded newlines.
When you omit the variable name and the `-a` option, `read` assigns the record to `REPLY` without field splitting.
Native and Bash modes accept array elements as targets, as in `read 'values[1]'`.
In native mode, `read -n` stops at the delimiter or the input limit.
It counts escaped input once and excludes backslash-newline pairs, unless you use `-r`.
In native mode, `read -t 0` checks whether input or EOF is ready.
It leaves the input and destination variables untouched.
At end of input, `read` assigns the partial record and returns status 1.
It discards an unpaired trailing backslash unless `-r` is active.

`set -` disables tracing and verbose mode. Operands after `set -` replace the positional parameters.
`set -v` writes each line of shell input to standard error when the shell reads the line.
The lines include comments, blank lines, and the lines of a here-document.
The shell writes the text of a function or of a compound command one time.
In the `bash` dialect, the shell also writes the text that `eval` reads and the text of a trap action, as Bash does.
`set -x` writes one trace line for a command that `command` runs.
In non-POSIX modes, `set -x` also traces each evaluated term of `[[ ]]`, each arithmetic command, and the head of `for`, `select`, and `case`.
The format is that of Bash 5.3. In POSIX mode, these heads have no trace line, as in dash.
`$-` contains `s` when the shell reads its commands from standard input.
When standard input has the `O_NONBLOCK` flag, the shell removes the flag and waits for data, as dash, Bash, ksh, yash, and zsh do.
`read` and `mapfile` do the same for their input descriptor.
`wait 0` returns status 127, because no process has the ID 0.
In POSIX mode, `test` and `[` apply the collation order of the locale to the `<` and `>` operators. The other dialects apply the byte order, as Bash does outside POSIX mode.
`unset -f` accepts each function name. A name that no function has is not an error.
With `-f` and `-v` together, `unset` applies the last option in POSIX mode. The other dialects report an error with status 1, as Bash does.
`unset LINENO` removes the special meaning of `LINENO`. A later assignment makes an ordinary variable.
`kill -l 130` prints `INT`. Use `--` to end option parsing in `kill`.
`jobs` prints nothing when no jobs exist. `export NAME` can export a readonly variable.
`jobs` and each job notice show a simple command as the user gave it, such as `sleep $x > /dev/null`. The text does not show the expanded words. Only the `bash` dialect also shows the text of a here-document.
In POSIX mode and the `bash` dialect, an interactive shell prints `[1] 1234` for a new background job, as POSIX requires. The number after the job number is the value of `$!`.
In these two modes, the notice for a job that ended or stopped has the format of the `jobs` line, such as `[1] + Done sleep 1` in POSIX mode.
The `cjsh` dialect adds the command name to the first notice and keeps its own format for the other notices.

## Script error rules

A runtime diagnostic identifies the input and the command's line. Lines start at one.
For sourced files, the location uses the source path. For `eval`, lines count from the start of its argument.

A non-interactive shell stops a script after the errors that stop it in bash 5.3.
In `--posix` mode, it stops after the errors that stop it in dash. These rules apply
to `-c` strings, script files, and scripts on standard input.

An interactive shell continues after these errors, with one exception.
In `--posix` mode and in the `bash` dialect, `set -e` also ends an interactive shell after a command fails.
dash and Bash do the same.

| Error | Native exit status | `--posix` exit status |
| --- | --- | --- |
| A command fails while `set -e` (`errexit`) is on | The status of the command | The status of the command |
| An unset parameter while `set -u` (`nounset`) is on | 127 for `-c`, 1 for files and stdin | 2 |
| `${name?word}` with an unset `name` | 127 for `-c`, 1 for files and stdin | 2 |
| A syntax error | 2 | 2 |
| An error in `$((expression))`, such as a division by zero | The shell skips the rest of the line with status 1. The script continues. | 2 |
| An invalid `${...}` expression | The shell skips the rest of the line with status 1. The script continues. | 2 |
| An invalid parameter name in `${!name}` | The shell skips the rest of the line with status 1. The script continues. | Not available |
| An unknown transformation, such as `${name@Z}` | 1 | Not available |
| `break` or `continue` with a count that is not a number | 2 | 1 |
| `break` or `continue` with a count less than 1 | The loops end with status 1. The script continues. | 2 |

In the `bash` dialect, an error that skips the rest of the line gives status 1.
An arithmetic error in an array subscript, or in a value for an integer variable, also skips the rest of the line.
Such an error does not run the `ERR` trap. After an arithmetic error, the script continues even with `set -e`.
An error in `((expression))`, `let`, or `[[ ... ]]` only gives that command status 1.
In the `bash` dialect, a command runs without a prefix assignment to a readonly variable. In the other dialects, the command does not run.

If `x` is unset, `${x?boom:137}` reports `x: boom:137` in both dialects.
The colon and digits belong to the error message.

If a redirection on a foreground brace group fails, the shell skips the group and returns status 1.
During interactive startup, Ctrl-C in a command substitution also cancels the enclosing command and its redirections.
When SIGINT interrupts a command under `cjsh -i` with redirected standard input,
the shell resumes at the next complete command.
An interactive POSIX shell ignores untrapped TERM. An interactive native shell exits on untrapped TERM.
When untrapped TERM or HUP terminates the shell, it also cancels active command and process substitutions.
Without a controlling terminal, the shell also signals the substitution's process group, including background jobs and external grandchildren.
With a controlling terminal, foreground commands share terminal input and Ctrl-C with the surrounding pipeline.
With job control, the terminal sends Ctrl-C to the foreground job only.
A script with `set -m` that does not trap or ignore `SIGINT` then ends too, as in dash, Bash, and ksh.
For a pipeline, the last command counts, as in dash. Bash also ends the script when `SIGINT` ends a different command of the pipeline.
The same rule applies to a job that `fg` waits for.
The `SIGINT` trap action does not run in that case, because the shell did not receive the signal.
After a trapped or ignored `SIGINT`, the commands that follow continue.
An interactive shell that traps or ignores `SIGINT` runs the rest of the line after Ctrl-C ends the foreground job, as in Bash.
Ctrl-C at the prompt sets `$?` to 130, as in dash, Bash, and zsh.
The `INT` trap action runs then, as in dash, Bash, ksh, and zsh.
A trapped signal interrupts `wait`. The status is 128 plus the signal number.
A signal that arrives while a trap action runs starts its action in that action, as in dash and Bash.
As in Bash, `WINCH` and `CHLD` do not start their action again in that action.
dash and Bash crash when trap actions nest without end. cjsh stops the script with an error.
Pending trap actions run in signal number order, as in dash and Bash.
A `CHLD` trap action runs one time after one or more child processes end.
A builtin in a command substitution can run without a child process and then starts no `CHLD` action.
The shell keeps its `SIGCHLD` handler when a script ignores or resets `CHLD`, so the shell can still wait for child processes.
In POSIX mode, a pending `CHLD` action stops `wait` with status 128 plus the signal number when `wait` must wait longer, as in dash.
In the other dialects, the `CHLD` action runs and `wait` continues, as in Bash.
A directory of `PATH` with the name of a command is not a command. The status is 127, as in dash and Bash.
A command that the system finds but cannot start gives status 126, as in dash and Bash. An example is an argument list that is too long.
A path that the system cannot resolve gives status 127, as in dash and zsh. Examples are a path through a file, a loop of symbolic links, and a name that is too long. Bash gives status 126 for these paths.
`exec` gives the same status as a simple command for each of these errors.
`wait` handles its operands in order, and the last operand sets the status.
Without operands, `wait` in a subshell ignores the jobs of the parent shell and returns status 0.
`fg` and `bg` in a subshell fail for a job of the parent shell.
A command substitution reports the `monitor` option of the shell in `$-`, `set -o`, and `set +o`.
A bad operand gives status 2, or 1 in the `bash` dialect, and `wait` continues with the next operand.
In POSIX mode, `wait` stops at an operand that is not a number or a job ID.

In both dialects, a non-interactive shell keeps the inherited action for untrapped `SIGTSTP`.
With the default action, `SIGTSTP` suspends the shell unless its process group is orphaned.
Use `SIGSTOP` to suspend a shell in an orphaned process group.

The shell reads and runs one complete command at a time, as bash and dash do. A
complete command ends at a newline that is not inside a quote, a substitution, or a
compound command. The complete commands before a syntax error run. No part of the
complete command that has the error runs, and the error then stops the script.

A command substitution or a subshell stops only itself. An interactive shell does not
exit after these errors. It stops the current command line and shows a new prompt.
For the two parameter errors above, the child exits with status 1 in native mode and 2
in `--posix` mode.

A subshell of an interactive shell follows the rules for a non-interactive shell, as POSIX requires.
An error that ends a non-interactive shell ends that subshell, and the interactive shell continues.
In `--posix` mode, an interactive shell also stops the command line after an assignment to a readonly variable or an error in `$((expression))`.
The status is 2. dash, Bash, ksh, yash, and zsh stop the line too.
After an error in a special builtin, an interactive `--posix` shell continues the line, as Bash does. dash stops the line.
An error that stops the line keeps its status. A leading `!` does not change it.

`exit` asks for confirmation only in an interactive top-level shell.
A native or `bash` shell asks when it has a running job or a stopped job.
A POSIX shell asks only when it has a stopped job, as dash, Bash, ksh, and yash do.
A second `exit` directly after the warning ends the shell.
Scripts and subshells exit immediately.

In `--posix` mode, an error in a special builtin ends a non-interactive shell, as in dash.
A syntax error in `eval`, or in a file that `.` reads, ends the shell with status 2.
The `command` prefix removes this exit. After `command eval 'if'`, the status is 2 and the script continues.
When the operand of `.` is a directory, the status is 1 and the script continues, as in `bash --posix`.
After `command break` or `command continue` with an invalid count, the script and the loop continue, as in dash.
In POSIX mode, `set` with an invalid option and `exit` with more than one operand give status 2.
An invalid `trap` option also ends a non-interactive POSIX shell with status 2. The shell continues after an action without a condition (status 2), as dash does, and after an invalid condition name (status 1).
In POSIX mode, a pattern removal such as `${@%pattern}` applies to each positional parameter, as in Bash, ksh, and yash.
A test such as `"${@:-word}"` gives one field for each positional parameter, as in dash and Bash.
In POSIX mode, a command with a name does its redirections before the shell expands its prefix assignments, as in dash, ksh, yash, and zsh. A command substitution in an assignment sees the files and the descriptors of those redirections. The error for a readonly name goes to the error stream that those redirections set. Bash and the other dialects expand the assignments first.
An assignment to a readonly variable also ends a non-interactive POSIX shell with status 2, as in dash and yash.
In POSIX mode, `hash` without operands prints one path name on each line, as dash and yash do. An empty table prints nothing.
In POSIX mode, `read` gives status 1 only for the end of input. An invalid name or a readonly variable gives status 2.

When you invoke a `.cjsh` script as a command, CJSH passes the command arguments
to a new shell. The script can exit without ending the caller. The command name must
contain a `/`, such as `./setup.cjsh`. Like other shells, CJSH does not run a file
from the current directory for a bare name such as `setup.cjsh`. A script without
the `.cjsh` extension runs in CJSH only when its `#!` line names `cjsh` as the
interpreter, directly or through `env`.

`fc` reads, edits, and replays history only in an interactive shell.
In non-POSIX modes, its explicit `-c` and `--command` forms remain available in non-interactive shells.
POSIX mode rejects `-c` and `--command`.
A negative history number counts back from the current entry. Use `fc -e -` to replay without an editor.
`command -v` reports functions, aliases, builtins, keywords, and executable paths.
In POSIX mode, `command -V` identifies a special builtin as a `special shell builtin`.
POSIX mode does not have the extension builtins, such as `history`, `shopt`, and `pushd`.
There, such a name runs an external command. Without one, the status is 127.
In POSIX mode, special builtins such as `eval` take precedence over functions with the same name.
In native mode, the function takes precedence. Both modes prefer functions over regular builtins.
`cjsh --posix -n` rejects function definitions that use a special builtin name.
`getopts` sets the result to `?` for an invalid option and allows the option loop to continue.
At the end of options, `getopts` returns status 1, sets the result to `?`, and unsets `OPTARG`.

`test` and `[` compare file modification times in both dialects. Native `[[` uses the same rules.
If only one path resolves to a file, `-nt` and `-ot` treat that file as newer.
If neither path resolves, both comparisons return false.

In both dialects, `cd` uses the current value of `HOME` when you omit the directory. `cd -` uses the current value of `OLDPWD`.
`cd ""` rejects the empty directory operand and normally returns status 1.
With `cd -Pe`, status 1 means the directory changed but cjsh could not determine its physical pathname.
Other errors under `cd -Pe` return status 2. The last `-L` or `-P` option selects the directory mode.
`pwd` prints the directory that `cd` set. An assignment to `PWD` does not change the output.
At startup, the shell takes `PWD` from the environment only when the value is an absolute path of the current directory without a `.` or `..` component. For each other value, the shell sets `PWD` to the physical path, as POSIX requires.
In both dialects, `command exec >file` redirects subsequent commands in the same shell.

In non-POSIX modes, cjsh expands a redirection target as Bash does, with word splitting and globs.
The result must be one word. Another count gives `WORD: ambiguous redirect` and status 1.
In the `cjsh` dialect, a glob that matches more than one path stays as text, and the pattern is the file name.
A descriptor that a redirection duplicates onto itself, such as `3>&3`, stays as it is. This is not an error for a closed descriptor.
A here-string does not split its text or expand globs in it.
POSIX mode does not split a redirection target or expand globs in it.

In POSIX mode, `cmd &> file` means `cmd &` and then `> file`, as in dash and yash.
The command runs in the background with the standard output of the shell, and the file is empty.
`cmd &>> file` means `cmd &` and then `>> file`. The shell gives no message for either form.
Bash with `--posix` still writes the output and the errors of the command to the file.
In a portable script, use `cmd > file 2>&1`. `cjsh --posix -n` reports `&>` and `&>>`.

Pathname expansion keeps the slashes of the pattern, as dash and zsh do. The pattern `d//e*` gives `d//e1`.
The last component of a pattern needs only read permission for its directory.
A last component without a pattern character, or a slash after the last component, needs the file to exist.
A symbolic link whose target does not exist is a match. With a slash after the link, it is not a match.
With `globstar`, `**` does not go below a symbolic link to a directory.
After a directory prefix, the link itself is a match, as in bash.

In POSIX mode and the `bash` dialect, cjsh expands aliases in the text of each complete command before it parses the command.
An alias value can supply a reserved word such as `do` or `in`, the end of a `case` item, or the start of a here-document.
A value that ends in a blank makes cjsh check the next word for an alias.
cjsh does not replace a `case` pattern or a number before a redirection operator, and it keeps the lines of a here-document.
That expansion does not include the body of a command substitution.
cjsh reads the body again when the body runs, and the aliases of that time apply.
Bash in default mode, ksh, and yash in POSIX mode do the same. dash and Bash in POSIX mode expand the aliases of a body with its command.
A function body thus keeps the aliases of the function definition, but its command substitutions do not.
POSIX finds the end of a command substitution in double quotes without alias replacement. cjsh does this for each command substitution.
The native dialect expands the aliases of a pipeline, with its command substitutions, when the pipeline runs. An alias value cannot start a here-document there.

An alias value can start with another alias in each dialect.
A reserved word in its position is not an alias in any dialect. Bash in default mode replaces it.
An alias does not apply in its own value. In the native dialect, this rule includes the command substitutions of the value.
In POSIX mode and the `bash` dialect, an alias can run again in a command substitution of its own value. Bash, ksh, and yash start processes without end there.
cjsh stops after 128 levels and reports `alias: maximum nesting depth exceeded`.

`alias` rejects a name that has a blank, a quote character, `$`, a backquote, a backslash, or an operator character.
The `bash` dialect also rejects `/`, as Bash does.
In POSIX mode and the `bash` dialect, `unalias -a` ignores its operands, as in dash and Bash. The native dialect reports them.

A command substitution in a downstream pipeline stage can read the output of the preceding stage.
For example, `printf hello | printf '%s' "$(cat)"` prints `hello`.
A command substitution removes only the final newlines of the output. A final carriage return stays.
A backslash at the end of the input is a literal backslash, as in Bash and dash.

In both dialects, a pipeline stage that runs `exit N` supplies status N to the pipeline.
For example, `true | exit 7` returns 7 and the surrounding shell can continue.
In POSIX mode, `case` expands a leading unquoted tilde in the subject and each tested pattern.
Pattern characters from the home directory match literally.
In non-POSIX modes, `~+` and `~-` give `PWD` and `OLDPWD`. `~N`, `~+N`, and `~-N` give an entry of the directory stack.
In an assignment value, a tilde starts a tilde prefix only at the start of the value or after an unquoted colon.
A tilde that follows an expansion stays a tilde, also when the expansion gives no text: `a=${empty}~` assigns `~`.
The native dialect ends a tilde prefix at an escaped slash, so `~\/x` is a path below the home directory. POSIX mode and the `bash` dialect keep `~/x`.

`export`, `readonly`, `local`, `declare`, and `typeset` expand each `NAME=value` operand as an assignment.
The value gets no field splitting and no pathname expansion, and a tilde expands after the `=` and after each colon.
`alias` expands its `NAME=value` operands in the same way, as dash and Bash do.
`command` keeps these rules for the utility that it runs. In the `bash` dialect, the name of the utility must be the first word, as in Bash.
An operand of an ordinary utility gets field splitting: `command printf '%s\n' a=$v` prints one line for each field.

`cd` keeps exactly two leading slashes of a logical path, as POSIX requires. `cd //usr` sets `PWD` to `//usr`, and `cd ///usr` sets it to `/usr`.
A quoted `~` operand of `cd` names a directory with that name. In POSIX mode and the `bash` dialect, `cd -- -/sub` names the directory `-/sub`. In the native dialect, `-/sub` is a path below the previous directory.
`umask` accepts an octal mode of one to four digits. The `bash` dialect prints the new mask for `umask -S MODE`, as Bash does.

History expansion uses the shell grammar inside backquotes.
In `` echo `ls # it's` !! ``, the apostrophe belongs to the comment, and cjsh expands the final `!!`.
An unmatched apostrophe inside backquotes also leaves later history events active.
For example, cjsh expands both events in `` echo `echo it's !!` z !! ``.
Bash 5.3 leaves both example lines unchanged during interactive history expansion.

### ERR trap

The native dialect supports `trap COMMAND ERR` with bash semantics. The ERR trap runs
after a command returns a nonzero status, in the cases where `set -e` would stop the
script. It does not run for these commands:

- the condition of `if`, `while`, or `until`
- a command in a `&&` or `||` list, except the last command
- a command after `!`

The trap sees the failed status in `$?`. Functions, command substitutions, and subshells
inherit the ERR trap only when `set -E` (`set -o errtrace`) is on.

`--posix` mode rejects `trap COMMAND ERR` with the message `ERR: bad trap` and status 1,
as dash does. The script continues. `--posix` mode also rejects `set -E` and
`set -o errtrace`. When `set` rejects an option, it changes no options.

## Experimental Bash dialect

Use `cjsh --dialect bash script` for experimental support for GNU Bash 5.3 scripts.
All dialects share the cjsh parser, executor, and builtins.

- The default dialect is `cjsh`. The invocation names `sh` and `bash` select `posix` and `bash`, respectively.
- The last `--dialect NAME` or `--posix` flag wins. The alias `sh` selects `posix`. The status command prints `posix` for either name.
- `cjshopt dialect bash` changes the dialect for the next command that cjsh parses. A switch preserves explicit shell options and reads no startup files.
- Subshells and command substitutions inherit the dialect. Their changes stay local.

The `bash` dialect disables automatic and smart `cd`, extension dispatch, `huponexit`, and `extglob` by default.
It also disables alias expansion by default in scripts. Only POSIX mode sets `POSIXLY_CORRECT`.

`PIPESTATUS` holds an indexed array in `bash` and a space-separated string in `cjsh`.
Command substitutions clear `errexit` unless you run `shopt -s inherit_errexit` in `bash`.
The `bash` dialect rejects cjsh's errexit severity options and the `&^` and `&^!` operators.

cjsh keeps its own startup files. It ignores Bash shebangs for dialect selection and does not read `.bashrc`, `.bash_profile`, or `BASH_ENV`.
In `bash` mode, cjsh populates `BASH_VERSINFO` for version checks such as `fzf --bash`, while leaving `BASH_VERSION` and `BASH` unset so scripts can distinguish cjsh from GNU Bash when required.
The `bash` dialect disables builtin `--help` interception, enables `patsub_replacement` by default, and bridges `bind -x`, `complete`, and `compgen` to the cjsh editor and completion engine.

### Bash prompt and directory tools

Start an interactive shell with `cjsh --dialect bash`. Use one prompt renderer per session.
For Starship and zoxide, add this block to `~/.cjshrc`.

```bash
if [[ $(cjshopt dialect status) == bash ]]; then
    eval "$(starship init bash)"
    eval "$(zoxide init bash)"
fi
```

For Oh My Posh, replace the Starship line with `eval "$(oh-my-posh init bash)"`.
Use `--config` to select a local theme. Keep zoxide last.
Only use initialization commands from tools you trust.

- `PROMPT_COMMAND` accepts a command string or an indexed array. Each array entry sees the last command status.
- `PS0` supports shell substitutions before each command. cjsh ignores the initial value from the parent environment.
- `PS1` and `PS2` accept a single function call such as `PS1='$(render)'`. cjsh treats the function output as data.
- `shopt -u promptvars` disables these prompt substitutions. `${value@P}` decodes prompt escapes.
- `shopt -u checkwinsize` disables the size check before each prompt. Resize signals still update the terminal size.
- `RANDOM` supplies values from 0 through 32767 by default. Assignments store ordinary values and do not seed a generator.

## Configuration

Language options use `shopt`; editor configuration and dialect selection use `cjshopt`:

```bash
shopt -s extglob
shopt -u extglob
shopt -p extglob
cjshopt dialect posix
cjshopt dialect status
cjshopt dialect cjsh
```

Add the desired command to `~/.cjshrc` to apply it to future interactive sessions.

## Variable scope

In the native dialect, `local` uses dynamic scope, as in Bash. A function can read
and change a caller's local variables. A new local declaration hides a variable of
the same name until the declaring function returns.

POSIX does not define `local`, but dash, `bash --posix`, and many `sh` scripts use it.
In POSIX mode, `local NAME` and `local NAME=VALUE` work in a function as in the native dialect:

- `local NAME` without a value makes the variable unset, as in Bash. In dash, the variable keeps the value of the caller.
- Outside a function, `local` gives an error and status 1, and the script continues, as in Bash. dash ends the script.
- POSIX mode rejects the options of `local`, `NAME+=VALUE`, and array operands. `cjsh --posix -n` reports an option.
  `declare` and `typeset` stay disabled.

No cjsh dialect supports `local -`. In dash and Bash 5.3, that form restores the `set` options when the function returns.

`readonly` in a function marks the local variable if one with that name is visible. The mark ends with the function
that declared the variable. Without a local variable, `readonly` marks the global variable.

## Known boundaries

- [`--posix`](../how-to/scripting.md#strict-posix-mode) targets POSIX.1-2024, with explicit extension restrictions and dedicated mode tests. It is not a standards certification.
- Only one coprocess connection is retained by the parent shell at a time. Starting another
  coprocess closes the parent's previous coprocess descriptors.
- Associative-array enumeration is deterministic and key-sorted in CJSH. Scripts should not depend
  on Bash or Zsh producing the same enumeration order.
- Assigning `"${map[*]}"` to a variable preserves separators for empty associative-array values.
- `PIPESTATUS` is a space-separated string in native `cjsh` mode and an indexed array in `bash` mode.
- Native `cjsh` enables `expand_aliases` in non-interactive scripts. The `bash` dialect disables it in scripts by default.
- The `shopt` registry supports a broad subset of Bash options. Unknown options fail.
- CJSH bridges `bind -x`, `complete`, and `compgen` to the cjsh editor and completion engine alongside native `cjshopt` and `cjsh-widget`.
- Native `printf -v NAME` assigns formatted text to a scalar or array element. Native `read -a NAME` assigns fields to an indexed array.
- Zsh-only parameter modifiers, glob qualifiers, option dialect, modules, and completion language
  are outside the supported extensions listed above.

For maximally portable scripts, continue to target POSIX `sh` syntax and test with `cjsh --posix`.
