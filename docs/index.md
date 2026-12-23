---
template: home.html
title: Overview
hide:
  - toc
---

<!--
  index.md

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

## Quick install

=== "Homebrew"

    ```sh
    brew install CadenFinley/tap/cjsh
    ```

=== "Arch Linux"

    ```sh
    yay -S cjsh-bin
    ```

    To build from source, use `yay -S cjsh`. See [both AUR packages](how-to/install.md#arch-linux-aur).

=== "From source"

    ```sh
    git clone https://github.com/CadenFinley/cjsh && cd cjsh
    cmake --preset release
    cmake --build --preset release --parallel
    ./build/release/cjsh
    ```

Run `cjsh` after you install the package. See the [installation guide](how-to/install.md) for prebuilt binaries and build requirements.

## Start here

- [Five-minute quick start](how-to/quick-start.md) — Try a prompt and save your first settings.
- [Playground](playground.md) — Run three cjsh builtins in your browser.
- [Using cjsh](how-to/using-cjsh.md) — Complete commands, search history, and navigate directories.
- [Line editing](how-to/editing.md) — Edit multiline commands and assign keys to actions.
- [Configuration](how-to/configuring.md) — Customize your prompt, colors, and startup files.
- [Scripting](how-to/scripting.md) — Run scripts and compare native mode with strict POSIX mode.

## Why use cjsh?

CJ's Shell combines the tools you use at the prompt with a familiar `sh` scripting language.
You can use completions, history search, and Git prompts without a framework or a plugin manager.
The shell and its line editor ship in one binary.

### Why did I make cjsh?

I got tired of configuring a shell, a prompt tool, and a set of plugins every time I changed machines.
I wanted to keep writing `sh` scripts and get the editing tools I used every day from one program.
That became cjsh.

### Why POSIX?

Many install commands and build scripts use `sh` syntax.
cjsh targets POSIX shell behavior and supports selected Bash extensions.
The [compatibility reference](reference/language-compatibility.md) lists the differences and known limits.
