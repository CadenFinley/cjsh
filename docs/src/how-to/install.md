<!--
  install.md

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

# Install cjsh

cjsh ships as a single executable. You can install a prebuilt release, use a package manager, or
build it from source. Pick whichever fits your machine.

## Prebuilt binaries

Every [GitHub release](https://github.com/cjshell/cjsh/releases/latest) includes ready-to-run
archives:

- **macOS:** Intel on macOS 12+, Apple Silicon on macOS 15+, and Universal2 on macOS 12+.
- **Linux:** x86-64 and ARM64, with either a glibc or a fully static musl build.

Each release includes a `SHA256SUMS` manifest and GitHub attestations. An ad hoc macOS signature
checks the binary's integrity. It does not identify the publisher or provide Apple notarization.

1. Download the archive for your platform.
2. Use the GitHub CLI to verify that the cjsh release workflow produced the archive.
   Replace `ARCHIVE` with the filename. For releases from the cjshell organization, run this command.

    ```bash
    gh attestation verify ARCHIVE --repo cjshell/cjsh \
      --signer-workflow cjshell/cjsh/.github/workflows/release.yml
    ```

    For releases through v2.0.3, verify the attestation under the original owner instead.

    ```bash
    gh attestation verify ARCHIVE --owner CadenFinley \
      --signer-workflow CadenFinley/cjsh/.github/workflows/release.yml
    ```

3. After verification succeeds, extract the archive.
4. Place the `cjsh` executable in a directory on your `PATH`.

## Package managers

### Homebrew (macOS and Linux)

```bash
brew tap cjshell/tap
brew install cjsh
```

If you use `CadenFinley/tap`, see the [Homebrew migration guide](https://github.com/cjshell/homebrew-tap/blob/main/MIGRATION.md).

### Arch Linux (AUR)

Install one of the two AUR packages. Both provide the `cjsh` command.

#### Prebuilt binary

Use [`cjsh-bin`](https://aur.archlinux.org/packages/cjsh-bin) to install the release binary on x86-64 or ARM64.

```bash
yay -S cjsh-bin
```

If you use `paru`, run `paru -S cjsh-bin`.

#### Alternative source build

Use [`cjsh`](https://aur.archlinux.org/packages/cjsh) to compile the shell locally.

```bash
yay -S cjsh
```

If you use `paru`, run `paru -S cjsh`.

#### Manual installation

To install the prebuilt binary without an AUR helper, run these commands.

```bash
git clone https://aur.archlinux.org/cjsh-bin.git
cd cjsh-bin
makepkg -si
```

For a source build, replace `cjsh-bin` with `cjsh` in the first two commands.

## Build from source

### Requirements

- A C compiler and a C++ compiler (for example GCC or Clang)
- CMake 3.25 or newer
- Ninja (the configured presets use the Ninja generator)
- Python 3 for parts of the test suite

cjsh vendors its line-editing dependency, so there is no external shell framework to install.

### Official source archives

For distribution packages, use `cjsh-vX.Y.Z-source.tar.gz` from the
[release assets](https://github.com/cjshell/cjsh/releases). The release workflow writes the
version from the validated Git tag to `cjsh-X.Y.Z/VERSION`. CMake reads that file without
Git or network access.

Replace `X.Y.Z` with the release version. Check that `--version` shows `cjsh vX.Y.Z`
without a prerelease label. The Git hash can read `unknown`.

```bash
tar -xzf cjsh-vX.Y.Z-source.tar.gz
cd cjsh-X.Y.Z
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target cjsh --parallel 2
./build/cjsh --version
```

GitHub also generates **Source code (tar.gz)** and **Source code (zip)** downloads.
They omit both Git history and `VERSION`, so cjsh can report `dev (no version found)`.

### Git checkouts

CMake uses Git tags in a checkout. Fetch the full tag history to identify the latest
reachable release. A commit after that release gets the next patch version and a prerelease label.

```bash
git clone https://github.com/cjshell/cjsh && cd cjsh

# Configure an optimized Release build in ./build/release
cmake --preset release

# Compile using all available cores
cmake --build --preset release --parallel
```

Run it directly from the build tree:

```bash
./build/release/cjsh
```

Install it under a prefix when you are ready:

```bash
cmake --install build/release --prefix ~/.local
```

Other presets:

| Preset | Use it for |
| --- | --- |
| `release` | Everyday optimized builds (default) |
| `debug` | Debugging with AddressSanitizer enabled |
| `minimal` | The smallest binary profile |
| `relwithdebinfo` | Optimized build with debug info |
| `minsizerel` | Size-optimized release build |

List them with `cmake --list-presets`. To test from source, configure the pinned Oils and yash
checkouts described in [the test guide](https://github.com/cjshell/cjsh/blob/master/tests/README.md#conformance-corpus-and-crash-matrix-tests),
then run:

```bash
ctest --preset release --parallel 4
```

## Run cjsh for the first time

Start the shell:

```bash
cjsh
```

You should see the default prompt. Try a command, then use the built-in help:

```bash
help                 # overview of built-in commands
help cd              # usage for one built-in
cjsh --help          # command-line flags
cjshopt --help       # interactive configuration options
```

To make cjsh your login shell, point your system at the installed binary (for example with
`chsh -s "$(command -v cjsh)"`). cjsh also works as a one-off shell or inside another shell without
changing your login shell.

## Where cjsh reads configuration

cjsh reads four native startup files. Each one also has an alternate under `~/.config/cjsh/`.

| File | When it runs | What goes here |
| --- | --- | --- |
| `~/.cjshenv` | Every shell start, before login and interactive setup | Environment variables shared by scripts and interactive sessions |
| `~/.cjprofile` | Login shells, before interactive setup | Login-only environment and hooks |
| `~/.cjshrc` | Every interactive shell, unless `--no-source` is used | Prompt definitions, aliases, abbreviations, key bindings |
| `~/.cjlogout` | When a login shell exits | Cleanup hooks and session summaries |

Generate starter files with:

```bash
cjshopt generate-env
cjshopt generate-profile
cjshopt generate-rc
cjshopt generate-logout
```

Add `--alt` to write the `~/.config/cjsh/` variant instead. The generated files are ordinary shell
scripts, so edit them directly.

Useful overrides:

- `CJSH_ENV` changes the search path for the environment file.
- `--config-dir DIR` redirects all four native startup files to `DIR`.
- `CJSH_CONFIG_HOME` does the same when `--config-dir` is absent.
- `--no-config` skips automatic startup and logout files entirely.
- `--no-source` (`-N`) skips only the interactive rc file.

An absolute `XDG_CONFIG_HOME` changes the alternate startup file directory to `$XDG_CONFIG_HOME/cjsh/`.
An absolute `XDG_CACHE_HOME` changes the cache directory to `$XDG_CACHE_HOME/cjsh/`.
The default cache directory is `~/.cache/cjsh/`. It contains history and generated completions.

## Next step

Continue with [Using cjsh](using-cjsh.md) to learn the prompt, completions, history, and the
shortcuts that make the shell feel like cjsh rather than plain `sh`.
