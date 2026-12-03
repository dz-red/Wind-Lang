# Wind 2.0.0

[Русский](RELEASE_NOTES.ru.md)

## Changes since the previous generation

- Hosted validation now runs before C emission. `wind check` does not generate C or invoke the C compiler. Editor integrations can keep using `--check --stdin --diag-json`.
- The parser handles interpolation and decimal/exponent literals independently of argument separators. Use `.` for fractions, `%` for remainder, `(expr)` to group, and `[expr]` for a one-element list.
- Range bounds are evaluated once. Structural collection mutations during iteration are diagnosed. `take` exposes only the requested names; module-local dependencies remain local.
- `int(frac)` truncates toward zero and checks the signed 32-bit range. `int(str)` validates the whole string. Invalid constant conversions fail at check time; invalid dynamic conversions fail at runtime. Numeric `bool` is false only for zero.
- Hosted C emission and runtime are split into focused components. GCC remains the default; `--cc` selects another C compiler. WGC and Boehm are available on verified Linux builds.
- New `build`, `run`, `check`, `ast` and `test` commands complement legacy forms. `run` passes arguments after `--` and returns the program status; `test` reads `Windtests`. See [INSTALL.md](INSTALL.md) and [LANGUAGE.md](LANGUAGE.md).
- The compiler can be installed outside the source tree. Release bundles include the installed runtime sources, licenses, matching source archive and SHA‑256 sums.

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
[installation and verification](INSTALL.md). The matching `wind-2.0.0-source.tar.gz`
contains the compiler, templates, runtime and build scripts. The Windows ZIP
includes MinGW-w64 and GCC runtime notices; the installer also includes the
Inno Setup notice. Toolchains, Boehm, libclang and optional WindBind libraries
are separate dependencies. The Windows installer has no publisher signature;
macOS archives are not signed with Developer ID or notarized.
