English | [Русский](README.ru.md)

# Wind 4.1.0

<img width="180" alt="Wind — DZ-RED" src="logos/wind_1024x1024.png" />

Wind is a statically typed language with type inference for `var`. Its compiler translates `.wnd` files to C and invokes GCC. Hosted is the default target; on Linux it uses Wind’s garbage collector (WGC) by default.

[Release notes](RELEASE_NOTES.md) · [Installation](INSTALL.md) · [Package status](packaging/README.md) · [Migration](MIGRATION.md) · [Language reference (Russian)](LANGUAGE.md)

See [installation and verification](INSTALL.md) for native packages, Windows Setup and portable ZIP, macOS PKG and archives, and the Linux source build.

## Build and run

See [INSTALL.md](INSTALL.md) for installing outside the source tree, required
and optional dependencies, archives, and platform status. The CLI provides
`wind build`, `wind run`, `wind check`, `wind ast`, and `wind test`.

On Linux, build the standalone compiler with GCC and `make`. The default WGC build needs no third-party library headers.

```sh
git clone https://github.com/dz-red/Wind-Lang.git
cd Wind-Lang
make
```

Save as `hello.wnd`:

```wnd
func.square(int.n) -> int {
    return n * n
}

var n = 7
console.print("Wind: ${n} squared is ${square(n)}")
```

```console
$ ./wind run hello.wnd
Wind: 7 squared is 49
```

| Command | Behavior |
| --- | --- |
| `wind build hello.wnd` | Generates `output_ast.c` and builds a native executable. |
| `wind run hello.wnd -- arg` | Runs a temporary build, passes arguments and returns the program's exit status. |
| `wind check --diag=learn hello.wnd` | Checks Wind code without generating C or invoking a C compiler, with explanations. |
| `wind ast hello.wnd` / `wind test` | Prints the AST / runs the programs listed in `Windtests`. |

Use `./wind` before installation. Legacy flags such as `-s` and `--check`
and the editor's `--check --stdin --diag-json` protocol still work.

V3 uses braces for blocks and `Type.name` for typed declarations. Conditions require `bool`, locals must be initialized before reading, and a declaration cannot be repeated in the same scope. Structure values copy by value; class and interface variables carry references.

## Objects and targets

