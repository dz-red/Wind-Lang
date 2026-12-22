# SPDX-License-Identifier: GPL-3.0-only
import os
from pathlib import Path
import subprocess
import sys
import tempfile

wind, manager = (Path(arg).resolve() for arg in sys.argv[1:3])
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    sdk = root / "profile.toml"
    env = dict(PATH="/usr/bin:/bin", HOME=tmp, WNDPKG_STORE=str(root / "store"), WNDPKG_SDK=str(sdk))
    gcc = Path("/usr/bin/gcc").resolve()
    triple = subprocess.check_output([gcc, "-dumpmachine"], text=True).strip()
    musl = "musl" in triple
    target = triple.split("-")[0] + ("-linux-musl" if musl else "-linux-gnu")
    def locate(name, option="-print-file-name="):
        return Path(subprocess.check_output([gcc, option + name], text=True, env=env).strip()).resolve()
    files = dict(compiler=gcc, linker=Path("/usr/bin/ld").resolve(), headers=Path("/usr/include/math.h"),
                 assembler=Path("/usr/bin/as").resolve(), frontend=locate("cc1", "-print-prog-name="),
                 libc=locate("libc.so"), lib_m=locate("libm.a" if musl else "libm.so"))
    if not musl:
        files.update(runtime_c=locate("libc.so.6"), runtime_m=locate("libm.so.6"))
    sdk.write_text("[files]\n" + "".join(f'{k}="{v}"\n' for k,v in files.items()) +
                   "[versions]\n" + "".join(f'{k}="1.0"\n' for k in files))
    def run(*cmd, fail=False):
        p = subprocess.run(cmd, env=env, cwd=root, capture_output=True, text=True, timeout=100)
        assert bool(p.returncode) == fail, p
        return p
    (root / "main.wnd").write_text("use cmath\nconsole.print(cmath.pow(2.0,8.0))\n")
    pkg = root / "cmath"
    pkg.mkdir()
    spec = Path("examples/ffi/cmath/wind.toml").read_text().replace("x86_64-linux-gnu", target)
    install = [manager, "install", "--offline", "--local", pkg]
    for version in ("2.0", "1.0"):
        (pkg / "wind.toml").write_text(spec.replace('capability="libm"', f'capability="libm"\nsystem_version="{version}"'))
        if version == "2.0":
            run(*install, fail=True)
    del env["WNDPKG_SDK"]
    run(*install, fail=True)
    env["WNDPKG_SDK"] = str(sdk)
    original = sdk.read_text()
    for role in files:
        sdk.write_text(original.replace(str(files[role]), "/usr/bin/true"))
        run(*install, fail=True)
        assert not (root / "wind.lock").exists()
    sdk.write_text(original)
    run(*install)
    lock = (root / "wind.lock").read_text()
    assert "sdk =" in lock and 'system_version = "1.0"' in lock and tmp not in lock
    assert run(wind, "run", "--wgc", "main.wnd").stdout.strip() == "256"
    run(wind, "build", "--cc=clang", "main.wnd", fail=True)
    before = sdk.read_text()
    sdk.write_text(before.replace('lib_m="1.0"', 'lib_m="2.0"'))
    run(wind, "check", "main.wnd", fail=True)
    run(*install, fail=True)
    assert lock == (root / "wind.lock").read_text()
    sdk.write_text(before.replace(str(files["headers"]), "/usr/include/stdlib.h"))
    run(wind, "check", "main.wnd", fail=True)
    del env["WNDPKG_SDK"]
    run(wind, "check", "main.wnd", fail=True)
    print("SDK lock, changed headers, version, compiler and removal OK")
