# SPDX-License-Identifier: GPL-3.0-only
"""Exchange only native lock metadata. Compile against the current host's own store."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib

wind, pkg, output = (Path(p).resolve() for p in sys.argv[1:4])
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    env = dict(os.environ, HOME=tmp, WNDPKG_STORE=str(root / "store"))

    def run(*cmd, cwd=root, fail=False):
        p = subprocess.run(cmd, cwd=cwd, env=env, text=True, capture_output=True, timeout=90)
        assert p.returncode == int(fail), p
        return p.stdout

    helper = root / "fixture"
    run("gcc", "-Isrc/packager/include", "-Isrc/packager/src", "-Isrc/packager/vendor/tomlc99",
        "src/packager/tests/prepared.c", "src/packager/build/libwndpkg-core.a", "-o", helper, cwd=Path.cwd())
    directory = root / "desktopcalc"
    (directory / "lib").mkdir(parents=True)
    (directory / "scale.c").write_text("int scale(int n){return 2*n;}\n")
    run("gcc", "-c", "scale.c", cwd=directory)
    run("ar", "rcs", "lib/libscale.a", "scale.o", cwd=directory)
    run(helper, "lib/libscale.a", cwd=directory)
    run(pkg, "install", "--offline", "--local", directory)
    lock = root / "wind.lock"
    output.write_bytes(lock.read_bytes())
    target = tomllib.loads(lock.read_text())["package"][0]["ffi"]["target"]
    run(pkg, "lock", "combine", "duplicate", output, output, fail=True)
    assert not (root / "duplicate").exists()
    if len(sys.argv) > 4:
        others = [p.resolve() for p in Path(sys.argv[4]).rglob("*.lock")]
        assert len(others) == 7, f"Expected lock artifacts from all seven native targets, found {len(others)}"
        run(pkg, "lock", "combine", "first", *others)
        run(pkg, "lock", "combine", "second", *reversed(others))
        combined = (root / "first").read_bytes()
        assert combined == (root / "second").read_bytes()
        variants = tomllib.loads(combined.decode())["variants"]
        assert len(variants) == 7
        foreign = [p for p in others if tomllib.loads(p.read_text())["package"][0]["ffi"]["target"] != target]
        assert len(foreign) == 6
        run(pkg, "lock", "combine", "active", output, *foreign)
        active = (root / "active").read_bytes()
        lock.write_bytes(active)
        (root / "main.wnd").write_text("use desktopcalc\nconsole.print(desktopcalc.scale(21))\n")
        assert run(wind, "run", "--wgc", "main.wnd").strip() == "42"
        run(pkg, "uninstall", "--local", "desktopcalc", fail=True)
        assert lock.read_bytes() == active
        lock.write_bytes(active.replace(b"c-llp64-le-v1", b"c-lp64-le-v1"))
        run(wind, "check", "main.wnd", fail=True)
        run(pkg, "lock", "combine", "foreign", *foreign)
        lock.write_bytes((root / "foreign").read_bytes())
        run(wind, "check", "main.wnd", fail=True)
        print("Seven target locks: deterministic combination, native execution and rejection checks OK")
    print(target, "native lock OK")
