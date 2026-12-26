<!--
  using-cjsh.md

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

# Using cjsh

This is the everyday tour: what the prompt is telling you, how completions and history work, and
the shortcuts that save the most typing. Everything here is on by default unless a section says
otherwise.

## The prompt

cjsh skips the startup title if the terminal reports fewer columns than the title needs.

The default `PS1` is:

```bash
PS1='\S  [color=#5fd7ff]\p[/color] \g'
```

That gives you three pieces:

- `\S` — a status arrow that turns green when the last command succeeded and red when it failed.
- `\p` — the working directory, abbreviated so parent directories keep their first character and
  the current directory stays full: `~/Documents/Github` becomes `~/D/Github`.
- `\g` — `git:(branch)` plus a dirty marker when you are inside a Git repository, and nothing
  outside one.

The right prompt (`RPS1`) is unset by default, so it stays empty until you define one. See
[Configuring and theming](configuring.md) for prompt markup and layout options.

## Running commands

Nothing special is required. cjsh runs standard shell syntax: pipelines, redirections,
`&&`/`||`, functions, subshells, and background jobs all behave the way you expect.

```bash
ls -la | less
make -j8 && ./run-tests
git status --short
```

Use `Ctrl+C` to cancel the current input or the running foreground command, `Ctrl+D` to exit when
the buffer is empty, and `Ctrl+L` to clear the screen.

## Tab completion

Press `Tab` to complete commands, paths, variables, options, users, and hostnames. Matching is
fuzzy and case-insensitive by default, so `gti` can still find `git`.

- **One match:** `Tab` completes it immediately.
- **Several matches:** the first `Tab` opens a single-column menu and selects the first entry. A
  second `Tab` cycles forward (`Shift+Tab` cycles backward).
- **Navigate:** arrow keys move the selection; `PgUp`/`PgDn` or `Shift+Up`/`Shift+Down` page
  through longer lists.
- **Accept:** `Enter` inserts the selection. `Esc` cancels and keeps your input.
- **Empty prompt:** `Tab` offers unique commands from history, newest first.

Completion menus show a preview of the selected command when previews are enabled, and the
selected entry can be styled with the same syntax highlighter used for the command line.

Common completion options:

```bash
cjshopt completion-preview off|lines|status    # limit preview rows (default off)
cjshopt completion-case on|off|status          # case-sensitive matching (default off)
cjshopt completion-spell on|off|status         # spell correction (default on)
cjshopt completion-spell-enter on|off|status   # correct a unique misspelling on Enter (default off)
cjshopt auto-tab on|off|status                 # complete unique matches automatically (default off)
cjshopt completion-auto-menu on|off|status     # show passive suggestions while typing (default off)
cjshopt set-completion-max <number|default|status>
```

Run `cjshopt completion-preview 3` to show up to three terminal rows of the selected completion.
Use `off` to disable the preview. Use `status` to check the current setting.
Wrapped lines count toward the limit. The terminal can limit either preview to fewer rows.
The value `on` uses the available rows.

Add any `cjshopt` line to `~/.cjshrc` to keep it between sessions.

Tab can show candidates while cjsh reads a manual page. The active menu updates when the description or options arrive.

### Inline hints

When exactly one completion is possible, cjsh shows the rest of the word as dimmed ghost text.
Press `Right` (or `End`) to accept the hint. Hints appear immediately by default; adjust them with:

```bash
cjshopt hint on|off|status
cjshopt hint-delay <milliseconds|status>
```

## History

The default history file is `~/.cache/cjsh/history.txt`. Each entry records its exit status and duration.
If the shell cannot allocate memory for a history update, it retains the previous file.
If a saved command contains an invalid escape, cjsh skips that command and reads the next record.
Set `HISTFILE` to select a file when `CJSH_HISTORY_FILE` is unset.

Two variables limit history:

- `HISTSIZE` limits the entries that the editor shows. The editor shows at most 5,000 entries.
  A value of zero disables history storage and does not change the file.
- `HISTFILESIZE` limits the records in the history file. Older records stay in the file when the
  editor does not show them.

| `HISTFILESIZE` | History file |
| --- | --- |
| A number | Keeps the newest records up to that number |
| `0` | Becomes empty when the session starts and when it ends |
| Negative, empty, or not a number | Has no limit |
| Unset at startup | Uses `HISTSIZE` without the maximum of 5,000, or the `set-history-max` limit |
| Unset during a session | Has no limit |

