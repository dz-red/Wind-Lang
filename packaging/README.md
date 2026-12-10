# Wind 3.0.0 distribution candidates

The [distribution workflow](../.github/workflows/distribution.yml) builds and tests artifacts without publishing them. Its Linux job produces the corresponding source archive once. Windows, macOS and the [Linux packaging workflow](../.github/workflows/linux-packaging.yml) use that source from the same run. Linux builds record the container digest and verify the source commit. The final candidate bundle includes a `SHA256SUMS` manifest.

## Native Linux targets

All repository rows target x86-64. The table describes the candidate jobs; previous release results do not certify new artifacts.

| Target | Package | 3.0.0 verification |
| --- | --- | --- |
| Debian 12 (bookworm) | DEB/APT | Native job pending |
| Debian 13 (trixie) | DEB/APT | Native job pending |
| Ubuntu 22.04 (jammy) | DEB/APT | Native job pending |
| Ubuntu 24.04 (noble) | DEB/APT | Native job pending |
| Ubuntu 26.04 (resolute) | DEB/APT | Native job pending |
| Fedora 44 | RPM | Native job pending |
| Fedora 45 | RPM | Native job pending |
| openSUSE Leap 16.0 | RPM | Native job pending |
| openSUSE Tumbleweed | RPM | Native job pending |
| Alpine 3.24 | APK (musl) | Native job pending |
| Void glibc | XBPS | Native job pending |
| Void musl | XBPS | Native job pending |
| Arch Linux | `wind-lang` and `wind-lang-bin` | Both built, upgraded from 2.0.1, smoke-tested and removed locally with `pacman` against an isolated root; system hooks still need native CI |
| Nix | Flake, x86-64 and AArch64 | Native flake jobs pending |

Related distributions such as CachyOS or Manjaro are not separately tested. Arch packages are built independently of AUR; no submission is planned for this release. The portable Linux binary archive is for glibc x86-64 and does not replace musl packages. The corresponding source archive can be built on a compatible Linux toolchain.

Local verification on Linux x86-64: GCC, Clang and ASan/UBSan builds passed 158 Stage 1 checks, 18 shell suites and the four additional V3 suites, with WGC stress and Boehm. The Freestanding tests audited, linked and ran the ELF programs without libc. The staged and extracted builds passed distribution smoke tests. The local binary uses glibc 2.38 symbols; the portable CI candidate is built on Ubuntu 22.04 for an older glibc baseline and must be verified there. Windows, macOS and the 12 native repository targets have not yet run the 3.0.0 candidate jobs.

## Building candidate recipes

Extract or download the exact Linux distribution artifact. Verify its checksum manifest, then fill the versioned recipe templates with the digests of those assets:

```sh
(cd /path/to/verified-artifact && sha256sum --strict -c SHA256SUMS)
python3 packaging/ci/materialize.py /path/to/verified-artifact /path/to/new-recipes
```

The output directory must not exist. Use the resulting recipes: `arch/wind-lang` and `arch/wind-lang-bin` with `makepkg`; `deb/debian` with `dpkg-buildpackage`; `rpm/wind-lang.spec` with `rpmbuild`; `alpine/APKBUILD` with `abuild`; and `void/wind-lang/template` with `xbps-src`. The CI scripts show how to seed each tool's source cache without publishing an archive. The templates deliberately have no fabricated final-release hashes. Standalone release builds require the reviewed manifest in `packaging/ci/releases/`. The repository signing workflow is a separate, manual step; see [the signing instructions](pages/README.md).

## Windows and macOS

The native Windows job targets Windows x86-64 with MSYS2 UCRT64. It builds Inno Setup and the portable ZIP, tests upgrading from 2.0.1, installer removal, user PATH, existing file associations, Unicode paths and installed/portable programs. It does not redistribute the C toolchain or Boehm. The macOS 15 jobs target Intel and Apple Silicon, build a PKG and archive on each architecture, and test installed and extracted programs. Setup and PKG use artwork derived from the original Wind logo. These 3.0.0 jobs still need a native candidate run. See [installation and dependencies](../INSTALL.md).
