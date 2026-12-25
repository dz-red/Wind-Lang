#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise typed C interfaces and lock v4 with manual and generated declarations."""
import argparse
import hashlib
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import tomllib

from cases import CHECK_ERRORS, RUNTIME_ERRORS, SUCCESS


HERE = Path(__file__).resolve().parent


def verify(work, options):
    project, store, package = work / "project", work / "store", work / "probe"
    project.mkdir()
    env = dict(os.environ, HOME=str(work), XDG_DATA_HOME=str(work / "data"),
               WNDPKG_STORE=str(store), WGC_STRESS="1")
    pkg = options.wndpkg
    wind = work / "standalone/wind"
    wind.parent.mkdir()
    shutil.copy2(options.wind, wind)
    runtime = options.wind.parent / "runtime"
    if not runtime.is_dir():
        runtime = options.wind.parent.parent / "share/wind/runtime"
    shutil.copytree(runtime, wind.parent / "runtime")
    env["PATH"] = "/usr/bin:/bin"
    if options.sanitize:
        wrapper = work / "gcc"
        wrapper.write_text('#!/bin/sh\nexec /usr/bin/gcc -fsanitize=address,undefined '
                           '-fno-sanitize-recover=all -fno-omit-frame-pointer -no-pie "$@"\n')
        wrapper.chmod(0o700)
        env["PATH"] = str(work) + ":" + env["PATH"]
    flags = ("--boehm" if options.boehm else "--wgc", f"--cc={options.cc}")

    def run(*argv, cwd=project, error=None):
        r = subprocess.run(argv, cwd=cwd, env=env, text=True, capture_output=True, timeout=90)
        if (r.returncode < 0 or (r.returncode != 0) != bool(error)
                or (error and error not in r.stderr)
                or "Sanitizer:" in r.stderr or "runtime error:" in r.stderr):
            raise AssertionError((argv, error, r))
        return r.stdout.strip()

    def program(body, output=None, error=None, check=False, prelude="use probe as api\n"):
        (project / "main.wnd").write_text(prelude + body + "\n")
        if check:
            run(wind, "check", "main.wnd", error=error)
            return
        run(wind, "build", *flags, "main.wnd")
        result = run(project / "app", error=error)
        if output is not None and result != output:
            raise AssertionError((body, output, result))

    machine = run("gcc", "-dumpmachine")
    target = machine.split("-")[0] + "-linux-" + ("musl" if "musl" in machine else "gnu")
    generate = (pkg, "ffi", "generate", "--target", target)
    (package / "include").mkdir(parents=True)
    (package / "lib").mkdir()
    shutil.copy(HERE / "probe.h", package / "include")
    files = []
    for unit in ("probe", "codec"):
        obj = work / f"{unit}.o"
        archive = f"lib/lib{unit}.a"
        run(options.cc, "-c", HERE / f"{unit}.c", "-o", obj)
        run("ar", "rcs", package / archive, obj)
        digest = hashlib.sha256((package / archive).read_bytes()).hexdigest()
        files.append(f'{{role="archive",path="{archive}",sha256="{digest}"}}')
    metadata = ('schema=2\n[package]\nname="probe"\nversion="1.0.0"\ntype="native"\n'
                + (HERE / "manual.toml").read_text()
                + f'[[native.providers]]\ntarget="{target}"\nkind="static"\nlibraries=["pthread"]\n'
                + 'files=[' + ','.join(files) + ']\n')
    manifest = package / "wind.toml"
    libraries = ["pthread"]
    if options.sanitize:
        libraries.extend(["asan", "ubsan"])
        metadata = metadata.replace('["pthread"]', '["pthread","asan","ubsan"]')
    manifest.write_text(metadata)
    run(*generate, cwd=package)
    run(*generate, "--check", cwd=package)
    interface = package / "wind.api.toml"
    original = interface.read_bytes()
    if options.clang_api:
        automatic = re.sub(r'params=\[[^\]]*\], result="[^"]+"', 'mode="clang"',
                           metadata.replace('mode = "manual"', 'mode = "clang"'))
        automatic = automatic.replace('name="handler", mode="clang"', 'name="handler", params=["int"], result="int"')
        assert 'symbol="scale", mode="clang"' in automatic
        manifest.write_text(automatic)
        isolated_pkg = wind.parent / "wndpkg"
        shutil.copy2(pkg, isolated_pkg)
        run(isolated_pkg, *generate[1:], cwd=package, error="wndpkg-clang")
        isolated_pkg.unlink()
        assert interface.read_bytes() == original
        run(*generate, "--check", cwd=package)
        run(*generate, cwd=package)
        assert interface.read_bytes() == original
        mixed = automatic.replace('symbol="scale", mode="clang"',
                                  'symbol="scale", mode="manual", params=["int"], result="int"')
        manifest.write_text(mixed)
        run(*generate, "--check", cwd=package)
        for bad in ('symbol="variadic"', 'symbol="no_such_symbol"', 'symbol="scale", result="double"',
                    'symbol="scale", params=["double"]'):
            manifest.write_text(automatic.replace('symbol="scale"', bad))
            run(*generate, cwd=package, error="unsupported C ABI")
            assert interface.read_bytes() == original
        header = package / "include/probe.h"
        source = header.read_text()
        manifest.write_text(automatic)
        header.write_text(source.replace("int scale(int n);", "typedef int scalar_t; scalar_t scale(scalar_t n);"))
        run(*generate, "--check", cwd=package)
        for before, after in [
            ("struct point {", "struct __attribute__((packed)) point {"),
            ("int x; double y;", "int x:16; double y;"),
            ("int x; double y;", "int x; volatile double y;"),
            ("int *data", "volatile int *data"),
            ("int scale(int n);", "union Value { int x; double y; }; int scale(union Value n);"),
            ("int scale(int n);", "int scale(long n);"),
            ("int scale(int n);", "int scale(int n) __attribute__((ms_abi));"),
            ("int scale(int n);", "int scale(struct outer { struct point field; } n);"),
            ("int scale(int n);", "#define scale(n) (n)"),
        ]:
            assert before in source
            header.write_text(source.replace(before, after, 1))
            run(*generate, cwd=package, error="unsupported C ABI")
            assert interface.read_bytes() == original
        header.write_text(source)
        manifest.write_text(metadata)
        print("manual / clang / mixed byte equality, mismatches and missing symbols OK", flush=True)
    interface.write_text("stale\n")
    run(*generate, "--check", cwd=package, error="verify native interface")
    run(pkg, "install", "--dry-run", "--local", "--offline", package, error="verify native interface")
    assert interface.read_text() == "stale\n"
    interface.write_bytes(original)
    run(pkg, "install", "--dry-run", "--local", "--offline", package)
    assert not (project / "wind.lock").exists() and not store.exists()
    if options.clang_api:
        manifest.write_text(automatic)
    run(pkg, "install", "--local", "--offline", package)
    lock = project / "wind.lock"
    saved = lock.read_bytes()
    graph = tomllib.loads(saved.decode())
    assert graph["schema"] == 4 and str(work).encode() not in saved + original
    item = graph["package"][0]
    assert item["ffi"]["interface"] == hashlib.sha256(original).hexdigest()
    assert item["ffi"]["libraries"] == libraries
    assert all(a["role"] == "archive" for a in item["artifact"])
    assert [a["path"] for a in item["artifact"]] == ["lib/libprobe.a", "lib/libcodec.a"]
    root = store / "objects/sha256" / item["sha256"]
    replica = work / "replica"
    replica.mkdir()
    other = replica / "probe"
    shutil.copytree(package, other)
    (other / "wind.api.toml").unlink()
    run(*generate, cwd=other)
    assert (other / "wind.api.toml").read_bytes() == original
    env["WNDPKG_STORE"] = str(replica / "store")
    run(pkg, "install", "--local", "--offline", other, cwd=replica)
    assert (replica / "wind.lock").read_bytes() == saved
    env["WNDPKG_STORE"] = str(store)
    (other / "wind.toml").write_text(metadata.replace('name="probe"', 'name="duplicate"'))
    run(pkg, "install", "--local", other, error="Conflicting C symbol")
    assert lock.read_bytes() == saved
    for before, after, error in [
        (', args=[{index=1,policy="borrow_cstr"}]', '', "ownership"),
        (', args=[{index=1,policy="borrow_buffer",length=2}]', '', "ownership"),
        (', args=[{index=1,policy="borrow_callback",type="handler"}]', '', "ownership"),
        (', result_policy="copy_cstr"', '', "ownership"),
        ('symbol="scale"', 'symbol="variadic"', "ABI check"),
        ('policy="borrow_cstr"', 'policy="invalid"', "ownership"),
        ('length=2', 'length=1', "ownership"),
        ('policy="borrow_callback"', 'policy="borrow_handle"', "ownership"),
        ('result_policy="copy_cstr"', 'result_policy="borrow_cstr"', "ownership"),
        ('symbol="scale"', 'symbol="scale;exit"', "signature"),
        ('params=["int"], result="int"', 'params=["double"], result="int"', "ABI check"),
        ('"pthread"', '"-Wl,evil"', "provider"),
        ('"probe.h"', '"../probe.h"', "ABI check"),
        (','.join(files), ','.join(reversed(files)), "ABI check"),
    ]:
        assert before in metadata
        manifest.write_text(metadata.replace(before, after, 1))
        run(pkg, "install", "--local", package, error=error)
        assert lock.read_bytes() == saved
    manifest.write_text(metadata)
    for before, after in [(b'"pthread"', b'"bad"'), (b"c-lp64-le-v1", b"unknown"),
                          (b"schema = 4", b"schema = 5"), (b"ffi = {", b"ffi = { bad = 1,")]:
        assert before in saved
        lock.write_bytes(saved.replace(before, after))
        program("api.scale(1)", check=True, error="lock")
    lock.write_bytes(saved)
    api_path = root / "wind.api.toml"
    for before, after in [(b"schema = 1", b"schema = 2"), (b"ref=0", b"ref=999"),
                          (b"offset=8", b"offset=7"), (b"length=2", b"length=0")]:
        assert before in original
        invalid = original.replace(before, after, 1)
        api_path.write_bytes(invalid)
        digest = hashlib.sha256(invalid).hexdigest()
        plan = f"hosted/c-lp64-le-v1/{target}/probe/{digest}/\n"
        for a in item["artifact"]:
            plan += f'static:{a["path"]}:{a["sha256"]}\n'
        plan += "".join(f"system:{lib}\n" for lib in libraries)
        lock.write_text(saved.decode().replace(item["ffi"]["interface"], digest)
                        .replace(item["ffi"]["plan"], hashlib.sha256(plan.encode()).hexdigest()))
        program("api.scale(1)", check=True, error="Invalid native interface")
    lock.write_bytes(saved)
    api_path.write_bytes(original)
    for path, error in (("wind.api.toml", "digest"), ("lib/libcodec.a", "archive")):
        member = root / path
        data = member.read_bytes()
        member.write_bytes(data + b"!")
        program("api.scale(1)", check=True, error=error)
        member.write_bytes(data)
    print("v4, digests, policies, rollback and ordered libraries OK", flush=True)
    facade = work / "facade"
    facade.mkdir()
    (facade / "wind.toml").write_text('schema=1\n[package]\nname="facade"\ntype="pure"\n'
                                      '[dependencies]\nprobe="^1.0.0"\n')
    (facade / "facade.wnd").write_text("use probe as p\nfunc.value() -> int { return p.scale(21) }\n")
    isolated = work / "isolated"
    isolated.mkdir()
    run(pkg, "install", "--local", "--offline", facade, cwd=isolated)
    (isolated / "main.wnd").write_text("use facade as f\nconsole.print(f.value())\n")
    assert run(wind, "run", *flags, "main.wnd", cwd=isolated) == "42"
    (isolated / "main.wnd").write_text("use probe as p\nconsole.print(p.scale(21))\n")
    run(wind, "check", "main.wnd", cwd=isolated, error="cannot read module")
    (project / "probe.wnd").write_text("func.scale(int.x) -> int { return 7 }\n")
    program("console.print(api.scale(21))", "7")
    (project / "probe.wnd").write_text("func.broken(\n")
    program("api.scale(1)", check=True, error="probe.wnd")
    (project / "probe.wnd").unlink()
    plain = work / "plain"
    plain.mkdir()
    (plain / "plain.wnd").write_text("func.value() -> int { return 42 }\n")
    run(pkg, "install", "--local", plain, cwd=isolated)
    plain_item = next(p for p in tomllib.loads((isolated / "wind.lock").read_text())["package"]
                      if p["name"] == "plain")
    (isolated / "main.wnd").write_text("use plain as p\nconsole.print(p.value())\n")
    for version in (1, 2, 3):
        text = f"schema = {version}\n"
        if version > 1:
            text += f'[roots]\nplain="sha256:{plain_item["sha256"]}"\n'
        text += "[[package]]\n" + "".join(f'{key}="{value}"\n' for key, value in plain_item.items())
        (isolated / "wind.lock").write_text(text)
        run(wind, "check", "main.wnd", cwd=isolated)
        assert (isolated / "wind.lock").read_text() == text
    print("direct dependencies, local priority and Pure Wind v1-v3 OK", flush=True)
    sys = work / "sysprobe"
    sys.mkdir()
    spec = work / "external.toml"
    spec.write_text(f'''[native]
schema=1
headers=["math.h"]
mode="manual"
functions=[{{name="root",symbol="sqrt",params=["double"],result="double"}}]
providers=[{{target="{target}",kind="system",capability="libm"}}]
''')
    run(*generate, "--spec", spec, cwd=sys)
    if options.clang_api:
        spec.write_text(spec.read_text().replace('mode="manual"', 'mode="clang"')
                        .replace(',params=["double"],result="double"', ''))
    run(*generate, "--spec", spec, "--check", cwd=sys)
    assert not (sys / "wind.toml").exists()
    prepared = sys / "wind.plan.toml"
    plan_bytes = prepared.read_bytes()
    prepared.unlink()
    (sys / "sysprobe.wnd").write_text("func.fake() -> int { return 0 }\n")
    run(pkg, "install", "--local", sys, error="Incomplete or ambiguous")
    (sys / "sysprobe.wnd").unlink()
    prepared.write_bytes(plan_bytes)
    assert lock.read_bytes() == saved
    run(pkg, "install", "--local", sys)
    assert next(p for p in tomllib.loads(lock.read_text())["package"]
                if p["name"] == "sysprobe")["ffi"]["capability"] == "libm"
    program("take root as value from sysprobe\nconsole.print(value(20.25))", "4.5", prelude="")
    hybrid = work / "hybrid"
    hybrid.mkdir()
    (hybrid / "wind.toml").write_text('schema=2\n[package]\nname="hybrid"\ntype="hybrid"\n' +
                                      spec.read_text())
    (hybrid / "hybrid.wnd").write_text("use native as raw\nfunc.answer() -> frac { return raw.root(9.0) }\n")
    run(pkg, "install", "--local", hybrid)
    program("use hybrid as h\nconsole.print(h.answer())", "3", prelude="")
    program("use hybrid as h\nconsole.print(h.root(1.0))", check=True, error="private", prelude="")
    program("take root from hybrid", check=True, error="no function", prelude="")
    hybrid_meta = (hybrid / "wind.toml").read_text()
    run(pkg, "uninstall", "--local", "hybrid")
    hybrid_lock = lock.read_bytes()
    (hybrid / "wind.toml").write_text(hybrid_meta.replace('name="root"', 'name="answer",public=true'))
    run(pkg, "install", "--local", hybrid, error="Conflicting Hybrid export")
    assert lock.read_bytes() == hybrid_lock
    (hybrid / "wind.toml").write_text(hybrid_meta.replace('name="root"', 'name="root",public=true'))
    run(pkg, "install", "--local", hybrid)
    program("take root from hybrid\nconsole.print(root(16.0))", "4", prelude="")
    program("use probe\nconsole.print(probe.scale(21))", "42", prelude="")
    program("take scale from probe\nconsole.print(scale(21))", "42", prelude="")
    program("use probe as a\nuse probe as b\nconsole.print(a.point_sum(b.point_make(1,2.0)))",
            "3", prelude="")
    (project / "main.wnd").write_text("target freestanding\nuse probe\n")
    run(wind, "check", "--target=x86_64-elf", "main.wnd", error="Hosted target")
    print("system, manifest-free, Hybrid privacy and aliases OK", flush=True)
    shutil.rmtree(package)
    shutil.rmtree(root / "include")
    program('''func.gc_visit(int.x) -> int {
    repeat 50 { str.tmp = api.echo_text("visit ${x}") }
    return x
}
repeat 250 {
    var s = api.stream_open(42)
    api.stream_visit(s, gc_visit)
    api.stream_close(s)
    api.events_on(gc_visit)
    api.fire(42)
    api.events_off()
}
console.print(api.fire(1))''', "-1")
    for name, (body, output) in SUCCESS.items():
        program(body, output)
        print(name, "OK", flush=True)
    for name, (body, error) in CHECK_ERRORS.items():
        program(body, check=True, error="no function" if name == "varargs" else error)
        print(name, "OK", flush=True)
    for name, (body, error) in RUNTIME_ERRORS.items():
        program(body.replace('throw "stop"', 'throw -> "stop"'), error=error)
        print(name, "OK", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wind", type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("wndpkg", type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--sanitize", action="store_true", help="instrument GCC fixtures, runtime and programs")
    parser.add_argument("--clang-api", action="store_true", help="compare with isolated libclang generation")
    parser.add_argument("--cc", choices=("gcc", "clang"), default="gcc")
    options = parser.parse_args()
    if options.sanitize and (options.cc != "gcc" or options.boehm):
        parser.error("--sanitize requires GCC and WGC")
    with tempfile.TemporaryDirectory(prefix="manual v4 ") as tmp:
        verify(Path(tmp), options)
