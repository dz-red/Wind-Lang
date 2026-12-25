# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

manager = Path(sys.argv[1]).resolve()
triple = subprocess.check_output(["gcc", "-dumpmachine"], text=True)
target = triple.split("-")[0] + "-linux-" + ("musl" if "musl" in triple else "gnu")
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    project = root / "client"
    pkg = root / "sample"
    lib = pkg / "lib"
    project.mkdir()
    lib.mkdir(parents=True)
    (pkg / "include").mkdir()
    (pkg / "include/sample.h").write_text("int sample(void);\n")
    src = root / "sample.c"
    src.write_text("#include <stdio.h>\nint sample(void){return puts(\"ok\");}\n")
    env = dict(os.environ, HOME=tmp, WNDPKG_STORE=str(root / "store"))
    manifest = pkg / "wind.toml"
    lock = project / "wind.lock"
    static = lib / "libsample.a"
    shared = lib / "libsample.so"

    def provider(file):
        kind, role = ("static", "archive") if file == static else ("shared", "shared")
        sha = hashlib.sha256(file.read_bytes()).hexdigest()
        return (f'[[native.providers]]\ntarget="{target}"\nkind="{kind}"\n'
                f'files=[{{role="{role}",path="lib/{file.name}",sha256="{sha}"}}]\n')

    def install(files, diagnostic=None):
        manifest.write_text('schema=2\n[package]\nname="sample"\ntype="native"\n'
                            '[native]\nschema=1\nmode="manual"\nheaders=["sample.h"]\n'
                            'functions=[{name="sample",symbol="sample",params=[],result="int"}]\n' +
                            "".join(map(provider, files)))
        p = subprocess.run([manager, "install", "--local", "--offline", pkg],
                           env=env, cwd=project, text=True, capture_output=True, timeout=60)
        if diagnostic:
            assert p.returncode and diagnostic in p.stderr and not lock.exists(), p
        else:
            assert not p.returncode, p

    def cc(*args):
        subprocess.run(["gcc", src, *args], check=True)

    cc("-shared", "-fPIC", "-Wl,-soname,libsample.so", "-o", shared)
    good = shared.read_bytes()
    for bad in [good[:64], good[:18] + b"\x00\x00" + good[20:], b"INPUT(/tmp/foo)",
                good.replace(b"libsample.so", b"libunsafe.so"),
                good.replace(b"libc.so.6", b"libc.so.0") if b"libc.so.6" in good else good.replace(b"libc.", b"libx.")]:
        assert bad != good
        shared.write_bytes(bad)
        install([shared], "Invalid shared library")
    shared.write_bytes(good)
    obj = root / "sample.o"
    cc("-flto", "-c", "-o", obj)
    subprocess.run(["ar", "rcs", static, obj], check=True)
    install([shared, static], "Invalid static archive")
    static.unlink()
    cc("-c", "-o", obj)
    subprocess.run(["ar", "rcsT", static, obj], check=True)
    install([static], "Invalid static archive")
    static.unlink()
    subprocess.run(["ar", "rcs", static, obj], check=True)
    install([shared, static])
    assert 'linkage = "static"' in lock.read_text()
    print(target, "ELF, LTO, thin archive and provider priority OK")
