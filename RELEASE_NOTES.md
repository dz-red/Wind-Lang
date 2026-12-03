# Wind V2 — release notes draft

Version: `dev`. Platform status below describes this candidate, not an announced release.

## Changes since the previous generation

- Hosted validation now runs before C emission. `wind check` does not generate C or invoke the C compiler. Editor integrations can keep using `--check --stdin --diag-json`.
- The parser handles interpolation and decimal/exponent literals independently of argument separators. Use `.` for fractions, `%` for remainder, `(expr)` to group, and `[expr]` for a one-element list.
- Range bounds are evaluated once. Structural collection mutations during iteration are diagnosed. `take` exposes only the requested names; module-local dependencies remain local.
- `int(frac)` truncates toward zero and checks the signed 32-bit range. `int(str)` validates the whole string. Invalid constant conversions fail at check time; invalid dynamic conversions fail at runtime. Numeric `bool` is false only for zero.
- Hosted C emission and runtime are split into focused components. GCC remains the default; `--cc` selects another C compiler. WGC and Boehm are available on verified Linux builds.
- New `build`, `run`, `check`, `ast` and `test` commands complement legacy forms. `run` passes arguments after `--` and returns the program status; `test` reads `Windtests`. See [INSTALL.md](INSTALL.md) and [LANGUAGE.md](LANGUAGE.md).
- The compiler can be installed outside the source tree. Release bundles include the installed runtime sources, licenses, matching source archive and SHA‑256 sums.

## Candidate status

**Verified locally:** Linux x86‑64 (GCC/Clang, WGC/Boehm), explicit and automatic WindBind, WindFetch, Freestanding MVP `x86_64-elf` with system GCC, installation outside the source tree, the local Arch/CachyOS package recipe and the locked Nix package on Linux x86‑64 (Hosted/WGC).

**Pending hosted CI acceptance:** Windows x86‑64 (UCRT64 GCC/Clang, Boehm, explicit WindBind, ZIP and Inno Setup); macOS Intel and Apple Silicon (Apple Clang, WGC/Boehm, explicit WindBind); Nix CI on Linux x86‑64 and AArch64 (Hosted/WGC). Include binary assets only for configurations that passed on the release revision.

**Scope limits:** Freestanding remains the Linux MVP profile; Apple Silicon Hosted does not add ARM64 Freestanding. Automatic WindBind is not configured on Windows, macOS or in the Nix flake. Local experimental bindings are excluded. Terms for emitted support code and binaries are in [LICENSE](LICENSE).

## Distribution notes

Keep the matching `wind-source.tar.gz` available alongside the published binaries. It contains the compiler, templates, runtime, and build and packaging scripts. The Windows ZIP includes MinGW-w64 runtime and GCC runtime notices; the installer also installs the notice of the Inno Setup version used. Toolchains, Boehm, libclang, and external WindBind libraries are installed separately. Before publishing, confirm the shipped notices against the exact toolchain artifacts and decide whether to sign the Windows installer and sign/notarize the macOS packages.
