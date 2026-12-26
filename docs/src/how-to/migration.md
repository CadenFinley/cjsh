# Migrate from another shell

Keep your current shell installed while you test cjsh. Copy only settings that cjsh supports. Do not overwrite or source your Bash, Zsh, or Fish startup file as `~/.cjshrc`.

[Install cjsh](install.md) and run `cjsh --no-config` in your terminal.
Test each setting before you add it to [your interactive startup file](configuring.md#where-settings-go).

## From Bash

Bash uses `~/.bashrc` for interactive settings. Copy simple aliases and your history limits.

```sh
alias ll='ls -lah'
HISTSIZE=2000
HISTFILESIZE=20000
```

`HISTFILESIZE` limits the history file, as in Bash. Set it before you point `HISTFILE` at your Bash history file. Without a limit from you, cjsh keeps only the newest 1,000 records. See [History](using-cjsh.md#history).

Cjsh supports common Bash command syntax, arrays, arithmetic, and prompt escapes. Check the [language compatibility reference](../reference/language-compatibility.md) before you rely on less common Bash behavior. In particular, `RANDOM` and `SECONDS` are ordinary variables in cjsh.

## From Zsh

Zsh uses `~/.zshrc` for interactive settings. Translate your prompt to cjsh escapes. Enable inline hints without a plugin.

```sh
cjshopt hint on
export PS1='[b]\u[/b] [color=cyan]\w[/color] \$ '
```

Zsh prompt forms such as `%n`, `%~`, and `%#` do not work as cjsh prompt escapes. Use `\u`, `\w`, and `\$` instead. Replace Zsh plugin commands with cjsh features described in [Configuring](configuring.md) and [Editing](editing.md).

## From Fish

Fish uses `~/.config/fish/config.fish` and has different syntax for variables, functions, and aliases. Replace `set -gx EDITOR vi` with `export`. Convert `abbr -a gs git status` to the assignment form.

```sh
abbr gs='git status'
export EDITOR=vi

mkcd() {
    mkdir -p -- "$1" && cd -- "$1"
}
```

Fish prompt functions do not transfer directly. Set `PS1` with cjsh prompt escapes, as shown in the [configuration cookbook](cookbook.md#prompt). Use braces for functions. Replace `$argv[1]` with `"$1"` to access the first argument.

## Test the migration

Start cjsh and check your prompt, aliases, and functions. Run `cjshopt --help` to find supported settings. Keep scripts with their intended interpreter. Changing to cjsh does not make Bash or Fish scripts compatible.

See [Quick start](quick-start.md) to get started and [Using cjsh](using-cjsh.md) for daily commands.
