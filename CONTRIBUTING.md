# Working on Wind

| Path | Contents |
| --- | --- |
| [`src/`](src/) | Compiler frontend, semantic checks, GCC code generation and build driver. |
| [`runtime/`](runtime/) | Hosted runtime, WGC and support code for generated programs. |
| [`examples/`](examples/) | Runnable Hosted and Freestanding examples, including WindBind fixtures. |
| [`packaging/`](packaging/) | Distribution recipes, source-archive rules, installed-binary smoke tests and packaging instructions. |
| [`.github/workflows/`](.github/workflows/) | Candidate builds, native package tests and manually gated repository deployment. |

Use the [language reference](LANGUAGE.md) for language changes, the
[installation guide](INSTALL.md) for prerequisites, and the [distribution
guide](packaging/README.md) for package and release workflows. Keep existing
English and Russian user-facing links valid.

## Local checks

From the repository root, build with the default GCC toolchain and pass both
smoke tests:

```sh
make -j2
python3 packaging/smoke.py ./wind gcc --wgc
sh packaging/ci/smoke-freestanding.sh "$PWD/wind"
```

Add `--boehm` to the Hosted command when Boehm is installed. The Freestanding
script requires an x86-64 Linux toolchain. See the candidate workflows for
the native Windows, macOS and package-specific checks.

Keep local binaries, build outputs, downloaded packages, credentials and
diagnostic captures out of Git. Put reports and candidate artifacts under
`artifacts/`. Tracked release checksum manifests and file-association artwork
are inputs to packaging and should stay in their existing locations.
