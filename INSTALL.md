# Installing Wind

[Русский](INSTALL.ru.md)

Wind 2.0.0 provides native compiler packages for Linux x86-64,
Windows x86-64, macOS Intel (x86-64), and macOS Apple Silicon (arm64).
The Nix package covers Linux x86-64 and AArch64. See the
[platform matrix](RELEASE_NOTES.md#platforms) for toolchains and limits.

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

Download the archive for your platform and `SHA256SUMS` from the same entry
on the [official releases page](https://github.com/dz-red/Wind-Lang/releases).
Check that the release links to a successful distribution run for the release
commit. With all assets present, use `sha256sum -c SHA256SUMS` on Linux or
`shasum -a 256 -c SHA256SUMS` on macOS. For a single asset, run
`sha256sum <file>` or `shasum -a 256 <file>` and compare its full digest with
the corresponding line. Extract into a dedicated prefix and add its
`bin` to `PATH`; remove that directory and the `PATH` entry to uninstall.
Archives require host C development tools to build Wind programs. Linux
binaries use glibc and require a compatible version (CI uses Ubuntu 24.04);
on older or musl distributions, build from source. Binary distributions
include license notices and a separate corresponding-source archive in CI.

### Linux package managers

**Debian 12/13 and Ubuntu 22.04/24.04/26.04 (amd64).** Download the matching
`.deb` and `SHA256SUMS` from the [Linux DEB release](https://github.com/dz-red/Wind-Lang/releases/tag/linux-packages-v2.0.0).
For example, on Debian 13, run the following in the download directory:

```sh
sha256sum --check --ignore-missing SHA256SUMS
sudo apt install ./wind-lang_2.0.0-1_debian-13_amd64.deb
```

Use only the file for your distribution and version. Remove it with
`sudo apt remove wind-lang`. The public APT repository and PPA are pending.

**Arch Linux (local build).** In a project checkout, go to
`packaging/arch/wind-lang` and run `makepkg -si` as a regular user with
`base-devel` installed. This recipe verifies the stable source archive.
For the official prebuilt executable use `packaging/arch/wind-lang-bin`
instead. Install only one variant. Neither recipe is published on the AUR.

**Other distributions.** See the [package status and maintainer guide](packaging/README.md)
for tested builds and publication status.

### Nix

With flakes enabled, use `nix profile install 'github:dz-red/Wind-Lang/v2.0.0#wind'`
to install from the stable tag and `nix profile remove wind` to uninstall.
Use `nix run 'github:dz-red/Wind-Lang/v2.0.0#wind' -- --version` to try it without installing.
The package provides a GCC wrapper for default Hosted/WGC builds. Automatic
WindBind and Boehm are not configured by this flake. `flake.lock` pins `nixpkgs`;
CI checks the installed Hosted/WGC compiler on Linux x86-64 and AArch64.

## Windows (x86-64)

Use the MSYS2 UCRT64 toolchain: install `make`,
`mingw-w64-ucrt-x86_64-gcc` and `mingw-w64-ucrt-x86_64-gc` in MSYS2;
build from the UCRT64 shell with `make -j`. Windows defaults to Boehm;
keep UCRT64 `bin` on `PATH` in shells used to build or run Wind programs so
GCC and the Boehm DLL can be found. The workflow also tests `--cc=clang`
with `mingw-w64-ucrt-x86_64-clang`; use the GNU-style `clang`, not `clang-cl`.
`--cc` accepts a name on `PATH` or a single executable path.
WindBind supports explicit declarations; WGC, automatic WindBind and
Freestanding builds are not offered on Windows.

The per-user Inno Setup installer optionally adds Wind's `bin` to `PATH`
and removes its own entry when uninstalled. Open a new shell after install.
The installer does not install MSYS2. Uninstall Wind from Windows' installed
apps list. ZIP users can set `PATH` manually and remove the extracted prefix
and their entry to uninstall. The installer has no publisher signature:
SmartScreen may flag an unknown publisher. Verify the official source and
match the full PowerShell hash below to the filename in `SHA256SUMS`. Do not
disable Windows protection to open an unverified download.

```powershell
Get-FileHash -Algorithm SHA256 .\wind-2.0.0-windows-x86_64-setup.exe
```

Unicode paths handed to the external C compiler depend on the selected
MinGW toolchain.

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

## macOS (Intel and Apple Silicon)

Install the Xcode Command Line Tools (`xcode-select --install`), build with
`make CC=clang`, install as above, and use `wind build --cc=clang main.wnd`.
This builds native Hosted Mach-O executables, not ARM64 Freestanding objects.
For `--boehm`, install `bdw-gc` (e.g. with Homebrew), and add
`$(brew --prefix bdw-gc)/include` to `CPATH` and
`$(brew --prefix bdw-gc)/lib` to `LIBRARY_PATH` if needed. The executable
uses the native `.dylib` from that installation. Automatic WindBind is not
configured on macOS; use explicit signatures. A Homebrew formula is a
future distribution option after native CI results and a version are agreed.
CI tests Mach-O binaries on macOS 15. The archives have no Developer ID
signature or notarization; Gatekeeper may warn about or block a downloaded
binary. Keep Gatekeeper enabled, check the origin and digest, and build from
the matching verified source archive if your Mac blocks the downloaded
binary. Older macOS versions are not covered by the release tests.

## Release preparation

When distributing an independent program using Wind's covered support code,
include the Wind copyright notice and the Wind Output and Runtime Exception.
Both files are installed in `share/licenses/wind` under the Wind prefix:
`LICENSE` and `Wind-Output-and-Runtime-Exception.txt`. Check any third-party
libraries you distribute separately, including Boehm if you bundle it.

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
binaries, offer the matching source archive (published as
`wind-2.0.0-source.tar.gz`) alongside them; do not
rely on a mutable branch link or an expiring Actions artifact. Checksums
detect corruption, but do not authenticate the publisher.
DEB/RPM are deferred until the main layout and dependency policy are stable.
