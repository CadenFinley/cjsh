<!--
  README.md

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

# CJ's Shell (cjsh) <a href="https://github.com/CadenFinley/cjsh/actions/workflows/ci.yml"><img src="https://github.com/CadenFinley/cjsh/actions/workflows/ci.yml/badge.svg" alt="CI"></a> <a href="https://app.codacy.com/gh/CadenFinley/cjsh/dashboard?utm_source=gh&utm_medium=referral&utm_content=&utm_campaign=Badge_grade"><img src="https://app.codacy.com/project/badge/Grade/4e33a26accb6450da43c91c7b8e872e7" alt="Codacy Badge"></a> <a href="https://cadenfinley.github.io/cjsh/"><img src="https://img.shields.io/badge/docs-GitHub%20Pages-blue" alt="Documentation"></a> <img src="https://img.shields.io/github/repo-size/CadenFinley/cjsh" alt="Repo Size">

<p align="center"><strong>POSIX-first scripting with a modern interactive shell experience</strong></p>
<p align="center"><img src="docs/src/cjsh_recording.svg" alt="Terminal recording showing CJ's Shell features"></p>

`cjsh` is a POSIX-first shell with an enhanced interactive layer. It combines standards-oriented scripting behavior with modern shell features such as rich completions, customizable keybindings, syntax highlighting, multiline editing, prompt styling, spell correction, and history search.

The project builds into a single `cjsh` binary and vendors its line-editing dependency, so the shell works out of the box without an external plugin stack or framework.

> `cjsh` is under active development. For the most stable experience, prefer tagged releases or package-manager builds.

## Features

### Completions

Press `Tab` to complete commands, subcommands, options, and paths. Each candidate shows a description. Matching is fuzzy and ignores case, and an empty prompt offers commands from history.

<p align="center"><img src="docs/src/demos/completions.svg" alt="Terminal recording of completion menus with descriptions for git subcommands, cjshopt settings, and git commit options, then directory, file, and history completion"></p>

### Syntax highlighting and live diagnostics

cjsh highlights commands, keywords, strings, variables, and operators as you type. The status line below the prompt reports syntax errors and unknown commands before you press `Enter`.

<p align="center"><img src="docs/src/demos/highlighting.svg" alt="Terminal recording of a highlighted pipeline, an if statement that shows an error until fi is typed, and a misspelled command with suggestions"></p>

### Multiline editing

Unfinished input such as a function, a `for` loop, or an open quote continues on the next line. cjsh indents each new line and can show line numbers.

<p align="center"><img src="docs/src/demos/multiline.svg" alt="Terminal recording of a greet function with a nested for loop typed over five numbered, indented lines, then called with two names"></p>

### History search and expansion

Press `Ctrl+R` for fuzzy history search. Each entry shows when it ran and its exit status. Bash-style history expansion such as `^old^new` and `!$` also works.

<p align="center"><img src="docs/src/demos/history.svg" alt="Terminal recording of fuzzy history search for git commands, followed by caret substitution and last-argument expansion"></p>

### Abbreviations and inline hints

Abbreviations expand in place when you type a space, so you can read the full command before you run it. When one completion is possible, cjsh shows the rest of the word as a dimmed hint that `Right` accepts.

<p align="center"><img src="docs/src/demos/abbreviations.svg" alt="Terminal recording of the gs and gl abbreviations expanding to full git commands, and an inline hint completing a file path"></p>

### Command palette and key help

Press `Alt+P` to search every editor action by name. Press `F1` to show all key bindings.

<p align="center"><img src="docs/src/demos/palette.svg" alt="Terminal recording of the command palette filtered to Clear Screen, followed by the F1 key binding help"></p>

### Agent mode

cjsh can send a request to an AI command-line tool that you configure, such as `claude -p` or `copilot --prompt`. Start a line with your trigger prefix, or press `Alt+A` on the current buffer. Suggested commands open in a menu and load into the editor for review. A command runs only when you press `Enter`. cjsh prints answers to general questions as text. See [Agent-assisted command writing](https://cadenfinley.github.io/cjsh/how-to/editing/#agent-assisted-command-writing).

<p align="center"><img src="docs/src/demos/agent.svg" alt="Terminal recording of agent mode suggesting a command to count lines in C files, turning a plain-language buffer into a tar command with Alt+A, and answering a question about git stash"></p>

### Prompt styling

Prompts use the standard `PS1` and `RPS1` variables with BBCode-style color markup. The status arrow turns red after a command fails.

<p align="center"><img src="docs/src/demos/prompt.svg" alt="Terminal recording of a two-line PS1 with colors and git status, a right prompt with the time, and the status arrow changing color"></p>

## Install

Detailed install and onboarding guides are available in the [documentation site](https://cadenfinley.github.io/cjsh/how-to/install/).

### Prebuilt binaries

Each GitHub release includes ready-to-run archives for macOS and Linux. macOS artifacts cover
Intel on macOS 12+, Apple Silicon on macOS 15+, and Universal2 on macOS 12+. Linux artifacts cover
x86-64 and ARM64 with either glibc or a fully static musl build. Every release also includes a
`SHA256SUMS` manifest, and its artifacts have GitHub build-provenance attestations.

Download the appropriate archive from the
[latest release](https://github.com/CadenFinley/cjsh/releases/latest), extract it, and place the
included `cjsh` executable somewhere on your `PATH`.

### Homebrew (macOS/Linux)
```bash
brew tap CadenFinley/tap
brew install cjsh
```

### Arch Linux (AUR)

Use [`cjsh-bin`](https://aur.archlinux.org/packages/cjsh-bin) for the prebuilt binary.
Choose [`cjsh`](https://aur.archlinux.org/packages/cjsh) if you prefer to build from source.

| Package | yay | paru |
| --- | --- | --- |
| Prebuilt binary | `yay -S cjsh-bin` | `paru -S cjsh-bin` |
| Source build | `yay -S cjsh` | `paru -S cjsh` |

## Build From Source

### Requirements

- C compiler
- C++ compiler
- CMake 3.25 or newer
- Ninja
- Python 3 for parts of the test suite

### Build

```bash
git clone https://github.com/CadenFinley/cjsh && cd cjsh
cmake --preset release
cmake --build --preset release --parallel
```

Run the shell with:

```bash
./build/release/cjsh
```

Install it under a prefix with:

```bash
cmake --install build/release --prefix ~/.local
```

List all configured presets with `cmake --list-presets`.

### Test

Configure the [Oils and yash checkouts](tests/README.md#conformance-corpus-and-crash-matrix-tests)
before running the full release tests.

```bash
ctest --preset release --parallel 4
```

CTest runs the shell files and focused C, C++, and Python suites, then reports
combined individual-test counts. See [Local Verification](CONTRIBUTING.md#local-verification)
for filtering, serial runs, and repeating failures.

## Documentation

Project documentation is published at [cadenfinley.github.io/cjsh](https://cadenfinley.github.io/cjsh/).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for development setup, formatting, testing, and pull request expectations.

## Security

See [SECURITY.md](SECURITY.md) for private vulnerability reporting, supported security-fix
versions, and the security boundaries of the shell. `--secure` is not a sandbox.

## License

This project is licensed under the MIT License. See [LICENSE](LICENSE).
Vendored-code attributions and license terms are collected in
[THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES), which ships with release archives and is
installed alongside the project license under `share/licenses/cjsh` by default.
