<!--
  configuring.md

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

# Configuring and theming

cjsh is configured the same way any shell is: with shell files. There is no theme directory, plugin
manager, or generated config language. `cjshopt` changes editor behaviour at runtime, and your
dotfiles hold the settings you want to keep.

## Where settings go

| File | Runs | Put this here |
| --- | --- | --- |
| `~/.cjshenv` | Every shell start | Environment variables used by scripts and interactive sessions |
| `~/.cjprofile` | Login shells | Login-only environment and hooks |
| `~/.cjshrc` | Every interactive shell | Prompts, aliases, abbreviations, key bindings, `cjshopt` toggles |
| `~/.cjlogout` | Login shell exit | Cleanup |

Each file may also live under `~/.config/cjsh/`. Generate starters with
`cjshopt generate-env`, `generate-profile`, `generate-rc`, and `generate-logout` (add `--alt` for the
`~/.config/cjsh/` location). See [Install cjsh](install.md) for the startup-file overrides
(`CJSH_ENV`, `--config-dir`, `CJSH_CONFIG_HOME`, `--no-config`, `--no-source`).

## cjshopt

See the [cjshopt reference](../reference/cjshopt.md) for each setting and its default.
Use the [cookbook](cookbook.md) to try a prompt, a shortcut, or a key binding.

`cjshopt` is the runtime control panel. Most subcommands follow the same shape:

```bash
cjshopt <option> on|off|status
```

- `on` / `off` change the setting for the current session.
- `status` prints the current value.
- To persist a change, put the same command in `~/.cjshrc`.

Run `cjshopt --help` for the full list. The options used most often:

| Option | Controls |
| --- | --- |
| `multiline`, `multiline-indent`, `line-numbers` | Multiline editing and numbering |
| `completion-preview`, `completion-auto-menu`, `auto-tab` | Completion display and behaviour |
| `history-preview`, `history-tag-expansion` | Expand the selected history command or its metadata tag |
| `completion-spell`, `completion-spell-enter`, `completion-case` | Spell correction and matching |
| `hint`, `hint-delay` | Inline hints |
| `menu-controls`, `inline-help` | Key controls in menus |
| `status-line`, `status-line-under-menu`, `status-reporting`, `status-hints` | Status visibility and placement |
| `mouse-clicking`, `mouse-clicking-status-line` | Mouse capture modes |
| `prompt-newline`, `prompt-refresh`, `right-prompt-follow-cursor` | Prompt layout |
| `smart-cd` | Directory suggestions |
| `history-directory`, `history-directory-subdirs`, `history-directory-parents` | History scope |
| `history-search-case`, `set-history-max`, `set-completion-max` | History and completion limits |
| `exit-confirmation` | When `exit` asks for confirmation |
| `keybind` | Key bindings and profiles |
| `style_def` | Syntax and prompt styles |
| `dialect` | Select `cjsh`, `posix` (alias `sh`), or experimental `bash` at runtime. |

Add `cjshopt title-line off` to `~/.cjshrc` to hide the startup title line.
Use `cjshopt title-line status` to check the current setting.

A few examples:

```bash
cjshopt completion-auto-menu on
cjshopt line-numbers relative
cjshopt prompt-newline on
cjshopt keybind profile set vi        # modal Vi editing (use 'vim' for Emacs + Alt-HJKL)
cjshopt set-history-max 5000
```

## Prompts

### Prompt variables

cjsh reads the standard prompt variables:

- `PS1` — the primary prompt.
- `RPS1` (or `RPROMPT`) — the right-aligned prompt. Unset by default.
- `PS2` — continuation lines in multiline input.
- `PS3` — the `select` prompt.
- `PS4` — the `set -x` trace prefix.
- `PS5` — the fuzzy history search prompt.
- `PS6` — the command palette prompt.
- `PROMPT_COMMAND` — commands run before each prompt (disabled in POSIX mode).
- `TWINPROMPT` — optional second prompt template.
- `PROMPT_EOL_MARK` — the marker shown when output leaves the cursor mid-line.
- `PS1_FINAL` / `RPS1_FINAL` — restyle the submitted line after `Enter`.

A useful starting point:

```bash
export PS1='[b hotpink]\u[/b] in [color=#87ceeb]\w[/color]\n$ '
export RPS1='[color=gray]\A[/color]'
export PROMPT_COMMAND='__update_git_info'
export PROMPT_EOL_MARK='[b reverse][color=ansi-yellow]![/color][/b]'
```

### Prompt escapes

Escapes are expanded before markup is parsed.

