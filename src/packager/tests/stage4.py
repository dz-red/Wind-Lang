#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("wind", type=lambda name: Path(name).resolve())
    parser.add_argument("wndpkg", type=lambda name: Path(name).resolve())
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--system-only", action="store_true", help="omit Linux ELF fixtures")
    parser.add_argument("--build", action="append", default=[], choices=["make", "cmake", "meson"])
    options = parser.parse_args()
    if options.system_only and options.build:
        parser.error("--system-only cannot be combined with --build")

    with tempfile.TemporaryDirectory(prefix="wndpkg-stage4-") as directory:
        work = Path(directory).resolve()
        project = work / "project"
        project.mkdir()
        env = dict(os.environ, WNDPKG_STORE=str(work / "store"),
                   XDG_DATA_HOME=str(work / "data"), HOME=str(work / "home"))

        def run(binary, *args, status=0):
            if binary == options.wind and args[0] == "run" and not any(str(arg).startswith("--cc=") for arg in args):
                args = (*args[:-1], f"--cc={options.cc}", args[-1])
            if options.boehm and binary == options.wind and args[0] == "run":
                args = tuple("--boehm" if arg == "--wgc" else arg for arg in args)
            result = subprocess.run([binary, *args], cwd=project, env=env, text=True,
                                    capture_output=True, timeout=90)
            assert result.returncode == status, (args, result)
            return result

        def write(path, text):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            return path

        declaration = 'header <stdlib.h>\nlink "m"\nfunc magnitude(int.value) -> int = abs\n'
        native = work / "nativecalc"
        write(native / "nativecalc.windbind", declaration)
        run(options.wndpkg, "install", "--local", native)

        lock = project / "wind.lock"
        selection = tomllib.loads(lock.read_text())
        assert selection["schema"] == 3
        assert selection["package"][0]["binding"] == "nativecalc.windbind"
        assert selection["package"][0]["target"] == "system"
        program = write(project / "main.wnd", "use nativecalc\nterminal.paste -> nativecalc.magnitude(-42)\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        write(program, "use nativecalc as n\nterminal.paste -> n.magnitude(-42)\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        write(program, "take magnitude as absolute from nativecalc\nterminal.paste -> absolute(-42)\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        write(program, "take magnitude from nativecalc\nterminal.paste -> magnitude(-42)\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"

        hybrid = work / "hybridcalc"
        write(hybrid / "wind.toml", 'schema = 1\n[package]\nname = "hybridcalc"\ntype = "hybrid"\nbinding = "bindings/ccalc.windbind"\n')
        write(hybrid / "bindings" / "ccalc.windbind", declaration)
        write(hybrid / "hybridcalc.wnd",
              "c.import <ccalc>\nfunc.answer() -> int { return ccalc.magnitude(-41) + 1 }\n")
        run(options.wndpkg, "install", "--local", hybrid)
        write(program, "use hybridcalc as h\nterminal.paste -> h.answer()\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        run(options.wndpkg, "doctor")

        write(program, "target freestanding\nuse nativecalc\n")
        assert "requires the Hosted target" in run(options.wind, "check", "--target=x86_64-elf", program, status=1).stderr

        write(project / "nativecalc.wnd", "func.answer() -> int { return 41 }\n")
        write(program, "use nativecalc as n\nterminal.paste -> n.answer() + 1\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"

        old_lock = lock.read_bytes()
        rejected = work / "rejected"
        write(rejected / "rejected.windbind", 'header <stdlib.h>\nlink "../lib"\n')
        assert "expected a library name" in run(options.wndpkg, "install", "--local", rejected, status=1).stderr
        assert lock.read_bytes() == old_lock
        write(rejected / "rejected.windbind", 'header <wndpkg_missing_header.h>\nlink "wndpkg_missing_library"\n')
        assert "Missing system dependency" in run(options.wndpkg, "install", "--local", rejected, status=1).stderr
        assert lock.read_bytes() == old_lock
        if options.system_only:
            if sys.platform in ("darwin", "win32"):
                pending = work / "needs_runner"
                write(pending / "needs_runner.windbind", declaration)
                write(pending / "wind.toml", 'schema = 1\n[package]\nname = "needs_runner"\n'
                      'type = "native"\n[build]\nsystem = "make"\noutput = "libneeds_runner.a"\n')
                write(pending / "Makefile", "all:\n\t@echo WNDPKG_UNISOLATED_BUILD\n")
                failure = run(options.wndpkg, "install", "--local", "--offline", pending, status=1)
                assert "unsupported ABI for native source build" in failure.stderr, failure
                assert "WNDPKG_UNISOLATED_BUILD" not in failure.stdout + failure.stderr
                assert lock.read_bytes() == old_lock
            print("wndpkg Stage 4 (system-only): Native/Hybrid calls, lock v3 and legacy priority: OK")
            return

        package = work / "archcalc"
        source = write(work / "scaled.c", "int scale(int value) { return value * 2; }\n")
        obj = work / "scaled.o"
        archive = package / "lib" / "libscaled.a"
        archive.parent.mkdir(parents=True)
        subprocess.run(["gcc", "-c", source, "-o", obj], check=True)
        subprocess.run(["ar", "rcs", archive, obj], check=True)
        machine = subprocess.check_output(["gcc", "-dumpmachine"], text=True).strip()
        arch = machine.split("-", 1)[0]
        abi = "musl" if "musl" in machine else "gnu"
        target = f"{arch}-linux-{abi}"
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        manifest = write(package / "wind.toml", (
            'schema = 1\n[package]\nname = "archcalc"\ntype = "native"\n'
            f'[[artifact]]\ntarget = "{target}"\npath = "lib/libscaled.a"\nsha256 = "{digest}"\n'
            '[build]\nsystem = "make"\noutput = "should-not-be-built.a"\n'
        ))
        write(package / "archcalc.windbind", 'header <scaled.h>\nlink "scaled"\nfunc scale(int.value) -> int = scale\n')
        write(package / "include" / "scaled.h", "int scale(int value);\n")
        run(options.wndpkg, "install", "--local", package)
        write(program, "use archcalc\nterminal.paste -> archcalc.scale(21)\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        wrong_cc = write(work / "wrong-cc", "#!/bin/sh\n"
                         "test \"$1\" = -dumpmachine || exit 99\n"
                         "case \"$(uname -m)\" in x86_64) echo aarch64-linux-gnu;; *) echo x86_64-linux-gnu;; esac\n")
        wrong_cc.chmod(0o700)
        result = run(options.wind, "run", "--wgc", f"--cc={wrong_cc}", program, status=1)
        assert "C compiler target does not match" in result.stderr
        selection = tomllib.loads(lock.read_text())
        static = next(item for item in selection["package"] if item["name"] == "archcalc")
        assert static["artifact"] == [{"target": target, "path": "lib/libscaled.a", "sha256": digest}]
        old_lock = lock.read_bytes()
        write(manifest, manifest.read_text().replace(digest, "0" * 64))
        assert "archive SHA-256 mismatch" in run(options.wndpkg, "install", "--local", package, status=1).stderr
        assert lock.read_bytes() == old_lock
        wrong_arch = "aarch64" if arch == "x86_64" else "x86_64"
        write(manifest, manifest.read_text().replace("0" * 64, digest).replace(target, f"{wrong_arch}-linux-{abi}"))
        assert "incompatible object format" in run(options.wndpkg, "install", "--local", package, status=1).stderr
        assert lock.read_bytes() == old_lock

        builds = {
            "make": ("Makefile", """all: libscaled.a
libscaled.a:
	test ! -w /source && test ! -e /home && test -z "$$WNDPKG_TEST_MARKER"
	$(CC) -c /source/scaled.c -o scaled.o
	ar rcs $@ scaled.o
"""),
            "cmake": ("CMakeLists.txt", """cmake_minimum_required(VERSION 3.20)
project(scaled C)
add_library(scaled STATIC scaled.c)
"""),
            "meson": ("meson.build", """project('scaled', 'c')
static_library('scaled', 'scaled.c')
"""),
        }
        env["WNDPKG_TEST_MARKER"] = "not available to native builds"
        for system in options.build:
            name = "source_" + system
            package = work / name
            write(package / "wind.toml", (
                f'schema = 1\n[package]\nname = "{name}"\ntype = "native"\n'
                f'[build]\nsystem = "{system}"\noutput = "libscaled.a"\n'
            ))
            write(package / (name + ".windbind"),
                  'header <scaled.h>\nlink "scaled"\nfunc scale(int.value) -> int = scale\n')
            write(package / "include" / "scaled.h", "int scale(int value);\n")
            write(package / "scaled.c", source.read_text())
            build_file, content = builds[system]
            write(package / build_file, content)
            previous = lock.read_bytes()
            run(options.wndpkg, "install", "--offline", "--dry-run", "--local", package)
            assert lock.read_bytes() == previous
            run(options.wndpkg, "install", "--offline", "--local", package)
            write(program, f"use {name}\nterminal.paste -> {name}.scale(21)\n")
            assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
            built = next(item for item in tomllib.loads(lock.read_text())["package"] if item["name"] == name)
            assert built["build"]["system"] == system and len(built["build"]["source"]) == 64
            assert built["artifact"][0]["target"] == target
            assert not (package / "libscaled.a").exists()

    print("wndpkg Stage 4: system Native/Hybrid, ELF static archive, lock v3 and legacy priority: OK")


if __name__ == "__main__":
    main()
