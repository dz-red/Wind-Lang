# SPDX-License-Identifier: GPL-3.0-only
"""Native desktop tests: VM preparation or consumption of trusted test artifacts."""
from pathlib import Path
import hashlib
import os
import platform
import shutil
import subprocess
import sys
import tempfile

wind, manager = (Path(s).resolve() for s in sys.argv[1:3])
cc, gc = sys.argv[3:5]
prepared = sys.argv[5:] == ["--prepared"]
windows = sys.platform == "win32"
assert windows or sys.platform == "darwin"
arch = {"AMD64": "x86_64", "arm64": "aarch64", "x86_64": "x86_64"}[platform.machine()]
target = arch + ("-windows-ucrt" if windows else "-apple-darwin")
suffix = ".dll" if windows else ".dylib"
app = "app.exe" if windows else "app"

with tempfile.TemporaryDirectory(prefix="wind native ") as tmp:
    root = Path(tmp).resolve()
    env = dict(os.environ, HOME=str(root), WNDPKG_STORE=str(root / "store"))
    def run(*cmd, cwd=root, settings=env, fail=False):
        p = subprocess.run(cmd, cwd=cwd, env=settings, capture_output=True, text=True, timeout=420)
        assert bool(p.returncode) == fail, p
        return p.stdout

    if prepared:
        helper = root / ("fixture.exe" if windows else "fixture")
        run(cc, "-Isrc/packager/include", "-Isrc/packager/src", "-Isrc/packager/vendor/tomlc99",
            "src/packager/tests/prepared.c", "src/packager/build/libwndpkg-core.a", "-o", helper, cwd=Path.cwd())
        print("Prepared package consumption only; isolated VM preparation unavailable", flush=True)
    else:
        assert "VM probe passed" in run(manager, "doctor")
    for kind in (("static", "shared") if prepared else ("system", "static", "shared", "source-static", "source-shared")):
        work = root / kind
        work.mkdir()
        pkg = work / "desktopcalc"
        (pkg / "include").mkdir(parents=True)
        lib = pkg / "lib"
        lib.mkdir()
        extended = kind == "shared"
        declarations = "int scale(int);\n"
        if extended:
            declarations += """#include <stddef.h>
typedef struct counter CounterAlias;
int counter_create(const char *, size_t, CounterAlias **, const char **);
void counter_close(CounterAlias *);
int counter_read(const CounterAlias *);
unsigned int roundtrip(unsigned int);
"""
        (pkg / "include/scale.h").write_text(declarations)
        src = pkg / "scale.c"
        source = ("#ifdef _WIN32\n#define EXPORT __declspec(dllexport)\n#else\n#define EXPORT\n#endif\n"
                  if "shared" in kind else "#define EXPORT\n")
        source += "EXPORT int scale(int n){return 2*n;}\n"
        if extended:
            source += """#include <stddef.h>
struct counter { int value; };
static struct counter counter = {42};
EXPORT int counter_create(const char *text, size_t length, struct counter **out, const char **tail) {
    if (*out || tail || length != 4 || text[length]) return 17;
    *out = &counter;
    return 0;
}
EXPORT void counter_close(struct counter *c) { c->value = 0; }
EXPORT int counter_read(const struct counter *c) { return c->value; }
EXPORT unsigned int roundtrip(unsigned int flags) { return flags; }
"""
        src.write_text(source)
        filename = "libscale" + (suffix if "shared" in kind else ".a")
        flags = (["-shared", "-Wl,--out-implib," + filename + ".a"] if windows else
                 ["-dynamiclib", "-Wl,-install_name,@rpath/" + filename])
        header, symbol = ("stdlib.h", "abs") if kind == "system" else ("scale.h", "scale")
        functions = [f'{{name="scale",symbol="{symbol}",params=["int"],result="int"}}']
        resources = ""
        if extended:
            resources = ('resources=[{name="counter",c_name="CounterAlias",c_tag="counter",'
                         'create="counter_create",close="counter_close"}]\n')
            functions += [
                '{name="counter_create",symbol="counter_create",'
                'params=["const char*","size_t","out_handle:counter","const char**"],result="int",'
                'args=[{index=1,policy="borrow_cstr",length=2},{index=3,policy="out_handle",type="counter"},'
                '{index=4,policy="null_out"}]}',
                '{name="counter_close",symbol="counter_close",params=["handle:counter"],result="void"}',
                '{name="counter_read",symbol="counter_read",params=["const_handle:counter"],result="int",'
                'args=[{index=1,policy="borrow_handle",type="counter"}]}',
                '{name="roundtrip",symbol="roundtrip",params=["unsigned int"],result="unsigned int"}',
            ]
        prefix = (f'schema=2\n[package]\nname="desktopcalc"\ntype="native"\n'
                  f'[native]\nschema=1\nmode="manual"\nheaders=["{header}"]\n{resources}'
                  f'functions=[{",".join(functions)}]\n[[native.providers]]\ntarget="{target}"\n')
        if kind == "system":
            provider = 'kind="system"\ncapability="libc"\n'
        elif kind.startswith("source"):
            provider = f'kind="source"\n[build]\nsystem="make"\noutput="{filename}"\n'
            rule = ('"$(CC)" "$(VPATH)/scale.c" ' + " ".join(flags) + " -o " + filename if "shared" in kind
                    else '"$(CC)" -c "$(VPATH)/scale.c" -o scale.o\n\tar rcs libscale.a scale.o')
            if not windows and "shared" in kind:
                rule += "\n\tcodesign -s - --force " + filename
            (pkg / "Makefile").write_text("all:\n\t" + rule + "\n")
        else:
            if kind == "static":
                run(cc, "-c", src, "-o", work / "scale.o")
                run("ar", "rcs", lib / filename, work / "scale.o")
            else:
                run(cc, *flags, src, "-o", filename, cwd=lib)
                if not windows:
                    run("codesign", "--force", "-s", "-", lib / filename)
            files = []
            for path in sorted(lib.iterdir()):
                sha = hashlib.sha256(path.read_bytes()).hexdigest()
                role = "import" if path.name.endswith(".dll.a") else "archive" if kind == "static" else "shared"
                files.append(f'{{role="{role}",path="lib/{path.name}",sha256="{sha}"}}')
            provider = f'kind="{kind}"\nfiles=[' + ",".join(files) + "]\n"
        (pkg / "wind.toml").write_text(prefix + provider)
        install = [manager, "install", "--offline", "--local", pkg]
        missing = env.copy()
        missing.pop("WNDPKG_VM_RUNNER", None)
        run(*install, cwd=work, settings=missing, fail=True)
        assert not (work / "wind.lock").exists()
        if prepared:
            (pkg / "wind.toml").unlink()
            run(helper, *(["--extended"] if extended else []),
                *("lib/" + file.name for file in sorted(lib.iterdir())), cwd=pkg)
        run(*install, cwd=work)
        arg = -42 if kind == "system" else 21
        program = f"use desktopcalc\nconsole.print(desktopcalc.scale({arg}))\n"
        if extended:
            program += """var c = desktopcalc.counter_create("wind")
console.print(desktopcalc.counter_read(c))
desktopcalc.counter_close(c)
console.print(desktopcalc.roundtrip(4294967295))
"""
        (work / "main.wnd").write_text(program)
        run(wind, "build", "--" + gc, "--cc=" + cc, "main.wnd", cwd=work)
        lock = work / "wind.lock"
        original = lock.read_bytes()
        assert target.encode() in original
        if prepared and kind == "static" and cc in ("gcc", "clang") and gc == "wgc" and os.getenv("WIND_TEST_LOCK"):
            Path(os.environ["WIND_TEST_LOCK"]).write_bytes(original)
        lock.write_bytes(original.replace(target.encode(), b"incompatible-target"))
        run(wind, "check", "main.wnd", cwd=work, fail=True)
        assert lock.read_bytes() == original.replace(target.encode(), b"incompatible-target")
        lock.write_bytes(original)
        moved = work / "moved"
        moved.mkdir()
        for path in [work / app, *work.glob("app.libs-*"), *work.glob("*.dll")]:
            shutil.move(path, moved)
        shutil.rmtree(root / "store")
        clean = {k:v for k,v in env.items() if not k.startswith(("DYLD_", "LD_", "WNDPKG_"))}
        assert run(moved / app, settings=clean).splitlines() == (
            ["42", "42", "4294967295"] if extended else ["42"])
        if "shared" in kind:
            next(moved.rglob(filename)).unlink()
            run(moved / app, settings=clean, fail=True)
        print(target, cc, gc, kind, "OK", flush=True)
