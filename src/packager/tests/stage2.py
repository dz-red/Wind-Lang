#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import concurrent.futures
import os
import select
import shutil
import subprocess
import sys
import time
import tomllib
from pathlib import Path
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description="Exercise offline package environments and collection")
    parser.add_argument("wind", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("wndpkg", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--fsync-fault", type=lambda p: Path(p).resolve(strict=True))
    options = parser.parse_args()
    with TemporaryDirectory(prefix="wndpkg stage2 ") as tmp:
        work = Path(tmp).resolve()
        home, shared, managed = (work / name for name in ("home", "shared", "managed"))
        env = dict(os.environ, HOME=str(home), LOCALAPPDATA=str(home), WNDPKG_STORE=str(shared),
                   XDG_CONFIG_HOME=str(home / "config"), XDG_DATA_HOME=str(home / "data"), WGC_STRESS="1")
        managed_env = dict(env, WNDPKG_STORE=str(managed))

        def write(path, text):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8", newline="\n")
            return path

        def call(binary, *args, cwd=work, settings=env, code=0):
            result = subprocess.run([binary, *args], cwd=cwd, env=settings, encoding="utf-8",
                                    capture_output=True, timeout=90)
            assert result.returncode == code, (args, result)
            return result

        def pkg(*args, **kwargs):
            return call(options.wndpkg, *args, **kwargs)

        def project(name):
            folder = work / name
            folder.mkdir()
            return folder

        def source(folder, name, version, body, deps=(), wind=None):
            path = work / "sources" / folder
            manifest = ['schema = 1', '[package]', f'name = "{name}"',
                        f'version = "{version}"', 'type = "pure"']
            if wind:
                manifest.append(f'wind = "{wind}"')
            manifest += ['[dependencies]', *(f'{name} = "{value}"' for name, value in deps)]
            write(path / "wind.toml", "\n".join(manifest) + "\n")
            write(path / (name + ".wnd"), body)
            return path

        def batch(name, roots, paths):
            lines = ['schema = 1', '[dependencies]', *(f'{key} = "{value}"' for key, value in roots)]
            for path in paths:
                lines += ['[[local]]', f'path = "{path.relative_to(work).as_posix()}"']
            return write(work / (name + ".toml"), "\n".join(lines) + "\n")

        def lock(path):
            return tomllib.loads(path.read_text(encoding="utf-8"))

        def item(path, name):
            return next(p for p in lock(path)["package"] if p["name"] == name)

        def execute(cwd, expected, settings=env, cc=options.cc):
            collector = "--boehm" if options.boehm else "--wgc"
            result = call(options.wind, "run", collector, f"--cc={cc}", cwd / "main.wnd",
                          cwd=cwd, settings=settings)
            assert result.stdout.strip() == expected, result

        num = lambda value: f"func.value() -> int {{ return {value} }}\n"
        base1 = source("base1", "base", "1.0.0", num(10))
        base2 = source("base2", "base", "2.0.0", num(20))
        api1 = source("api1", "api", "1.0.0", "use base as b\nfunc.value() -> int { return b.value() }\n",
                      [("base", "^1.0.0")], ">=3.0.0 <4.0.0")
        api2 = source("api2", "api", "2.0.0", (api1 / "api.wnd").read_text(), [("base", "^2.0.0")])
        report = source("report", "report", "1.0.0", "use base as b\nfunc.value() -> int { return b.value() }\n",
                        [("base", "~1.0.0")])
        future = source("future", "api", "9.0.0", num(99), wind=">=100.0.0")
        beta = source("beta", "api", "3.0.0-rc.1", num(30))
        request = batch("backtrack", [("api", "latest"), ("report", "latest")],
                        [api2, base2, beta, report, api1, future, base1])

        one = project("one")
        plan = pkg("install", "--local", "--dry-run", "-f", request, cwd=one)
        assert "api@1.0.0" in plan.stdout and not shared.exists() and not list(one.iterdir()), plan
        pkg("install", "--local", "-f", request, cwd=one)
        lock1 = one / "wind.lock"
        assert lock(lock1)["schema"] == 2 and lock(lock1)["roots"] == {"api": "latest", "report": "latest"}
        assert item(lock1, "api")["dependencies"] == {"base": "^1.0.0"}
        assert item(lock1, "base")["version"] == "1.0.0"
        write(one / "main.wnd", "use api as a\nterminal.paste -> a.value()\n")
        write(one / "base.wnd", num(70))
        execute(one, "10")
        (one / "base.wnd").unlink()
        write(one / "private.wnd", "use base as b\nterminal.paste -> b.value()\n")
        call(options.wind, "check", one / "private.wnd", cwd=one, code=1)

        two = project("two")
        pkg("install", "--local", "api@2.0.0", cwd=two)
        write(two / "main.wnd", (one / "main.wnd").read_text())
        execute(two, "20")
        pkg("install", "--global", "api@3.0.0-rc.1")
        outside = project("outside")
        write(outside / "main.wnd", (one / "main.wnd").read_text())
        execute(outside, "30")

        before = lock1.read_bytes()
        pkg("upgrade", "api@2.0.0", cwd=one, code=1)
        pkg("downgrade", "base@1.0.0", cwd=two, code=1)
        pkg("uninstall", "base", cwd=one, code=1)
        assert lock1.read_bytes() == before
        pkg("uninstall", "report", cwd=one)
        pkg("upgrade", "api", cwd=one)
        execute(one, "20")
        pkg("downgrade", "api@1.0.0", cwd=one)
        execute(one, "10")
        execute(two, "20")
        execute(outside, "30")
        pkg("gc", "--dry-run", cwd=one, code=1)

        legacy = project("legacy")
        p = item(lock1, "base")
        write(legacy / "wind.lock", f"""schema = 1
[[package]]
name = "base"
version = "{p['version']}"
source = "{p['source']}"
sha256 = "{p['sha256']}"
entry = "{p['entry']}"
target = "any"
""")
        write(legacy / "main.wnd", "use base as b\nterminal.paste -> b.value()\n")
        execute(legacy, "10")
        assert lock(legacy / "wind.lock")["schema"] == 1
        pkg("install", "api@1.0.0", cwd=legacy)
        assert lock(legacy / "wind.lock")["roots"]["base"] == f"sha256:{p['sha256']}"

        circle_a = source("circle_a", "circle_a", "1.0.0", num(0), [("circle_b", "latest")])
        circle_b = source("circle_b", "circle_b", "1.0.0", num(0), [("circle_a", "latest")])
        cycle = batch("cycle", [("circle_a", "latest")], [circle_a, circle_b])
        before = lock1.read_bytes()
        err = pkg("install", "-f", cycle, cwd=one, code=1).stderr
        assert "cycle" in err and lock1.read_bytes() == before, err
        rogue = source("rogue", "rogue", "1.0.0", "use api as a\nfunc.value() -> int { return a.value() }\n",
                       [("base", "latest")])
        err = pkg("install", rogue, cwd=one, code=1).stderr
        assert "cannot read module 'api'" in err and lock1.read_bytes() == before, err
        things = [source(name, name, "1.0.0", num(i)) for i, name in enumerate(("zero", "plus", "minus"))]
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            for task in [pool.submit(pkg, "install", path, cwd=one) for path in things]:
                task.result()
        assert set(lock(lock1)["roots"]) == {"api", "zero", "plus", "minus"}
        pkg("doctor", cwd=one)
        if options.fsync_fault:
            interrupted = source("interrupted", "interrupted", "1.0.0", num(0))
            before = lock1.read_bytes()
            crash_env = dict(env, LD_PRELOAD=str(options.fsync_fault), WPK_KILL_DIRECTORY_SYNC=str(one / ".stage-"))
            pkg("install", interrupted, cwd=one, settings=crash_env, code=-9)
            assert lock1.read_bytes() == before and list(one.glob(".stage-*"))
            pkg("doctor", "--recover", cwd=one)
            assert not list(one.glob(".stage-*")) and lock1.read_bytes() == before
            pkg("install", interrupted, cwd=one)
            assert "interrupted" in lock(lock1)["roots"]

        qa, qb, copied = [project(name) for name in ("managed_one", "managed_two", "copied")]
        pkg("store", "init", "--dry-run", cwd=qa, settings=managed_env)
        assert not managed.exists()
        pkg("store", "init", cwd=qa, settings=managed_env)
        pkg("install", "--local", base1, cwd=qa, settings=managed_env, code=1)
        for folder in (qa, qb):
            pkg("store", "register", "--local", cwd=folder, settings=managed_env)
        pkg("install", base1, cwd=qa, settings=managed_env)
        pkg("install", base2, cwd=qb, settings=managed_env)
        write(qa / "main.wnd", (legacy / "main.wnd").read_text())
        write(qb / "main.wnd", (legacy / "main.wnd").read_text())
        execute(qa, "10", managed_env)
        shutil.copyfile(qa / "wind.lock", copied / "wind.lock")
        shutil.copyfile(qa / "main.wnd", copied / "main.wnd")
        assert "not registered" in call(options.wind, "check", copied / "main.wnd",
                                        settings=managed_env, cwd=copied, code=1).stderr

        keep = managed / "objects" / "sha256" / item(qa / "wind.lock", "base")["sha256"]
        unused = managed / "objects" / "sha256" / item(qb / "wind.lock", "base")["sha256"]
        pkg("store", "unregister", qb / "wind.lock", "--dry-run", cwd=qa, settings=managed_env)
        assert "No unused objects" in pkg("gc", "--dry-run", cwd=qa, settings=managed_env).stdout
        pkg("store", "unregister", qb / "wind.lock", cwd=qa, settings=managed_env)
        assert "not registered" in call(options.wind, "check", qb / "main.wnd",
                                        settings=managed_env, cwd=qb, code=1).stderr
        assert unused.name in pkg("gc", "--dry-run", cwd=qa, settings=managed_env).stdout
        pkg("store", "register", cwd=qb, settings=managed_env)
        assert "No unused objects" in pkg("gc", "--dry-run", cwd=qa, settings=managed_env).stdout
        pkg("uninstall", "base", cwd=qb, settings=managed_env)
        preview = pkg("gc", "--dry-run", cwd=qa, settings=managed_env)
        assert unused.name in preview.stdout and keep.name not in preview.stdout and unused.exists()
        pkg("gc", cwd=qa, settings=managed_env)
        assert unused.exists()

        saved = qb / "saved.lock"
        (qb / "wind.lock").rename(saved)
        pkg("gc", "--dry-run", cwd=qa, settings=managed_env, code=1)
        saved.rename(qb / "wind.lock")
        interrupted = write(managed / "objects/sha256/.stage-123-0/file", "interrupted")
        pkg("doctor", "--recover", "--dry-run", cwd=qa, settings=managed_env)
        assert interrupted.exists()
        pkg("doctor", "--recover", cwd=qa, settings=managed_env)
        assert not interrupted.parent.exists() and keep.exists()

        if sys.platform != "win32":
            def activate_during_confirmation():
                pkg("install", "base@2.0.0", cwd=qb, settings=managed_env)

            interactive_gc(options.wndpkg, qa, managed_env, change=activate_during_confirmation)
            assert unused.exists()
            pkg("uninstall", "base", cwd=qb, settings=managed_env)
            lease_test(options, qa, managed_env, managed, work, write)
            interactive_gc(options.wndpkg, qa, managed_env)
            assert keep.exists() and not unused.exists()
            execute(qa, "10", managed_env)

    print("wndpkg Stage 2: backtracking, lock migration, offline updates, isolation, recovery and GC: OK")


def interactive_gc(wndpkg, directory, env, change=None):
    import pty

    master, terminal = pty.openpty()
    child = subprocess.Popen([wndpkg, "gc"], cwd=directory, env=env, stdin=terminal,
                             stdout=terminal, stderr=terminal)
    os.close(terminal)
    output = bytearray()

    def await_text(pattern):
        deadline = time.monotonic() + 30
        while pattern not in output:
            remaining = deadline - time.monotonic()
            assert remaining > 0 and select.select([master], [], [], remaining)[0], bytes(output)
            output.extend(os.read(master, 4096))

    try:
        await_text(b"[y/N]")
        os.write(master, b"y\n")
        await_text(b"Type DELETE")
        if change:
            change()
        os.write(master, b"DELETE\n")
        await_text(b"GC candidates changed" if change else b"Removed local:sha256:")
        assert child.wait(timeout=30) == 0, bytes(output)
    finally:
        os.close(master)
        if child.poll() is None:
            child.kill()
            child.wait()


def lease_test(options, directory, env, store, work, write):
    import fcntl
    ready = work / "backend-ready"
    gate = work / "backend-gate"
    os.mkfifo(gate)
    wrapper = write(work / "backend-wrapper", f"""#!{sys.executable}
import os
import sys
from pathlib import Path
ready = Path({str(ready)!r})
if not ready.exists():
    ready.touch()
    with open({str(gate)!r}, "rb") as gate:
        gate.read(1)
os.execvp({options.cc!r}, [{options.cc!r}, *sys.argv[1:]])
""")
    wrapper.chmod(0o700)
    collector = "--boehm" if options.boehm else "--wgc"
    child = subprocess.Popen([options.wind, "run", collector, f"--cc={wrapper}", directory / "main.wnd"],
                             cwd=directory, env=env, encoding="utf-8", stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 30
        while not ready.exists() and child.poll() is None and time.monotonic() < deadline:
            time.sleep(0.01)
        assert ready.exists(), child.poll()
        with (store / ".install.lock").open("rb") as handle:
            try:
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                pass
            else:
                raise AssertionError("Wind did not hold the managed store lease while invoking GCC")
        with gate.open("wb") as file:
            file.write(b"x")
        stdout, stderr = child.communicate(timeout=90)
        assert child.returncode == 0 and stdout.strip() == "10", (stdout, stderr)
        with (store / ".install.lock").open("rb") as handle:
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
    finally:
        if child.poll() is None:
            try:
                with os.fdopen(os.open(gate, os.O_WRONLY | os.O_NONBLOCK), "wb") as file:
                    file.write(b"x")
            except OSError:
                pass
            child.kill()
            child.wait()


if __name__ == "__main__":
    main()