A `HISTSIZE` value that is negative, empty, or not a number also gives the file no limit when
`HISTFILESIZE` is unset. If you share one history file with Bash, set both variables to the values
that you use in Bash. Without these variables, cjsh keeps the newest 1,000 records.

Cjsh applies the file limit when an interactive session starts, when the limit changes, and when the session ends.
During the session, cjsh appends each new entry. It rewrites the file when the
records past the limit exceed a quarter of the limit. If `HISTFILESIZE` is less than `HISTSIZE`,
the file can hold up to `HISTSIZE` records and this quarter until the session ends.
History commands and recall show only the newest entries up to the limit.

Cjsh does not change the records that another shell wrote, and it keeps their `#<seconds>` time lines.
It removes such a record only when the file limit applies or when you use `history -d` or `history -c`.
In a file with such records, or in a file larger than 1 MiB, cjsh can replace a removed record with a
comment line of the same length.

The editor suppresses duplicate entries by default. Set `HISTCONTROL` to change which entries it records.
`ignorespace` skips commands with a leading space. `ignoredups` suppresses duplicate entries.
`ignoreboth` applies both rules. `HISTIGNORE` accepts a colon-separated list of shell patterns.

- `Up`/`Down` move through history when the cursor is at the end of the buffer.
- `Shift+Up`/`Shift+Down` move through history from any cursor position.
- `Alt+<` jumps to the oldest entry and `Alt+>` to the newest.
- `Alt+.` or `Alt+_` inserts the last argument of the previous command; press again to cycle older
  arguments.

### Fuzzy search

Press `Ctrl+R` or `Ctrl+S` to open fuzzy history search. Type to filter, use `Up`/`Down` to select,
then press `Enter` to run the command or `Tab` to load it for editing. `Ctrl+U` clears the query. `Esc` cancels.

Use `tag::ci` to match entries whose `tag` metadata equals `ci`.
While you type `tag::`, history search continues to match the other words in your query.

History search truncates commands that exceed one row by default. Run `cjshopt history-preview 3`
to show up to three terminal rows of the selected command. Use `off` to disable the preview.
Use `status` to check the current setting.

History search expands the selected result's metadata tag by default. Run
`cjshopt history-tag-expansion off` to keep the tag compact. Add either command to `~/.cjshrc`
to keep the setting between sessions.

Inside the search menu:

| Binding | Effect |
| --- | --- |
| `Alt+C` | Toggle case sensitivity |
| `Alt+D` | Toggle current-directory scope |
| `Alt+N` | Include nested directories |
| `Alt+P` | Include ancestor directories |
| `Alt+S` | Cycle sort order |

The directory toggles match these persistent settings:

```bash
cjshopt history-directory on|off|status
cjshopt history-directory-subdirs on|off|status
cjshopt history-directory-parents on|off|status
cjshopt history-search-case on|off|status
cjshopt set-history-max <number|default|status>
```

`set-history-max` accepts 0 to 5000 (default 1000). It limits the entries in the editor. It also
limits the history file when `HISTFILESIZE` is unset. A value of 0 stops new writes without erasing
what is already saved.

### History expansion

Interactive sessions support bash-style expansion before the line is parsed:

```bash
!!            # rerun the previous command
!git          # most recent command starting with "git"
!?status?     # most recent command containing "status"
!$            # last argument of the previous command
!^            # first argument of the previous command
!*            # all arguments of the previous command
^old^new      # replace the first "old" in the previous command
```

Expansion is interactive-only. It turns off for scripts, `cjsh -c`, and non-TTY input. Use
`--no-history-expansion` to disable it at startup, or `--no-history` to disable history altogether.

### History builtins

```bash
history          # print history
history 20       # print the last 20 entries
fc               # edit the previous command in $EDITOR and run it
fc -l 10 20      # list a range
fc -s old=new    # re-run a command with a substitution
```

Set `FCEDIT` (or `EDITOR`) if you want a specific editor for `fc`.

## Navigation and smart `cd`

`cd`, `pushd`, `popd`, and `dirs` work as usual. `cd -` prints and returns to the previous
directory.

Smart `cd` is the quality-of-life feature: if you ask for a directory that does not exist, cjsh
suggests real nearby directories instead of failing silently. Pick one from the list, then run `cd`
with it.

