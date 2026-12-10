# Wind 3.0.0

[Русский](RELEASE_NOTES.ru.md) · [Migration guide](MIGRATION.md) · [Installation](INSTALL.md)

## The V3 language

- Function declarations use `func.name(...)` and blocks use braces, including loops, exceptions and HTTP handlers. Typed declarations retain the dot. Repeating a declaration in one scope is an error; nested scopes can shadow it. Conditions require `bool`, and the compiler rejects reachable reads before assignment.
- Hosted and Freestanding share type and symbol resolution, definite-assignment analysis, overload selection and evaluation rules. The C backends lower resolved places, stores and calls instead of resolving them again. Loop bounds and arguments are evaluated once in source order; compound assignment captures the destination and old value before evaluating its right-hand side.
- Structures copy by value and compare by fields. Classes and interface variables carry nullable references and compare by object identity. Constructors, functions and methods overload by parameters. Classes support single inheritance, multiple interfaces, `super.constructor(...)`, access controls, static members and default interface methods. Regular methods are direct calls; `virtual`, `override` and `abstract` enable dynamic dispatch explicitly.
- Hosted keeps WGC and Boehm. Freestanding `x86_64-elf` supports the same object semantics without a mandatory collector or libc. Construct with `Type(...)` using `wind_fs_alloc(size, align)`; free with `release(ref)` using `wind_fs_free(ptr, size, align)`. Release through an interface or base reference uses the dynamic type's size and alignment. `release(null)` does nothing; out-of-memory and null dereference trap. Lifetime and aliased references are the program's responsibility. The internal object layout is not a public ABI.
- WindBind retains its file syntax and existing ownership rules. Automatic binding discovery remains optional and requires libclang on Linux; explicit bindings remain usable without it.

## Compatibility and distribution

V3 is the only grammar in this compiler. Migrate `.wnd` sources and modules together; `end`, `fn` and unqualified function declarations from V2 are not accepted. The [migration guide](MIGRATION.md) covers the common rewrites. There is no automatic migration tool. Project licenses and the Wind Output and Runtime Exception are unchanged.

The [distribution matrix](packaging/README.md) defines Linux packages and portable archives, Windows x86-64 Inno Setup and ZIP, macOS Intel/Apple Silicon PKG and archives, and the Linux Nix flake. Packages include Wind and the runtime sources. To build Hosted programs, install a compatible C toolchain; Windows also needs Boehm from MSYS2 UCRT64. Freestanding needs a suitable linker and startup code. AUR publication is on hold. Windows Setup is unsigned by default; macOS PKG is neither Developer ID signed nor notarized by default. Hosted HTTP does not provide TLS.

The release workflow verifies native installers and runs public smoke tests with GCC, Clang and sanitizers. It audits and executes the public Freestanding ELF example and collects `SHA256SUMS`. See [package status](packaging/README.md) for what has actually been verified before publication.
