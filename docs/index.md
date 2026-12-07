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

# CJ's Shell

## Introduction

CJ's Shell (cjsh) pairs POSIX Shell Scripting with modern interactive tooling. Built in are a POSIX shell interpreter with bash extensions, customizable keybindings, syntax highlighting, fuzzy completions, smart directory navigation, advanced history search, multiline editing, mouse-driven cursor and menu selection, spell correction, typeahead, rich prompts, and inline BBCode-style theming handled directly inside `PS1`/`RPS1` plus related prompt variables such as `PROMPT_COMMAND` and `PROMPT_EOL_MARK`. Everything ships in one binary with a single vendored dependency, so cjsh works out of the box on all *nix-like systems and Windows via WSL. cjsh delivers a POSIX+ experience, standard scripting semantics with an enhanced interactive layer you can dial up or down as needed.

The core scripting engine targets broad POSIX compatibility, validated by 1700+ standards-focused tests, while the interactive layer intentionally stretches beyond POSIX through configurable POSIX+ features. This is not a claim of formal POSIX certification or complete Bash/Zsh emulation; the [compatibility inventory](reference/language-compatibility.md) records the supported extensions and known boundaries.

## Why did I make cjsh?

Truly it was out of spite and annoyance, like all passion projects. I got so tired of all of these different prompt tools, frameworks, different shells entirely. Many of which were non POSIX compliant which basically made them useless for me. I found that no matter what combination of prompt tools, frameworks with different shells on top of having a bunch of rust rewrites of coreutils that it made the shell I was using so bloated, slow, and SO annoying to configure and setup on new machines or if I wanted to add a new tool all the while I felt like these tools could just be so much better. Which is exactly when I said "I bet I could do this so much better." So I did. I set out to basically make bash + zoxide + eza + starship/ohmyposh/p10k + tab completions + auto completions + spell corrections + themes + custom keybindings + syntax highlighting + full multiline editing suite while keeping the scripting surface familiar. Oh and did I mention cjsh only uses one external library which is baked into cjsh itself. Yep, I did all of that. It has taken me a little over a year of on and off work, but I am super proud of where cjsh stands and I am continuing to make constant improvements and additions. It just works.

## Why POSIX?

I chose to make cjsh POSIX-based so that it is actually usable in normal and basic terminal interactions and so that it will act and respond the way users expect. Instead of requiring people to learn a proprietary shell language, cjsh uses the basic sh scripting language plus some bash syntax for added functionality. I found that many shell scripts on Stack Overflow or Google for installations, build tools, and other various commands that users would need to run are all in sh. Using these commands in many other shells and they would simply not work or not work as intended and cause unforeseen issues. I did not want any of that. I wanted users to be able to switch over and not notice any difference when it came to interacting with scripting. I also found that I could keep the script engine standards-aligned while layering rich, optional interactive features on top, such as custom `cd` or `ls` implementations.

## Why use cjsh?

cjsh was designed to just work. No need for shell frameworks, plugin managers, or hand-curated completion scripts. Prompts and visuals are defined directly in your configuration files by editing `PS1`, `RPS1`, `PROMPT_COMMAND`, and `PROMPT_EOL_MARK` with the BBCode markup described in [Configuring and theming](how-to/configuring.md), so there is no separate theme DSL to learn or ship. `cjshopt style_def` and prompt layout toggles like `cjshopt prompt-newline` let you dial visuals in precisely, while every interactive feature—keybinds, completions, syntax highlighting, hints, and more—can be customized from the same place.

## Start here

- [Install cjsh](how-to/install.md) — packages, prebuilt binaries, and building from source.
- [Using cjsh](how-to/using-cjsh.md) — the prompt, completions, history, navigation, and daily shortcuts.
- [Editing](how-to/editing.md) — the multiline editor, key bindings, menus, and mouse support.
- [Configuring and theming](how-to/configuring.md) — `cjshopt`, startup files, prompts, hooks, and styles.
- [Scripting](how-to/scripting.md) — running scripts and the POSIX+ syntax cjsh adds.

> cjsh is under active development. For the most stable experience, prefer tagged releases or package-manager builds.
