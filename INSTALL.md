# Installing Wind

[Русский](INSTALL.ru.md)

Linux x86-64 is the locally verified distribution target. The Windows and
macOS recipes below are candidates: the CI workflow builds and tests them on
native runners before retaining their artifacts. `VERSION` currently says
`dev`; it is not a Wind V2 release number.

## Linux

Build requirements: GNU Make, GCC (or Clang via `make CC=clang`) and the
normal C development toolchain. The installed compiler's parser, AST printer
and checker do not invoke a C compiler. Hosted builds need GCC on `PATH` by
default; `--cc=clang` selects Clang. WGC ships as source and needs no external
GC. Freestanding `x86_64-elf` uses a compatible GCC; the verified setup is
Linux x86-64 with system GCC. The example also uses binutils.

Optional packages: Boehm headers and library (`gc` on Arch/CachyOS,
`libgc-dev` on Debian/Ubuntu) for `--boehm`; libclang headers at build time
and a compatible shared libclang at runtime for automatic WindBind (required
by WindFetch). Explicit WindBind declarations need no libclang. Each binding's
own headers and libraries must be installed when building its program (e.g.
zlib development files for the FFI example). Use `WIND_CLANG_INCLUDE=/path/to/include`
when building Wind if the headers are outside the compiler's search path.

```sh
make -j
make install PREFIX="$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"
wind --version
wind run main.wnd -- 'argument with spaces'
```

`make uninstall PREFIX="$HOME/.local"` removes installed Wind files. The
default prefix is `/usr/local`; packagers stage without root using
`make install PREFIX=/usr DESTDIR=/path/to/staging`. Keep `bin/wind` and
`share/wind/runtime` under the same prefix; the executable resolves resources
relative to its real location, including when invoked via a Linux symlink.
There is a separate `runtime/` lookup beside an executable built in-tree.
The installed `.windbind` files are examples, not global imports.

### Binary archive

Download the archive for your platform and `SHA256SUMS` from the same verified
build. On Linux use `sha256sum -c SHA256SUMS`; on macOS use
`shasum -a 256 -c SHA256SUMS`. Extract into a dedicated prefix and add its
`bin` to `PATH`; remove that directory and the `PATH` entry to uninstall.
Archives require host C development tools to build Wind programs. Linux
binaries use glibc and require a compatible version (CI uses Ubuntu 24.04);
on older or musl distributions, build from source. Binary distributions
include license notices and a separate corresponding-source archive in CI.

### Arch Linux / CachyOS

Use the local recipe in `packaging/arch/PKGBUILD`. From a reviewed source
revision run `git archive --format=tar.gz --prefix=wind-source/ -o /tmp/wind-source.tar.gz HEAD`.
Copy the archive next to a copy of the `PKGBUILD`, then run `makepkg -si`
as a regular user. The recipe assumes a locally supplied archive; when using
a downloaded source archive verify its checksum first. Remove with
`sudo pacman -R wind`. Do not use the recipe to publish a package as-is.

### Nix

With flakes enabled, `nix build .#wind` produces a prefix at `result`;
`nix run .#wind -- --version` runs the compiler. To install or remove it from
your profile, use `nix profile install .#wind` or `nix profile remove wind`.
The package provides a GCC wrapper for default Hosted/WGC builds. Automatic
WindBind and Boehm are not configured by this flake. `flake.lock` pins `nixpkgs`;
CI checks the installed Hosted/WGC compiler on Linux x86-64 and AArch64.

## Windows candidate (x86-64)

Use the MSYS2 UCRT64 toolchain: install `make`,
`mingw-w64-ucrt-x86_64-gcc` and `mingw-w64-ucrt-x86_64-gc` in MSYS2;
build from the UCRT64 shell with `make -j`. Windows defaults to Boehm;
keep UCRT64 `bin` on `PATH` in shells used to build or run Wind programs so
GCC and the Boehm DLL can be found. The CI candidate also tests `--cc=clang`
with `mingw-w64-ucrt-x86_64-clang`; use the GNU-style `clang`, not `clang-cl`.
`--cc` accepts a name on `PATH` or a single executable path.
WindBind supports explicit declarations; WGC, automatic WindBind and
Freestanding builds are not offered on Windows.

The per-user Inno Setup installer optionally adds Wind's `bin` to `PATH`
and removes its own entry when uninstalled. Open a new shell after install.
The CI installer is unsigned and does not install MSYS2. ZIP users can set `PATH` manually and
remove the extracted prefix to uninstall. Use `Get-FileHash -Algorithm SHA256`
in PowerShell to check downloads. Unicode paths handed to the external C
compiler depend on the selected MinGW toolchain.

To build the installer locally, stage the prefix with `make install`. Copy
the UCRT64 `share/licenses/crt/COPYING.MinGW-w64-runtime.txt` into the staged
`share/licenses/wind`, together with `share/licenses/gcc/COPYING.RUNTIME`
as `GCC-COPYING.RUNTIME.txt` and `share/licenses/gcc/COPYING3` as
`GCC-COPYING3.txt`. Pass the staged prefix, output path and Inno license
from the installed Inno Setup 6 to `ISCC.exe`:

```powershell
$version = (Get-Content VERSION -Raw).Trim()
& 'C:\Program Files (x86)\Inno Setup 6\ISCC.exe' "/DWindVersion=$version" `
  '/DStageDir=C:\path\to\staged-prefix' '/DArtifactDir=C:\path\to\artifacts' `
  '/DInnoLicense=C:\Program Files (x86)\Inno Setup 6\license.txt' `
  packaging/windows/Wind.iss
```

## macOS candidate (Intel and Apple Silicon)

Install the Xcode Command Line Tools (`xcode-select --install`), build with
`make CC=clang`, install as above, and use `wind build --cc=clang main.wnd`.
This builds native Hosted Mach-O executables, not ARM64 Freestanding objects.
For `--boehm`, install `bdw-gc` (e.g. with Homebrew), and add
`$(brew --prefix bdw-gc)/include` to `CPATH` and
`$(brew --prefix bdw-gc)/lib` to `LIBRARY_PATH` if needed. The executable
uses the native `.dylib` from that installation. Automatic WindBind is not
configured on macOS; use explicit signatures. A Homebrew formula is a
future distribution option after native CI results and a version are agreed.
CI tests unsigned Mach-O binaries on macOS 15; older systems, signing and
notarization are not verified.

## Release preparation

`.github/workflows/distribution.yml` creates CI artifacts only, without
tags, GitHub Releases or package-repository publication. On Linux you can
produce the same layout locally from the exact clean binary build revision:

```sh
stage=$(mktemp -d)
artifacts=$(mktemp -d)
make install PREFIX=/wind DESTDIR="$stage"
git archive --format=tar.gz --prefix=wind-source/ -o "$artifacts/wind-source.tar.gz" HEAD
python3 packaging/archive.py "$stage/wind" "$artifacts" linux-x86_64
(cd "$artifacts" && sha256sum -c SHA256SUMS)
```

The Python 3.11+ script checks the installed layout and source bundle,
then writes the binary archive and `SHA256SUMS`. When distributing the
binaries, offer the matching `wind-source.tar.gz` alongside them; do not
rely on a mutable branch link or an expiring Actions artifact. Checksums
detect corruption, but do not authenticate the publisher.
DEB/RPM are deferred until the main layout and dependency policy are stable.
