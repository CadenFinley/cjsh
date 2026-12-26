# Packaging cjsh

This guide is for people who package cjsh for a distribution or package manager.
If you publish a package, open an issue so that the installation guide can link to it.

## Source

Use `cjsh-vX.Y.Z-source.tar.gz` from the [release assets](https://github.com/cjshell/cjsh/releases).
It contains the version number and builds without Git or network access.
The `SHA256SUMS` file of the release lists its checksum.

Releases up to 2.0.3 do not have this archive. For those releases, build from a Git checkout of the tag.
Do not use the archives that GitHub names **Source code**. A build from them reports the version `dev`.

## Build

cjsh needs CMake 3.25 or later, a C11 compiler, and a C++17 compiler. It has no other dependencies.
On Linux, the build links the C++ runtime statically. The binary needs only the C library.

```sh
cmake -S . -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCJSH_BUILD_TESTS=OFF \
    -DCJSH_STRIP_BINARY=OFF \
    -DCJSH_USE_CCACHE=OFF
cmake --build build
DESTDIR="$pkgdir" cmake --install build
```

`CJSH_STRIP_BINARY=OFF` keeps the symbols, so that the package tools can create a debug package.
Remove that option if your package tools do not strip binaries.
For a static binary on Linux, add `-DCJSH_STATIC_LINK=ON`. Use musl for that build.

## Test

Run these commands on the installed binary. The first command must show the release version.

```sh
cjsh --version
test "$(cjsh -c 'echo hello')" = hello
```

The full suite needs a terminal and more tools. See the [test guide](tests/README.md).

## Install

The build installs these files:

- `bin/cjsh`
- `share/man/man1/cjsh.1`
- `share/licenses/cjsh/LICENSE`
- `share/licenses/cjsh/THIRD_PARTY_NOTICES`

Keep both license files in the package, at the path that your distribution requires.

`chsh` accepts only the shells that `/etc/shells` lists. When the user installs the package, add the path of cjsh to that file.
When the user removes the package, remove the path. Do not remove it during an upgrade.
The [project recipes](https://github.com/cjshell/packaging) show how to do this for DEB, RPM, APK, Arch Linux, and Nix packages.

Do not make cjsh the default `/bin/sh`, and do not change the login shell of a user.
