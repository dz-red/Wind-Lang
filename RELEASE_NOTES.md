# Wind 2.0.1

[Русский](RELEASE_NOTES.ru.md)

## Changes since 2.0.0

- Linux installs two text types, `text/x-wind` for `.wnd` sources and `text/x-windbind` for `.windbind` bindings, with separate document icons based on the official Wind logo.
- The Windows installer has an unchecked option to register the two document types and icons for the current user when no association exists. A pre-existing editor choice is preserved. Neither platform registers a command that runs Wind files on double-click.
- macOS continues to ship a portable CLI archive without Finder file-type registration. The Windows ZIP does not register file types either.
- The language, compiler behavior and runtime are unchanged. See the [2.0.0 release](https://github.com/dz-red/Wind-Lang/releases/tag/v2.0.0) for the major-version changes.

## Platforms

| Target | Hosted configuration | Limits |
| --- | --- | --- |
| Linux x86‑64 (glibc) | GCC or Clang; WGC or Boehm | Automatic WindBind requires libclang. WindFetch is Linux-only. Freestanding MVP targets `x86_64-elf` with system GCC. |
| Windows x86‑64 | MSYS2 UCRT64 GCC or GNU-style Clang; Boehm | Explicit WindBind. The per-user installer and ZIP do not bundle MSYS2 or Boehm. |
| macOS 15 Intel and Apple Silicon | Apple Clang; WGC or Boehm | Explicit WindBind. Hosted only; no ARM64 Freestanding support. |
| Nix on Linux x86‑64 and AArch64 | Wrapped GCC; Hosted/WGC | Boehm and automatic WindBind are not configured in the flake. |

The Freestanding MVP emits an audited object file. Bring your own startup
code and linker configuration; it does not supply an OS, libc or a GC. Hosted
HTTP is plain HTTP and does not provide TLS. See [the language reference](LANGUAGE.md)
for the syntax and the exact supported C ABI.

The compiler remains GPL-3.0-only. The [Wind Output and Runtime Exception](LICENSES/Wind-Output-and-Runtime-Exception.txt)
allows independent applications that include covered Wind support code to
be distributed under terms of the author's choice, including proprietary
terms. Include the Wind copyright and exception notices. The MIT terms of
Wind examples and the terms of third-party code do not change.

## Distribution notes

Use the official release and verify the assets against `SHA256SUMS`; see
[installation and verification](INSTALL.md). The matching `wind-2.0.1-source.tar.gz`
contains the compiler, templates, runtime and build scripts. The Windows ZIP
includes MinGW-w64 and GCC runtime notices; the installer also includes the
Inno Setup notice. Toolchains, Boehm, libclang and optional WindBind libraries
are separate dependencies. The Windows installer has no publisher signature;
macOS archives are not signed with Developer ID or notarized.
