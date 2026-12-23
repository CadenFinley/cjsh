# Configuration cookbook

Try each recipe at the prompt. Add the settings you want to keep to [your interactive startup file](configuring.md#where-settings-go).

## Prompt

This prompt shows the abbreviated directory, Git branch, and previous command's status.

```sh
export PS1='[b color=cyan]\u[/] [color=blue]\p[/] \g\n[ic-diminish]\S[/] \$ '
```

Use this prompt for the directory path with `~` for your home directory.

```sh
export PS1='\w \$ '
```

See [Prompts](configuring.md#prompts) for escapes, markup, right prompts, and styles.

## Aliases and functions

```sh
alias ll='ls -lah'
alias c='clear'
abbr gs='git status --short'

mkcd() {
    mkdir -p -- "$1" && cd -- "$1"
}
```

Type `gs` and press ++space++ to expand the abbreviation. The function creates a directory and enters it. Run `alias` to list aliases and `type mkcd` to inspect the function.

## Key bindings

Select the Vim profile. Use `emacs` to restore the default profile.

```sh
cjshopt keybind profile set vim
```

Add **Insert date** to the command palette. Press ++alt+p++ to find the action.

```sh
cjshopt keybind ext set palette:today --title 'Insert date' 'cjsh-widget insert "$(date +%F)"'
```

Run `cjshopt keybind --help` for supported actions and key names. See [Editing](editing.md) for editor controls.

## Completion and history

```sh
cjshopt completion-preview 3
cjshopt completion-auto-menu on
cjshopt hint on
cjshopt history-preview 3
cjshopt set-history-max 2000
```

These settings limit previews to three rows and retain 2,000 history entries. See the [cjshopt reference](../reference/cjshopt.md) for all defaults.

## Useful workflows

Create a directory and enter it.

```sh
mkcd scratch
```

Search history by current directory. Press Ctrl+R, then press Alt+D to toggle directory scope. Add `cjshopt history-directory on` to the startup file to enable this scope by default.

Run a script in POSIX mode.

```sh
cjsh --posix ./script.sh
```

For native and POSIX behavior differences, see the [language compatibility reference](../reference/language-compatibility.md). For a move from Bash, Zsh, or Fish, see the [migration guide](migration.md).