```bash
cjshopt smart-cd on|off|status
```

Use `cjsh --no-smart-cd` to start with it disabled. cjsh does not print a directory listing
automatically after `cd`; add an alias or `chpwd` hook in `~/.cjshrc` if you want one.

## Abbreviations

Abbreviations are fish-style inline expansions. They expand when you type a space, tab, or newline
after the trigger, or when you press `Enter`.

```bash
abbr gs='git status --short --branch'
abbr ll='ls -lah'
abbr                    # list active abbreviations
unabbr gs               # remove one
```

Put `abbr` definitions in `~/.cjshrc` to load them on startup. They are separate from aliases:
aliases are expanded by the parser, abbreviations are expanded by the editor as you type.

## Typeahead

Keystrokes typed while a command is running are buffered and replayed when the prompt returns.
You do not lose input, and you do not have to wait for a slow command to finish before typing the
next one. Typeahead is always enabled.

## The status line

Below the prompt, cjsh uses a status row for three things:

- syntax validation and inline diagnostics while you type;
- a shortcut banner when the buffer is empty;
- a command hint that tells you how the word under the cursor resolves.

For example, with the cursor on `ls`, the status row shows the path and a short description:
`(/bin/ls) - list directory contents`. Builtins, aliases, abbreviations, functions, and keywords
get the same treatment.

On terminals that support color, diagnostic underline colors indicate severity.
Cjsh updates built-in diagnostics for long buffers after typing pauses.

```bash
cjshopt status-line on|off|status          # hide or show the entire row
cjshopt status-line-under-menu on|off|status  # show status below menus (default off)
cjshopt status-reporting on|off|status     # keep the row but mute validation text
cjshopt status-hints off|normal|transient|persistent|status
cjshopt menu-controls on|off|status
```

Press `F1` at the prompt for the full key-binding cheat sheet.

## The command palette

Press `Alt+P` to open the command palette. It lists editor actions and any custom palette commands
you define, and it is searchable. This is also where entries such as **Ask agent** and **Open
buffer in browser** live when those features are configured.

## Keyboard cheat sheet

These are the defaults from the Emacs-inspired profile.

| Keys | Action |
| --- | --- |
| `Ctrl+A` / `Ctrl+E` | Start / end of line |
| `Ctrl+F` / `Ctrl+B` | Forward / backward one character |
| `Alt+F` / `Alt+B` | Forward / backward one word |
| `Ctrl+W` / `Alt+D` | Delete word before / after the cursor |
| `Ctrl+U` / `Ctrl+K` | Delete to start / end of line |
| `Ctrl+Z` / `Ctrl+_` | Undo |
| `Ctrl+Y` | Redo |
| `Ctrl+T` | Transpose characters |
| `Tab` / `Shift+Tab` | Complete / cycle backward |
| `Ctrl+R` / `Ctrl+S` | Fuzzy history search |
| `Ctrl+C` | Cancel input or the foreground command |
| `Ctrl+D` | Exit when the buffer is empty |
| `Ctrl+L` | Clear the screen |
| `F1` | Show help at the prompt or toggle controls in a menu |
| `F2` | Toggle mouse clicking for this prompt |
| `Alt+P` | Command palette |
| `Esc` | Close a menu, or clear non-empty input |

Switch to the `vim` profile for `Alt+H/J/K/L/W` navigation on top of Emacs bindings.
Switch to the `vi` profile for opt-in modal Vi editing with insert and normal modes.

```bash
cjshopt keybind profile set vim
cjshopt keybind profile set vi
```

[Editing](editing.md) covers custom bindings, mouse modes, and the rest of the editor.

## Getting help

```bash
help                 # list built-in commands
help <builtin>       # detailed usage for one built-in
cjsh --help          # command-line flags
cjshopt --help       # interactive options
cjshopt <topic> --help
```

## Turning features down

If you want a plainer shell, start with fewer extras:

```bash
cjsh --minimal   # no colors, completions, highlighting, smart cd, rc sourcing, hints, and more
cjsh --secure    # skip startup files, history, the cache, and smart cd
cjsh --posix     # strict POSIX.1-2024 language mode
```

Individual features can also be turned off with `cjshopt` or the matching startup flag. The
[scripting guide](scripting.md) covers `--posix` in more detail.
