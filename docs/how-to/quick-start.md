# Five-minute quick start

Get cjsh running, try its interactive features, and save a small configuration. Start with the [install guide](install.md) if you need a package or build steps.

## 1. Start cjsh

Start a temporary session without startup files. This leaves your login shell unchanged.

```sh
cjsh --no-config
```

Print a greeting and count the lines in a pipeline.

```sh
pwd
printf 'Hello, %s\n' "$USER"
printf '%s\n' one two three | wc -l
```

The last command prints `3`. Press ++ctrl+r++ and type `Hello` to find the greeting again. Press ++esc++ to cancel.

## 2. Try a prompt and an alias

Enter these settings at the prompt.

```sh
alias ll='ls -lah'
export PS1='\S  [color=cyan]\p[/] \g '
cjshopt completion-preview 3
```

The prompt shows the previous command's status, the directory, and the branch in a Git repository.
Run `false` to see the arrow change color. Type `ll /` and press ++tab++ to complete a path.
Press ++ctrl+c++ to cancel the line.

## 3. Keep your changes

1. Run `exit` to return to your original shell.
2. Add the settings you want to [your interactive startup file](configuring.md#where-settings-go), usually `~/.cjshrc`.
3. Check the syntax with `cjsh -n ~/.cjshrc` if you use that path.
4. Start `cjsh` and run `ll` to test the alias.

See the [cookbook](cookbook.md) for more settings or [migrate from Bash, Zsh, or Fish](migration.md).
