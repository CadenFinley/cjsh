<!--
  quick-start.md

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

# Quick Start

This guide gets you running cjsh, a POSIX-based interactive shell with integrated modern features, as quickly as possible.

## Prerequisites

- A C compiler and C++ compiler (for example GCC or clang)
- CMake 3.25 or newer
- Ninja (the configured CMake presets use the Ninja generator)
- Python 3 to include the Python test suites when building from source

cjsh vendors its line editor dependency (`cjsh-isocline`) in this repository, so you do not need to install a separate shell framework or plugin stack.

## Installation

cjsh can be downloaded or built in multiple different ways.

### As a package

cjsh is available through multiple package managers:

#### Homebrew (macOS/Linux)

```bash
    brew tap CadenFinley/tap
    brew install cjsh
```

#### Arch Linux (AUR)

```bash
    # Using yay
    yay -S cjsh

    # Using paru
    paru -S cjsh

    # Or manually
    git clone https://aur.archlinux.org/cjsh.git
    cd cjsh
    makepkg -si
```

Hopefully more package managers to come as cjsh gets bigger.

### Manual building and installation

cjsh is super easy to download and install. Everything is hosted on the github repo at: `https://github.com/CadenFinley/cjsh`

The master branch holds the most recent commits and may not always be stable and may have breaking changes with no backwards compatibility. For the most stable release, stick to using the latest tagged release from the public GitHub releases.

cjsh is still in active, rapid development so even the latest release can still have breaking changes with no backwards compatibilities, although they will always be noted in the release if they exist.

```bash
    # First clone the repo
    git clone https://github.com/CadenFinley/cjsh && cd cjsh

    # Configure a Release build (outputs to ./build/release)
    cmake --preset release

    # Compile using all available cores
    cmake --build --preset release --parallel
```

After building, the `cjsh` executable will be in `build/release/`. You can run it directly with `./build/release/cjsh`.

Configure the external suites as described in the [development testing guide](development.md#test).
Then run the full release tests from the repository root.

```bash
ctest --preset release --parallel 4
```

## Build info

By default the commands above produce an optimized Release build.

- Use `cmake --preset debug` to build with sanitizers and full debug info.
- Use `cmake --preset minimal` for the ultra-small binary profile.
- Additional presets are available: `relwithdebinfo` and `minsizerel`.
- List all presets with `cmake --list-presets`.
- `cmake --build --preset release --target clean` removes the build artifacts for the release preset.
- Disable compile database emission with `-DCJSH_GENERATE_COMPILE_COMMANDS=OFF` if your tooling does not need it.
- Install the binary anywhere with `cmake --install build/release --config Release --prefix ~/.local` (adjust the prefix as desired).
- Export `CJSH_STRIP_BINARY=0` before configuring to keep symbols in non-Debug builds.

As before, git revision information is embedded automatically; use `CJSH_GIT_HASH_OVERRIDE` if you need to pin a custom value.

---

## Next Steps

Now that you have cjsh installed, run `cjsh --help` to review invocation flags, type `help` inside the shell for the built-in quick reference, and check out [What You Need to Know](what-to-know.md) to learn about all the powerful features available out of the box and how to configure them to suit your workflow.
