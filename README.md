English | [Русский](README.ru.md)

# Wind

<img width="1743" height="1024" alt="wind_logo_update2" src="https://github.com/user-attachments/assets/08ac8bbd-d419-445b-be71-c2ee5b2b4262" />

Wind is a statically typed language with type inference for `var`. Its compiler translates `.wnd` files to C and invokes GCC. Hosted is the default target; on Linux it uses Wind’s garbage collector (WGC) by default.

[Installation](INSTALL.md) · [Linux package status](packaging/README.md) · [2.0.0 release notes](RELEASE_NOTES.md) · [Language reference (Russian)](LANGUAGE.md) · [Examples](examples/)

Linux: [signed APT, RPM, APK and XBPS repositories](INSTALL.md#linux-package-managers),
[standalone `.deb` files](https://github.com/dz-red/Wind-Lang/releases/tag/linux-packages-v2.0.0)
and a [stable Nix flake](INSTALL.md#nix).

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
func square(int.n) -> int
    return n * n
end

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

Blocks end with `end`. Fractional literals use a decimal point or exponent (`3.14`, `1.25e-2`); commas are separators. The remainder operator is `%`. Hosted prints `bool` values as `true` and `false`.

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

[WindFetch](wnd%20files/windfetch.wnd) is a complete Linux example that displays system information in the terminal. Its three WindBind files ship alongside it. Install the libclang development headers before building Wind and keep the shared library available when compiling the example.

```sh
./wind -s "wnd files/windfetch.wnd"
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

The example declares `target freestanding`. It uses `extern func` and `export func` to exchange calls with C or assembly. [Linking and running without libc](examples/freestanding/README.md) is a separate step.

## Licensing

The compiler is [GPL-3.0-only](LICENSES/GPL-3.0-only.txt); project-owned `.wnd`
examples are [MIT](LICENSES/MIT.txt). The [Wind Output and Runtime Exception](LICENSES/Wind-Output-and-Runtime-Exception.txt)
lets you distribute independent applications that include covered Wind
support code under terms of your choice, including proprietary terms. Include
the Wind copyright notice and a copy of the exception when you distribute such
a combination. Third-party components keep their own terms. See [LICENSE](LICENSE).