| Escape | Meaning |
| --- | --- |
| `\u` | Username |
| `\h` / `\H` | Short / full hostname |
| `\w` | Working directory with `$HOME` shortened to `~` |
| `\W` | Basename of the working directory |
| `\p` | Abbreviated working directory (parents keep their first character) |
| `\S` | Status arrow: green on success, red on failure, yellow when stopped jobs exist |
| `\g` | `git:(branch)` plus a dirty marker inside a repo |
| `\t` / `\T` / `\A` / `\@` | Times |
| `\d` / `\D{fmt}` | Date, or a `strftime` format |
| `\j` | Number of background jobs |
| `\l` | Current TTY |
| `\s` | Shell name |
| `\v` / `\V` | Short / full version |
| `\$` | `#` for root, otherwise `$` |
| `\?` | Exit status of the last command |
| `\a` | ASCII bell character (`\007`) |
| `\n` / `\r` | Newline / carriage return |
| `\e` / `\E` | Escape |
| `\\` | Literal backslash |
| `\[` / `\]` | Zero-width control regions |
| `\033` | Octal escapes |

### Markup

Prompt text accepts BBCode-style tags. Tags can be nested, and `[/]` closes the most recent one.

- `[b]…[/b]`, `[i]…[/i]`, `[u]…[/u]`, `[r]…[/r]`
- `[color=<name|#RRGGBB>]…[/color]`
- `[bgcolor=<name|#RRGGBB>]…[/bgcolor]`
- `[ansi-sgr=<sequence>]…[/]` for raw SGR codes
- `[width=<columns>;<align>;<fill>;<dots>]…[/]` to constrain width

Attributes can be combined inline:

```bash
export PS1='[b color=hotpink]\u[/] [color=#87ceeb]\w[/color] $ '
```

Color names cover the HTML table plus `ansi-` variants such as `ansi-red`, `ansi-lightgray`, and
`ansi-teal`. Hex values work anywhere a color is accepted.

Invalid tags are ignored. Set `ISOCLINE_BBCODE_DEBUG=1` if you need to debug a prompt.

### Named styles

The highlighter exposes reusable style names. In `cjshopt style_def`, pass the unprefixed name.
In `PS1` prompt tags, prefix syntax style names with `cjsh-` (for example `[cjsh-unknown-command]`).
Use `ic-*` style names directly in both `style_def` and `PS1`.

```text
unknown-command  agent-prefix  agent-request  colon  file-argument
path-exists  path-not-exists  glob-pattern  operator  keyword  builtin  system
variable  assignment-value  string  comment  heredoc-delimiter
command-substitution  arithmetic  option  number
function-definition  history-expansion
ic-prompt  ic-hint  ic-error  ic-info  ic-emphasis
ic-source  ic-diminish  ic-bracematch  ic-whitespace-char
ic-linenumbers  ic-linenumber-current
```

