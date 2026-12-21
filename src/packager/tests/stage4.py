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

        machine = subprocess.check_output([options.cc, "-dumpmachine"], text=True).strip()
        arch = machine.split("-", 1)[0]
        abi = "musl" if "musl" in machine else "gnu"
        target = f"{arch}-linux-{abi}"
        def declaration(name, kind="native", capability="libc"):
            return (f'schema=2\n[package]\nname="{name}"\ntype="{kind}"\n[native]\nschema=1\n'
                    'mode="manual"\nheaders=["stdlib.h"]\n'
                    'functions=[{name="magnitude",symbol="abs",params=["int"],result="int"}]\n'
                    f'providers=[{{target="{target}",kind="system",capability="{capability}"}}]\n')
        native = work / "nativecalc"
        write(native / "wind.toml", declaration("nativecalc"))
        if not sys.platform.startswith("linux"):
            run(options.wndpkg, "install", "--local", native, status=1)
            assert not (project / "wind.lock").exists()
            print("Native installation rejected without a supported sandbox")
            return
        run(options.wndpkg, "install", "--local", native)

        lock = project / "wind.lock"
        selection = tomllib.loads(lock.read_text())
        assert selection["schema"] == 4
        assert selection["package"][0]["ffi"]["capability"] == "libc"
        program = write(project / "main.wnd", "use nativecalc\nconsole.print(nativecalc.magnitude(-42))\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        write(program, "use nativecalc as n\nconsole.print(n.magnitude(-42))\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        write(program, "take magnitude as absolute from nativecalc\nconsole.print(absolute(-42))\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        write(program, "take magnitude from nativecalc\nconsole.print(magnitude(-42))\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"

        hybrid = work / "hybridcalc"
        write(hybrid / "wind.toml", declaration("hybridcalc", "hybrid"))
        write(hybrid / "hybridcalc.wnd",
              "use native as ccalc\nfunc.answer() -> int { return ccalc.magnitude(-41) + 1 }\n")
        run(options.wndpkg, "install", "--local", hybrid)
        write(program, "use hybridcalc as h\nconsole.print(h.answer())\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        run(options.wndpkg, "doctor")

        write(program, "target freestanding\nuse nativecalc\n")
        assert "requires the Hosted target" in run(options.wind, "check", "--target=x86_64-elf", program, status=1).stderr

        write(project / "nativecalc.wnd", "func.answer() -> int { return 41 }\n")
        write(program, "use nativecalc as n\nconsole.print(n.answer() + 1)\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"

        old_lock = lock.read_bytes()
        rejected = work / "rejected"
        for lib in ("../lib", "wndpkg_missing_library"):
            write(rejected / "wind.toml", declaration("rejected", capability=lib))
            run(options.wndpkg, "install", "--local", rejected, status=1)
            assert lock.read_bytes() == old_lock
        if options.system_only:
            print("Native/Hybrid, lock v4 and local priority OK")
            return
        scaled = ('[native]\nschema=1\nmode="manual"\nheaders=["scaled.h"]\n'
                  'functions=[{name="scale",symbol="scale",params=["int"],result="int"}]\n'
                  f'[[native.providers]]\ntarget="{target}"\n')
        package = work / "archcalc"
        source = write(work / "scaled.c", "int scale(int value) { return value * 2; }\n")
        obj = work / "scaled.o"
        archive = package / "lib" / "libscaled.a"
        archive.parent.mkdir(parents=True)
        subprocess.run(["gcc", "-c", source, "-o", obj], check=True)
        subprocess.run(["ar", "rcs", archive, obj], check=True)
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        manifest = write(package / "wind.toml", (
            'schema=2\n[package]\nname="archcalc"\ntype="native"\n' + scaled +
            f'kind="static"\nfiles=[{{role="archive",path="lib/libscaled.a",sha256="{digest}"}}]\n'
        ))
        write(package / "include" / "scaled.h", "int scale(int value);\n")
        run(options.wndpkg, "install", "--local", package)
        write(program, "use archcalc\nconsole.print(archcalc.scale(21))\n")
        assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
        wrong_cc = write(work / "wrong-cc", "#!/bin/sh\n"
                         "test \"$1\" = -dumpmachine || exit 99\n"
                         "case \"$(uname -m)\" in x86_64) echo aarch64-linux-gnu;; *) echo x86_64-linux-gnu;; esac\n")
        wrong_cc.chmod(0o700)
        result = run(options.wind, "run", "--wgc", f"--cc={wrong_cc}", program, status=1)
        assert "C compiler target does not match" in result.stderr
        selection = tomllib.loads(lock.read_text())
        static = next(item for item in selection["package"] if item["name"] == "archcalc")
        assert static["artifact"] == [{"role": "archive", "target": target, "path": "lib/libscaled.a", "sha256": digest}]
        old_lock = lock.read_bytes()
        write(manifest, manifest.read_text().replace(digest, "0" * 64))
        assert "archive SHA-256 mismatch" in run(options.wndpkg, "install", "--local", package, status=1).stderr
        assert lock.read_bytes() == old_lock
        wrong_arch = "aarch64" if arch == "x86_64" else "x86_64"
        write(manifest, manifest.read_text().replace("0" * 64, digest).replace(target, f"{wrong_arch}-linux-{abi}"))
        assert "unavailable provider" in run(options.wndpkg, "install", "--local", package, status=1).stderr
        assert lock.read_bytes() == old_lock

        builds = {
            "make": ("Makefile", """all: libscaled.a
libscaled.a:
	! touch /source/.write-probe && test ! -e /home && test -z "$$WNDPKG_TEST_MARKER"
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
        if options.build:
            run(options.wndpkg, "uninstall", "--local", "archcalc")
        for system in options.build:
            name = "source_" + system
            package = work / name
            write(package / "wind.toml", (
                f'schema = 2\n[package]\nname = "{name}"\ntype = "native"\n'
                f'[build]\nsystem = "{system}"\noutput = "libscaled.a"\n'
                + scaled + 'kind="source"\n'
            ))
            write(package / "include" / "scaled.h", "int scale(int value);\n")
            write(package / "scaled.c", source.read_text())
            build_file, content = builds[system]
            write(package / build_file, content)
            previous = lock.read_bytes()
            run(options.wndpkg, "install", "--offline", "--dry-run", "--local", package)
            assert lock.read_bytes() == previous
            run(options.wndpkg, "install", "--offline", "--local", package)
            write(program, f"use {name}\nconsole.print({name}.scale(21))\n")
            assert run(options.wind, "run", "--wgc", program).stdout.strip() == "42"
            built = next(item for item in tomllib.loads(lock.read_text())["package"] if item["name"] == name)
            assert built["build"]["system"] == system and len(built["build"]["source"]) == 64
            assert built["artifact"][0]["target"] == target
            assert not (package / "libscaled.a").exists()
            run(options.wndpkg, "uninstall", "--local", name)

    print("wndpkg Stage 4: system Native/Hybrid, ELF static archive, lock v4 and local priority: OK")


if __name__ == "__main__":
    main()
