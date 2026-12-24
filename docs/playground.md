# Playground

Run cjsh in your browser. Select the terminal, then type a command.

<link rel="stylesheet" href="../assets/playground/xterm.css">
<div class="playground" data-worker="../assets/playground/cjsh.js">
  <div class="screen"></div>
  <div class="session">
    <output>Loading cjsh…</output>
    <button type="button">Restart</button>
  </div>
</div>
<script type="module" src="../assets/playground.js"></script>

## What to try

- Type `ec` and press ++tab++ to complete a [builtin](reference/builtins.md) name.
- Type `echo "$((6 * 7))"`. The [syntax highlighting](how-to/editing.md) changes as you type.
- Define a function, then call it: `greet() { echo "Hello, $1"; }` and `greet cjsh`.
- Press ++arrow-up++ to recall a command from the history.
- Run `ls` and `cat .cjshrc` to read the startup file of the session.
- Run `help` to list the builtins.

## How it works

The playground compiles the complete shell and its line editor to WebAssembly.
The session runs in your browser with a temporary file system. It has no access to your files or environment, and **Restart** discards all changes.
The module is a build of the development branch, so it can differ from the latest release.

## Limits

A browser cannot start processes. These features fail with a `failed to fork` or `failed to create process` error.
Use a [local session](how-to/quick-start.md) for them:

- External programs such as `grep` and `git`
- Pipelines
- Subshells
- Background jobs

The playground also differs from a local session in these ways:

- A script file cannot run as a program. Run it with `source`, for example `source hello.sh`.
- `ls`, `cat`, and `clear` are shell functions from the startup file, because the browser has no such programs.
- ++ctrl+c++ interrupts only a command that waits for input, such as `read`. Select **Restart** to stop other commands.
- The terminal ignores keys that you press before the shell starts.
- Unbounded recursion, such as `f() { f; }; f`, stops the session.
- **Restart** and a page reload discard the files and the history of the session.
