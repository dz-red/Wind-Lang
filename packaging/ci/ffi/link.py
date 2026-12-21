#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the separate Hosted and x86_64-elf link paths on Linux."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parent
DEMO = ROOT.parents[2] / "examples/freestanding"


def verify(wind, cc, work, wndpkg):
    env = dict(os.environ, HOME=str(work), XDG_DATA_HOME=str(work),
               WNDPKG_STORE=str(work / "store"), CPATH=str(work), LIBRARY_PATH=str(work))

    def run(*args):
        result = subprocess.run(args, cwd=work, env=env, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise AssertionError(result)
        return result.stdout.strip()

    for obj in ("demo.o", "repeat.o"):
        run(wind, "build", "--target=x86_64-elf", f"--cc={cc}", DEMO / "demo.wnd", "-o", obj)
    assert (work / "demo.o").read_bytes() == (work / "repeat.o").read_bytes()
    if run("nm", "-u", "demo.o").split() != ["U", "platform_store"]:
        raise AssertionError("unexpected imports from demo.o")
    run(cc, "-c", DEMO / "start.S", "-o", "start.o")
    run("ld", "-T", DEMO / "layout.ld", "--orphan-handling=error",
        "-o", "demo.elf", "start.o", "demo.o")
    if run("nm", "-u", "demo.elf") or run("./demo.elf") != "Wind Freestanding: 42":
        raise AssertionError("Freestanding ABI mismatch")
    elf = run("readelf", "-ld", "demo.elf")
    assert "INTERP" not in elf and "NEEDED" not in elf
    print(run("readelf", "-SWr", "demo.o"))
    print("Freestanding extern/export, stack arguments and pointer write OK")

    run(cc, "-c", ROOT / "codec.c", "-o", "codec.o")
    run("ar", "rcs", "libwindcodec.a", "codec.o")
    source = work / "main.wnd"

    if wndpkg:
        pkg = work / "codec"
        (pkg / "include").mkdir(parents=True)
        (pkg / "lib").mkdir()
        (pkg / "include/codec.h").write_text("int finish_decode(int x);\n")
        archive = pkg / "lib/libwindcodec.a"
        archive.write_bytes((work / "libwindcodec.a").read_bytes())
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        manifest = '''schema=2
[package]
name="codec"
type="native"
[native]
schema=1
mode="manual"
headers=["codec.h"]
functions=[{name="finish",symbol="finish_decode",params=["int"],result="int"}]
[[native.providers]]
target="x86_64-linux-gnu"
kind="static"
''' + 'files=[{role="archive",path="lib/libwindcodec.a",sha256="' + digest + '"}]\n'
        (pkg / "wind.toml").write_text(manifest + 'libraries=["missing_codec_dependency"]\n')
        failed = subprocess.run([wndpkg, "install", "--local", "--offline", pkg], cwd=work, env=env,
                                capture_output=True, text=True, timeout=60)
        assert failed.returncode == 1 and "ABI check failed" in failed.stderr, failed
        assert not (work / "wind.lock").exists()
        (pkg / "wind.toml").write_text(manifest)
        run(wndpkg, "install", "--local", "--offline", pkg)
        env.pop("LIBRARY_PATH")
        env.pop("CPATH")
        source.write_text("use codec\nconsole.print(codec.finish(40))\n")
        assert run(wind, "run", "--wgc", f"--cc={cc}", source) == "42"
        (work / "helper.wnd").write_text("use codec\nfunc.answer() -> int { return codec.finish(40) }\n")
        source.write_text("use helper\nconsole.print(answer())\n")
        assert run(wind, "run", "--wgc", f"--cc={cc}", source) == "42"
        print("Structured plan: missing library rejected; entry and module returned 42")
        (work / "wind.lock").unlink()
        package = work / "hybridtest"
        package.mkdir()
        (package / "wind.toml").write_text(
            'schema=2\n[package]\nname="hybridtest"\ntype="hybrid"\n[native]\nschema=1\n'
            'mode="manual"\nheaders=["stdlib.h"]\nfunctions=[{name="magnitude",symbol="abs",params=["int"],result="int"}]\n'
            'providers=[{target="x86_64-linux-gnu",kind="system",capability="libc"}]\n')
        (package / "hybridtest.wnd").write_text('link "m"\nfunc.answer() -> int { return 42 }\n')
        result = subprocess.run([wndpkg, "install", "--local", package], cwd=work, env=env,
                                capture_output=True, text=True, timeout=60)
        if (result.returncode != 1 or not result.stderr
                or (work / "wind.lock").exists()):
            raise AssertionError(result)
        print("Hybrid link rejection before activation OK")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wind", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--wndpkg", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--cc", choices=("gcc", "clang"), default="gcc",
                        help="Freestanding compiler")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wind link ") as directory:
        verify(args.wind, args.cc, Path(directory), args.wndpkg)
