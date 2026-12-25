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

CJSH is a POSIX-focused shell with native extensions. It does not claim formal
POSIX certification or Bash/Zsh emulation. This inventory
is the source of truth for the extensions that are intentionally supported.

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
| Parameter extensions | Supported extension | Supports substrings `${var:off:len}`, case modification `${var^}`/`${var^^}`/`${var,}`/`${var,,}`, transformations `${var@Q}`, `${var@P}`, `${var@a}`, `${var@u}`, `${var@U}`, `${var@L}`, `${var@E}`, `${var@A}`, `${var@K}`, and `${var@k}`, indirect expansion `${!var}` and `${!prefix@}`/`${!prefix*}`, and array-wide forms. Disabled in POSIX mode. |
| Named file descriptors | Supported extension | Supports `{fd}>file`, `{fd}<file`, and `{fd}>&-` to allocate and close descriptors `>= 10` dynamically. Disabled in POSIX mode. |
| No-fork command substitution | Supported extension | Supports `$(< file)`, `${ cmd; }`, and `${| cmd; }` without forking a subshell. Disabled in POSIX mode. |
| `shopt` options | Supported extension | Supports `assoc_expand_once`, `autocd`, `cdspell`, `checkwinsize`, `cmdhist`, `dotglob`, `expand_aliases`, `extdebug`, `extglob`, `failglob`, `globasciiranges`, `globskipdots`, `globstar`, `histappend`, `huponexit`, `inherit_errexit`, `interactive_comments`, `lastpipe`, `nocaseglob`, `nocasematch`, `nullglob`, `patsub_replacement`, `progcomp`, `promptvars`, and `sourcepath`, plus `shopt -o` for `set -o` options. Disabled in POSIX mode. |
| `DEBUG` and `RETURN` traps | Supported extension | `trap COMMAND DEBUG` runs before commands and `trap COMMAND RETURN` runs after functions or sourced files in native and `bash` modes. Functions inherit `DEBUG` and `RETURN` traps only when `set -T` (`functrace`) is active. With `shopt -s extdebug`, a nonzero `DEBUG` trap skips the next command. Rejected in POSIX mode. |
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
- An invalid digit, operator, or operand is an error with status 2.
In a native array literal, `values=(")" "" "two words")` preserves all three elements.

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
`dirs` supports `-c`, `-l`, `-p`, `-v`, `+N`, and `-N`. `pushd` and `popd` support `-n`, `+N`, and `-N`.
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
`PROMPT_DIRTRIM` trims leading path segments in `\w` prompt escapes.
`shopt -s lastpipe` runs the last stage of a non-job-control pipeline in the current shell.

In both dialects, `eval` and `unset` succeed with no operands. They accept `--` before their operands.
The `shift`, `return`, and `exit` builtins accept `--` before an optional numeric operand.
Both dialects accept `. -- FILE [ARG ...]`. Native mode also accepts `source -- FILE [ARG ...]`.
Omitting the filename gives status 2.
Use `printf -- FORMAT` to end option parsing. The `%c` conversion prints the first character of its operand.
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
`kill -l 130` prints `INT`. Use `--` to end option parsing in `kill`.
`jobs` prints nothing when no jobs exist. `export NAME` can export a readonly variable.

## Script error rules

A runtime diagnostic identifies the input and the command's line. Lines start at one.
For sourced files, the location uses the source path. For `eval`, lines count from the start of its argument.

A non-interactive shell stops a script after the errors that stop it in bash 5.3.
In `--posix` mode, it stops after the errors that stop it in dash. These rules apply
to `-c` strings, script files, and scripts on standard input.

| Error | Native exit status | `--posix` exit status |
| --- | --- | --- |
| A command fails while `set -e` (`errexit`) is on | The status of the command | The status of the command |
| An unset parameter while `set -u` (`nounset`) is on | 127 for `-c`, 1 for files and stdin | 2 |
| `${name?word}` with an unset `name` | 127 for `-c`, 1 for files and stdin | 2 |
| A syntax error | 2 | 2 |
| `break` or `continue` with a count that is not a number | 2 | 1 |
| `break` or `continue` with a count less than 1 | The loops end with status 1. The script continues. | 2 |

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
A trapped signal interrupts `wait`. The status is 128 plus the signal number.

In both dialects, a non-interactive shell keeps the inherited action for untrapped `SIGTSTP`.
With the default action, `SIGTSTP` suspends the shell unless its process group is orphaned.
Use `SIGSTOP` to suspend a shell in an orphaned process group.

The shell reads and runs one complete command at a time, as bash and dash do. A
complete command ends at a newline that is not inside a quote, a substitution, or a
compound command. The commands before a syntax error run, and the error then stops
the script.

A command substitution or a subshell stops only itself. An interactive shell does not
exit after these errors. It stops the current command line and shows a new prompt.
For the two parameter errors above, the child exits with status 1 in native mode and 2
in `--posix` mode.

`exit` asks for confirmation only in an interactive top-level native or `bash` shell.
Interactive POSIX shells, scripts, and subshells exit immediately even when background jobs run.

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
In both dialects, `command exec >file` redirects subsequent commands in the same shell.
A command substitution in a downstream pipeline stage can read the output of the preceding stage.
For example, `printf hello | printf '%s' "$(cat)"` prints `hello`.

In both dialects, a pipeline stage that runs `exit N` supplies status N to the pipeline.
For example, `true | exit 7` returns 7 and the surrounding shell can continue.
In POSIX mode, `case` expands a leading unquoted tilde in the subject and each tested pattern.
Pattern characters from the home directory match literally.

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