`path-not-exists` marks a missing path only where a command needs an existing path. See
[Syntax highlighting](editing.md#syntax-highlighting).

Use them in prompts, or redefine them:

```bash
export PS1='[ic-error]\$[/ic-error] [cjsh-unknown-command]demo[/cjsh-unknown-command] '
cjshopt style_def ic-error "bold color=#ff5f5f"
cjshopt style_def unknown-command "bold color=#ff5f5f"
```

Redefining a style changes both the syntax highlighter and any prompt tag that uses it.

### Prompt layout

```bash
cjshopt prompt-newline on|off|status             # blank line after each command
cjshopt right-prompt-follow-cursor on|off|status # right prompt follows the cursor row
cjshopt prompt-refresh <seconds|off|status>      # redraw the prompt while editing
```

A refresh keeps the prompt in place at the bottom of the terminal when its height stays the same.
Refreshes pause while the terminal reports that cjsh does not have focus, and resume when focus returns.
In tmux, add `set -g focus-events on` to `~/.tmux.conf` so that only the active pane refreshes.

The default `PS1` is `\S  [color=#5fd7ff]\p[/color] \g`. With `--minimal` or `--secure`, the default
becomes `cjsh> `.

In an interactive `PS1`, `\g` shows the branch immediately.
If cjsh needs a fresh Git status, it adds the dirty marker when Git reports changes.

In the native and POSIX dialects, cjsh expands `$name`, `${name}`, `$(command)`, and `$((expression))` in
interactive `PS1` once per new prompt. Redraws reuse the results. Secure mode skips these expansions.
Use only trusted text for `PS1`. To display a path, use `\w` or a single-quoted template such as
`PS1='$PWD > '`. This keeps command syntax in directory names literal.

For example, this command lets zoxide record the directory before each prompt.

```sh
eval "$(zoxide init posix --hook prompt)"
```

### Partial-line marker

If output does not end in a newline, cjsh preserves the partial line, prints `PROMPT_EOL_MARK`, and
forces a wrap before the next prompt. The default is a reverse+bold `%` for normal users and `#` for
root.

```bash
export PROMPT_EOL_MARK='[b reverse]![/]'   # custom marker
export PROMPT_EOL_MARK=''                  # hide the text, keep the wrap
```

### Right prompts and continuation

`PS2` is used for continuation lines. `PS5` and `PS6` accept the same markup as `PS1`.
`PS1_FINAL` and `RPS1_FINAL` let the submitted prompt line look different from the editing prompt.
When you set only `PS1_FINAL`, the shell clears the right prompt on submission.

## Hooks

Hooks run shell functions at lifecycle points.

| Hook | Runs |
| --- | --- |
| `precmd` | Before the prompt, after the previous command. `$?` and `CJSH_COMMAND_DURATION_MS` describe the previous command. |
| `preexec` | After `Enter`, before execution. `$1` is the command that will run. |
| `chpwd` | After a successful `cd`. |
| `idle` | After a configured period without terminal input. Requires `cjshopt idle-timeout`. |

```bash
function my_precmd() {
    echo "Last command finished at $(date)"
}
hook add precmd my_precmd

hook list
hook list precmd
hook remove precmd my_precmd
hook clear precmd
```

A directory hook is a common use:

```bash
function venv_chpwd() {
    if [ -f .venv/bin/activate ]; then
        . .venv/bin/activate
    fi
}
hook add chpwd venv_chpwd
```

An idle hook runs in the foreground with the terminal restored, then puts your pending buffer and
cursor back:

```bash
function idle_notice() {
    echo "Terminal was idle"
}
cjshopt idle-timeout 120
hook add idle idle_notice
```

Two function names are recognized without registration:

```bash
function command_not_found_handler() {
    echo "Unknown command: $1" >&2
    return 127
}

function cjshexit() {
    echo "bye"
}
```

`command_not_found_handler` runs when lookup fails. Returning `127` keeps the normal error and exit
code; any other return code overrides it. `cjshexit` runs during shutdown, before `trap ... EXIT`.
Both are ignored under `--minimal`, `--secure`, and `--posix`.

## Custom widgets

`cjsh-widget` exposes the editor to shell code. Combine it with command key bindings:

```bash
cjshopt keybind ext set ctrl-g --title 'Accept line' 'cjsh-widget accept'
cjshopt keybind ext set palette:today --title 'Insert date' 'cjsh-widget insert "$(date +%F)"'
```

See [Editing](editing.md#command-driven-bindings) for the full widget and key-binding syntax.

## A small starter rc

```bash
# ~/.cjshrc

# Prompt
export PS1='[b color=#5fd7ff]\u[/] [color=#87ceeb]\p[/color] \g\n$ '
export RPS1='[color=gray]\A[/color]'
export PROMPT_EOL_MARK='[b reverse]%[/]'

# Editing
cjshopt hint on
cjshopt multiline on
cjshopt line-numbers absolute

# Behaviour
cjshopt smart-cd on
cjshopt prompt-newline off

# Abbreviations
abbr gs='git status --short --branch'
abbr ll='ls -lah'

# Key bindings
cjshopt keybind profile set vi        # modal Vi editing (use 'vim' for Emacs + Alt-HJKL)
```

## Turning configuration off

```bash
cjsh --minimal   # no colors, completions, highlighting, smart cd, rc sourcing, hints, and more
cjsh --secure    # skip startup files, history, the cache, and smart cd
cjsh --no-config # skip automatic startup and logout files entirely
cjsh --no-source # skip only ~/.cjshrc
```

`--secure` does these things:

- It skips `~/.cjshenv`, `~/.cjprofile`, `~/.cjshrc`, and `~/.cjlogout`.
- It turns off history, history expansion, completion learning, and smart cd. The shell does not read
  or write the history file, and it does not create the cache directory.
- It ignores `command_not_found_handler`, `cjshexit`, `PROMPT_COMMAND`, `CJSH_MAN_PATH`, and
  `CJSH_ERROR_LOG`. It does not choose an interpreter from a file extension.
- It takes priority over `-H` and `--script-extension-interpreter`, in any order.

`--secure` is not a sandbox. Commands that you run still have your permissions. See
[SECURITY.md](https://github.com/CadenFinley/CJsShell/blob/master/SECURITY.md).
