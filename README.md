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

# CJ's Shell (cjsh)

[![CI](https://github.com/cjshell/cjsh/actions/workflows/ci.yml/badge.svg)](https://github.com/cjshell/cjsh/actions/workflows/ci.yml)
[Documentation](https://cjshell.github.io/cjsh/) · [Try it in your browser](https://cjshell.github.io/cjsh/playground/) · [Quick start](https://cjshell.github.io/cjsh/how-to/quick-start/)

cjsh combines POSIX shell scripting with fuzzy completion, syntax highlighting, multiline editing, and searchable history. One binary includes the shell and its editor.

[![cjsh expands a Git abbreviation, suggests a correction, and indents a loop](docs/src/cjsh_recording.svg)](https://cjshell.github.io/cjsh/)

## Why cjsh?

- **Three dialects.** Run native cjsh scripts, select POSIX mode with `--posix`, or try experimental Bash 5.3 support with `--dialect bash`.
- **Conformance.** Native mode passed **92.5%** of 2,469 Oils cases. The experimental Bash dialect passed **94.1%** of the same cases. POSIX mode passed **99.8%** of 11,071 yash tests.
- **Performance.** cjsh shows completions while it loads descriptions. In native mode, `text=$(<file)` reads a file without starting a subshell or running `cat`.

See [how cjsh tests conformance and performance](https://cjshell.github.io/cjsh/reference/language-compatibility/#conformance-tests).

## Install

Use Homebrew on macOS or Linux.

```sh
brew install cjshell/tap/cjsh
cjsh
```

You can also [download a release](https://github.com/cjshell/cjsh/releases/latest),
[install from the AUR](https://cjshell.github.io/cjsh/how-to/install/#arch-linux-aur),
or [build from source](https://cjshell.github.io/cjsh/how-to/install/#build-from-source).

## Project

- [Contributing](CONTRIBUTING.md) and [testing](tests/README.md)
- [Security policy](SECURITY.md) and private reporting. `--secure` does not provide a sandbox.
- [MIT license](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES)
