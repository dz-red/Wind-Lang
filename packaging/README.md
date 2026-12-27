# Wind 4.0.0 distribution

The [distribution workflow](../.github/workflows/distribution.yml) builds and tests artifacts without publishing them. Its Linux job produces the corresponding source archive once. Windows, macOS and the [Linux packaging workflow](../.github/workflows/linux-packaging.yml) use that source from the same run. Linux builds record the container digest and verify the source commit. The final candidate bundle includes a `SHA256SUMS` manifest.

## Native Linux targets

`make install` stages `wind` and `wndpkg` together, plus `wndpkg-clang`
on Linux. Only the manager links curl, OpenSSL, libarchive and cJSON.
Only the Linux reader loads libclang. Native preparation needs unprivileged
bubblewrap; the root container smoke test exercises a local Pure Wind package.
Use `python3 packaging/ci/distribution.py PATH_TO_SOURCE_TAR_GZ` as a regular
user with the Linux SDKs installed to test both FFI preparation modes.
The historical release archives do not supply these tools. Use matching
source and binaries from the same build for the new recipes.

All repository rows target x86-64. The table lists the targets verified in the [4.0.0 distribution run](https://github.com/dz-red/Wind-Lang/actions/runs/52126021024).

| Target | Package | 4.0.0 verification |
| --- | --- | --- |
| Debian 12 (bookworm) | DEB/APT | Passed |
| Debian 13 (trixie) | DEB/APT | Passed |
| Ubuntu 22.04 (jammy) | DEB/APT | Passed |
| Ubuntu 24.04 (noble) | DEB/APT | Passed |
| Ubuntu 26.04 (resolute) | DEB/APT | Passed |
| Fedora 44 | RPM | Passed |
| Fedora 45 | RPM | Passed |
| openSUSE Leap 16.0 | RPM | Passed |
| openSUSE Tumbleweed | RPM | Passed |
| Alpine 3.24 | APK (musl) | Passed |
| Void glibc | XBPS | Passed |
| Void musl | XBPS | Passed |
| Arch Linux | `wind-lang` and `wind-lang-bin` | Passed |
| Nix | Flake, x86-64 and AArch64 | Passed |

The portable Linux jobs target glibc and musl on x86-64 and AArch64. Native
distribution recipes in this workflow target x86-64. Arch packages are
built independently of AUR. The release asset list identifies the targets
that passed verification.

The portable Linux job builds on Ubuntu 22.04 and checks the compiler’s glibc
baseline. The Arch binary recipe uses the maximum glibc requirement of all
three tools. The full native example test runs on Ubuntu 24.04 because it
needs bubblewrap with `--disable-userns`. A build on another distribution
does not qualify a native repository target.

## Building candidate recipes

Extract or download the exact Linux distribution artifact. Verify its checksum manifest, then fill the versioned recipe templates with the digests of those assets:

```sh
(cd /path/to/verified-artifact && sha256sum --strict -c SHA256SUMS)
python3 packaging/ci/materialize.py /path/to/verified-artifact /path/to/new-recipes
```

The output directory must not exist. Use the resulting recipes: `arch/wind-lang` and `arch/wind-lang-bin` with `makepkg`; `deb/debian` with `dpkg-buildpackage`; `rpm/wind-lang.spec` with `rpmbuild`; `alpine/APKBUILD` with `abuild`; and `void/wind-lang/template` with `xbps-src`. The CI scripts show how to seed each tool's source cache without publishing an archive. The templates deliberately have no fabricated final-release hashes. Standalone release builds require the reviewed manifest in `packaging/ci/releases/`. The repository signing workflow is a separate, manual step; see [the signing instructions](pages/README.md).

## Windows and macOS

The native Windows job targets Windows x86-64 with MSYS2 UCRT64. It builds Inno Setup and the portable ZIP, tests upgrading from 2.0.1, installer removal, user PATH, existing file associations, Unicode paths and installed/portable programs. It does not redistribute the C toolchain or Boehm. The macOS jobs target Intel on macOS 15 and Apple Silicon on macOS 26, build a PKG and archive on each architecture, and test installed and extracted programs. Setup and PKG use artwork derived from the original Wind logo. The Intel package uses the system curl and libarchive. Its [installer and archive checks](https://github.com/dz-red/Wind-Lang/actions/runs/52129932156) passed. The [Apple Silicon installer and archive checks](https://github.com/dz-red/Wind-Lang/actions/runs/52129610943/job/161282027021) passed. Their release checksums are in `SHA256SUMS.macos-arm64`. Native Hosted threading on Intel macOS remains unqualified. See [installation and dependencies](../INSTALL.md).

For native WGC qualification, use two UCRT64 environments with only their native toolchain on `PATH`. In the first, keep Boehm and run `packaging/smoke.py` on staged, installed and extracted Wind with both `--wgc` and `--boehm`, using `gcc` and `clang`. In the second, omit the UCRT64 `gc` package and run the explicit-WGC matrix on the same artifacts; the general smoke script also runs the default collector, so it is for the first environment. Check PE imports of generated applications as well as `wind.exe`. The local qualification suite covers the collector, exception cleanup, profiling and Memcheck; it is not part of the public distribution. The Windows distribution job verifies the installed compiler and the portable build.
