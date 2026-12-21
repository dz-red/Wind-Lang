#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Test a staged Linux installation and its corresponding source."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tarfile
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "packaging"))
import archive


def run(*args, cwd=root, **kwargs):
    return subprocess.run(args, cwd=cwd, check=True, text=True, **kwargs)


def verify(source):
    with tarfile.open(source) as tar:
        names = {Path(name) for name in tar.getnames()}
    for path in names:
        if (set(path.parts) & {".gitignore", "WindSnake", "bindings"}
                or "windbind" in path.name.lower()):
            raise SystemExit(f"Unexpected distribution path: {path}")
    return names


def test(work, source, inventory_only):
    prefix = work / "Wind prefix"
    out = work / "checks"
    out.mkdir()
    install = ["make", f"PREFIX={prefix}", "UPDATE_DESKTOP_CACHES=no"]
    run(*install, "install")
    run("sh", "packaging/ci/file-types.sh", "staged", prefix / "share")
    archive.verify_source(source, {})
    verify(source)
    for path in (".gitignore", "examples/WindSnake/snake.wnd", "examples/ffi/bindings/math.windbind"):
        if archive.source_file(path):
            raise SystemExit(f"Unexpected source permission: {path}")
    staged = prefix / ".gitignore"
    staged.touch()
    try:
        archive.main([prefix, out, "linux-x86_64"])
    except SystemExit as exc:
        if "unexpected or empty staged member" not in str(exc):
            raise
    else:
        raise SystemExit("Unexpected staged file accepted")
    staged.unlink()
    (out / "wind-source.tar.gz").write_bytes(source.read_bytes())
    archive.main([prefix, out, "linux-x86_64"])
    binary = next(out.glob("*-linux-x86_64.tar.gz"))
    names = verify(binary)
    for tool in ("wind", "wndpkg", "wndpkg-clang"):
        if Path("bin", tool) not in names:
            raise SystemExit(f"Missing {tool}")
    if not inventory_only:
        test_ffi(work, prefix)
    old = prefix / "share/wind/examples/ffi/bindings"
    old.mkdir()
    user = old / "math.windbind"
    user.write_text("user edit")
    run(*install, "install")
    run(*install, "uninstall")
    run("sh", "packaging/ci/file-types.sh", "removed", prefix / "share")
    if user.read_text() != "user edit" or {p for p in prefix.rglob("*") if p.is_file()} != {user}:
        raise SystemExit("Incorrect uninstall inventory")


def test_ffi(work, prefix):
    env = dict(os.environ, WNDPKG_STORE=str(work / "store"))
    example = prefix / "share/wind/examples/ffi"
    (work / "main.wnd").write_bytes((example / "main.wnd").read_bytes())
    for mode in ([], ["--manual"]):
        if mode:
            (work / "wind.lock").unlink()
            (prefix / "bin/wndpkg-clang").unlink()
        run(sys.executable, example / "prepare.py", "--wndpkg", prefix / "bin/wndpkg",
            *mode, cwd=work, env=env)
        if mode:
            (prefix / "bin/wndpkg").unlink()
        result = run(prefix / "bin/wind", "run", "--wgc", "main.wnd",
                     cwd=work, env=env, stdout=subprocess.PIPE)
        if not result.stdout.startswith("2^8 = 256, zlib "):
            raise SystemExit(result.stdout)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--inventory-only", action="store_true",
                        help="skip native preparation on hosts without sandbox support")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="wind-dist-") as tmp:
        test(Path(tmp), args.source.resolve(strict=True), args.inventory_only)
