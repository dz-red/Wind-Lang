# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

wind, manager = map(Path.resolve, map(Path, sys.argv[1:3]))
cc, gc = sys.argv[3:]
machine = subprocess.check_output([cc, "-dumpmachine"], text=True)
target = machine.split("-")[0] + "-linux-" + ("musl" if "musl" in machine else "gnu")
with tempfile.TemporaryDirectory(prefix="wind shared é ") as tmp:
    root = Path(tmp)
    project = root / "project"
    package = root / "scaled"
    store = root / "store"
    lib = package / "lib"
    lib.mkdir(parents=True)
    project.mkdir()
    (package / "include").mkdir()
    (package / "include/scale.h").write_text("int scale(int);\n")
    (project / "main.wnd").write_text("use scaled\nconsole.print(scaled.scale(21))\n")
    env = dict(os.environ, HOME=tmp, WNDPKG_STORE=str(store))
    env.pop("LD_LIBRARY_PATH", None)

    def run(*cmd, fail=False, cwd=project):
        p = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=150)
        assert bool(p.returncode) == fail, (cmd, p)
        return p.stdout.strip()

    def compile_so(name, code, *flags):
        src = root / (name + ".c")
        src.write_text(code)
        run(cc, "-shared", "-fPIC", src, "-o", lib / name, "-Wl,-soname," + name, *flags)

    def manifest(names):
        files = ",".join('{role="shared",path="lib/%s",sha256="%s"}' %
                         (n, hashlib.sha256((lib / n).read_bytes()).hexdigest()) for n in names)
        (package / "wind.toml").write_text(
            'schema=2\n[package]\nname="scaled"\ntype="native"\n'
            '[native]\nschema=1\nmode="manual"\nheaders=["scale.h"]\n'
            'functions=[{name="scale",symbol="scale",params=["int"],result="int"}]\n'
            f'[[native.providers]]\ntarget="{target}"\nkind="shared"\nfiles=[{files}]\n')

    install = [manager, "install", "--offline", "--local", package]
    build = [wind, "build", "--" + gc, "--cc=" + cc, "main.wnd"]
    names = ["libscale.so", "libfactor.so"]
    compile_so(names[1], "int factor(void){return 2;}")
    for path in ["/tmp", "$ORIGIN"]:
        compile_so(names[0], "extern int factor(void); int scale(int n){return factor()*n;}",
                   "-L" + str(lib), "-lfactor", "-Wl,-rpath," + path)
        manifest(names)
        run(*install, fail=path != "$ORIGIN")
    lock = (project / "wind.lock").read_bytes()
    spec = package / "wind.toml"
    original = spec.read_text()
    second = root / "second"
    second.mkdir()
    (second / "main.wnd").write_bytes((project / "main.wnd").read_bytes())
    env["WNDPKG_STORE"] = str(root / "store2")
    run(*install, cwd=second)
    assert (second / "wind.lock").read_bytes() == lock
    run(*build, cwd=second)
    env["WNDPKG_STORE"] = str(store)
    assert next(store.rglob("wind.api.toml")).read_bytes() == next((root / "store2").rglob("wind.api.toml")).read_bytes()
    spec.write_text(original + f'[[native.providers]]\ntarget="{target}"\nkind="shared"\n')
    run(*install, fail=True)
    spec.write_text(original + f'[[native.providers]]\ntarget="{target}"\nkind="source"\n'
                    '[build]\nsystem="make"\noutput="libscale.so"\n')
    third = root / "third"
    third.mkdir()
    run(*install, cwd=third)
    assert b'linkage = "shared"' in (third / "wind.lock").read_bytes()
    spec.write_text(original)
    assert lock == (project / "wind.lock").read_bytes()
    manifest(names[:1])
    run(*install, fail=True)
    assert lock == (project / "wind.lock").read_bytes()
    run(manager, "doctor")
    assert run(wind, "run", *build[2:]) == "42"
    run(*build)
    app = project / "app"
    data = app.read_bytes()
    assert data == (second / "app").read_bytes()
    assert tmp.encode() not in data
    run(*build)
    assert app.read_bytes() == data
    libs, = project.glob("app.libs-*")
    bad = libs / "extra"
    bad.symlink_to("/tmp")
    run(*build, fail=True)
    assert app.read_bytes() == data
    bad.unlink()
    moved = root / "moved"
    moved.mkdir()
    shutil.move(app, moved)
    shutil.move(libs, moved)
    shutil.rmtree(store)
    assert run(moved / "app", cwd=root) == "42"
    if "musl" in target:
        loader = "/lib/ld-musl-" + target.split("-")[0] + ".so.1"
        trace = run(loader, "--list", moved / "app", cwd=root)
    else:
        env["LD_TRACE_LOADED_OBJECTS"] = "1"
        trace = run(moved / "app", cwd=root)
        del env["LD_TRACE_LOADED_OBJECTS"]
    for name in names:
        assert str(moved / libs.name / name) in trace, trace
    (moved / libs.name / names[1]).unlink()
    run(moved / "app", fail=True)
    (project / "wind.lock").unlink()
    shutil.rmtree(lib)
    spec = package / "wind.toml"
    spec.write_text(spec.read_text().split('kind="shared"')[0] +
                    'kind="source"\n[build]\nsystem="make"\noutput="libscale.so"\n')
    (package / "scale.c").write_text("int scale(int n){return n*2;}\n")
    (package / "Makefile").write_text(
        "all:\n\t! touch /source/.write-probe && test ! -e /home\n"
        "\t$(CC) -shared -fPIC -Wl,-soname,libscale.so /source/scale.c -o libscale.so\n")
    run(*install)
    assert run(wind, "run", *build[2:]) == "42"
    run(manager, "doctor")
    print(target, cc, gc, "shared relocation and rollback OK")
