# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

wind, manager = (Path(arg).resolve() for arg in sys.argv[1:3])
cc, gc = sys.argv[3:]
machine = subprocess.check_output([cc, "-dumpmachine"], text=True)
target = machine.split("-")[0] + "-linux-" + ("musl" if "musl" in machine else "gnu")

with tempfile.TemporaryDirectory(prefix="wind-closure-") as tmp:
    root = Path(tmp)
    store = root / "store"
    project = root / "client"
    project.mkdir()
    env = dict(os.environ, HOME=tmp, WNDPKG_STORE=str(store))
    for key in ["LD_LIBRARY_PATH", "LD_PRELOAD", "LD_AUDIT"]:
        env.pop(key, None)

    def run(*cmd, fail=None):
        p = subprocess.run(cmd, cwd=project, env=env, capture_output=True, text=True, timeout=150)
        if fail is None:
            assert not p.returncode, (cmd, p)
        else:
            assert p.returncode and fail in p.stderr, (cmd, p)
        return p.stdout.strip()

    def package(name, code, dependency=None, requirement=None):
        path = root / name
        path.mkdir()
        (path / "include").mkdir()
        (path / "lib").mkdir()
        (path / "include" / f"{name}.h").write_text(f"int {name}(void);\n")
        src = path / "lib.c"
        src.write_text(code)
        soname = f"lib{name}.so"
        binary = path / "lib" / soname
        flags = [] if dependency is None else [
            str(dependency / "lib" / f"lib{dependency.name}.so"), "-Wl,-rpath,$ORIGIN"]
        run(cc, "-fPIC", "-shared", src, "-o", binary, f"-Wl,-soname,{soname}", *flags)
        sha = hashlib.sha256(binary.read_bytes()).hexdigest()
        dep = f'[dependencies]\n{requirement}="1.0.0"\n' if requirement else ""
        (path / "wind.toml").write_text(f'''schema=2
[package]
name="{name}"
version="1.0.0"
type="native"
{dep}
[native]
schema=1
mode="manual"
headers=["{name}.h"]
functions=[{{name="{name}",symbol="{name}",params=[],result="int"}}]
[[native.providers]]
kind="shared"
target="{target}"
files=[{{role="shared",path="lib/{soname}",sha256="{sha}"}}]
''')
        return path

    base = package("base", "int base(void){return 21;}")
    mid = package("middle", "int base(void); int middle(void){return base()*2;}", base, "base")
    top = package("top", "int middle(void); int top(void){return middle();}", mid, "middle")
    bad = package("broken", "int base(void); int broken(void){return base();}", base, "middle")
    req = project / "req.toml"
    def install(p):
        req.write_text(f'''schema=1
[dependencies]
{p.name}="1.0.0"
[[local]]
path="../base"
[[local]]
path="../middle"
[[local]]
path="../{p.name}"
''')
        return manager, "install", "--offline", "--local", "-f", req

    run(*install(bad), fail="invalid runtime dependency")
    missing = package("missing", "int base(void); int absent(void); int missing(void){return base()+absent();}",
                      base, "base")
    run(*install(missing), fail="unresolved shared library symbols")
    assert not (project / "wind.lock").exists()
    run(*install(top))
    (project / "main.wnd").write_text("use top\nconsole.print(top.top())\n")
    build = [wind, "build", "--" + gc, "--cc=" + cc, "main.wnd"]
    run(*build)
    original = (project / "app").read_bytes()
    with subprocess.Popen(build, cwd=project, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as a:
        run(*build)
        assert a.communicate(timeout=150) and not a.returncode
    assert original == (project / "app").read_bytes()
    out = root / "output"
    out.mkdir()
    shutil.move(project / "app", out)
    bundle, = project.glob("app.libs-*")
    assert sorted(p.name for p in bundle.iterdir()) == ["libbase.so", "libmiddle.so", "libtop.so"]
    shutil.move(bundle, out)
    shutil.rmtree(store)
    assert run(out / "app") == "42"
    print(target, cc, gc, "transitive shared packages and concurrent publication OK")
