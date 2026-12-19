English | [Русский](README.ru.md)

# Wind 3.0.0

<img width="180" alt="Wind — DZ-RED" src="logos/wind_1024x1024.png" />

Wind is a statically typed language with type inference for `var`. Its compiler translates `.wnd` files to C and invokes GCC. Hosted is the default target; on Linux it uses Wind’s garbage collector (WGC) by default.

[Installation](INSTALL.md) · [Package status](packaging/README.md) · [3.0.0 release notes](RELEASE_NOTES.md) · [V2 migration](MIGRATION.md) · [Language reference (Russian)](LANGUAGE.md) · [Contributing](CONTRIBUTING.md)

See [installation and verification](INSTALL.md) for native packages, Windows Setup and portable ZIP, macOS PKG and archives, and the Linux source build.

## Build and run

See [INSTALL.md](INSTALL.md) for installing outside the source tree, required
and optional dependencies, archives, and platform status. The CLI provides
`wind build`, `wind run`, `wind check`, `wind ast`, and `wind test`.

On Linux, build the compiler with GCC and `make`. No binding files, third-party library headers, or Boehm GC are required for a basic build.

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
terminal.paste -> "Wind: ${n} squared is ${square(n)}"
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

## C libraries

The compiler does not ship built-in bindings. `c.import` loads a named `.windbind` file when a program requests it. Manual bindings work without libclang. For automatic bindings on Linux, install the libclang development headers before building Wind and the libclang shared library before using them. Building the Wind program also requires the headers and libraries named by its bindings.

For example, put `bindings/math.windbind` beside the entry file:

```text
header <math.h>
link "m"
```

```wnd
c.import <math>
terminal.paste -> math.pow(2.0, 8.0)
```

This prints `256`. See the [FFI reference](LANGUAGE.md#внешние-библиотеки) for signature checks, strings, buffers, resource ownership, and callbacks. The [math and zlib example](examples/ffi/main.wnd) also requires zlib development files.

## WindFetch

[WindFetch](examples/WindFetch/windfetch.wnd) is a Linux example that displays system information in the terminal. Its WindBind files ship alongside it. Install the libclang development headers before building Wind and keep the shared library available when compiling the example.

```sh
./wind run examples/WindFetch/windfetch.wnd
```

Optional system utilities provide GPU, display, disk, and package information when available.

## Runtime and targets

Linux x86‑64 and macOS Intel/Apple Silicon default to WGC; `--boehm` requires
the Boehm headers and library. Windows x86‑64 uses Boehm with MSYS2 UCRT64.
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
