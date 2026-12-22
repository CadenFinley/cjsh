<!--
  editing.md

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

# Editing

cjsh uses the embedded [isocline](https://github.com/cadenfinley/isocline) editor. That is where
multiline input, syntax highlighting, completions, hints, menus, and key bindings come from. This
page covers the editor itself; [Using cjsh](using-cjsh.md) covers completions and history from the
user's side.

## Multiline editing

cjsh enters multiline mode automatically when a line is obviously unfinished:

- a trailing backslash;
- an unclosed quote or backtick;
- an incomplete `if`, `while`, `for`, `case`, or similar block;
- a heredoc (`<<` or `<<-`);
- an unclosed `(`, `[`, or `{`.

Continuation lines are indented automatically and use `PS2` (default `[ic-hint]> [/ic-hint]`).

Useful controls:

```bash
cjshopt multiline on|off|status                 # multiline input (default on)
cjshopt multiline-indent on|off|status          # automatic indentation (default on)
cjshopt multiline-start-lines <count|status>    # prompt rows preallocated before typing
cjshopt multiline-max-lines <count|status>      # visible input rows (default 15)
cjshopt multiline-bottom-lines <count|status>   # scroll margin (default 3)
cjshopt multiline-expand-on-submit on|off|status
cjshopt scrollbars on|off|status
```

When input is taller than the viewport, the visible rows scroll with the cursor and a scrollbar
appears beside the text. Pressing `Enter` shows the full command before running it;
`multiline-expand-on-submit off` keeps the clipped view instead. `Ctrl+J` inside any menu toggles
between its configured height and all available terminal space.

## Line numbers

Line numbers appear in multiline input and can be absolute or relative:

```bash
cjshopt line-numbers absolute|relative|off|status   # default absolute
cjshopt current-line-number-highlight on|off|status
cjshopt line-numbers-continuation on|off|status
cjshopt line-numbers-replace-prompt on|off|status
```

A custom continuation prompt normally suppresses line numbers. Turn them back on with
`line-numbers-continuation on`. `line-numbers-replace-prompt on` puts the number gutter on the final
prompt row instead of above it, which is handy when your prompt renders a banner.

## Whitespace, wrapping, and braces

By default, cjsh wraps input at the last available column. Use `cjshopt word-wrap on` to keep words together as you type or resize the terminal.
Add that command to `~/.cjshrc` to keep the setting for future sessions.
If a word is too wide for the next row, cjsh splits it across rows.
Wrapping changes only the display. Your command keeps its original spaces and newlines.

```bash
cjshopt visible-whitespace on|off|status              # show spaces as middle dots (default off)
cjshopt word-wrap on|off|status                       # keep words together (default off)
cjshopt line-wrap-marker '↪'                          # custom wrap glyph
cjshopt line-wrap-marker ''                           # hide the wrap glyph
cjshopt style_def ic-whitespace-char "<style>"        # style the whitespace marker
```

Matching parentheses, brackets, and braces are highlighted while you edit. Typing an opening
delimiter inserts the closing one automatically (`()`, `[]`, `{}`, `""`, `''`). Press `Enter`
between `()`, `[]`, or `{}` to start an indented line with the closing delimiter on the line after
it. Inside that block, `Enter` adds a line until the whole command is complete, and then runs it.
These behaviors come from the editor defaults and do not have `cjshopt` toggles.

## Syntax highlighting

Highlighting runs as you type and distinguishes commands, keywords, strings, variables, operators,
comments, paths, heredoc delimiters, and syntax errors.
Bracket highlighting treats brackets inside single quotes and `$'…'` strings as literal text.
History references such as `!?status?` use the `history-expansion` style in command arguments.
An argument that names an existing file or directory uses the `file-argument` or `path-exists` style.
A missing path uses the `path-not-exists` style only where the command needs an existing path:

- the argument of `cd`, `pushd`, `source`, and `.`
- the target of a `<` redirection

Other words that contain `/`, such as branch names, URLs, and output files, keep the default style.

```bash
cjsh --no-syntax-highlighting          # disable at startup
cjshopt style_def <token> <style>      # change a style
```

Styles are shared between the highlighter and prompt markup, so redefining one changes both. The
available token names include:

```text
keyword  builtin  system  unknown-command
string  comment  variable  number  operator
file-argument  option  glob-pattern  path-exists  path-not-exists
assignment-value  command-substitution  arithmetic  heredoc-delimiter
function-definition  history-expansion
agent-prefix  agent-request
ic-prompt  ic-hint  ic-error  ic-info  ic-emphasis
ic-source  ic-diminish  ic-bracematch  ic-whitespace-char
ic-linenumbers  ic-linenumber-current
```

Example:

```bash
cjshopt style_def heredoc-delimiter "bold color=#8BE9FD"
cjshopt style_def unknown-command "bold color=#ff5f5f"
```

## The completion menu

`Tab` is the main entry point. With one match it completes immediately. With several matches it
opens a menu, selects the first entry, and lets you cycle from there.

The menu always opens as a single column. Use `PgUp`/`PgDn` or `Shift+Up`/`Shift+Down` to page.
Menus shrink to fit the terminal and default to 15 content rows; adjust each menu independently:

```bash
cjshopt completion-menu-max-lines <count|status>
cjshopt history-menu-max-lines <count|status>
cjshopt command-palette-max-lines <count|status>
cjshopt custom-menu-max-lines <count|status>
cjshopt menu-highlighting none|single|all|reverse|status
cjshopt menu-controls on|off|status
```

Menus show key controls by default. Press `F1` to show or hide them for the current session.
Use `cjshopt keybind set show-help <key>` to change the key for both menus and editor help.
Add `cjshopt menu-controls off` to `~/.cjshrc` to hide the controls when the shell starts.

### Passive suggestions

`cjshopt completion-auto-menu on` shows an unselected list while you type. The list does not extend
your input. `Tab` refreshes lookups and fetches missing documentation. Pressing `Down` at the end of
the buffer, scrolling, or clicking activates the menu. `Space` or moving to the next argument hides
it, and `Esc` dismisses it until you press `Tab` again.

### Completion behaviour

```bash
cjshopt completion-preview off|lines|status    # limit preview rows (default off)
cjshopt auto-tab on|off|status                  # insert unique matches automatically (default off)
cjshopt completion-case on|off|status           # case-sensitive matching (default off)
cjshopt completion-spell on|off|status          # spell correction (default on)
cjshopt completion-spell-enter on|off|status    # autocorrect on Enter when unique (default off)
cjshopt completion-click-accept on|off|status   # clicks accept entries (default off)
cjshopt set-completion-max <number|default|status>
```

Completion data comes from builtins, `PATH`, your history, and man pages. The first time you ask for
an external command's options, cjsh scrapes its manual page and caches the result under
`~/.cache/cjsh/generated_completions/`. Command summaries include wrapped lines from the manual page's `NAME` section.
When a command's spec gives the type of the value under the cursor, the type controls the file
candidates. A file slot shows files. A directory slot shows only directories. A branch, choice,
command, or process slot shows no files, even when the word contains `/`. A slot from a man page
can have the wrong type. When such a slot has no candidates, cjsh shows files.

Use these commands to prepare the cache.

```bash
generate-completions                 # fill missing or outdated caches for PATH
generate-completions --force git     # regenerate one entry
generate-completions --subcommands -j 8
cjshopt completion-learning off      # stop on-demand scraping
```

Use `--no-completion-learning` at startup to disable learning from the first prompt. If a cache file
is wrong, delete it to force a rescrape on the next `Tab`. When an update changes the cache format,
cjsh reads older cache files as missing. It rescrapes each command on its next `Tab` and replaces
the file. Run `generate-completions` to rebuild all outdated caches at once.

## Hints, help, and the status line

```bash
cjshopt hint on|off|status                       # inline ghost-text hints (default on)
cjshopt hint-delay <milliseconds|status>         # default 0
cjshopt inline-help on|off|status                # alias for menu-controls
cjshopt status-line on|off|status                # the whole status row (default on)
cjshopt status-line-under-menu on|off|status     # show status below menus (default off)
cjshopt status-reporting on|off|status           # validation and error text
cjshopt status-hints off|normal|transient|persistent|status
cjshopt status-line-callback <function|off|status>
```

Use `cjshopt status-line-under-menu on` to show the status below menus, including automatic completions.
The editor hides the prompt shortcuts for completion, history search, and help while a menu is open.
The editor shows fewer menu entries when it needs space for the status.

`status-line-callback` lets a shell function write the status row. The function receives the buffer
as `$1` and in `CJSH_STATUS_INPUT`, and sets `CJSH_STATUS_OUTPUT` to the text to display.

Press `F1` at the prompt to see the full cheat sheet.

## Mouse support

Mouse handling has four modes:

```bash
cjshopt mouse-clicking all-off|off|simple|smart|status
cjshopt mouse-clicking-status-line on|off|status
```

- `off` (default) leaves prompt editing to the terminal but lets menus capture clicks and wheel
  events.
- `all-off` prevents capture everywhere.
- `simple` and `smart` add click-to-position editing. `smart` also releases capture when you drag, so
  the terminal can select text.

`F2` toggles mouse clicking for the current prompt only. Completion, history, and palette menus
capture the mouse in every mode except `all-off`.
Menus ignore wheel events that would move the selection past either end of the list.

## Key bindings

Three profiles ship:

- `emacs` — the default Emacs-inspired bindings.
- `vim` — inherits `emacs` and adds `Alt+H/J/K/L/W` navigation. It is not a modal Vi mode.
- `vi` — opt-in modal Vi editing with insert and normal modes.

```bash
cjshopt keybind profile list
cjshopt keybind profile set emacs|vim|vi
cjshopt keybind list
```

### Modal Vi editing

Enable modal Vi editing with `cjshopt keybind profile set vi`.
Add the same command to `~/.cjshrc` to keep it across sessions.
Each prompt starts in insert mode and shows `[INSERT]` on the status line.
Press `Esc` in insert mode to enter normal mode and show `[NORMAL]` on the status line.
Bracketed paste in normal mode switches to insert mode and inserts literal text.

Supported normal-mode bindings:

| Group | Bindings |
| --- | --- |
| Enter insert mode | `i`, `I`, `a`, `A`, `o`, `O` |
| Motions | `h`, `l`, `0`, `^`, `$`, `w`, `W`, `b`, `B`, `e`, `E`, `f`, `F`, `t`, `T`, `;`, `,`, `%`, `gg`, `G`, arrow keys, `Home`, `End` |
| Counts | Numeric prefixes before motions, operators, paste, and undo (such as `3h`, `2dw`, `2x`, `3p`, `2u`) |
| Delete and change | `x`, `X`, `s`, `S`, `r<ch>`, `~`, `d<motion>`, `D`, `dd`, `c<motion>`, `C`, `cc` |
| Yank and paste | `y<motion>`, `Y`, `yy`, `p`, `P` (single internal yank buffer) |
| Undo and redo | `u`, `Ctrl+Y` |
| History and completion | `k`, `j`, `Up`, `Down`, `Ctrl+P`, `Ctrl+N`, `Ctrl+R`, `/`, `?`, `Tab` |
| Prompt control | `Enter`, `Ctrl+C`, `Ctrl+D`, `Ctrl+L`, `Ctrl+O` |

This profile implements a focused Vi subset and does not aim for full Vim compatibility.
The following Vim operations are not supported:

- Visual selection modes (`v`, `V`, `Ctrl+V`)
- Text objects (such as `iw`, `aw`, `i"`, `a(`)
- Dot repeat (`.`), macros (`q`, `@`), marks (`m`, `'`), and named registers (`"a`)
- Ex commands (`:w`, `:q`, `:s/...`)
- Custom normal-mode keymaps

Customize individual actions:

```bash
cjshopt keybind set cursor-left ctrl-h|left   # replace bindings
cjshopt keybind add delete-word-end alt-d     # add without removing
cjshopt keybind clear ctrl-h ctrl-b           # remove specific keys
cjshopt keybind clear-action delete-word-end  # remove all keys for an action
cjshopt keybind reset                         # restore defaults
```

Key specs are `ctrl-<key>`, `alt-<key>`, `shift-<key>`, `f<N>`, or a plain key name such as `tab`
or `enter`. Changes apply immediately; put the same commands in `~/.cjshrc` to persist them.

### Command-driven bindings

Bind a key to a shell command, or add a palette-only command:

```bash
cjshopt keybind ext list
cjshopt keybind ext set ctrl-g --title 'Accept line' 'cjsh-widget accept'
cjshopt keybind ext set palette:uuid --title 'Generate UUID' 'uuidgen'
cjshopt keybind ext clear ctrl-g
cjshopt keybind ext reset
```

`cjsh-widget` is the bridge to the editor. It can read or replace the buffer, move the cursor,
insert text, run an editor action, or accept the current line:

```bash
cjsh-widget get-buffer
cjsh-widget set-buffer 'git status'
cjsh-widget insert ' --short'
cjsh-widget action cursor-up
cjsh-widget accept
```

## Agent-assisted command writing

cjsh can hand the current buffer to any command-line AI executor you configure. It does not pick a
provider or store credentials. The executor returns JSON; cjsh shows command suggestions in a menu,
or prints a text answer to a general question.

```bash
cjshopt agent-mode set \
  --trigger-prefix '@@ ' \
  --system-prompt 'Prefer portable commands and flag destructive behavior.' \
  --command 'copilot --reasoning-effort low --prompt'
```

Then type:

```text
@@ find the largest files under this directory
```

Press `Enter`, pick a suggestion with `Up`/`Down`, and press `Tab` or `Enter` to load it into the
editor for review. `Esc` keeps the original buffer. Press `Alt+A` to invoke the agent on the current
buffer, or use **Ask agent** from the command palette. Other controls:

```bash
cjshopt agent-mode status
cjshopt agent-mode on|off
cjshopt agent-mode key <key|default|off|status>
cjshopt agent-mode clear --all
cjshopt agent-mode reset
```

Start with `--no-agent` to keep agent mode off even when configured. Requests are passed to the
executor as an argument, so other local users can see them with `ps`.

## Open the buffer in a browser

Choose **Open buffer in browser** from the command palette to search the web for the current buffer.
Bind it to a key if you use it often:

```bash
cjshopt keybind ext set alt+o 'cjsh-widget open-browser'
```

Set `BROWSER` if you want a specific launcher. If the launcher fails, your buffer is preserved.

## Heredocs

Heredoc input is a normal part of the editor. While you type one you keep syntax highlighting,
multiline editing, history, and your key bindings:

```bash
cat <<EOF
hello
EOF
```

The opening marker and its matching closing line use the `heredoc-delimiter` style; the body uses
the `string` style.

## When input is not a terminal

When stdin is not a TTY — scripts, `cjsh -c`, piped input — the interactive editor and its features
switch off automatically. Prompts, completions, hints, and history expansion stay out of the way so
the same shell can run unattended.
