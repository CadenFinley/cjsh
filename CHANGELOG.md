<!--
  CHANGELOG.md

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

# Changelog

Notable changes to cjsh are recorded in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/).
Version labels follow the repository's tags; historical releases do not strictly adhere to
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

Historical entries are reconstructed from tagged history. Dates use the release publication
date where available and the tag date otherwise, in the tag's local time zone.

## [Unreleased]

### Added

- Support Bash initialization scripts for Starship, Oh My Posh, and zoxide in the experimental `bash` dialect.
- Add the experimental `bash` dialect for GNU Bash 5.3 scripts. Select it with `--dialect bash`, `cjshopt dialect bash`, or the invocation name `bash`. The `sh` alias selects `posix`.
- Add the opt-in `vi` key binding profile for modal Vi editing with insert and normal modes. The `emacs` and `vim` profiles keep their existing behavior.
- Measure a compound command or a whole pipeline with the `time` keyword: a group, a subshell, a loop, or a function call. `time` gave an error for a compound command.
- Format the `time` report with `TIMEFORMAT`, as Bash does.

### Changed

- Move the shell to [cjshell/cjsh](https://github.com/cjshell/cjsh) and the documentation to [cjshell.github.io/cjsh](https://cjshell.github.io/cjsh/).
- Compile through `ccache` when it is installed. Worktrees of the same commit share cache entries. Set `CJSH_USE_CCACHE=OFF` to compile without it.
- Apply an ad hoc signature to every architecture in macOS builds of `cjsh`, including the Intel slice of Universal2.
- Reduce interactive startup, Enter submission, history navigation, and fuzzy search latency with single-read history parsing, arena storage, zero-copy snapshots, and safe append-or-rewrite persistence.
- Reuse Isocline's in-memory history cache and a flat `PATH` executable index to reduce first-keystroke latency during interactive editing.
- Start side-effect-free external pipeline stages with `posix_spawn` in non-interactive shells to reduce pipeline overhead.
- Run at most one prompt Git status check at a time. In a large repository, prompts that appear during a slow check wait for it, and then one check runs for the newest prompt.
- Write each `set -x` trace line to standard error in one write. Tracing costs fewer instructions, and concurrent tracers no longer split lines in a shared file.

- Run small `$(echo ...)` and `$(printf ...)` substitutions in the shell process instead of a forked child. Backquote substitutions still fork.
- Start one external command in `$(...)` without a fork of the shell when the shell has job control or a controlling terminal. Without both, the shell still forks. Backquote substitutions still fork.
- Run a background or pipeline `( ... )` stage in its own forked child. It no longer forks a second time.
- Load only the `LC_CTYPE`, `LC_COLLATE`, `LC_NUMERIC`, and `LC_TIME` locale categories at startup.
- Match ASCII text against `case` and other patterns without `fnmatch` in a UTF-8 locale when the pattern has no bracket expression.
- Skip the process environment scan on assignment to a name that was never in the environment.
- Start simple external commands in non-interactive Linux shells with `posix_spawn`, as on macOS, instead of `fork` and `exec`.
- Link `libstdc++` and `libgcc` statically in Linux release builds. Startup takes about half the time.
- Read and write shell variables with fewer lookups. The parser no longer keeps its own copy of every variable.
- Evaluate `$((name + 1))` and other one-operator expressions of names and decimal numbers without the full arithmetic parser.
- Run a single `name=value` assignment, and expand a word that is only `$name` or `"$name"`, without the general expansion path.
- Pause `cjshopt prompt-refresh` while the terminal reports that cjsh does not have focus. In tmux, set `focus-events on` so that only the active pane refreshes.
- Print values in the Bash 5.3 formats in the `cjsh` and `bash` dialects. `declare -p` prints `declare -- name="value"` and `declare -a name=([0]="a" [1]="b")`. `set`, `${name@Q}`, `${name@A}`, `${name@K}`, and the `set -x` trace quote a value as Bash does. In the `bash` dialect, `printf %q` escapes with backslashes. POSIX mode keeps its formats.
- Print the directory stack after each `pushd` and `popd` change, as Bash and zsh do. `pushd +N` and `pushd -N` turn the stack. `popd +N` and `popd -N` remove one entry.
- Follow the Bash lookup order in `type`: alias, keyword, function, builtin, then file. `type -p` prints only a path, `type -P` searches only `PATH`, `type -f` skips functions, and `type -a` lists each `PATH` match. In POSIX mode, `type` names a special builtin as `a special shell builtin`.
- List traps in the Bash order: `EXIT`, the signals by number, then `DEBUG`, `ERR`, and `RETURN`.
- In the `bash` dialect, repeat the first character of `PS4` in the trace for each `eval`, `source`, and command substitution level. In the `bash` dialect, `command -v` returns 0 when it finds one of its names.
- Return status 2 from `shift` and `history` for an operand that is not a number, and from `eval` for an option. `wait` returns 2 for a bad operand, and 1 in the `bash` dialect.
- Handle the operands of `wait` in order. A bad operand does not stop the wait for the other operands, and the last operand sets the status. `wait -n` skips an operand that names no job.
- Run no part of a complete command that has a syntax error, as bash and dash do. The complete commands on earlier lines run. `echo one; while` on one line printed `one` before the error.
- Skip only the rest of the line after an arithmetic error or an invalid `${...}` expression in the `cjsh` and `bash` dialects, as Bash does. The status is 1 in the `bash` dialect. The error does not run the `ERR` trap. After an arithmetic error, a script continues even with `set -e`.
- In the `bash` dialect, run a command without its prefix assignment when the variable is readonly. An assignment to a readonly array skips the rest of the line.
- Return status 1 from `mapfile` for an invalid count or array name, and status 2 from `return` for an operand that is not a number.
- In POSIX mode, give status 127 for `[[` that comes from an expansion, as for a command that is not found.
- In POSIX mode, end a non-interactive shell with status 2 after a syntax error in `eval` or in a file that `.` reads. dash and `bash --posix` do the same. The `command` prefix removes the exit.
- In POSIX mode, end the shell with status 2 when `set` has an invalid option or `exit` has more than one operand.
- Speed up `${x#pattern}`, `${x%pattern}`, `${#x}`, and `${x/a/b}` in command words. A quoted `"${x##*/}"` takes about 15% fewer processor cycles in the `cjsh` dialect and in POSIX mode.
- In POSIX mode, end the shell with status 2 after an invalid `trap` option, as dash, Bash, and yash do. The shell continues after an action without a condition and after an invalid condition name.
- In POSIX mode, end the shell with status 2 after an assignment to a readonly variable, as dash and yash do. The status was 1.
- In POSIX mode, print only the path names from `hash` without operands, as dash and yash do.
- In POSIX mode, return status 2 from `read` for an invalid name or a readonly variable. POSIX keeps status 1 for the end of input.
- Keep the slashes of a pattern in pathname expansion, as dash and zsh do. `echo d//e*` gives `d//e1`.
- In POSIX mode, end a non-interactive shell that receives `SIGINT` while it waits for a foreground command, as dash does. The shell ends after the command ends.
- In POSIX mode, expand the words of a command before its redirections and its prefix assignments. A background command gets the null input before its own redirections apply.
- In POSIX mode, do the redirections of a command before the shell expands its prefix assignments, as dash, ksh, yash, and zsh do. A command substitution in an assignment sees the files and the descriptors of those redirections. A failed redirection stops the command before the assignments. The error for a readonly name goes to the error stream that those redirections set.
- In POSIX mode, count the `ulimit -f` limit in blocks of 512 bytes, and reject an operand for `ulimit -a` with status 2.
- In POSIX mode, remove a slash at the end of `HOME` before a slash in a tilde expansion, as POSIX.1-2024 requires. With `HOME=/foo/bar/`, `~/x` gives `/foo/bar/x`.
- In POSIX mode, print the job and return 0 from `bg` for a job that already runs. `wait` gives no message for a process ID that is not a child, and the status stays 127.
- In POSIX mode, set `OPTARG` and `OPTIND` in `getopts` before it rejects an invalid variable name with status 2.
- Run `echo` as the first command of a pipeline in POSIX mode without a new process, as the `cjsh` dialect does. A loop of 100 `echo hi | cat` commands takes 84 ms of processor time. It took 141 ms before.
- Accept `local NAME` and `local NAME=VALUE` in POSIX mode, as dash and `bash --posix` do. macOS `man` and Debian `dpkg-realpath` need them. The options of `local` stay disabled, and `cjsh --posix -n` now reports them.
- In POSIX mode, run `cmd &> file` as `cmd &` and then `> file`, as dash and yash do. The command runs in the background, its output does not go to the file, and the shell gives no message. `&>>` follows the same rule. Before, each script with `&>` stopped with POSIX008, also in a branch that did not run. Each `configure` script from libtool has such a branch. `cjsh --posix -n` still reports both operators.
- Run a trap action after the foreground command ends. `$?` in the action is the status of that command. When a signal interrupts `wait`, `$?` in the action is above 128.
- Print the `time` report in the Bash format, with `real`, `user`, and `sys` on three lines. `time -p` keeps the POSIX format.
- Print a message on standard error when a signal ends a foreground command, such as `Hangup` or `Terminated`, as Bash and dash do. `SIGINT` and `SIGPIPE` give no message. In the `cjsh` and `bash` dialects, `wait` also prints the message for a job, except after `SIGTERM`.
- Ignore NUL bytes in a script, in standard input, and in a sourced file, as Bash and dash do. In the `cjsh` and `bash` dialects, a file with a NUL byte in its first line is a binary file, and the status is 126.
- Ignore NUL bytes in the input of `read` and `mapfile`.
- Set the shell options from `SHELLOPTS` in the environment when the shell starts, as Bash does. POSIX mode ignores the variable.
- Copy only the selected elements for `${name[@]:offset:length}` and `${@:offset:length}`. A slice of one element from a 100,000-element array took about 40M instructions and now takes about 3,400.
- Read `mapfile` and `readarray` input in blocks instead of one byte for each system call. A pipe or other input that cannot seek still gets one-byte reads when `-n` or `-C` is set, so the next reader gets the remaining input. `mapfile` after `read` on the same file, and a `-C` callback that reads the same file, now get the correct records.

### Fixed

- cjsh turns off bracketed paste before it runs a command. Before, a program that asked for a password
  or a token, such as `gh secret set`, could save parts of the paste markers with the text.
- `type`, `command -v`, `hash`, completion, and highlighting read an empty `PATH` entry as the
  working directory. Before, only the start of a command did so, and on musl a script without an
  interpreter line did not start.
- Page Down moves in the completion menu also when the list has the maximum of 10,000 completions.
  Before, it made the same list again.
- In the `cjsh` and `bash` dialects, `$?` after a command substitution in the same command gives the
  status of that substitution, as in Bash. `echo $(exit 3) $?` prints `3`.
- A local scalar that becomes an array loses its value, as in Bash. `local s=1; local s[1]=2` gives
  an array with one element.
- `wait` accepts joined options, such as `wait -fn`.
- `hash -lt NAME` prints the location in the format of `hash -l`, `hash -l NAME` remembers the
  location of `NAME`, and `hash -p PATH` without a name gives status 2, as in Bash.
- A program that starts through a path with a slash gets that path in `$0`. cjsh gave it the
  absolute path, so a script that ran as `./script` printed a different name than in other shells.
- In the `cjsh` and `bash` dialects, a script whose interpreter does not exist gives status 126 and
  the message `bad interpreter`, as in Bash. The status was 127.
- In the `cjsh` and `bash` dialects, `hash` gives status 1 after `set +h`, as in Bash.
- `type` and `command -v` ignore aliases when `expand_aliases` is off, as in Bash.
- `return` with an operand that is not a number ends the function with status 2 in non-POSIX modes, as in Bash. The function continued.
- `select NAME in; do` accepts an empty list, as Bash does.
- A backslash in the value of a replacement quotes `&` and itself, as in Bash. With `r='\&'`, `${x/a/$r}` gives `&` in place of `a`.
- Arithmetic text from a value expands each array subscript, such as `let 'x=a[$((i+1))]'`. It rejects `$name` outside a subscript, as Bash does.
- The line editor keeps the text and its colors aligned when the system has no free memory.
- A control key without a binding, such as Ctrl+X, no longer puts a control character in the line or in the query of a menu. Ctrl+U clears the query of the history search and of other menus.
- The line editor uses the history again after a change of the history file, when an earlier access to the storage failed.
- `bg` for a job that already runs in the background gives status 0 in all modes, as POSIX requires.
- `%-` names the only job when no previous job exists in non-POSIX modes, as in Bash.
- A `RETURN` trap that a function sets runs when that function and its callers return. Other functions no longer run it without `functrace`, as in Bash.
- `trap -l` writes the numbered table of `kill -l`, as Bash does.
- `set -a` also exports each function that the shell defines in non-POSIX modes, as Bash does.
- `printf` gives no warning for the text after a character constant, such as `printf %d "'ab"`. Bash and dash do the same.
- Run a pipeline stage or a background command that has only redirections, or whose words expand to nothing, as an empty command. dash and Bash do the same. `printf hi | > file` and `$empty | cat` gave the error "command in pipeline is empty".
- Expand `~N`, `~+N`, and `~-N` to an entry of the directory stack in non-POSIX modes, as Bash does.
- Export functions with `export -f` and remove the export with `export -nf` in non-POSIX modes, as Bash does. Only `declare -fx` worked.
- Enable `functrace` and `errtrace` with `shopt -s extdebug`, as Bash does. A `DEBUG` trap did not control the commands of a function.
- Stop the command when `${NAME=word}` assigns to a readonly variable or a positional parameter in non-POSIX modes, as Bash does. The shell printed an error and continued with the word.
- Print no `getopts` error when `OPTERR` is 0 in non-POSIX modes, as Bash does.
- Set `BASH_SOURCE` to the path that the `source` operand gives, as Bash does. The path was always absolute.
- Accept the `-R` operator in `test` and `[` in non-POSIX modes, as Bash does.
- In a `for` loop whose variable is a name reference, make the variable refer to each word in turn, as Bash does. The loop assigned the words to the first target.
- Expand `${!ref}` to the last name in a chain of name references, and report an error for a circular chain, as Bash does.
- Accept each `printf` flag and a precision with each conversion, such as `%#d` and `%.0c`, as dash and Bash do. The command gave an error.
- Print a message when a command substitution cannot start because the system has no free process or pipe. The value was empty, and the shell gave no message. A coprocess that cannot connect its pipes also gives a message.
- Keep the input of a here-document or here-string on a descriptor that the shell opened for its own pipe, such as `exec 4<<EOF`. The descriptor was closed, and a later read failed.
- Keep the positional parameters that `set` assigns in a file that `source` or `.` reads with arguments, as Bash does. A function still gets its own parameters back.
- Write the newline at the end of the input of `select` to standard output, as Bash does.
- Report `$((16#))` as an error, as Bash 5.3 does. The value was 0.
- Decode `$'\c'` as Bash does. `\c` takes the next character, and a quote can follow it.
- Give `${value@E}` the same escapes as `$'...'`, and end the value at a NUL byte.
- Remove quotes from the pattern of `${name^pattern}`, `${name,pattern}`, `${name~pattern}`, and `${name/pattern/text}` in double quotes, such as `"${name/$'\''/X}"`.
- Do not add `text` after the value for an empty match in `${name//pattern/text}`, as Bash does. `${name//*(z)/-}` of `abc` is `-a-b-c`.
- Print the variables or functions for `declare -g` and `declare -gf` without names, and keep the type of a global associative array in `declare -g name+=([key]=value)`.
- Print the positional parameters for `${@@A}`, and print the attributes and the elements for `${name[@]@A}`, as Bash does.
- Trace `[[ ]]`, `(( ))`, and the heads of `for`, `select`, and `case` with `set -x` in non-POSIX modes, as Bash does. These commands had no trace line.
- Trace the expanded and quoted elements of an array declaration, such as `declare a+=(2)`, as Bash 5.3 does.
- Expand `${!name=word}` and `${!name:=word}` when `name` refers to a present array element or a positional parameter. The shell reported an invalid variable name.
- In POSIX mode, return status 127 for an extension builtin such as `history` or `shopt` when no external command has the name. The status was 1.
- In POSIX mode, return status 2 from `read` with an option that this mode disables. POSIX uses status 1 for the end of the input.
- Reject a carriage return, a vertical tab, and a form feed inside an arithmetic expression, as Bash and dash do. POSIX mode accepts them around the value of a variable, as dash does.
- Accept a carriage return, a vertical tab, and a form feed around an integer operand of `test` and `[`, as Bash and dash do. The status was 2.
- Encode a surrogate and a value from U+110000 to U+7FFFFFFF in `\u` and `\U` of `printf`, `echo -e`, and `$'...'`, as Bash does. In POSIX mode, a value above U+10FFFF gives no text, as in dash.
- Print all aliases in reusable form, ignore operands, and return status 0 for `alias -p`, as Bash 5.3 does.
- Support flags, field width, precision, embedded NUL bytes, and `\c` termination in `printf %b`. Accept one to four hex digits for `\u`, one to eight hex digits for `\U`, and `\E` in `printf` and `$'...'`.
- Fail with status 1 and an error on standard error for `pwd -P` in a deleted directory, and for `pwd`, `pwd -L`, and `pwd -P` in POSIX mode. Keep printing the last known path for `pwd` and `pwd -L` outside POSIX mode.
- Run the `mapfile -C` callback before assigning the array element, as Bash does.
- Allow `declare -fx` and `declare -f +x` to manage exported functions instead of rejecting `-x` with `-f`.
- Expand nested brace expressions inside unmatched outer braces, such as `{a{b,c}`, without re-expanding literal prefixes.
- Parse `$'\c\\'` as control-backslash (byte `0x1c`) in ANSI-C quotes instead of reporting a syntax error.
- Reset the mid-word `getopts` character position when `OPTIND` is assigned `1` or unset, and restore the caller position after `local OPTIND` returns.
- Reject `umask --version` with status 2 instead of returning status 0 with no output.
- Respect `enable -n` in standalone builtin fast paths and inline command substitutions.
- Resolve nameref targets in temporary command-prefix assignments, including `name+=value cmd` and `name=value cmd`.
- Match Bash 5.3 in `compgen`, `complete`, and `compopt`. A word list expands braces, parameters, and command substitutions. Filters accept `&` and extended patterns. The user, group, service, host, job, signal, and help topic actions produce names. `compgen -V` stores the matches in an array.
- Keep the interactive shell open when a completion word list has an expansion error. Tab ended the shell.
- Print the error of a failed redirection for a negated builtin or function. `! </no/such/file true` printed no message, and a POSIX shell ended without a message when the command was a special builtin.
- Print the error of a failed redirection to the error stream of that moment, as Bash and dash do. An earlier redirection of the same command applies to the message. `true 2>/dev/null </no/such/file` printed the message for a builtin, a function, and a compound command.
- Run the trap action of a signal that arrives while a trap action runs, as dash and Bash do. The shell lost that signal. Trap actions that nest without end stop the script with an error.
- Run pending trap actions in signal number order, as dash and Bash do.
- Run the `CHLD` trap action after a child process ends. The action never ran. In POSIX mode, a pending `CHLD` action stops `wait` when `wait` must wait longer, as in dash.
- Keep the wait for child processes after `trap '' CHLD`. Each external command failed with a `waitpid` error.
- Give status 127 for a command name that is only a directory in `PATH`, as dash and Bash do. The status was 126.
- Keep a final carriage return in the output of a command substitution, as the other shells do. `$(printf 'a\r\n')` gave only `a`.
- Keep a backslash at the end of the input as text, as Bash and dash do. `cjsh -c 'echo a\'` printed `a`.
- Print a null byte for an empty or absent `%c` operand of `printf`, as dash, Bash, ksh, and zsh do. `printf '%c' ''` printed nothing.
- Keep `\c` in a `printf` format as text, as Bash and dash do. Only a `%b` operand stops the output with `\c`.
- Keep `\"` in a `%b` operand of `printf` as two characters, as the other shells do. `printf '%b' '\"'` printed only the quote.
- In POSIX mode, print nothing for `hash` with an empty table, as dash, Bash, ksh, and yash do.
- Give status 0 for `type` without a name, as Bash and dash do. `type` printed an error and gave status 1.
- Give the same result for a parameter expansion in an assignment value, a `case` pattern, and a here-document as in a command word. In these places, `${x/b/&}` did not insert the matched text and `${x//b/_}` did not obey `nocasematch`. `${#ref}` gave a wrong count for a name reference to an array, and `${x//$p/}` did not obey `set -u`.
- Apply `CJSH_POINT` when a `bind -x` command changes only the `CJSH_*` variables.
- Report status 126 for a binary file that the system cannot execute, as in Bash. On Linux, cjsh ran the file as a `/bin/sh` script.
- Keep frame pointers in Intel macOS builds. An error in `echo $((1/0))` could crash the shell, because the macOS unwinder misread a frame without one.
- Use `HISTFILESIZE` to limit the history file, as in Bash. A negative, empty, or non-numeric value means no limit. `HISTSIZE` and the maximum of 5,000 entries now limit only the entries in the editor. Earlier versions removed the older records of a file that Bash also uses.
- Preserve history records that Bash or another program writes, and their time lines, when cjsh rewrites the file.
- Prevent duplicate prompts when the terminal narrows during a command and the right prompt wraps.
- Write the output of each builtin before the next command starts. When standard output was a pipe or a file, the output of builtins such as `type`, `umask`, and `declare -p` came after the output of later commands, and a pipeline or a subshell printed it a second time. A builtin now reports a write error with status 1.
- Trace each command with `set -x`. cjsh printed no trace line for a command with a redirection, a pipeline stage, a negated command, a background command, or a function call.
- Keep the status of each stage in `PIPESTATUS` when the last stage of a pipeline runs in the shell process. A `wait` in the last stage could take the statuses of the other stages.
- Move an `OPTIND` that points after the last argument back to the end of the argument list in `getopts`, as Bash and dash do.
- Accept a signal number with leading zeros in `trap`, such as `trap 00 EXIT` and `trap 07 INT`.
- Print a command name that has a slash as you gave it in `type`, and in `command -v` in the `bash` dialect.
- Expand globs and split words in a redirection target in the `cjsh` and `bash` dialects, as Bash does. `echo x > *.log` wrote to a file named `*.log`. A target that does not give one word is an error: `WORD: ambiguous redirect` with status 1. In the `cjsh` dialect, a glob with more than one match stays as the file name.
- Redirect both standard output and standard error for `>&WORD` when `WORD` is not a descriptor, in the `cjsh` and `bash` dialects. `1>&WORD` does the same. For another descriptor, such as `2>&WORD`, cjsh reports `WORD: ambiguous redirect` with status 1.
- Check the whole `${...}` expression before cjsh expands it. An invalid expression, such as `${a b}` or `${#name:1}`, is a bad substitution. cjsh printed a partial value or nothing.
- Apply each parameter operator to `${!name}`, and accept array elements, positional parameters, and special parameters as its target. A name that does not exist is an error.
- Evaluate each array subscript with the arithmetic rules of the shell, and report its errors. `${a[$i]}`, `unset 'a[i+1]'`, `printf -v 'a[i]'`, and `read 'a[i]'` find the same element.
- Keep each associative array key as you write it. A key can contain `]`, spaces, quotes, and `$` from a value. `m[~]=x` expands the tilde.
- Join `$@`, `$*`, `${a[@]}`, and `${a[*]}` with the correct separator in an assignment. `v="${a[*]}"` ignored `IFS`.
- Apply the integer, lowercase, and uppercase attributes in `read`, `printf -v`, `getopts`, `for`, and `select`.
- Add the `${name~}` and `${name~~}` operators, which change the case of the first character or of each character.
- Print the directory that `cd` set in `pwd` after an assignment to `PWD`. Export `OLDPWD` after the first `cd`.
- Print only the name for `declare -F NAME`. `declare -p NAME` prints the variable even when you also give an attribute option that it does not have.
- Expand an alias in a command substitution of a command that starts with an alias, in each dialect. `alias e=echo` followed by `e $(e text)` reported `e: command not found`.
- In POSIX mode and the `bash` dialect, read the body of a command substitution again when the body runs. Bash, ksh, and yash in POSIX mode do the same. The aliases of that time apply. An alias that runs again in a substitution of its own value stops after 128 levels. Those shells start processes without end there.
- In the native dialect, do not apply an alias again in a backquote substitution of its own value. ``alias l='echo `l`'`` started processes without end.
- Read commands from a standard input that has the `O_NONBLOCK` flag. The shell stopped with `Resource temporarily unavailable` and ran no command. The shell now removes the flag and waits for data, as dash, Bash, ksh, yash, and zsh do. `read` and `mapfile` do the same for their input descriptor.
- Write each input line one time with `set -v`, when the shell reads the line. The shell wrote each pipeline before the pipeline ran. Comments, blank lines, and the lines of a here-document were absent, and the body of a function appeared at each call.
- Write one `set -x` line for a command that `command` runs. `command echo hi` wrote the line `+ command echo hi` and the line `+ echo hi`.
- In POSIX mode, identify a special builtin in the output of `command -V`, as POSIX requires.
- Accept each function name in `unset -f`. `unset -f` of a name with a dash reported `invalid name`, and that error ended a POSIX shell. The native dialect could not remove a function that has such a name.
- Accept `-f` and `-v` together in `unset`. POSIX mode applies the last option, as dash, ksh, and yash do. The other dialects report the Bash error with status 1. The two options gave a usage error that ended a POSIX shell.
- Remove the special meaning of `LINENO` with `unset LINENO`, as dash, Bash, ksh, and yash do. The variable kept its line number.
- Return status 127 from `wait 0`, as dash, Bash, yash, and zsh do. The status was 2.
- Include `s` in `$-` when the shell reads its commands from standard input.
- Write the first byte of the operand for `printf %c`, as POSIX requires and as dash, Bash, and zsh do. The conversion wrote a complete multibyte character.
- In POSIX mode, apply the collation order of the locale to the `<` and `>` operators of `test` and `[`. The operators applied the byte order.
- Set `PWD` to the physical path at startup when the value from the environment has a `.` or `..` component, as POSIX requires. `$PWD` kept the value while `pwd` printed the physical path.
- End an interactive shell in POSIX mode and in the `bash` dialect after a command fails while `set -e` is on, as POSIX requires. dash and Bash do the same. The shell continued. The cjsh dialect keeps an interactive shell.
- Return status 0 from `wait` without operands in a subshell while the parent shell has a background job, as POSIX requires. The status was 127.
- Report the `monitor` option in a command substitution. `$(set +o)` and `$(echo $-)` omitted the option, so `eval "$(set +o)"` turned `monitor` off.
- End a script with `set -m` when `SIGINT` ends its foreground job and the script does not trap or ignore `SIGINT`, as dash, Bash, and ksh do. The script continued. The same rule applies to a job that `fg` waits for.
- Continue the command list after a trapped or ignored `SIGINT`, as dash, Bash, and zsh do. `trap 'echo int' INT; (kill -INT $$; exit 130); echo after` ended before `echo after`.
- In an interactive shell that traps or ignores `SIGINT`, run the rest of the line after Ctrl-C ends the foreground job, as Bash does. The line stopped.
- Report an error from `fg` and `bg` in a pipeline member for a job of the parent shell, as dash and Bash do. `fg` printed the command of the job.
- In an interactive POSIX shell, stop the command line after an assignment to a readonly variable or an error in `$((expression))`. dash, Bash, ksh, yash, and zsh do the same. The shell ran the rest of the line.
- End a subshell of an interactive shell after an error that ends a non-interactive shell, as POSIX requires. In POSIX mode, `(r=2; echo next)` printed `next` for a readonly `r`.
- Keep the error status of a command line that an error stopped. A leading `!` changed the status to 0.
- Warn about stopped jobs when `exit` runs in an interactive POSIX shell, as dash, Bash, ksh, and yash do. A second `exit` ends the shell. The first `exit` ended the shell.
- Set `$?` to 130 after Ctrl-C at the prompt, as dash, Bash, and zsh do. `$?` kept its value.
- Run the `INT` trap action after Ctrl-C at the prompt, as dash, Bash, ksh, and zsh do. The action did not run.
- In POSIX mode and the `bash` dialect, print `[1] 1234` for a new background job, as POSIX requires. The process ID is the value of `$!`. The notice also had the command name.
- In POSIX mode and the `bash` dialect, print the notice for an ended or stopped job in the format of the `jobs` line. POSIX requires this format. A notice such as `[1] Done` had no mark for the current job, and a tab came before the command.
- Show a simple command in `jobs` and in each job notice as the user gave it, as Bash, yash, and zsh do. POSIX requires this text. The list showed the expanded words without the quotes and the redirections.
- With job control, run the rest of a subshell after a subshell in its body. `( (exit 3); echo after )` printed nothing in an interactive shell and with `set -m`: the exit of the inner subshell ended the outer one.
- Do the redirections of a foreground subshell in the process of the subshell, as dash, Bash, and zsh do. `( (daemon) & ) >/dev/null 2>&1` kept a copy of the caller's output open in the background command, so a command substitution or a pipeline waited for it.
- Accept an extended glob in the pattern of `=`, `==`, and `!=` in `[[ ]]` during the syntax check, as Bash does. `cjsh -n` reported a syntax error for `[[ $x == @(a|b) ]]` without `shopt -s extglob`, although the shell ran the command.
- Print no window title sequence on a dumb terminal. With `TERM=dumb`, the `cjsh` and `bash` dialects printed the escape sequence of the title before each prompt, and the terminal showed it as text.
- Run each line that the user types ahead on a terminal without the line editor, such as a dumb terminal. The shell took the lines that came during a command and did not run them, so the second of two lines sent together was lost.
- On a terminal without the line editor, such as a dumb terminal, show a new prompt after Ctrl-C, as dash and Bash do. The shell ended, because it took the interrupted read as the end of the input. The status is 130, the `INT` trap action runs one time, and the interrupt drops a partial line and an incomplete command. A signal with a trap action also ended the shell during the read, and so did `SIGTERM` in an interactive POSIX shell.
- On a terminal without the line editor, read the terminal again after the end-of-input key, as dash and Bash do. With `set -o ignoreeof`, one Ctrl-D printed the notice ten times and ended the shell. The shell also ended after a partial line that Ctrl-D gave to it.
- On a terminal without the line editor, keep a signal that comes just before the shell waits for input. After such a Ctrl-C, the shell showed no new prompt and dropped the next line. A trapped signal also no longer prints the notice of an ended job inside a partial line.
- On a terminal without the line editor, accept an empty line. Two empty lines in a row ended the shell. An empty line in an incomplete command ended that command, so the shell ran the later lines of a here-document as commands.
- Give status 126 for a command that exists but that the system cannot start, as POSIX requires. An argument list that was too long gave status 127, and `exec` gave status 1. A path that the system cannot resolve gives status 127, as in dash and zsh. `exec` gave status 1 for such a path.
- In POSIX mode, continue the script after `command break` or `command continue` with an invalid count, as dash, ksh, yash, and zsh do. The shell ended with status 1 or 2. In a loop, the loop also continues.
- In POSIX mode, give one field for each positional parameter from `"${@:-word}"`, `"${@-word}"`, `"${@:?word}"`, and `"${@?word}"`, as dash, Bash, ksh, yash, and zsh do. With two or more parameters, the expansion gave one field, so `for arg in "${@:-.}"` ran one time. An unquoted `${@:-word}` also joined the parameters when `IFS` was empty.
- Read `--` and `++` after a number or a group in parentheses as a binary sign and a unary sign in an arithmetic expression, as bash and dash do. `$(($x-$y))` with a negative `y` gave a syntax error in each dialect.
- In POSIX mode, continue the script after `.` with a directory as its operand, as dash, Bash, yash, and zsh do. The status is 1, as in `bash --posix`. The shell ended.
- Read the `}` that closes `${ command; }` also when other text follows it, as Bash does. `"${ command; }"` in double quotes and `${ command; }text` reported a syntax error.
- Read the next lines of an incomplete command at the `PS2` prompt on a terminal without the line editor, such as `TERM=dumb`. cjsh reported a syntax error for the first line.
- Keep a tilde that follows an expansion in an assignment value. `a=${empty}~` assigned the home directory.
- Keep field splitting for the operands of an ordinary utility that `command` or `exec` runs. `command printf '%s\n' a=$v` printed one field.
- Expand a `NAME=value` operand of `alias` as an assignment, as dash and Bash do. `alias name=$value` keeps the blanks of the value, and a tilde expands after the `=`.
- Keep exactly two leading slashes in the logical path of `cd`, as POSIX requires. `cd //usr` set `PWD` to `/usr`.
- Enter a directory named `~` for a quoted `~` operand of `cd`. cjsh changed to the home directory. In POSIX mode and the `bash` dialect, `cd -- -/sub` names the directory `-/sub`.
- Accept an octal `umask` mode of four digits, as dash and Bash do. In the `bash` dialect, `umask -S MODE` prints the new mask.
- Keep `~\/x` unchanged in the `bash` dialect, as Bash does.
- Follow a chain of aliases in the native dialect. `alias la='ll -a'` after `alias ll='ls -l'` reported `ll: command not found`.
- Reject an alias name that has a blank, a quote character, `$`, a backquote, a backslash, or an operator character. The `bash` dialect also rejects `/`, as Bash does.
- Ignore the operands of `unalias -a` in POSIX mode and the `bash` dialect, as dash and Bash do.
- Expand aliases in POSIX mode and the `bash` dialect as dash and Bash do. An alias value can supply `do`, `in`, the end of a `case` item, or the start of a here-document. cjsh does not replace a `case` pattern or a number before a redirection operator. For a script on standard input, the expanded text decides where a command ends.
- Match the last component of a pattern in a directory that has read permission and no search permission, as bash and dash do. cjsh found no match.
- Expand a pattern with a bracket expression after a quoted directory name, such as `'my dir'/[x]*`.
- Match a symbolic link whose target does not exist in pathname expansion.
- With `globstar`, do not search below a symbolic link to a directory. After a directory prefix, the link itself is a match, as in Bash.
- Set the shell variable `PATH` to the default path of the system when the environment has no `PATH`, as bash and dash do. cjsh does not export the value.
- Run the `EXIT` trap of each subshell environment: a background command, a command substitution, and a subshell in an `EXIT` trap action. The redirections of a background command or a pipeline stage stay in effect for its `EXIT` trap, as in Bash. In POSIX mode, the redirections of a `trap` command end with that command, as in dash.
- Set the status of an assignment to 128 plus the signal number when a signal ends its command substitution. The status was 0.
- Change the locale of the shell when `export`, `unset`, or a prefix assignment changes `LC_ALL`, `LC_CTYPE`, or `LANG`. The length of a string still used the locale from startup.
- In POSIX mode, apply `%`, `%%`, `#`, and `##` to each positional parameter in an expansion such as `${@%pattern}`, as Bash, ksh, and yash do. `"${@%pattern}"` gave one field.
- Accept a redirection that duplicates a descriptor onto itself, such as `3>&3`, also for a closed descriptor, as Bash and dash do. cjsh reported an error.
- Show hidden files and remove the matching paths while `GLOBIGNORE` has a value, as Bash does. A `GLOBIGNORE` from the environment has no effect before an assignment in the shell. The removal of `GLOBIGNORE` turns `dotglob` off.
- Expand a tilde prefix in the word of `case`, and in the operand of a parameter expansion in an assignment, such as `x=${u-~:~/x}`.
- Print the line number and the file from `declare -F NAME` when `extdebug` is on.
- Show the outer variable again after `unset` removes a prefix assignment in a function.
- Accept only local names in `local -p`. Count the slice of an associative array from 1, as Bash does.
- Redraw the completion menu once when you type a matching character. Reuse script headers from unchanged files when you complete paths such as `./`.
- Use the parser's reserved words for `type`, `command -V`, highlighting, and alias expansion. `type :` reports a builtin, not a keyword. In POSIX mode, `type select` reports that `select` is not found. Native mode does not expand an alias named `function`, `select`, or `[[`.
- End the shell at once for a `SIGTERM` or `SIGHUP` that arrives just before it waits for a foreground command. The shell noticed such a signal only when the command ended.
- Write the output of a builtin before the next command starts. With a pipe or a file as stdout, `umask; /bin/echo x` printed in the wrong order, a subshell repeated the output, and `exec` lost it.
- Report a failed write of a builtin and return status 1, as in Bash. `umask` with a closed stdout returned 0.
- Wait for the consumer of an unused `>(...)` that starts slowly. The shell stopped it after 250 ms, and its output was lost.
- Prevent a hang of `>(...)` on macOS when the system does not report the end of a FIFO to its reader.
- Keep a process substitution of `exec` running, as in Bash. `exec > >(tee log)` hung, and `exec 3< <(command)` gave no data.
- Connect `<(...)`, and `>(...)` after a redirection operator, with a pipe and a `/dev/fd` path, as Bash does. On macOS, a FIFO could lose its end, and the command then waited forever. A program that closes inherited descriptors, such as `sudo`, cannot open the path.
- Open two process substitutions for one compound command without an `Interrupted system call` error.
- Accept only ASCII letters, digits, and underscores in a variable name. In a UTF-8 locale, `export` accepted a name that contains a byte such as `\351`, but an assignment rejected it.
- Reject a number that has trailing text in `SHLVL`, `OPTIND`, `CJSH_POINT`, and the `cjsh-widget` cursor position. A value such as `5x` was read as `5`.
- Stop marking every word with a `/` as a missing path. Branch names, URLs, `sed` expressions, output files, and partly typed paths now keep the default style. The `path-not-exists` style now applies only to the arguments of `cd`, `pushd`, `source`, and `.`, and to the target of a `<` redirection.
- Use the value type from a command's spec to choose file candidates. Branch, choice, command, and process slots no longer show files, and directory slots show only directories.
- Show the full branch name in the Git prompt segment. A branch such as `feature/demo` showed as `demo`.
- Show the smart `cd` hint "Check if '<dir>' exists first." only when that parent directory does not exist.
- Remove the unsupported `[dim]`, `[strike]`, `[blink]`, and `[hidden]` prompt tags from the configuration guide.
- Keep Tab from inserting the only matching file while cjsh reads a manual page. `git re` and Tab completed to `README.md` before the subcommands arrived. The menu now opens and adds them.
- Read manual pages by indentation. Wrapped prose, list bullets, diagrams, and examples no longer become subcommands or options, such as `sufficient` for `git`. Each description starts at the entry's own text, and an entry with no description has none. cjsh ignores caches from older versions and rebuilds each one on that command's next `Tab`. Run `generate-completions` to rebuild them all at once.
- Keep the real description when a manual page lists a subcommand twice. An entry whose description has no letters or digits, such as `read-tree  (.)`, takes the description of a later entry for the same subcommand.
- Start an indented block when Enter is pressed between an auto-inserted pair, such as `{}` in `greet() {}`. The closing delimiter moves to the next line. Enter at the end of the buffer still runs the line.
- Stop the status line from reporting an agent request as an unknown command. With the `@@ ` trigger prefix, `@@ find the 5 largest files` showed "Unknown command: @@".
- Continue an unfinished block when Enter is pressed before an auto-inserted closing delimiter. Enter after `for name in "$@"; do` inside `greet() {` ran the buffer and reported an unexpected `}`. It now adds a line. A complete buffer still runs at any cursor position.
- Rejoin hyphen-wrapped words in manual page descriptions (such as `git-status(1)`) while keeping spaces after suspended hyphens (such as `pre- and post-image`).
- Preserve balanced compound value placeholders (such as `<name>=<value>` and `[<n>][/<m>]`) when scraping manual pages for completions.
- Search the default path of the system for `command -p` and leave `PATH` unchanged. A readonly `PATH` stopped the search, and the command received the default path as its `PATH` value.
- End `read` and the rest of the command line when you press Ctrl-C in an interactive shell. `read` continued to wait for input. With a `SIGINT` trap, `read` still continues.
- Report from `read -t 0` whether a descriptor above 1023 has input on macOS. For a device such as `/dev/null`, the check returned status 1.
- Expand the `case` subject one time. An `unset` or an assignment in a `;;&` body, or an assignment in a pattern, changed the subject of later patterns. The `unset` form read freed memory.
- Give the correct result for an arithmetic expression that a variable value nests more than 255 levels deep. A different expression at that depth replaced the code that outer levels still ran.
- Apply `set -u` to a name in the subscript of an array assignment or of `unset`. `set -u; a[name]=x` used index 0 when `name` was not set. As in bash, it is now an error.
- Hide an exported variable from child processes when a function-local array has the same name, as bash does. `unset`, `export -n`, and `declare +x` on an exported local now restore the value of the hidden variable for child processes. They removed the exported variable from the environment of the shell.
- Read the `select` reply as bash does, with the `read` builtin. `select` read ahead from standard input and took the lines of a later `read` or child command. The reply now also gets the backslash processing of `read`.
- Keep the saved standard input of a `lastpipe` stage out of child processes. The stage saved it on a low descriptor without close-on-exec, so `exec 4<file` in the stage replaced it and the shell then read from the file.
- End brace ranges at the limits of the integer type. `{-2147483648..-2147483648}` did not end and used memory without limit. Ranges now accept 64-bit endpoints and steps, and a range whose distance overflows stays literal, as in bash. A letter range with a step such as 256 gives only its first letter. A zero-padded range counts the sign in the width, so `{-01..1}` gives `-01 000 001`.
- Print the usage of a builtin for `help NAME` in the `bash` dialect without running the builtin. `help exit` exited the shell, and `help cd` tried to change to a directory named `--help`.
- Write and read the named file for native `history -w FILE`, `history -a FILE`, `history -r FILE`, and `history -n FILE`. They returned 0 and did nothing with FILE. `-w` writes the listed history, `-a` appends the entries of this session that no earlier `-a` wrote, and `-r` and `-n` add the entries of FILE to the editor history.
- Expand the line for the Readline function `shell-expand-line` as bash does, and do not run it. The function ran the line as shell code, so `;`, `&&`, `|`, and `>` in the line ran commands and opened files, and the spaces between words were lost. It now expands history and aliases, and then expands the line as one word: tilde, parameter, arithmetic, command, and process substitution, field splitting, and quote removal. Pathname expansion does not occur. As in bash, an expansion error, such as `$((1/0))`, `${name?word}`, an unset name under `set -u`, or an unclosed `${`, `$(`, or backquote, prints the error to stderr, discards the line, and sets `$?` to 1. After a successful expansion, `$?` is the status of the last command substitution. `$"..."` expands as `"..."`, and an unclosed quote loses its last character, as in bash.
- Keep the interactive shell running when syntax highlighting checks a `sudo ./path` argument that it cannot inspect. A path through a directory without search permission, or a path component longer than 255 bytes, ended the shell.
- Count only consecutive end-of-file inputs for `ignoreeof` and `IGNOREEOF`, as Bash does. A line that runs a command resets the count. Before, cjsh counted every Ctrl-D in the session and exited too early.
- Complete files after `ls` and `dir`. Only `cd` and `rmdir` show directories only. Completion and the unknown-command hint now find the command after a subshell `(` and after `NAME+=value` and `NAME[i]=value` prefix assignments. `(cd` no longer shows "Unknown command: (cd".
- Show long entries in the fuzzy history search and long descriptions in the command palette. A real match with a negative score was treated as no match, so `make` did not find `docker run ... make test`. In a case-insensitive search, a match with the same letter case as the query now ranks first.
- Close every inner style when a BBCode close tag skips them, so `[b][i]x[/b]y` shows `y` without bold or italic. Read all letters in style values: `[bold=OFF]` no longer turns bold on, and `[bgcolor=Navy]` no longer sets the text color. Turn off line editing only when `TERM` is the whole name `dumb`, `cons25`, or `emacs`. An empty `TERM` or a part of a name, such as `TERM=e`, turned it off.
- Keep all typed input that follows a Ctrl+Space or Ctrl+@ that you type while a command runs. The editor dropped the rest of that input.
- Report the system error when `cd` cannot inspect or enter a directory, as Bash does. `cd locked/x` prints `cd: locked/x: Permission denied`, and a name longer than the system limit prints `File name too long`. Before, cd printed an internal `filesystem error` message. `cjshopt generate-rc`, `generate-profile`, and `generate-env` report a target path that they cannot inspect. `fc` keeps the editor exit status when it cannot remove its temporary file. cjsh also starts when the working directory was removed and the shell was started with a relative path.
- Report `time -- cmd` in the POSIX format, as Bash does. The `time` keyword accepts only `-p` and `--`, so `time -l cmd` and `time -h cmd` fail. Use `command time -l cmd` for the options of the utility.
- Run the command after the prefix assignment `name+=( words )`, and give it the expanded words of `name=( words )` as text, as Bash does. The first form failed with "command not found". The second form gave the command the source text.
- Print the start directory of `dir/**/**` without a slash when `globstar` is on, as Bash does.
- Apply `shopt -s xpg_echo` when `echo` is the first command of a pipeline in the `bash` dialect. `echo 'a\tb' | cat` printed the backslash.
- End the `readonly` mark of a local variable when its function returns, and assign the local variable for `readonly NAME=VALUE`, as Bash and dash do. The global variable became readonly, so a second call of the function failed.

## [2.0.3] - 2026-12-09

### Fixed

- Fix duplicate prompts and stray text when Isocline redraws a wrapped menu in Ghostty.
- Skip the startup title when the terminal has fewer columns than the title needs.

## [2.0.2] - 2026-12-09

### Added

- Use native `printf -v NAME` to assign formatted text and native `read -a NAME` to assign fields to an array.
- Use `HISTFILE` and `HISTSIZE` to select and limit saved history. Use `HISTCONTROL` and `HISTIGNORE` to filter commands.
- Honor `XDG_CONFIG_HOME` and `XDG_CACHE_HOME` for configuration and cache paths.
- Use `cjshopt menu-controls` to configure whether menus show key controls. Press F1 to toggle the controls in an open menu.

### Security

- Refuse set-user-ID and set-group-ID startup before cjsh reads flags or writes `CJSH_ERROR_LOG`. The error log does not follow symbolic links, and cjsh creates it with mode 0600.
- Insert bracketed paste content as literal text. A paste cannot submit the line with Ctrl-O or end the paste with a forged key event.
- Reject BBCode attributes of 128 bytes or more instead of writing past a stack buffer.
- Replace control bytes and escape markup in file names, history entries, and menu text before the editor shows them.
- Under `--secure`, do not run `CJSH_MAN_PATH`, read the history file, or create the cache directory.
- Do not run a `.cjsh` file from the current directory for a bare name without `/`. Match the `#!` interpreter name exactly. Keep script paths that start with `+` and man page targets that start with `-` from being read as options.
- Show user, host, shell, and terminal names in `PS4` as literal text, so `set -x` cannot run code from `$USER` or `$0`. Escape command names and paths in the status line.
- Do not expand a `~` that comes from a variable value. Treat a word whose only glob characters come escaped from an expansion as a literal word, as bash and dash do.
- Create the cache directory with owner-only permissions.
- Keep the who of a `umask` clause for chained operators, so `umask u=r+w` no longer grants write to group and others. Reject signed `ulimit` values instead of wrapping `-1` to unlimited.
- Enforce `readonly` for namerefs, `declare`, `local`, loops, arithmetic, `coproc`, `wait -p`, `cd`, and assignment prefixes in both dialects.

### Changed

- Reduce overhead in shell expansion, command lookup, Git prompt checks, and terminal redraws.
- Hide prompt shortcuts while a menu is open. Press F1 at the prompt to see the key bindings.
- `local` cannot shadow a readonly variable, as in bash and dash. `local -r` lasts only until the function returns.
- `--secure` also turns off completion learning and the cache. It takes priority over `-H` and `--script-extension-interpreter` in any order.
- `history`, `fc`, and history expansion ignore the saved history when history is off.
- `cd` changes the directory but returns 1 when `PWD` or `OLDPWD` is readonly, as in bash.

### Fixed

- Interrupt `wait` when a trapped signal arrives. Return 128 plus the signal number.
- Use the current values of `HOME` and `OLDPWD` for `cd` and `cd -`. Reject an empty directory operand.
- Accept a single-byte delimiter in POSIX `read -d`. Preserve whitespace in implicit `REPLY` and check input readiness with native `read -t 0`.
- Accept `--` before operands to `.`, `shift`, `return`, and `exit`. Native `source` also accepts it.
- Preserve redirections from `command exec`. Allow command substitutions in a pipeline stage to read the preceding stage's output.
- Preserve the bottom terminal row when the editor refreshes the prompt.
- Apply the capped `HISTSIZE` before loading history. Skip repeated history rewrites when the effective limit stays the same.
- Trim imported history in one pass. Preserve clean history files at startup and reuse parsed records for saves and recall.
- Read the history file for expansion only when the input contains history syntax.
- Cache validated directory listings for Tab. Filter names during cold scans when a prefix is available.
- Show available Tab candidates while cjsh reads a manual page. Update the active menu when the documentation arrives.
- Delay built-in status analysis for long buffers until typing pauses. Keep custom status callbacks immediate.
- Preserve a leading empty associative-array value when assigning `"${map[*]}"` to a variable.
- Preserve wrapped manual page summaries and omit the separator from subcommand descriptions.
- Preserve history commands and metadata when a read or write runs out of memory.
- Preserve fuzzy history results while the user types a metadata filter such as `tag::`.
- Skip an invalid history record without treating its remaining text as another command.
- Preserve history expansion colors for substring searches and substitution modifiers in command arguments.
- `ic_enable_beep()` now returns whether the terminal beep was enabled before the call.
- Parse multi-parameter ANSI styles in terminal output and prompt markup. An empty ANSI style sequence resets the style.
- Preserve terminal dimensions when `COLUMNS` or `LINES` contains trailing text.
- Pass complete UTF-8 characters to token predicates when checking the start of a token.
- Apply `printf` precision when a numbered argument supplies the field width.
- Apply alignment, fill, and truncation options in prompt width markup.
- `exec --` runs the command that follows `--`.
- Rewrite the arithmetic evaluator to follow bash: compound bitwise and shift assignments, chained unary operators, the comma operator, `base#digits` constants, array elements, and variable values that are expressions now work. `x - -1` no longer decrements `x`. Invalid digits, operators, and operands are errors instead of silently ignored characters.
- `test` and `[` follow the POSIX rules for one to four arguments, so `[ -n ]`, `[ ! ]`, and `[ '(' = '(' ]` work. Both sides of `-a` and `-o` are always parsed, and an invalid or too large integer returns 2. `test --help` is a one-argument test and prints nothing.
- Pathname expansion supports POSIX bracket classes such as `[[:digit:]]`, a leading `]` in `[]-]`, and `^` negation on macOS too.
- `$LINENO` expands to the line of the running command, `OPTIND` starts at 1, and `times` prints the shell's times and its children's times on two lines, as POSIX requires.
- `$'…'` decodes `\u` (up to 4 hex digits) and `\U` (up to 8 hex digits) to UTF-8, as POSIX.1-2024 requires.
- A failed redirection on a builtin or function returns 1 instead of 71, as in bash.
- A builtin that writes to a closed or failing stdout now reports a write error and returns 1, as bash does. Later builtin output, including output to stderr, is no longer lost.
- Stop a recursion through functions, `eval`, or `.` with a "maximum nesting depth exceeded" error before it overflows the stack, as zsh does. Use POSIX extended regular expressions for `[[ =~ ]]`, which no longer hangs on patterns such as `(a|b)*c` and returns 2 for an invalid expression. Read the prompt's git files without blocking on a FIFO, and treat repeated `**/` as one.
- Close pipe descriptors in a pipeline stage before its redirections, so `cmd 5>file | …` keeps the file open. Keep process substitutions and coprocesses working when the shell's stdin or stdout is closed. Keep the terminal descriptor at 10 or above.
- Start `git` for the prompt and `man` for `generate-completions` with `posix_spawn` instead of forking the shell on a worker thread. Workers no longer run traps, and `generate-completions --jobs` uses at most 64 threads.

## [2.0.1] - 2026-12-08

### Added

- Add `cjshopt status-line-under-menu` to show the status line below menus.
- Add `cjshopt history-preview` to limit the selected history entry to a configurable number of rows.
- Add `cjshopt history-tag-expansion` to control whether history search expands the selected entry's metadata tag.

### Changed

- Disable completion previews by default. Set `cjshopt completion-preview` to a row count or use `on` to use the available rows.
- Ignore mouse wheel events that would move the menu selection past either end of the list.
- Derive the build version from Git tags. Untagged builds use the next patch version with a prerelease label.
- Remove unused code and legacy paths in the parser, executor, and editor.

### Fixed

- Pass command arguments to executable `.cjsh` scripts. Run the script in a separate shell so its exit leaves the caller running.
- Preserve pasted script text and history entries. Keep bracket negation literal during history expansion.
- Correct editor highlighting and diagnostics for case patterns, functions, arithmetic, and variable references.
- Preserve literal bytes in here-strings and exported values. Keep quoted `exec` arguments separate from redirections.
- Keep assignment syntax separate from ordinary command arguments in both dialects.
- Accept line continuations in scalar assignment names and before the equals sign in both dialects.
- Preserve the dialect-specific exit status for parameter expansion errors, regardless of the error message.

## [2.0.0] - 2026-12-07

### Added

- Add `cjshopt prompt-refresh` to redraw `PS1` and `RPROMPT` at an interval while you edit. It keeps clocks and the Git segment current, and it is off by default.

### Changed

- Speed up word expansion by appending literal arguments directly and scanning unquoted text between IFS delimiters.
- Speed up terminal redraws in the line editor.
- Organize the user documentation into guides for installation, daily use, editing, configuration, themes, and scripting.

- `cjsh -n` reads scripts with a new lexer, syntax tree, and parser. All 78 scripts of the release corpus pass, each in less than 0.2 seconds. This includes `configure` scripts with 59,000 lines. Before this change, 28 of these scripts took more than 20 seconds, and 36 failed with a syntax error.
- `cjsh -n` reports the first syntax error with its line number and exits with status 2, as dash does. It now rejects a `$( … )`, a quote, or a compound command that the script does not close.
- One set of grammar rules defines the differences between native and `--posix` mode for `cjsh -n`. In `--posix` mode, `cjsh -n` reports each bash extension, such as `[[ … ]]` or `${x:1}`, as not available in POSIX mode.
- `cjsh -n` reads all of standard input before it checks the syntax. A 2,000-line function on standard input takes about 0.01 seconds. Piped scripts use the tree executor.
- Piped standard input and the continuation prompt of the interactive command line find the end of each command with the syntax tree parser. Each check reads only the new line, so a 1,000-line function on standard input takes about 0.1 seconds. Before this change, it took 11 seconds. A backslash at the end of a comment no longer joins the next line to the comment.
- `cjsh -c`, script files, piped standard input, sourced files, `eval`, and the interactive command line read and run one complete command at a time, as bash and dash do. The commands before a syntax error run, and the error names its line in the script. Before this change, a syntax error anywhere in the script stopped all commands. Both dialects now use the syntax tree for every pipeline and substitution. This release removes the legacy executor and its environment setting.
- The syntax tree now runs loops, conditionals, case branches, functions, and command groups. Native aliases expand when the command runs. POSIX aliases expand before execution. Multiline command substitutions run one complete command at a time.
- On the new path, each here-document body comes from the syntax tree. In native mode, an unquoted body now joins a line that ends with a backslash to the next line, as bash does.
- SIGINT and SIGTERM stop a long `cjsh -n` check within one second. Before this change, cjsh ignored both signals until the check ended.
- History expansion reads quotes and words with the lexer of `cjsh -n`. A `!` in a comment stays literal, as in bash. Word designators such as `!:2` count a command substitution as one word.
- Syntax highlighting reads quotes, substitutions, parameters, comments, and here-documents with the lexer of `cjsh -n`. A `$'…'` string with `\'` is one string, and a quoted `}` stays inside `${…}`.
- Completion reads quotes and words with the lexer of `cjsh -n`. After `cmd "$(echo ")"`, the next word starts a new completion. A quote in a comment no longer opens a quote.
- Syntax validation, the status line, and the command split of the highlighter read quotes, comments, and substitutions with the lexer of `cjsh -n`. A `;`, `;;`, or blank inside `$( … )` no longer splits a command or an argument. A `<<` in a comment starts no here-document check.

### Fixed

- `getopts` starts at the first option character when `GETOPTS_POS` is below one.
- If a pipeline reaches the file descriptor limit during setup, cjsh closes the pipes it already opened. Later commands can use those descriptors.
- Retry interrupted waits for child processes during shell and subshell exit.
- Display malformed UTF-8 bytes individually in the editor and preserve their original values when the command runs.
- Preserve control bytes in `PS4` and match directory names literally in trace prefix and suffix patterns.
- Split expanded fields on whole UTF-8 characters in `IFS`. Quoted `"$*"` uses the first complete character between parameters.
- Honor ANSI-C quotes inside prefix and suffix removal patterns, including when double quotes surround the expansion.
- Resume a stopped non-interactive shell after `SIGCONT` even when the terminal stop arrived during a foreground command.
- POSIX login shells can load profiles that define functions with guarded calls to native builtins.

- Native `[[ ]]` string comparisons preserve spaces and quoted pattern characters in their operands.
- A missing here-document delimiter preserves the final body newline, including when the input ends immediately after a word.
- In native mode, an assignment value expands `~` at its start and after each unquoted `:`, as in bash and POSIX mode. Before this change, `f=~/f` stored the text `~/f`.
- An unquoted here-document body reduces `\\` to `\` and `` \` `` to `` ` ``, as POSIX specifies. Before this change, both kept their backslash.
- The words of a `for` or `select` loop expand from the syntax tree. An expansion error in them is reported. Before this change, `for i in $((1/0))` ran no iteration and gave status 0.
- With `set -u`, an unset parameter in a pipeline or a positional parameter past `$#` is an error that ends the script. Before this change, native mode printed `echo $y | cat` as `$y`, and `$2` expanded to nothing.
- In native mode, `${u:-'$HOME'}` gives `$HOME`, as in bash. Before this change, native mode expanded each `$name` in the value of `${…}` a second time.
- The words of a simple command expand from the syntax tree in both dialects: parameters, `$@`, `$*`, command substitutions, arithmetic, quotes, `$'…'`, and a leading `~`. IFS splits only the results of unquoted expansions, as POSIX specifies. Before this change, `IFS=:; set -- a:b:c` gave three parameters, and native mode dropped a parameter next to a quoted part, as in `x$x`.
- In a command with several assignments, each one takes effect before the next one expands, as POSIX specifies. `x="a b" y=$x` now sets `y` to `a b`.
- `s="${s}x"` and `s=$s...` append to a long value in place. 40,000 appends take about 0.1 seconds in each dialect, twice the time of 20,000. Before this change, 20,000 appends took 1.6 seconds natively and 3.3 seconds in `--posix` mode.
- A command with only assignments in a compound command expands its values from the syntax tree. A value with a parameter next to a quoted part, as in `s="$s"y` or `s=$s"z"`, is now complete. Before this change, native mode dropped the parameter.
- Let functions read and change local variables declared by their callers, as bash does (dynamic scope).
- A script continues after a child returns status 130. Ctrl-C still stops the active command line.
- An escaped `~`, as in `\~tt`, is literal in native mode. Before this change, native mode expanded it to a path in the working directory.
- An escaped brace, as in `x\{a,b\}`, is literal in native mode. Before this change, native mode used it for brace expansion.
- `~/` expands to the home directory with the slash in native mode, as in bash. Before this change, native mode dropped the slash.
- Lock the editor's key event queue. The async Git prompt worker thread and the editor thread could change it at the same time.
- `cjsh -n --posix` and the syntax tree accept `;&` in a `case` command, as POSIX.1-2024 specifies. Only `;;&` is an extension. Before this change, both were reported as not available in POSIX mode.
- `cjsh -n` and the syntax tree reject a `[[ … ]]` command whose parentheses do not balance, such as `[[ x =~ ^)a ]]`, as bash does.
- `getopts` keeps a readonly `OPTIND` and reports it. If the destination name or `OPTARG` is readonly, `getopts` reports the variable and returns 2. Before this change, `getopts` changed readonly variables.
- In `--posix` mode, an alias in an `if`, a loop, or a function body expands, as in bash. Before this change, `alias x="echo hi"` followed by `if true; then x; fi` reported `x: command not found`.
- A `;` or `&&` in a backquote substitution no longer splits the command, so `` echo `true; echo a` `` prints `a`. Before this change, it printed `` `true `` and `` a` ``.
- The body of a backquote substitution loses the backslash before `$`, `` ` ``, and `\`, and in double quotes before `"`, as POSIX specifies. A nested backquote with a here-document now runs.
- Each command substitution body runs from the syntax tree, also a body on one line. `` x=`cat <(echo hi); echo q` `` no longer hangs.
- Command substitution drops each NUL byte from its output and prints a warning, as bash does. Before this change, the value kept the NUL byte, and `${a#?}` could not remove it, so a loop that removed one character at a time did not end.
- A command substitution child that runs shell commands ends when its parent shell is gone. Before this change, the child of a killed shell could run for hours.

### Security

- The output of an unquoted command substitution is data. Before this change, cjsh ran output that had a `|` as a pipeline, so `echo $(echo "a | echo X")` ran `echo X`.
- The value of `${name:-word}` and the other parameter operators is data. Before this change, cjsh read a `|`, `>`, `<`, `&`, `;`, or parenthesis in the value as shell syntax. So `${x:-$y}` could run a command or create a file from the value of `y`.

## [1.5.15] - 2026-12-03

### Fixed

- Keep keys typed while an agent executor runs when the reply is plain text. Discard pending keys for suggestions and errors.
- Use `@@ ` as the example agent trigger prefix in the usage text and the documentation. The old example `: ` also matches the shell `:` command.

### Security

- Run the Git status check in the prompt with options that turn off repository hooks and fsmonitor, and without running Git in submodules. Skip the check when the configuration of the repository defines a filter driver or a Git LFS extension, or makes it a partial clone.
- Use the account home directory when `HOME` is unset or empty. Never use a shared directory as the home directory. When cjsh finds no home directory, it writes no startup, history, or cache files.
- Reject agent command suggestions that contain control characters. Show control characters other than newline and tab in suggestion descriptions with the glyphs of the command line.
- Show control characters other than newline and tab in agent answers, errors, and executor stderr with the glyphs of the command line.
- Document that other local users can read an agent request while the executor runs. Report `agent request too long` when the request does not fit in the executor arguments.
- Show directory names, Git branch names, and the window title in the prompt and in `PS4` trace lines as literal text. Limit the `[width=N]` markup to the terminal width.

## [1.5.14] - 2026-12-03

### Added

- Add conformance tests with pass lists that only grow: the Oils spec files and the yash POSIX tests, in native and `--posix` mode. The Oils and yash checkouts stay outside the repository at pinned commits. A CI job runs them.
- Add a corpus check that runs `cjsh -n` on scripts from the Oils checkout and on generated scripts. Each script on the pass list must pass in 2 seconds.
- Add a crash matrix that runs cjsh on redirection prefixes, compound commands, and endings in `-c`, file, and standard-input modes. A crash that is not on the known-crash list fails the test.
- Add `validation_fuzzer`, a second fuzz target for the syntax validation that `cjsh -n` uses. Add inputs for known crashes to the fuzz corpus.
- Add the `ERR` trap and `set -E` (`errtrace`) to the native dialect, with bash semantics. `--posix` mode rejects both, as dash does, and `trap` with a bad condition no longer ends a `--posix` script.
- Read `$'…'` quoting in the native dialect, as `--posix` mode already does.

### Fixed

- End a forked child, such as a command substitution, when an error such as `set -u` stops it. Before this fix, the error unwound into the child's copy of the parent shell: the message appeared twice, and x86_64 release builds crashed with status 139.
- Give the terminal back to the original process group when an interactive shell with job control exits or runs `exec`, as bash does. Before this fix, the next shell on that terminal could not take the terminal, ran without job control, and hung when a foreground child stopped.
- Check the working directory once for each redraw. When PATH held a relative entry such as a literal `~/bin`, each command word called `getcwd`, and a key in a line with 2,000 commands took about 28 ms. It now takes about 8 ms.
- Show control characters in the command line as visible glyphs: caret notation such as `^[` for ESC, and `<9b>` for a C1 control or a stray byte 0x80 to 0x9F. Before this fix, a recalled history entry or an agent suggestion could send raw escape sequences to the terminal. The command still runs with the original bytes.
- Read history entries with long working directories correctly. Before this fix, a header longer than 511 bytes split into an extra junk entry, and the next save wrote that entry back.
- Restore the terminal modes when cjsh ends by SIGABRT, and set the editor's raw modes again after SIGSTOP and SIGCONT. Before this fix, an abort left the terminal without echo, and typing after a resume went to the terminal in cooked mode.
- Escape special characters and terminal control bytes in completed file names, including C1 controls and bytes that are not valid UTF-8. A completed name now reaches the command as the same bytes.
- Read `$$'x'` as `$$` followed by `'x'` in `--posix` mode, as bash does. Before this fix, the shell printed `$x`.
- Keep the quote style of a quoted or escaped word when Tab completes a file name, and replace only the typed path component. Before this fix, `"aa m<Tab>` and `aa\ m<Tab>` changed the argument, and `~<Tab>` deleted text before the word.
- Start at most one manual-page reader for each Tab, also for subcommand documentation. Run `man` with `MANPAGER=cat`, which also works with mandoc and BusyBox. Before this fix, one Tab could wait for up to 10 readers before it showed the menu.
- Reuse the directory listing for completion hints while the directory does not change. Before this fix, each key read the whole current directory again, which took about 30 ms in a directory with 50,000 entries.
- Run a command file without a `#!` line as a `/bin/sh` script when the C library does not. Before this fix, such a file failed with `exec format error` on musl.
- Fix lint findings that failed the lint job.
- Treat a reserved word after a redirection as a command name, as bash and dash do. Before this fix, `>o for` and similar commands crashed the shell.
- Run a single command that follows a compound command without its `;` terminator. Before this fix, `for i in 1; do :; done; touch target;` created a file named `target;`. A failed command in a one-line `if` or `case` body no longer skips the commands after it.
- Run the commands that follow `esac`, also in a function body and in a subshell.
- Connect a loop, `if`, or `case` command to a pipe that follows `done`, `fi`, or `esac`. Before this fix, the shell ignored the pipe, and `while :; do echo y; done | head -1` did not end.
- Stop the script when `break` or `continue` gets a count that is not a number. Before this fix, the loop did not end.
- Accept `set -euo pipefail` and other flag clusters that contain `o`. `set` now checks all options first and changes no option when one of them is not valid.
- Stop a non-interactive shell after an error with `set -e`, an unset parameter with `set -u`, `${name?word}`, or a syntax error, also in the native dialect and on standard input. Interactive shells keep running.
- Make `exit` leave a script or a subshell immediately when background jobs run. Only an interactive top-level shell asks for confirmation.
- Keep the redirections of a background command, and run a background function call. Before this fix, `cmd > file &` wrote to the terminal and `f &` failed with `command not found`.
- Keep the full output of `$(…)` and wait for a `( … )` subshell when a trapped signal arrives. Before this fix, the output was cut short, and the subshell kept running after the shell continued.
- Let a non-interactive shell wait for its foreground child after SIGINT, as bash does. If the child dies from SIGINT, the shell runs the `EXIT` trap and then exits by SIGINT. If the child handles SIGINT, the script continues. Before this fix, the shell exited at once with status 130 and left the child running. Subshells and `$(…)` children stay in the shell's process group when job control is off, so a SIGINT to the group reaches them.
- Return from `wait` with a status above 128 when a trapped signal arrives, as POSIX requires. Before this fix, `wait` ran the trap and then waited again until the job ended.
- Remove the executor's record of a background job when `wait`, `fg`, or a job notice removes the finished job. Before this fix, each finished background job kept about 600 bytes until the shell exited.
- Print job start and completion notices only in an interactive shell, as bash does. Show a background subshell or brace group in `jobs` output as `( … )` or `{ …; }`, not as `__INTERNAL_SUBSHELL__`.
- Ignore SIGINT and SIGQUIT in a background command when job control is off, as POSIX requires. Run the trap for a signal such as SIGURG that has no dedicated handler state. Before this fix, `trap … URG` never ran.

## [1.5.13] - 2026-11-27

### Fixed

- Prevent prompt flicker during agent status updates, background Git checks, job notifications, and menu transitions.
- Preserve literal text during POSIX field splitting, including when `IFS` contains a character used in an unquoted word.

## [1.5.12] - 2026-11-09

The v1.5.11 release did not complete. This release includes all changes since v1.5.10.

### Added

- Add `cjshopt scrollbars on|off|status` and corresponding isocline APIs to control input and menu scrollbars. Scrollbars remain enabled by default.
- Add scrollbars for multiline input clipped by line limits, terminal height, or helper rows. With prompt mouse capture enabled, support track clicks and thumb dragging.
- Add mouse-wheel navigation over scrollable multiline input in simple and smart mouse modes. Each wheel event moves the cursor one rendered row.
- Add combined AddressSanitizer and UndefinedBehaviorSanitizer CI checks. Add a seeded parser fuzzer with bounded CI runs and saved failure artifacts. Expose the `CJSH_ENABLE_UBSAN` and `CJSH_BUILD_FUZZERS` build options.

### Changed

- Reuse bounded token caches for commands, aliases, pipelines, and redirections. Skip variable expansion and marker scans when input has no relevant syntax.
- Extend optimized pattern-endpoint matching to supported ASCII patterns in UTF-8 locales while retaining locale-sensitive fallback behavior.
- Centralize `cjshopt` dispatch, help, and completions in one registry for all 54 subcommands.
- Use one ordered representation for redirections and shared job records for execution and job control. Remove duplicate expansion, redirection, and child-status paths.
- Avoid repeated completion canonicalization and hash lookups. Use automatic cleanup for completion sessions and shared handlers for editor submission and menu mouse input.
- Move compiled test executables and helper libraries into `<build-dir>/tests/`. Keep the shell executable at `<build-dir>/cjsh`.
- Keep release memory limits enabled while reporting the RSS budget as skipped in sanitizer builds. Other resource checks remain active.

### Removed

- Remove unused core helpers, fields, metadata, build definitions, test scaffolding, and an unreferenced documentation image. Limit isocline cleanup to unreferenced private helpers and declarations.

### Fixed

- Make noninteractive `-n` and `noexec` check syntax without expansion or execution in both dialects. Interactive shells warn and ignore the option, with normal startup-file and PATH initialization.
- Keep exit statuses 253–255 as ordinary command results. Track `return`, `break`, and `continue` separately, and restore loop scope across nested evaluation and traps.
- Preserve `&&` and `||` after arithmetic expansion, including nested arithmetic, subshells, and short-circuited commands.
- Recognize loop and conditional boundaries across mixed line layouts, including nested blocks, inline branches, and commands after `fi`. Keep interactive continuation and syntax-only checks consistent with execution.
- Prevent `printf` from advancing beyond missing or exhausted arguments, including missing dynamic width and precision values.
- Preserve libc behavior on platforms that retry failed multibyte glob matches byte by byte.
- Keep multiline input rendering stable during scrollbar paging and dragging, clear stale row text, and remove the scrollbar on submission.
- Allow more time for the wrapped-input PTY check on slower macOS runners.
- Fix isocline's amalgamated include order so fuzzy-matching helpers are available before string-buffer code.
- Fix documentation for invocation flags, interactive `huponexit` and status-hint defaults, the startup configuration link, and WSL compiler guidance. Remove unsupported editor benchmark claims and obsolete debug-log instructions.

## [1.5.10] - 2026-10-07

### Added

- Add explicit `cjsh` and `posix` dialect selection through `--dialect` and `cjshopt dialect`, plus a `shopt` builtin for `autocd`, `extglob`, `globstar`, `huponexit`, and `expand_aliases`.
- Expand POSIX.1-2024 mode coverage with dedicated invocation, expansion, builtin, fatal-error, extension-restriction, and interactive regression tests, plus a POSIX mode reference guide.
- Restore `tools/lint.py` and enforce LLVM 23 formatting and static analysis in CI, including project headers, standalone headers, and tests. Add regressions for lint failures and release/install notice packaging.
- Add a security reporting and support policy, core and test contributor guides, isocline fork maintenance notes, and third-party notices for isocline and the adapted combining-character table. Include project and third-party license notices in release archives and CMake installations.
- Add a repeatable hotspot benchmark with alternating before/after runs for loops, direct function calls, redirections, and glob expansion.
- Agent mode can answer general questions with `{"text":"..."}` responses printed to stdout. Executors can return `{"error":"..."}` to report a problem through `error_out`; executor failures and malformed responses also use standard stderr diagnostics instead of an error menu.

### Changed

- Standardize short invocation options across dialects: `-v` selects verbose mode, `-h` hashall, `-C` noclobber, `-m` monitor mode, `-s` stdin, `-H` history expansion, and `-O NAME` a shell option. Use `--version`, `--help`, `--no-colors`, `--minimal`, `--secure`, `--no-history-expansion`, and `--no-completions` instead of the former native shortcuts.
- Move extended-glob configuration from `cjshopt extglob` to `shopt -s/-u extglob`, and hangup-on-exit configuration from `set -o/+o huponexit` to `shopt -s/-u huponexit`. Interactive native shells retain automatic directory changes by default; `shopt -u autocd` disables them.
- Keep automatic completion menus dismissed after Escape until explicit Tab or a new prompt. Preserve inline ghost-text hints alongside passive menus, honor completion-preview settings after activation, and hide suggestions that only repeat the current word or append a space.

### Removed

- Removed the experimental Bash compatibility dialect, `--bash`, and `inherit_errexit`. Dialect selection now accepts only `cjsh` and `posix`. Bash shebangs no longer change the dialect or redirect executable scripts into cjsh; executable scripts use their specified interpreter.

### Fixed

- Reduce repeated function-body validation and copying, simple-command dispatch overhead, and descriptor backups for redirected leaf builtins while preserving nested execution and shell error handling.
- Avoid redundant metadata lookups during supported bracket and extglob expansion, and use bounded directory snapshots when highlighting many file arguments. Filesystem answers refresh on each redraw.
- Improve POSIX-mode alias expansion, compound function bodies and positional parameters, special-builtin error handling, dot-file lookup, `read` field splitting and EOF behavior, restorable option and trap output, and exit-trap status handling. Support POSIX.1-2024 `$'…'` quoting and `;&` case fall-through while tightening nonstandard-extension restrictions.
- Refresh command and filesystem caches even when filesystem timestamps have coarse resolution.
- Restore missing typeahead and fuzzy-matching sources in isocline's amalgamated build and guard platform feature macros, including macOS feature visibility.
- Preserve interactive input while validating function bodies, preventing parser-cache invalidation from crashing the shell.
- Process signals received during foreground process launch before waiting for the child, so TERM can exit the shell promptly.
- Wait for redirected agent replies before checking stdout in interactive tests, including executors that pause while the editor is quiet.
- Wait for command execution before sending TERM in the signal regression test, avoiding startup races in sanitizer builds.
- Reject `in` as a likely mistyped `for` or `select` loop variable in normal mode while preserving POSIX-mode compatibility. Diagnose unexpected `then` keywords at the malformed conditional header, including an `f`-instead-of-`if` hint, before reporting a later unmatched `fi`.
- Keep arrow keys in the editor while automatic completion suggestions are passive, except for Down at the end of the input buffer, which activates the menu.
- Preserve backslash-escaped spaces and tabs in command paths and arguments through field splitting, including pipelines and commands such as `Start\ VM.command`.
- Recognize quoted and escaped command paths during syntax highlighting, so existing files such as `./"Start VM.command"` are no longer marked as unknown commands.

## [1.5.9] - 2026-09-18

### Added

- Added regression coverage for interactive history expansion, escaped history records, passive completion-menu activation, and variable-assignment diagnostics in command lists and inline loops.

### Changed

- Passive automatic completion menus now activate on Up/Down or mouse-wheel input with the first candidate selected. Right accepts the first suggestion, and Tab immediately completes a unique match while activating the menu for multiple matches. Accepted completions refresh suggestions in passive mode and return focus to the command line.
- Status-line command hints now show builtin command names and include the names of defined functions.

### Fixed

- History expansion now uses the newest completed command instead of skipping it, including after failed commands and multiline pastes. Persisted newlines, tabs, and backslashes are decoded before history expansion, `history`, and `fc` use the entries.
- Variable validation now recognizes assignments throughout command lists, conditionals, and loops without treating assignment-like arguments, test expressions, or operators inside expansions as new variable definitions. Diagnostics retain the correct source line after multiline quotes.
- Made automatic-completion PTY cancellation wait for Escape to close the menu before sending more keys, preventing slow runners from combining the input into an Alt sequence.

## [1.5.8] - 2026-09-16

### Added

- Added opt-in `cjshopt history-directory-parents on|off|status` and matching isocline APIs to include commands from all ancestor directories up to `/` while directory-aware history is enabled. It works independently of `history-directory-subdirs` and excludes sibling branches. `Alt+P` toggles it temporarily inside the history menu.
- Added independent isocline menu-height setters/getters for completion, history, command palette, and custom menus, exposed through `cjshopt completion-menu-max-lines`, `history-menu-max-lines`, `command-palette-max-lines`, and `custom-menu-max-lines` (`<count|status>`). Ctrl+J inside any menu temporarily toggles between its configured limit and all available terminal space; closing the menu resets the toggle.
- Added opt-in `cjshopt completion-auto-menu on|off|status` and matching isocline APIs. Typing shows an unselected, live completion list; Tab activates navigation, mouse interaction, preview, and acceptance without inserting a common prefix or accepting a lone match. With prompt mouse clicking enabled, clicking a passive entry activates and selects it; header/footer clicks select the first entry. The activating click never accepts. After acceptance, refreshed suggestions stay visible in passive mode until Tab or another menu click activates them.
- Added scrollbars to overflowing completion, history, command palette, and custom menus, with click-to-page and thumb-drag scrolling that respect the existing mouse settings.
- Added regression coverage for automatic completion menus, history-based completion ranking, ancestor-directory history, menu sizing and scrollbars, quick history substitution, and isocline performance and allocation-failure handling.

### Changed

- Organized `cjshopt --help` into nine sections by purpose, with consistent descriptions and defaults, lines that fit an 80-column terminal, and shared guidance for persistence and subcommand help.
- Menu content-row defaults are now 15 for completion, history, command palette, and custom menus. Per-menu `cjshopt` overrides and the temporary Ctrl+J height toggle remain available.
- Completion menus now always use the full single-column list with scrolling, paging, and mouse support.
- Refreshed menu headers, result counts, shortcut footers, and selected-entry styling, with terminal-space calculations that account for wrapped headers and help text.
- Reduced isocline editing overhead with indexed completion deduplication, reusable history snapshots, compact undo/redo storage, geometric string-buffer growth, and faster printable-ASCII width checks.
- Extended the agent waiting-status shimmer across the configured command while preserving literal markup and UTF-8 characters. Color-disabled terminals retain the once-per-second timer.

### Removed

- Removed the shared `ic_set_menu_max_line_count()` / `ic_get_menu_max_line_count()` API and `cjshopt menu-max-lines`. Use the per-menu isocline APIs or `cjshopt` settings instead, and replace the old option in startup files.
- Removed the collapsed completion menu, its expand/collapse controls, and `cjshopt completion-menu-expanded` (including the corresponding isocline API). Remove this setting from existing startup files.

### Fixed

- Quick history substitution now rejects empty search text such as `^^` instead of rerunning the previous command, and preserves text after the closing caret in expressions such as `^old^new^ extra`.
- Made history-sort PTY assertions handle wrapped headers at a fixed terminal width, avoiding false failures after adding the ancestor-directory status field.
- Made automatic-completion PTY checks wait for the expected screen state, avoiding false failures while mouse release or menu redraws are still being processed on slower runners.
- Successful bare-command history entries now defer to available regular command completions, so commands such as `lazygit` keep their executable description and trailing space as well as their history priority.
- Regular completions now retain priority from matching history when duplicate history suggestions are removed, preserving file and directory suffixes and command, option, subcommand, and value descriptions before applying result limits. Commands used with arguments also boost the bare command name, so `git clean -xdf` in history prioritizes `git`.
- Ranked matching command names shortest first with alphabetical ties before applying completion limits, so commands such as `git` precede `gen_bridge_metadata` for `g` in Tab completion and automatic suggestions.
- Passive automatic completion menus now reuse the prompt's PATH cache and defer manual-page lookups and dynamic completion providers until an explicit Tab request, avoiding expensive searches on each keystroke, especially on WSL.

## [1.5.7] - 2026-09-15

### Added

- Added cursor-aware status-line command hints showing executable paths and available descriptions, builtin and keyword summaries, function sources, and alias or abbreviation expansions. Hints also work after pipes and command separators, disappear in arguments, and respect `status-reporting` settings.
- Added regression coverage for command-hint resolution, cursor movement, literal markup escaping, and agent progress timing, animation, cancellation, and color-disabled behavior.

### Changed

- Replaced the agent waiting indicator with `Running [0s]: <configured command>`, showing the selected executor and elapsed time with a subtle text shimmer. Color-disabled terminals keep only the once-per-second timer, and progress resets for each request and clears on completion or cancellation.
- Styled command-hint sources consistently with completion menus and reused cached or registered descriptions without fetching manual pages or executing prompt input while typing. Cursor-only refreshes avoid repeating syntax validation or user status callbacks.

## [1.5.6] - 2026-09-15

### Added

- Added directory-aware interactive history with `cjshopt history-directory` and `cjshopt history-directory-subdirs`, both off by default, to scope arrow-key recall, fuzzy search, and history completions to the current directory and optionally its descendants. `Alt+D` and `Alt+N` toggle these settings temporarily inside the history menu.
- Added customizable `heredoc-delimiter` highlighting for opening and closing markers, including quoted or escaped delimiters, multiple heredocs, and `<<-` tab stripping. Heredoc bodies now use string styling rather than command highlighting.
- Added regression coverage for directory-scoped history, heredoc highlighting, completion lookup behavior, and glob and extended-glob matching endpoints.

### Changed

- History records now capture the physical working directory before command execution and deduplicate repeated commands per directory. Older records remain available in global history; `history`, `fc`, and history expansion continue to use the full history.
- Improved syntax-highlighting and completion hot paths with bounded per-redraw lookup caches, fewer redundant PATH and filesystem checks, earlier spell-correction filtering, and lighter history metadata parsing.
- Optimized pattern-based parameter trimming and replacement by reusing matching endpoints, and reduced repeated work when matching overlapping or empty extended-glob alternatives.

### Fixed

- Made history-menu mouse-click PTY coverage independent of the parent terminal width, checking both wrapped and single-row history headers.

## [1.5.5] - 2026-09-12

### Added

- Added an `Alt+O` browser shortcut and command-palette action that opens URL input directly or runs a web search for non-URL buffer text using the configurable `BROWSER` launcher.

### Changed

- Moved prompt internals into the core module layout and refreshed related keybinding application paths.
- Improved parser and interpreter hot paths with broader coverage for token dispatch, variable lookup, and redirection-focused regression scenarios.

### Fixed

- Fixed command-substitution evaluation in loop and `select` expressions so nested substitution results are handled consistently.
- Fixed `Alt+O` handling on WSL terminals by recognizing the escape sequence emitted for the key chord.
- Stabilized shell lifecycle and process-cleanup regressions by tightening synchronization in niche race-prone test flows.

## [1.5.4] - 2026-09-10

### Changed

- Updated repository links, badges, Codacy links, and clone commands for the GitHub repository rename to `CadenFinley/cjsh`.
- Standardized the changelog format and documented all tagged releases back to 1.0.0.
- Use each version's changelog entry as its GitHub release notes.

### Fixed

- Fixed GitHub Pages links in the documentation, shell help, and first-run message to use the new `/cjsh/` site URL.
- Restored normal PATH initialization in `--minimal` mode, including system paths for login shells and fallback paths when PATH is missing or empty.

## [1.5.3] - 2026-09-10

### Added

- Added `cjshopt line-wrap-marker <char|''|status>` and matching isocline APIs so wrapped-line markers can be customized with a single printable character or disabled with an empty string.
- Added and stabilized PTY coverage for wrap-marker customization, history navigation behavior, and `vim` profile interactions.

### Changed

- Improved interactive history navigation so `Up` and `Down` at the end of the buffer move through history with recalled entries placing the cursor at the end, while `Shift+Up` and `Shift+Down` navigate history from any cursor position.
- Updated wrapped-line marker behavior and documentation so marker width is reserved only when a marker is configured, including support for wide printable Unicode markers.
- Expanded syntax regression coverage with generated validation probes and focused tests for function/control-flow edge cases.

### Fixed

- Fixed wrapped-line rendering and menu layout interactions to avoid an extra padding column and keep redraw behavior consistent when the marker is customized or hidden.
- Fixed multiline function and control-flow parsing and validation so inline and multiline forms, quoted delimiters, and keyword-like arguments are handled correctly in both interactive checks and `-n` syntax mode.

## [1.5.2] - 2026-09-10

### Added

- Added Windows WSL 2 CI coverage for Ubuntu 24.04 x86_64, running the full CTest suite as an unprivileged user from a checkout in the Linux filesystem.

### Changed

- Extended cached PATH filename lookup to Tab completion, status-line analysis, and command-error suggestions, checking executability only for matching candidates and refreshing lookups on explicit Tab requests.
- Kept explicit command queries such as `type`, `which`, and `command -v` validating executable paths against the filesystem while avoiding unnecessary PATH lookups for shell builtins.
- Expanded regression coverage for completion refreshes, executable filtering, command suggestions, explicit command lookup, and PATH restoration.
- Replaced timing assumptions in shell lifecycle and background-job notification tests with synchronization suitable for slower WSL runners.

### Fixed

- Fixed `command -p` PATH restoration so empty and unset values are preserved after command execution and descriptive queries.
- Preserved known command names from searchable PATH directories that cannot be listed so they remain available as completion candidates.

## [1.5.1] - 2026-09-09

### Changed

- Improved command and syntax-highlighting lookup paths to cache PATH command names during interactive redraws, reducing repeated filesystem scans for incomplete prefixes.
- Updated inline completion hints to stay cache-only while typing: hint generation now avoids launching manual-page scraping and dynamic value providers until explicit Tab completion.
- Ran a broad clang-tidy cleanup pass across core and isocline modules to refresh diagnostics and consistency in shared code paths.
- Expanded regression and benchmark coverage for hint-fetch deferral, dynamic-provider gating, interactive PATH cache lifecycle, and cross-shell timing baselines.

### Fixed

- Fixed interactive PATH cache invalidation for relative PATH segments and working-directory changes so executable discovery updates correctly between prompts.
- Fixed cached-name completion filtering so non-executable files are rejected even when name-only PATH indexing is active.

## [1.5.0] - 2026-09-09

### Added

- Added and expanded regression coverage for startup interruption policy, terminal selection/recovery, process-group launch races, and command-palette/menu cleanup scenarios in PTY drivers.

### Changed

- Replaced the legacy `tests/run_shell_tests.sh` flow with CTest-first test execution across developer docs and CI helper scripts.
- Applied broad performance and cleanup passes across startup, history loading, parser/interpreter paths, completion, and isocline rendering.
- Improved musl CI token-validation stability and aligned release/developer documentation with the CTest workflow.

### Removed

- Removed the internal `--startup-test` shell flag and dropped `cjshopt login-startup-arg`, simplifying startup option handling and related documentation/completions.

### Fixed

- Fixed startup hangs triggered by special files and orphaned process groups during startup policy handling.
- Fixed command-palette action execution so the menu is dismissed and redrawn before the action runs, preventing stale UI artifacts on terminal resumes.
- Fixed spurious process-group launch failures on macOS foreground command paths.

## [1.4.15] - 2026-09-08

### Added

- Added `cjshopt menu-max-lines <count|status>` to limit content rows in completion, history, command palette, and custom menus. The default is 50 rows, including expanded item previews; headers and help text use separate rows. Positive counts above 256 are clamped to 256.
- Exposed menu height configuration through the isocline API with `ic_set_menu_max_line_count()` and `ic_get_menu_max_line_count()`.
- Added regression coverage for menu height defaults and bounds, command validation, quiet startup configuration, terminal fitting, scroll margins, paging, and expanded preview rows across menu types.

### Changed

- Applied the shared `multiline-bottom-lines` scroll margin, defaulting to 3 rows, around selected menu items. Menus respect the configured content limit and shrink to fit the terminal.
- Updated builtin help, completions, and editing documentation for menu height and shared scroll-margin settings.

### Fixed

- Corrected menu paging so the selected item stays within the new page's scroll margins and subsequent rendering preserves the requested page, including Page Up in expanded completions.
- Made menu viewport PTY tests drain redraw output as soon as it arrives, preventing macOS CI timeouts during long navigation sequences.

## [1.4.13] - 2026-09-08

### Added

- Added isolated coverage for path-file ordering, literal entries, deduplication, skipped inputs, fallback paths, and startup bypass modes, plus startup and nested-toolchain regressions.

### Changed

- Replaced `--login-path` with `--no-system-paths`. Native login shells now read `/etc/paths`, then non-hidden files in `/etc/paths.d` in filename order, before merging inherited entries without duplicates. Non-login shells initialize PATH only when it is missing or empty.
- Read system path files directly without invoking `path_helper`. Removed the former Linux-specific PATH/MANPATH additions and preserve inherited MANPATH. Updated invocation help, completions, and startup documentation.

### Fixed

- Restored a working PATH when starting cjsh from a terminal without an inherited PATH, using standard defaults when the system path files supply no entries.
- Preserve a nonempty inherited PATH exactly in non-login shells, including ordering, duplicates, and empty components, so nested shells retain virtual-environment and custom-toolchain precedence.

## [1.4.12] - 2026-09-07

### Added

- Added PTY regression coverage for tall and wrapped multiline completion previews, prompt-prefix layouts, resize handling, and acceptance and cancellation behavior while preview shortening is active.

### Changed

- Reworked completion-menu rendering so each candidate stays on one menu row, previewed multiline replacements stay at the prompt, and oversized previews are shortened with `...` while keeping menu controls visible.
- Updated completion-menu documentation to describe single-row entry rendering and shortened preview behavior.

### Fixed

- Limited startup-benchmark binary discovery to the `cjsh` shell executable so helper test binaries such as `cjsh_test_runner` are excluded.

## [1.4.11] - 2026-09-07

### Added

- Added `suspend [-f]` for interactive shells, restoring external terminal modes while the shell is stopped and waiting for foreground ownership when it resumes. Login shells require `-f`; POSIX shells do not support the command.
- Added native startup controls: `--config-dir DIR` and `CJSH_CONFIG_HOME` select the root for native startup files, while `--no-config` skips automatic native, POSIX, and platform-login startup processing. Added explicit `--login-path` platform setup for native login shells.
- Added safe startup policy for POSIX `ENV`, including expansion without field splitting or command evaluation, and reject execution when real and effective user or group IDs differ.
- Added durable concurrent history storage: writers share a lock, atomically commit complete snapshots, preserve metadata and frequency counts, and leave in-progress editor input private to its own session.
- Added permanent terminal-selection regressions for repeated startup benchmarks, redirected PTYs, read-only stdin, and fully redirected stdio.
- Added regression coverage for startup policy, lifecycle and shutdown ordering, terminal contracts and recovery, concurrent history writers, interactive menu interruption, loop syntax, and CTest result summaries.
- Added CMake presets licensing metadata and release-oriented test configuration.

### Changed

- Updated interactive startup sequencing so handlers are installed before startup files, `-i -c` sources interactive configuration before running its command, and scripts or standard input supplied to an interactive invocation finish without entering the prompt loop.
- Updated exit, signal, and shutdown handling so `cjshexit`, `EXIT` traps, and login logout configuration run once in order for normal exits and untrapped HUP or TERM. Interactive shells now enable `huponexit` by default and resume stopped jobs before sending them SIGHUP.
- Updated history search to retain the live draft separately from committed entries and improved fuzzy matching for history queries.
- Preserved external canonical terminal settings after foreground commands while keeping editor bindings independent; stopped foreground jobs retain their own terminal modes for `fg`.

### Fixed

- Fixed interactive job-control terminal selection to prefer stdin and stdout before `/dev/tty`, preventing PTY-based startup benchmarks from taking the caller's terminal and suspending the benchmark job while retaining support for redirected stdio.
- Restored terminal input that arrives during terminal-query handling, correctly route editor output to the controlling terminal, and preserve signal dispositions across editor use, replacement, restart, and trap changes.
- Fixed `exit` status parsing and confirmation behavior, including Ctrl+D, repeated exits, `--force`, signed status operands, and invalid or extra operands.
- Fixed failed `exec` behavior in noninteractive POSIX shells, preserving shell nesting levels and returning the required 126 or 127 status.
- Fixed logical `cd` normalization, shell invocation identity during startup, unavailable persistence behavior, and completion/history interactions.
- Restored portable Linux CI builds and made startup and terminal-recovery tests resilient to system profile output and busy runners.
- Replaced fixed-delay partial-pipeline assertions with process-state synchronization and child release handshakes, including deliberately delayed startup and exit coverage to prevent intermittent macOS Intel release CI failures.

## [1.4.10] - 2026-09-06

### Added

- Added the `\\p` prompt escape for an abbreviated working directory: parent directories are shortened to their first character while the final directory name remains intact, including correct handling of hidden and UTF-8 directory names.
- Added automatic indentation for incomplete multiline input. Continuation lines inherit their existing indentation and add a level after block-opening delimiters and shell keywords such as `do`, `then`, and `in`.
- Added regression coverage for multiline indentation, custom-menu previews and mouse selection, loop-header syntax, descriptor redirections, terminal recovery, process cleanup, option parsing, prompt startup behavior, and error formatting.
- Added a 1,024-launch regression test for immediate `SIGTERM` delivery to background commands and pipelines under parallel load.

### Changed

- Updated the default primary prompt to use the abbreviated working-directory display. Startup refreshes the formerly built-in `\\W` default while preserving custom inherited prompts and prompts set by startup files.
- Improved custom-menu rendering by expanding the selected item's description into a bounded multiline preview, with mouse selection accounting for the preview's rows.
- Updated release-artifact CI to run the complete CTest suite with bounded parallelism, excluding only build-system configuration tests where appropriate.
- Expanded push CI to match the release workflow's platform and architecture coverage.

### Fixed

- Strengthened `for` and `select` header validation: loops now require a valid variable and either a literal `in` or the end of the header, report malformed headers consistently, and preserve correct empty-list and positional-parameter behavior.
- Corrected redirection backup handling so saved descriptors never occupy descriptors named by the command, preventing invalid descriptor duplications from succeeding. Shell terminal ownership is preserved when commands redirect or close the controlling terminal.
- Fixed foreground-child cleanup and signal handling so non-monitor foreground commands participate in orderly termination without being displayed as jobs; shell shutdown waits for children it terminates.
- Corrected builtin option parsing after `--`, including literal option-like operands for `declare` and `set`, and improved associated diagnostics.
- Prevented early signals, including `SIGTERM`, from being lost during command startup by blocking signals across `fork` until child signal defaults are installed.
- Fixed musl CI and release test permissions by giving the unprivileged test user ownership of the build directory before CTest writes logs and fixtures.

## [1.4.9] - 2026-09-06

### Added

- Added asynchronous job-completion and stop notifications above the interactive prompt while preserving the pending input, cursor position, and undo history. Notifications wait until menus and bracketed paste complete before redrawing.
- Added terminal recovery around prompt and idle hooks, foreground jobs, and monitor-disabled shells so cjsh reclaims the terminal, restores its input settings, and preserves pending input after programs alter terminal state.
- Added regression coverage for asynchronous job notifications, terminal-state recovery, foreground-terminal races, drag detection, mouse-capture resumption, completion context, and parallel CTest scheduling.

### Changed

- Improved smart mouse mode to suspend capture while dragging, including in interactive menus, so the terminal can select text. Capture resumes on a reported release, keyboard input, or supported focus-in events.
- Updated CI and developer guidance to run the complete CTest suite with bounded parallelism, covering shell files alongside focused C, C++, and Python tests.

### Fixed

- Suppressed completions while the cursor is inside a recognized existing command or shell keyword, preventing insertions such as a filesystem candidate into `then` while retaining completion for unfinished words and word endings.
- Corrected job-control synchronization, process-group handling, terminal recapture, and signal delivery across foreground jobs, notifications, and prompt recovery.

## [1.4.8] - 2026-09-05

### Added

- Added `cjsh-widget action <name>` so command-backed widgets and custom key bindings can invoke built-in editor actions directly.
- Added richer hook context: `preexec` functions receive the expanded command as `$1`, and `precmd` functions can read its duration in milliseconds from `CJSH_COMMAND_DURATION_MS` while retaining the command's exit status in `$?`.
- Added regression coverage for hook context, sourced-file returns, editor actions, foreground interactive widgets, login-shell terminal startup, idle timeouts in menus, quiet startup key overrides, and multiline completion metadata.
- Added regression coverage for empty-prompt history ranking, deduplication, configurable completion limits, legacy history metadata, builtin options, and error formatting.

### Changed

- Changed Tab completion at empty or whitespace-only prompts to offer unique history entries ordered by most recent use, then frequency, up to the `cjshopt set-completion-max` limit (default: 1000). No candidates are shown when history is disabled or unavailable.
- Aligned builtin help, completion metadata, and command documentation with supported options, startup modes, and immediately applied key-binding changes.
- Temporarily restore normal terminal mode while external custom-key commands run, then reacquire and redraw the active editor so interactive programs can safely read from the terminal.
- Allowed `return [status]` in sourced files to stop only the sourced file, propagate its requested status, and continue the calling script or function.
- Suppressed expected key-override warnings while startup files configure custom bindings.
- Stabilized interactive agent, idle-hook, shutdown, and signal tests with prompt synchronization, partial PTY-write handling, and reliable process cleanup.

### Fixed

- Corrected `history COUNT` to show the most recent entries and `cjshopt hint-delay status` to report the actual delay, including its 5000-millisecond maximum.
- Fixed `kill -s SIGNAL` and `kill -n SIGNUM` parsing and rejected malformed numeric signal and editor-option values.
- Standardized builtin and job-control diagnostics, rejected unsupported options and extra operands, and preserved operand uses of `-h` in `echo` and `test`.
- Prevented login-shell startup from stopping on `SIGTTIN` or deadlocking while taking ownership of its launcher's foreground terminal.
- Kept idle timeouts active inside completion, history-search, command-palette, and custom menus so they close cleanly before the idle hook runs.
- Collapsed unselected multiline completion-source labels to a single abbreviated line instead of allowing their metadata to occupy multiple menu rows.

## [1.4.7] - 2026-09-04

### Added

- Added `idle` shell hooks and `cjshopt idle-timeout` to run foreground idle actions after a configurable period without terminal input, then restore the pending editor buffer and cursor.
- Expanded job-control interfaces with `set -m` / `set +m`, `jobs -lprs`, `wait -fn -p`, running-job selection and hangup protection for `disown`, and PID support for foreground and job-management commands.
- Added dynamic work scheduling for `generate-completions --subcommands`, allowing discovered subcommands to be generated concurrently while deduplicating targets and reporting their progress.
- Added regression coverage for idle-hook interactions, function-definition syntax, generated completion scheduling, startup semantics, history/menu rendering, and job-control edge cases.

### Changed

- Improved history-search menus with compact metadata, expanded selected-entry metadata, multiline previews, and width-aware truncation.
- Updated `cjsh -i -c` startup behavior to source `.cjshrc` before running the command without entering the interactive loop; logout hooks now run consistently at shell shutdown.
- Improved interactive prompt handling for hooks and idle processing, including reliable restoration of terminal/editor state.
- Moved release helper scripts under `.github/scripts` and allow release validation to skip build-system tests where appropriate.

### Fixed

- Corrected function-definition validation and highlighting for `name() ( ... )` syntax.
- Strengthened process-group, foreground-terminal, stopped-job, pipeline, and signal handling across job-control operations.

## [1.4.6] - 2026-09-04

### Added

- Added completion-context and full-buffer regression coverage for ordinary, append, and indexed assignments; quoted and invalid assignment-like text; existing-word boundaries; and assignment-value completion.

### Fixed

- Prevented command and control-structure completions while the cursor is within an assignment name, avoiding corrupt insertions such as replacing the `i` in `i=$((i+1))` with an `if` block.
- Suppressed insertion completions when the cursor is immediately before an existing shell word, preventing unrelated text from being inserted before tokens such as a loop-closing `done`, while preserving completion within words and assignment values.

## [1.4.5] - 2026-09-04

### Added

- Added automated, tag-driven release builds for macOS Intel, Apple Silicon, and Universal2 plus glibc and static musl Linux builds on x86-64 and ARM64.
- Added release archive validation, SHA-256 checksums, build provenance attestations, generated release notes, and a non-publishing manual dry-run mode.
- Added Ctrl+C cancellation for in-flight agent executors, including process-group cleanup and restoration of the original editor request.

### Changed

- Consolidated release validation around the comprehensive shell suite, which includes the CTest-backed component and interactive tests without running CTest separately.
- Set the Intel and Universal2 macOS deployment target to macOS 12 while retaining native Apple Silicon builds for macOS 15 and newer.

### Fixed

- Made release integration fixtures independent of the working directory, root privileges, and host-provided setuid files.
- Guarded glibc-only memory trimming so static musl builds compile and run correctly.
- Stabilized interactive agent-mode synchronization on slower hosted Intel macOS runners.

## [1.4.4] - 2026-09-03

### Added

- Added a `firstboot` builtin that atomically creates the first-boot marker and suppresses the welcome banner, with help, completion, documentation, and regression coverage.
- Added regression coverage for agent-mode tool-use prompting, history exit-code ordering, filesystem deduplication, and the `firstboot` builtin.
- Added PTY regression coverage for terminal-height caps, resized multiline layouts, truncated history previews, and multiline history editing.

### Changed

- Ranked successful history completions ahead of filesystem matches and failed history entries after them, while omitting history suggestions duplicated by file or directory completions.
- Limited the history candidates considered per completion pass to keep mixed completion results focused.
- Allowed agent-mode command-writing executors to use tools while retaining the required JSON-only response format.
- Updated first-run guidance to use the new `firstboot` builtin instead of exposing the marker-file implementation.

### Fixed

- Capped selected multiline history previews to the available terminal rows, marked truncated previews with an ellipsis, and preserved the complete command when accepted.
- Kept multiline editor and menu rendering within the physical terminal height after accounting for prompt-prefix rows, including after terminal-height changes.
- Placed the cursor at the end of the first line when editing a multiline history-search result.

## [1.4.3] - 2026-09-02

### Changed

- Expanded command-substitution regression coverage to 40 cases spanning escaped operators, nested and backtick substitutions, quoted and unquoted output, `nounset`, brace expansion, pipelines, multiline Bash scripts, and byte-exact installer payloads.
- Verified the Homebrew installer payload remains byte-identical through command substitution and parses successfully when passed to Bash.

### Fixed

- Fixed quoted command-substitution output containing escaped quotes and pipeline syntax being reparsed as outer-shell structure, including installer commands such as `/bin/bash -c "$(curl ...)"`.
- Preserved parameter, arithmetic, command, and brace syntax emitted by command substitutions instead of expanding it a second time in the parent shell.
- Kept unquoted substitution output opaque until the correct field-splitting and pathname-expansion stages, including within pipelines and `case` values.
- Corrected delimiter matching for quoted substitution commands whose content ends with an even run of backslashes.

## [1.4.2] - 2026-09-02

### Added

- Added `--no-agent` to disable agent-assisted command writing for the current startup, including its activation keys, trigger prefixes, and command-palette entry.
- Added `--no-agent` support to persistent login startup arguments, shell help, command completions, and the user documentation.
- Added regression coverage for the startup disable state, option completion metadata, and interactive prompt synchronization.

### Changed

- Kept agent mode disabled while executor definitions load after `--no-agent`; it can still be deliberately restored with `cjshopt agent-mode on`.

## [1.4.1] - 2026-09-02

### Added

- Added PTY regression coverage for completion and history footers in standard-width and short multiline viewports.

### Fixed

- Restored navigation footers across completion menus, including menus where every candidate fits.
- Fixed history-search footers being clipped when headers, mouse status, or footer text wrap across terminal rows.
- Corrected completion and history mouse targeting when wrapped menu headers shift candidate rows.

## [1.4.0] - 2026-09-02

### Added

- Added provider-neutral agent-assisted command writing with configurable executors, trigger prefixes, activation keys, and a review-before-execution suggestion menu.
- Added associative arrays, namerefs, coprocesses, opt-in extended globs, case continuation, brace-range strides, and pattern replacement.
- Added `select` with `PS3`, tracing prompt support through `PS4`, and configurable `PS5` / `PS6` prompts for history search and the command palette.
- Added versioned rich completion specifications with nested subcommands, typed values, aliases, constraints, positional arguments, and dynamic providers.
- Added `cjshopt exit-confirmation`, multiline viewport controls, additional mouse-capture behavior, and interactive progress display for `generate-completions`.
- Added configurable syntax highlighting for completion and history menus, including single, all, and reverse modes.
- Added extensive coverage for agent mode, language compatibility, `select` and prompt variables, rich completions, isocline PTY behavior, job-control races, shutdown, parameter expansion, and POSIX regressions.
- Added a language compatibility inventory and substantially updated command, completion, editing, feature, theme, and non-POSIX documentation.

### Changed

- Improved completion context detection, man-page metadata extraction, file highlighting, multiline candidate display, and completion-menu rendering.
- Changed history search to support sortable fuzzy results, richer metadata, selected-entry previews, and dedicated prompt handling.
- Changed isocline menus to temporarily release mouse capture after off-target clicks and restore it on keyboard or focus-in input.
- Moved typeahead handling into isocline and reorganized completion, menu, fuzzy-search, and terminal internals into focused modules.
- Strengthened `--posix` mode rejection of non-POSIX syntax and builtins while documenting supported language boundaries.
- Hardened temporary-file creation and fatal diagnostics, enabled `_FORTIFY_SOURCE=2` outside Debug builds, and increased release optimization to `-O3`.

### Fixed

- Fixed job-control reporting and foreground-terminal races, including killed jobs and non-interactive execution stealing terminal control.
- Fixed queued-input loss across readline interrupts and several typeahead, line-feeding, and multiline prompt redraw issues.
- Fixed exit behavior, loop and subshell-grouping edge cases, and POSIX parsing, arithmetic, quoting, and expansion regressions.
- Fixed completion menus so the first candidate is selected immediately when multiple results are shown.
- Fixed completion-menu glitches, history metadata and preview handling, OSC 133 prompt markers, redirect highlighting, and incorrect auto-CD or spell suggestions.

## [1.3.3] - 2026-07-08

### Added

- Added `cjshopt completion-click-accept` (`on|off|status`) plus completion/help metadata and isocline plumbing for click-accept behavior.
- Added `cjshopt menu-highlighting` (`none|single|all|reverse|status`) to syntax-highlight completion and history menu items with the existing buffer highlighter.
- Added transient prompt variables `PS1_FINAL` and `RPS1_FINAL` to restyle submitted prompt lines after Enter.
- Added the `file-argument` syntax-highlighting style and broader path-argument highlighting for existing file arguments.
- Added split-unknown command merge completions to recover from accidentally separated command tokens.
- Added richer history-search metadata rendering with relative timestamps, exit-code suffixes, and metadata-key previews.

### Changed

- Changed `cjshopt mouse-clicking` from boolean toggles to `disabled|simple|smart|status` modes with explicit smart suspend/resume behavior.
- Changed completion and history menus to handle multiline candidates and entries with inline previews while preserving scroll/selection behavior.
- Changed history deduplication to prefer entries that carry exit-code metadata when duplicate commands are collapsed.
- Changed docs/reference coverage across commands, editing, features, and themes for the new completion click mode, prompt-final variables, and prompt-layout model.
- Simplified `README.md` by removing duplicated preset/testing/doc-preview sections now covered in dedicated docs.
- Expanded completion/highlighter/isocline regression coverage for click-accept toggles, multiline menus, metadata filtering, and mouse behavior.
- Continued cleanup/refactor passes across filesystem setup, parser helpers, loop handling, exec flow, and completion generation internals.

### Removed

- Removed `cjshopt prompt-cleanup`, `prompt-cleanup-newline`, `prompt-cleanup-empty-line`, and `prompt-cleanup-truncate`; use `PS1_FINAL` and `RPS1_FINAL` for submitted-prompt styling.

### Fixed

- Fixed history staging so interactive commands are recorded using expanded command text, with new regression coverage for `!!` replay behavior.
- Fixed completion-application edge cases where accepted completions could duplicate already-present single-line or multiline suffix text.
- Fixed unknown-command suggestion and highlighting paths to better handle accidentally split command tokens.
- Fixed status-line unknown-command suggestions by merging split-token candidates with standard suggestion output.
- Fixed multiline mouse-targeting and menu interaction edge cases in isocline PTY flows.

## [1.3.2] - 2026-07-07

### Added

- Added `cjshopt completion-spell-enter` (`on|off|status`) plus builtin completion/help metadata for the new toggle.
- Added isocline spell-on-enter plumbing (`ic_enable_spell_correct_on_enter`) and PTY coverage for Enter-time spell correction behavior.
- Added a dedicated function-pipeline job-control regression suite (`tests/core/test_function_pipeline_job_control.py`) and wired it into `tests/run_shell_tests.sh`.

### Changed

- Changed completion context scoping to track the innermost unclosed command substitution when completing inside `$(...)`.
- Refactored arithmetic-command parsing helpers into shared parser utilities and reused them across interpreter, conditional, and loop paths.
- Updated `exec`, `read`, and `generate-completions` internals for stricter option/error handling and cleaner execution flow.
- Synced local isocline behavior with newer upstream-oriented updates across completion, help, string-buffer, and TTY handling paths.
- Expanded shell/isocline/completion regression coverage for spell-enter toggles, kitty control-sequence decoding, mouse-status rendering, command-substitution safety, and function syntax cases.
- Continued cleanup passes across interpreter, exec, and builtin implementations.

### Removed

- Removed the deprecated release workflow file.

### Fixed

- Fixed Enter-submit behavior so spell correction stays opt-in while still allowing single-match auto-correction when explicitly enabled.
- Fixed command-substitution regressions where prior builtin stdout could leak into `$()`/backtick results and break follow-on redirections.
- Fixed negated command output handling so `!` forms respect quiet redirections without runtime noise.
- Fixed subshell-style function parsing/execution edge cases, including inline semicolon forms and variable-scope preservation.
- Fixed interactive job-control handling for function pipelines so foreground control and `tostop` scenarios do not spuriously stop jobs.

## [1.3.1] - 2026-07-04

### Added

- Added a command palette action (`command-palette`) with default `Alt+P` binding and searchable built-in actions.
- Added `cjshopt keybind ext` support for custom command bindings and palette-only snippets with optional titles.
- Added `cjshopt status-line-callback` for per-refresh shell-function status messages via `CJSH_STATUS_INPUT` / `CJSH_STATUS_OUTPUT`.
- Added `cjshopt completion-menu-expanded` to set expanded completion menus as the default behavior.
- Added `cjshopt mouse-clicking` and `cjshopt mouse-clicking-status-line` to control prompt-level mouse defaults and indicator visibility.
- Added new completion and PTY/isocline coverage for status-line controls, mouse toggles, command palette paths, and expanded completion defaults.
- Added automated release workflow support (`.github/workflows/release.yml`).
- Added `cjshopt status-reporting` to control validation output while retaining status-line hints.

### Changed

- Changed status-line composition to combine callback output, spell hints, and validation summaries with safer refresh/state handling.
- Updated completion/history/help UI copy and menu headers to surface mouse-active context and improve interaction hints.
- Refined keybinding and palette plumbing across core/isocline integration for startup-driven customization.
- Updated documentation for new 1.3.1 `cjshopt` toggles, callback behavior, and command-driven keybinding flows.
- Landed cleanup passes in filesystem internals and broad formatting normalization across touched modules.

### Fixed

- Fixed mouse click cursor placement when hints/completions add extra rendered lines in the editor view.
- Fixed mouse menu interaction edge cases around completion rendering/scrolling paths.
- Fixed command-palette entry import bounds/validation in isocline options handling.

## [1.3.0] - 2026-07-02

### Added

- Added `declare` / `typeset` builtin support with attribute flags (including indexed array declarations and function-aware modes).
- Added `approot` builtin for jumping to or printing resolved cjsh paths (`config`, `cache`, `history`, `cjshenv`, profile/rc/logout files, and executable location).
- Added `restart` builtin for in-place shell re-exec with optional startup-flag reset via `--no-flags`.
- Added expanded keybinding behavior in isocline (including additional Alt bindings and stronger `Ctrl+A`/`Ctrl+E` handling).
- Added mouse-aware line-editor/menu interactions with runtime-togglable behavior and menu selection support.
- Added broader line-reflow, keybinding, and PTY integration coverage for isocline behavior.
- Added stronger startup and regression coverage across shell/interactive paths.

### Changed

- Renamed/restructured source layout toward `cjsh-core` and updated build wiring around the new module naming.
- Refactored execution internals into a more explicit exec subsystem and tightened call paths across main loop, parser, and interpreter layers.
- Updated version/pre-release metadata flow in CMake/build metadata generation.
- Improved bash-compat behavior across core builtins and refreshed long-option/help output handling.
- Improved `ulimit` behavior and completion metadata paths.
- Reworked history frequency ranking implementation and follow-up tuning.
- Improved shell test reporting and refreshed deprecated workflow usage in CI.
- Landed a broad optimization/cleanup pass touching parser, expansions, interpreter loops, and startup-related hot paths.

### Fixed

- Fixed hint-buffer clearing when returning to an empty interactive buffer.
- Fixed history-expansion regressions and associated parser integration edge cases (including issue #28 follow-up).
- Fixed completion/menu rendering issues, including scrolling behavior and small-menu mouse-toggle edge cases.
- Fixed POSIX control-flow/case handling regressions and additional parser validation corner cases.
- Fixed Linux linking issues around history-expansion tests and additional CI portability failures.
- Fixed build-setting regression tracked in issue #29.

## [1.2.0] - 2026-04-04

### Added

- Added `CJSH_HISTORY_FILE` support for explicit history-file routing.
- Added `--no-history` startup mode.
- Added command-not-found handling path.
- Added indexed array support.
- Added C-style arithmetic loop support.
- Added support to clear custom job names.
- Added mouse-wheel support in history search and expanded completion menus.
- Added dedicated build-system tests and updated CI wiring around the new layout.

### Changed

- Reorganized source layout into dedicated components (including split `cjsh` and `cjsh-isocline` trees) and updated CMake/build plumbing.
- Stopped sourcing `.profile` by default and introduced updated environment-startup handling (`cjshenv` flow).
- Consolidated builtin/job-control internals and reduced global-context usage through common utility extraction.
- Centralized `setenv` operations through the variable manager.
- Improved auto-`cd` handling for `-` with matching syntax-highlighting/status-line behavior.
- Improved prompt/menu collapse handling and terminal-health checks.
- Expanded build-system, PTY/isocline, array, arithmetic, hash, quoting, and regression test suites.

### Fixed

- Improved loop/signal handling (including stronger SIGSTP coverage).
- Improved job-selection defaults when only one background/stopped job exists.
- Improved error consistency by routing more `perror`/error paths through `error_out`.
- Improved completion generation and duplicate-suppression behavior.
- Improved key-sequence and visible-character handling in typeahead/editline paths.

## [1.1.6] - 2026-02-14

### Added

- Added script-dispatch support for cjsh scripting workflows.
- Added `--no-exec` handling (including pipeline behavior).
- Added automatic backgrounding support (`autobg`) with tests/docs (merged via PR #26).
- Added flags for disabling error suggestions and controlling prompt behavior in minimal modes.
- Added more completion coverage for variables and builtin-specific suggestions (`type`/`which`).

### Changed

- Updated Linux build behavior to support dynamic build flows.
- Adjusted default prompt/right-prompt behavior for safer minimal and non-set scenarios.
- Updated login/startup argument parsing to include additional flag handling.
- Continued POSIX-mode groundwork (skeleton + blocker tracking updates).
- Expanded syntax-highlighting and completion test coverage significantly.
- Stopped building tests by default in local builds while ensuring tests run in CI.
- Improved error-header consistency and removed duplicated version/header fragments.

### Fixed

- Fixed jobs mutex/race issues and improved invalid-argument handling for job commands.
- Fixed abbreviation expansion from command-front positions.
- Fixed bracket/case validation edge cases and several parser/highlighter regressions.
- Fixed TTY/typeahead synchronization issues, including line-editing/newline edge behavior.
- Fixed export error handling and improved source-command error output.

## [1.1.5] - 2026-02-06

### Added

- Added continuation callbacks through isocline integration.
- Added case-sensitivity toggles for history search.
- Added `set globstar`, `readonly -f`, `read -t`, and `set -o` feature work.
- Added explicit fatal-error path handling and structured error logging.

### Changed

- Moved status-line handling into a dedicated module and surfaced unknown-command errors there.
- Switched completion caching to an LRU-based strategy and improved suggestion filtering quality.
- Prioritized executable files for `./` completion scenarios.
- Introduced full async prompt behavior with non-blocking TTY reads and session gating for prompt refresh.
- Centralized command validation for both syntax-highlighting and status-line evaluation.
- Refactored expansion/conditional evaluation paths and consolidated parameter/variable management.
- Expanded shell/isocline coverage across redirection, signal, readonly, and process-control paths.
- Per-file license/header cleanup and documentation refresh shipped alongside refactor work.

### Removed

- Removed direct `getenv` usage in favor of variable-manager pathways.
- Removed timeout-based test workarounds and tightened CI behavior.

### Fixed

- Fixed duplicate status-line redraw artifacts during terminal resize/reflow.
- Fixed execution-error routing so failures consistently pass through `error_out`.
- Fixed job-control exit/cleanup races (including immediate job-table updates after signals).
- Fixed background builtin behavior and force-exit semantics around logout/exit traps.
- Fixed Linux/macOS portability regressions introduced during strict-compile cleanup.

## [1.1.4] - 2026-01-30

### Added

- Added fuller status-line control surface through `cjshopt`-driven configuration updates.
- Reintroduced terminal window-title handling.

### Changed

- Changed `hash -r` with no arguments to perform a full reset.
- Updated help/startup messaging for clearer boot-time guidance.
- Updated syntax-highlighting color choices and prompt-created-line context defaults.
- Continued main-namespace cleanup and directory/name organization updates.

### Removed

- Removed deprecated `--no-smart-cd` support.
- Removed prompt-item configuration from startup flags and shifted configuration responsibility.
- Removed noisy shutdown output and cleaned older help text variants.

### Fixed

- Prevented unnecessary hash rebuilds on hash command invocation.
- Removed arbitrary completion sorting in isocline to preserve stronger ordering guarantees.

## [1.1.3] - 2026-01-28

### Added

- Added job resolution by `+` and `-` selectors in job-control workflows.
- Added safer `cwd`/`pwd` handling paths.
- Added clearer completion source tagging.

### Changed

- Reorganized first-boot/startup sequence and timing paths.
- Reimplemented command hashing and tied completion lookups more directly to path hash behavior.
- Refactored validator modules with broad multiline-validation updates.
- Disabled completion learning behavior to keep completion output more deterministic.
- Expanded regression coverage for control-flow and filesystem edge cases.
- Included test harness cleanup after a revert/reapply cycle during this release window.

### Fixed

- Fixed right-aligned prompt rendering, including follow-cursor behavior.
- Fixed status-line cleanup before returning terminal control to child processes/callers.
- Fixed completion-menu collapse behavior on control-key interaction (`Ctrl+J`).

## [1.1.2] - 2026-01-27

### Added

- Added full secondary prompt (`PS2`) support, including a setting to disable PS2 line-number overrides.
- Added completions for all `cjshopt` options and extra job metadata in completion output.
- Added job-control quality-of-life features: `fg`, `bg`, and `kill` by command name, plus `kill` by job name.
- Added PID reporting when jobs are started in the background.
- Added invoked-as-`sh` warning with explicit suppression support.
- Added script line-continuation support.

### Changed

- Reworked completion behavior: configurable completion count, adjusted ordering/highlighting, and removed arbitrary completion/history limits.
- Split job-control builtins into dedicated files and moved shell hooks to a separate module.
- Improved help/status-line presentation with optional underline hints and cleaner keybinding hint display.
- Reworked startup/main-loop organization to reduce duplication and global-state coupling.
- Added/updated behavior tests for isocline integration, `read`, control structures, and validation edge cases.
- Vendored isocline-related code was normalized with explicit license coverage and follow-up cleanups.

### Fixed

- Fixed completion memory leaks and crash cases (including long file completion entries).
- Fixed terminal-resize handling and prompt/menu interaction bugs.
- Fixed control-structure and loop redirection validation edge cases.
- Fixed fake error emission in inlined subshell loop callbacks.
- Fixed background signal flow after `waitpid`, plus safer handling for quickly exiting jobs.
- Fixed alias behavior through pipelines and several non-interactive invocation edge cases.

## [1.1.1] - 2025-12-06

### Added

- Added parenthesized function definitions and support for functions in pipelines.
- Added hangup options and Shift+Arrow access to the expanded completion menu.

### Changed

- Improved typeahead interpretation and distinguished logical input lines from physical terminal rows in the editor.
- Simplified builtin error messages and error formatting.

### Fixed

- Restored exit confirmation when stopped jobs exist and corrected completed-job tracking in interactive and noninteractive shells.
- Improved `SIGTTOU` handling and corrected function-pipeline parsing and editor display behavior.

## [1.1.0] - 2025-11-13

### Added

- Added `PS1` and right-aligned prompt support, including empty prompts and integration scripts for Starship and zoxide.
- Added history exit-code metadata and filtering by exit status.
- Added live validation messages below the input buffer and automatic matching-quote insertion.

### Changed

- Reworked completion menus, disabled inline hints while the menu is open, and prioritized scripts and executables in `./` completions.
- Centralized error reporting and improved heredoc validation, terminal color detection, and prompt cleanup.
- Enabled link-time optimization in non-Debug builds and improved PowerPC and 32-bit build compatibility.

### Removed

- Removed the earlier `--posix` flag, which did not provide full POSIX compliance.
- Removed the deprecated bookmark database and its smart-directory navigation implementation.
- Removed the syntax and validation builtins in favor of the shared error reporter.

### Fixed

- Fixed foreground-job restoration and loss of terminal control after stdin, stdout, or stderr redirection.
- Fixed redirected commands incorrectly running in the background and `read` behavior in pipelines.
- Prevented auto-CD from taking precedence over commands and corrected directory completion fallbacks.
- Fixed empty prompts when colors are disabled, variable handling, and builtin output flushing in command substitutions.

## [1.0.11] - 2025-10-30

### Added

- Added man-page-based completion generation, command summaries, and the `generate-commands` builtin.
- Added visible-whitespace controls, configurable initial multiline height, scrollable history search, and grid-menu arrow navigation.
- Added a `--posix` mode with `sh` invocation detection, pipeline negation, and a `ulimit` builtin.
- Added alternate startup-file locations and matching file-generation options.

### Changed

- Replaced the nob build system with CMake and moved continuous integration to GitHub Actions.
- Improved builtin compatibility for `echo`, `printf`, `pwd`, `test`, and `umask`, and routed error messages to stderr.
- Reworked completion and history menus, added alias and abbreviation candidates, and completed common prefixes on the first Tab press.
- Improved parsing and arithmetic performance and reduced redraw work during bracketed paste.

### Removed

- Removed the custom `ls` implementation.

### Fixed

- Fixed history expansion with history synchronized from other sessions.
- Fixed recursion stack overflows, nested-loop execution, arithmetic and quoting regressions, and command-substitution output handling.
- Improved signal interruption of loops and `SIGPIPE` handling.
- Fixed completion-menu input buffering, prompt preservation during history search, and PowerPC and older macOS build failures.

## [1.0.10] - 2025-10-15

### Added

- Added Bash-style history expansion, fuzzy history search, prefix navigation with previews, and history synchronization between sessions.
- Added fish-style abbreviations and an initial command-widget interface.
- Added the `command` builtin, optional automatic directory changes, and right-aligned Starship prompts.
- Added variable string manipulation, octal arithmetic, and custom `IFS` splitting in `read`.

### Changed

- Disabled automatic Tab completion by default and improved spelling correction and directory previews.
- Expanded editor key bindings and prompt/input callbacks, and centralized variable management.

### Fixed

- Fixed inline and multiline `elif` parsing and condition evaluation in recursive functions.
- Fixed local-variable shadowing, `getopts`, builtin redirection flushing, and piping into loops.
- Corrected subshell grouping, arithmetic expansion, and multiline input handling.

## [1.0.9] - 2025-10-08

### Added

- Added configurable line numbers, relative numbering, and current-line highlighting.
- Added the `fc` history-editing builtin and expanded `cjshopt` access to editor settings.

### Changed

- Split parser and interpreter responsibilities into focused modules for variables, functions, loops, conditions, and expansions.
- Improved multiline completion display, newline highlighting, and heredoc history storage.

### Fixed

- Fixed multiline expressions read from stdin and interactive heredoc processing.
- Corrected line-number placement with indentation and preserved highlighting on submitted input.
- Fixed alphabetic brace expansion and handling of invalid ranges.

## [1.0.8] - 2025-10-05

### Added

- Added a Vim key-binding profile, transient prompt styling, and a `--no-prompt` startup flag.
- Added basic shell hooks, history suggestions when other completions are unavailable, and completion spelling correction.
- Added a directory blacklist for automatic bookmarks.

### Changed

- Changed theme loading to use sourced files and moved configuration away from the previous `.config` layout.
- Improved `test` and `set` behavior and expanded editing and configuration documentation.

### Removed

- Removed the legacy plugin system, built-in AI features, and the theme-management command.

### Fixed

- Fixed a completion memory leak, verbose `set -v` behavior, and escaping of `$#`.
- Corrected directory-blacklist handling and spelling correction for paths in `cd` commands.
- Improved Ctrl+C/Ctrl+D handling and terminal output flushing.

## [1.0.7] - 2025-10-04

### Added

- Added custom editor key bindings that can be changed after startup.
- Added configurable history and bookmark limits and a minimal build option.

### Changed

- Reduced startup memory reservations, bounded prompt caches, and improved login startup and typeahead handling.
- Expanded builtin help and added a Debug build option.

### Security

- Restricted files written through the shell's file-content helper to owner read/write permissions, including existing files.
- Hardened filesystem, command-execution, and Git prompt helper paths.

## [1.0.6] - 2025-10-02

### Added

- Added `cjshopt` configuration, case-sensitive completion controls, and the `builtin` command.
- Added recursive functions, pipelines within functions, POSIX heredocs, and builtin file redirections and process substitutions.
- Added smart history search, automatic executable-list refreshes, and pruning of broken directory bookmarks.
- Added logout-file handling, startup-file generators, a first-run welcome message, and build details in `version` output.

### Changed

- Replaced JSON themes with sourceable `.cjsh` theme definitions supporting variables and reusable segments.
- Improved prompt timing precision, startup configuration, terminal-health checks, and typeahead sanitization.
- Added build dependency tracking and improved build progress reporting.

### Removed

- Removed the JSON and utf8proc dependencies and the old installation script.

### Fixed

- Corrected command-not-found, non-executable, and signal exit statuses and error propagation.
- Fixed function scoping around builtins that change directories and prevented unexported variables from leaking into child environments.
- Corrected WSL permission handling, prompt alignment, and shutdown behavior.

## [1.0.5] - 2025-09-27

### Added

- Added typeahead buffering so input entered during command execution can be retained for the next prompt.
- Added the `which` builtin and explicit control over the custom `ls` implementation.
- Added theme gradients, conditional prompt segments, right-aligned inline segments, and theme hot reloads.

### Changed

- Replaced CMake with the nob build system.
- Deferred plugin, theme, and AI initialization until needed and cached language-version information for prompts.
- Reorganized parser and interpreter handling for quoting, expansions, control flow, and runtime errors.

### Fixed

- Fixed expansions in inline `case` statements and quoting of command-substitution results.
- Corrected literal-marker cleanup in output and diagnostics and improved custom `ls` portability.

## [1.0.4] - 2025-09-24

### Added

- Added completion source labels and priorities, highlighting for function definitions and sourced functions, and startup timing display.
- Added minimal-mode and custom-`ls` disable flags and a control for limiting smart directory changes.

### Changed

- Loaded plugins on demand and improved directory bookmarks, including paths below bookmarked directories.
- Improved syntax diagnostics and standardized builtin errors and completion filtering.

### Fixed

- Fixed duplicate completions, repeated AI messages, and memory cleanup.
- Corrected handling of spaces in directory names, bookmark collisions, and tilde expansion in pipelines.
- Restored Ctrl+J handling and fixed signal behavior that could leave looping processes unresponsive.

## [1.0.3] - 2025-09-19

### Added

- Added multiline and nested loops, `[[ ... ]]` expressions, the `local` builtin, and expanded function-definition support.
- Added literal brace expansion, more arithmetic and parameter expansions, here-string variable expansion, and `noclobber` with explicit overwrite support.
- Added syntax linting with detailed errors, command-failure suggestions, execution timing in prompts, and syntax-highlighting/completion disable flags.
- Added local directory bookmarks, the `..` navigation builtin, and installation/uninstallation helpers.

### Changed

- Improved syntax highlighting, command-specific completions, history completions, and multiline prompt rendering.
- Centralized filesystem operations and improved parser performance and runtime diagnostics.

### Fixed

- Fixed Ctrl+C terminating the main shell loop and improved foreground-job signal handling.
- Corrected redirections, alias expansion in pipelines, quoting, arithmetic precedence, and `case` execution.
- Fixed scripts ending prematurely after loops and prevented a child process exiting with status 127 from being misreported as command-not-found.

## [1.0.2] - 2025-09-11

### Added

- Added numeric and alphabetic brace ranges, syntax validation, and conditional startup flags for login shells.
- Added Unicode display-width calculations using utf8proc.

### Changed

- Reworked `trap` toward POSIX behavior and improved memory use, shutdown cleanup, and script-comment handling.
- Improved installation safety and build portability.

### Removed

- Removed the `restart` command, the startup tutorial, remote theme/plugin features, and the curl dependency.
- Removed job-priority controls.

### Fixed

- Corrected startup profile flag handling and an AI-help error.

## [1.0.1] - 2025-09-09

### Added

- Added directory sizes to the custom `ls` output.

### Changed

- Improved syntax highlighting and completion responsiveness.
- Improved POSIX compatibility of the custom `ls` command.

## [1.0.0] - 2025-09-08

### Added

- First release in the current tag history, with an interactive login shell, scripting support, syntax highlighting, and programmable completions.
- Included JSON prompt themes, a shared-library plugin engine, and an optional built-in AI assistant.
- Included CMake builds, installation helpers, and shell compatibility tests.

[Unreleased]: https://github.com/cjshell/cjsh/compare/v2.0.3...HEAD
[2.0.3]: https://github.com/cjshell/cjsh/compare/v2.0.2...v2.0.3
[2.0.2]: https://github.com/cjshell/cjsh/compare/v2.0.1...v2.0.2
[2.0.1]: https://github.com/cjshell/cjsh/compare/v2.0.0...v2.0.1
[2.0.0]: https://github.com/cjshell/cjsh/compare/v1.5.15...v2.0.0
[1.5.15]: https://github.com/cjshell/cjsh/compare/v1.5.14...v1.5.15
[1.5.14]: https://github.com/cjshell/cjsh/compare/v1.5.13...v1.5.14
[1.5.13]: https://github.com/cjshell/cjsh/compare/v1.5.12...v1.5.13
[1.5.12]: https://github.com/cjshell/cjsh/compare/v1.5.10...v1.5.12
[1.5.10]: https://github.com/cjshell/cjsh/compare/v1.5.9...v1.5.10
[1.5.9]: https://github.com/cjshell/cjsh/compare/v1.5.8...v1.5.9
[1.5.8]: https://github.com/cjshell/cjsh/compare/v1.5.7...v1.5.8
[1.5.7]: https://github.com/cjshell/cjsh/compare/v1.5.6...v1.5.7
[1.5.6]: https://github.com/cjshell/cjsh/compare/v1.5.5...v1.5.6
[1.5.5]: https://github.com/cjshell/cjsh/compare/v1.5.4...v1.5.5
[1.5.4]: https://github.com/cjshell/cjsh/compare/v1.5.3...v1.5.4
[1.5.3]: https://github.com/cjshell/cjsh/compare/v1.5.2...v1.5.3
[1.5.2]: https://github.com/cjshell/cjsh/compare/v1.5.1...v1.5.2
[1.5.1]: https://github.com/cjshell/cjsh/compare/v1.5.0...v1.5.1
[1.5.0]: https://github.com/cjshell/cjsh/compare/v1.4.15...v1.5.0
[1.4.15]: https://github.com/cjshell/cjsh/compare/v1.4.13...v1.4.15
[1.4.13]: https://github.com/cjshell/cjsh/compare/v1.4.12...v1.4.13
[1.4.12]: https://github.com/cjshell/cjsh/compare/v1.4.11...v1.4.12
[1.4.11]: https://github.com/cjshell/cjsh/compare/v1.4.10...v1.4.11
[1.4.10]: https://github.com/cjshell/cjsh/compare/v1.4.9...v1.4.10
[1.4.9]: https://github.com/cjshell/cjsh/compare/v1.4.8...v1.4.9
[1.4.8]: https://github.com/cjshell/cjsh/compare/v1.4.7...v1.4.8
[1.4.7]: https://github.com/cjshell/cjsh/compare/v1.4.6...v1.4.7
[1.4.6]: https://github.com/cjshell/cjsh/compare/v1.4.5...v1.4.6
[1.4.5]: https://github.com/cjshell/cjsh/compare/v1.4.4...v1.4.5
[1.4.4]: https://github.com/cjshell/cjsh/compare/v1.4.3...v1.4.4
[1.4.3]: https://github.com/cjshell/cjsh/compare/v1.4.2...v1.4.3
[1.4.2]: https://github.com/cjshell/cjsh/compare/v1.4.1...v1.4.2
[1.4.1]: https://github.com/cjshell/cjsh/compare/v1.4.0...v1.4.1
[1.4.0]: https://github.com/cjshell/cjsh/compare/v1.3.3...v1.4.0
[1.3.3]: https://github.com/cjshell/cjsh/compare/v1.3.2...v1.3.3
[1.3.2]: https://github.com/cjshell/cjsh/compare/v1.3.1...v1.3.2
[1.3.1]: https://github.com/cjshell/cjsh/compare/v1.3.0...v1.3.1
[1.3.0]: https://github.com/cjshell/cjsh/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/cjshell/cjsh/compare/v1.1.6...v1.2.0
[1.1.6]: https://github.com/cjshell/cjsh/compare/v1.1.5...v1.1.6
[1.1.5]: https://github.com/cjshell/cjsh/compare/v1.1.4...v1.1.5
[1.1.4]: https://github.com/cjshell/cjsh/compare/v1.1.3...v1.1.4
[1.1.3]: https://github.com/cjshell/cjsh/compare/v1.1.2...v1.1.3
[1.1.2]: https://github.com/cjshell/cjsh/compare/v1.1.1...v1.1.2
[1.1.1]: https://github.com/cjshell/cjsh/compare/v1.1.0...v1.1.1
[1.1.0]: https://github.com/cjshell/cjsh/compare/v1.0.11...v1.1.0
[1.0.11]: https://github.com/cjshell/cjsh/compare/v1.0.10...v1.0.11
[1.0.10]: https://github.com/cjshell/cjsh/compare/v1.0.9...v1.0.10
[1.0.9]: https://github.com/cjshell/cjsh/compare/v1.0.8...v1.0.9
[1.0.8]: https://github.com/cjshell/cjsh/compare/v1.0.7...v1.0.8
[1.0.7]: https://github.com/cjshell/cjsh/compare/v1.0.6...v1.0.7
[1.0.6]: https://github.com/cjshell/cjsh/compare/v1.0.5...v1.0.6
[1.0.5]: https://github.com/cjshell/cjsh/compare/v1.0.4...v1.0.5
[1.0.4]: https://github.com/cjshell/cjsh/compare/v1.0.3...v1.0.4
[1.0.3]: https://github.com/cjshell/cjsh/compare/v1.0.2...v1.0.3
[1.0.2]: https://github.com/cjshell/cjsh/compare/v1.0.1...v1.0.2
[1.0.1]: https://github.com/cjshell/cjsh/compare/v1.0.0...v1.0.1
[1.0.0]: https://github.com/cjshell/cjsh/releases/tag/v1.0.0