Constructors, functions and methods can be overloaded by their parameters. Classes support single inheritance, multiple interfaces, default interface methods and explicit `virtual`, `override` and `abstract`. Ordinary methods use direct calls. See the [object examples](LANGUAGE.md#классы-наследование-и-интерфейсы-в-hosted).

Hosted uses WGC or Boehm, depending on platform and options. Freestanding on Linux emits audited `x86_64-elf` objects without libc or GC. `Type(...)` uses the caller's `wind_fs_alloc(size, align)`; `release(ref)` uses `wind_fs_free(ptr, size, align)` with the dynamic type's size and alignment. The [Freestanding OOP example](examples/freestanding/README.md#объекты-и-пользовательский-аллокатор) links and runs with a user-supplied arena.

Hosted checks array reads and writes, including negative indices. A statically known invalid index is a compile-time error; a dynamic violation can be caught with `try`/`catch`. Freestanding leaves dynamic bounds to the program. Hosted also raises catchable exceptions for checked integer arithmetic failures, null object access, invalid conversions, malformed JSON, and file read/write/append failures. Out-of-memory and internal runtime failures remain fatal.

Parsed JSON numbers retain their original spelling through serialization. `.int()` requires an exact signed 32-bit value; `.frac()` permits IEEE 754 rounding but rejects overflow. Invalid numeric conversions are catchable. JSON parsing and serialization allow up to 128 nested containers to bound stack use. See [the language reference](LANGUAGE.md#json) for conversion and string details.

Hosted releases runtime-owned files, sockets and temporary native borrows on normal scope exit and exception unwinding. If an exception leaves an HTTP server handler and its server scope, both the current client and the listening socket are closed. User-owned native resources still follow their explicit ownership contract.

`defer { ... }` registers cleanup on block exit; `defer.func { ... }` runs on function exit and accumulates registrations in loops. Cleanup runs in reverse registration order within each scope. Captures read the variable's current value: definite assignment is checked when the action runs, including assignments from earlier-running actions. Hosted keeps the primary exception and records additional cleanup failures. Freestanding uses the caller's `wind_fs_alloc`/`wind_fs_free` for repeated function-scope registrations; bounded registrations can run without an allocator. See [the language reference](LANGUAGE.md#отложенные-действия).

On Hosted/WGC, `wind run main.wnd --memcheck` reports allocations, collection and reachability, and tracked resources. Use `--memcheck=basic` for counters only or `--memcheck=full` to add source locations and retention samples. `wind build ... --memcheck` embeds the instrumentation in the artifact. Reports default to stderr; `--memcheck-format=json` and `--memcheck-output=report.json` select a versioned JSON file. `--memcheck-strict` reacts to errors, while `--memcheck-strict=warning` also reacts to warnings. See [Memcheck in the language reference](LANGUAGE.md#memcheck-в-hosted) for limits and exit status.

Freestanding `wind build --memcheck` instruments allocator operations. Link one copy of `wind_fs_memcheck.c` and use the [Freestanding Memcheck v1 ABI](runtime/README.md#freestanding-memcheck-abi-v1) for caller-owned workspace, event callbacks, and explicit text or JSON reports. The runtime has no libc or OS dependency.

## C libraries

Import a native package with `use cmath` and call `cmath.pow(2.0, 8.0)`.
`wndpkg` prepares a typed interface and records the selected library in `wind.lock`.
Keep the lock and the local package store available. `wind` reads them offline.

Try the [math and zlib example](examples/ffi/main.wnd) on Linux x86-64 glibc
with [manager dependencies](INSTALL.md#linux), bubblewrap and zlib development files:

```sh
make wndpkg
cd examples/ffi
python3 prepare.py --manual --wndpkg ../../wndpkg
../../wind run --wgc main.wnd
```

The output starts with `2^8 = 256, zlib `. Omit `--manual` in a fresh project
to generate the zlib interface with `wndpkg-clang` and libclang.
See the [package guide](src/packager/README.md) and [FFI reference](LANGUAGE.md#внешние-библиотеки).

## WindFetch

From the repository root after `make wndpkg`, build [WindFetch](examples/WindFetch/windfetch.wnd)
on Linux x86-64 glibc. The script prepares three manual interfaces and builds
a local C adapter with Make in the sandbox.

```sh
sh examples/WindFetch/build-native.sh
./app
```

Optional system utilities provide GPU, display, disk, and package information when available.

## Runtime and targets

Linux x86‑64 and macOS Intel/Apple Silicon default to WGC; `--boehm` requires
the Boehm headers and library. Windows x86‑64 with MSYS2 UCRT64 defaults to
Boehm; explicit `--wgc` is also available.
See [installation and verification](INSTALL.md) for toolchains and SHA-256
instructions. Compiler and runtime sources are in [`src/`](src/) and [`runtime/`](runtime/).

On Linux, the Freestanding target can build an audited `x86_64-elf` object with no implicit system runtime dependency:

```sh
./wind --target=x86_64-elf -o demo.o examples/freestanding/demo.wnd
```

The example declares `target freestanding`. It uses `extern func.name` and `export func.name` to exchange calls with C or assembly. [Linking and running without libc](examples/freestanding/README.md) is a separate step.

## Licensing

The compiler is [GPL-3.0-only](LICENSES/GPL-3.0-only.txt); project-owned `.wnd`
examples are [MIT](LICENSES/MIT.txt). The [Wind Output and Runtime Exception](LICENSES/Wind-Output-and-Runtime-Exception.txt)
lets you distribute independent applications that include covered Wind
support code under terms of your choice, including proprietary terms. Include
the Wind copyright notice and a copy of the exception when you distribute such
a combination. Third-party components keep their own terms. See [LICENSE](LICENSE).
