# Wind 4.0.0

[Русский](RELEASE_NOTES.ru.md) · [Migration](MIGRATION.md) · [Installation](INSTALL.md)

- Wind retains the V3 grammar, C backend and Hosted WGC/Boehm runtime. Freestanding targets x86-64 ELF on Linux.
- Hosted supports native threads, automatic join, channels, atomics and unique ownership transfer with WGC and Boehm. Native Hosted threading on Intel macOS remains unqualified.
- Native FFI supports one owned output through a described C T**, an optional null const char ** and byte lengths for borrowed strings. The compiler checks contracts when modules share a C symbol. Variadic calls and callbacks from foreign threads remain unsupported.
- wndpkg verifies snapshot SHA-256 and checks the exact Pure Wind/Hybrid source buffer before parsing. It bounds TOML, archive expansion and dependency resolution. Snapshot publication and lock replacement use separate atomic operations. Keep write access to the store, lock, SDK and build directories limited to trusted users.
- Pure Wind lock schemas 1–3 remain readable. Native lock v4 and prepared interface schemas 1–3 retain their target and ABI requirements. Preserve the matching store and SDK during upgrades.

Linux support follows the verified target matrix. Windows and macOS Native preparation requires a disposable isolated guest and remains experimental. The release assets list identifies the targets with verified compiler packages. Windows Setup is unsigned by default. macOS packages are not Developer ID signed or notarized by default.
