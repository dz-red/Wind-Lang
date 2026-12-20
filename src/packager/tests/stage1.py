#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import concurrent.futures
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description="Test local Pure Wind package installation")
    parser.add_argument("wind", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("wndpkg", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--fsync-fault", type=lambda p: Path(p).resolve(strict=True))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="wndpkg baseline ") as d:
        work = Path(d).resolve()
        store, home, xdg = work / "store", work / "home", work / "xdg"
        env = dict(os.environ, HOME=str(home), LOCALAPPDATA=str(home), XDG_DATA_HOME=str(xdg / "data"),
                   XDG_CONFIG_HOME=str(xdg / "config"), WNDPKG_STORE=str(store), WGC_STRESS="1")

        def write(path, text):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8", newline="\n")

        def run(exe, *argv, cwd=work, status=0, settings=env):
            result = subprocess.run([exe, *argv], cwd=cwd, env=settings, encoding="utf-8", capture_output=True, timeout=90)
            assert result.returncode == status, (argv, result)
            return result

        def install(source, *opts, cwd=work, status=0, settings=env):
            return run(args.wndpkg, "install", "--offline", *opts, source, cwd=cwd, status=status, settings=settings)

        def program(path, text="use fixture as f\nterminal.paste -> f.value()\n"):
            write(path, text)
            return path

        def execute(path, expected, settings=env):
            collector = "--boehm" if args.boehm else "--wgc"
            assert run(args.wind, "run", collector, f"--cc={args.cc}", path, settings=settings).stdout.strip() == expected

        def digest(lock, name="fixture"):
            data = tomllib.loads(lock.read_text(encoding="utf-8"))
            assert data["schema"] in (1, 2)
            package = next(p for p in data["package"] if p["name"] == name)
            value = package["sha256"]
            assert package["source"] == f"local:sha256:{value}" and package["target"] == "any"
            assert re.fullmatch(r"[a-f0-9]{64}", value)
            return package

        run(args.wndpkg, "--help")
        run(args.wndpkg, "--version")
        run(args.wndpkg, "--global", "install", "--local", ".", status=1)
        global_source = work / "исходники" / "fixture"
        write(global_source / "fixture.wnd", "use helpers as h\nfunc.value() -> int { return h.number() }\n")
        write(global_source / "helpers.wnd", "func.number() -> int { return 11 }\n")
        write(global_source / ".git/config", "private metadata")
        write(global_source / "wind.lock", "not copied")
        run(args.wndpkg, "--global", "install", "--offline", global_source)
        standalone = program(work / "standalone" / "main.wnd")
        execute(standalone, "11")
        write(standalone.parent / "Wind.toml", "schema = 1\n")
        execute(standalone, "11")
        if sys.platform == "win32":
            global_lock = home / "Wind/global.lock"
        elif sys.platform == "darwin":
            global_lock = home / "Library/Application Support/Wind/global.lock"
        else:
            global_lock = xdg / "config/wind/global.lock"
        g = digest(global_lock)
        assert "version" not in g
        object_root = store / "objects/sha256" / g["sha256"]
        assert not (object_root / ".git").exists() and not (object_root / "wind.lock").exists()
        identity = hashlib.sha256(b"wndpkg-local-snapshot-v1\0")
        for file in ("fixture.wnd", "helpers.wnd"):
            key = file.encode()
            identity.update(b"F" + len(key).to_bytes(2, "big") + key +
                            hashlib.sha256((global_source / file).read_bytes()).digest())
        assert identity.hexdigest() == g["sha256"]

        project = work / "project"
        project.mkdir()
        copy = work / "copy" / "fixture"
        shutil.copytree(global_source, copy)
        os.utime(copy / "helpers.wnd", (1_234_567_890, 1_234_567_890))
        install(copy, "--local", cwd=project)
        lock = project / "wind.lock"
        assert not (project / "wind.toml").exists()
        assert lock.read_bytes() == global_lock.read_bytes()
        unchanged = lock.read_bytes()
        nested_program = program(project / "sub" / "main.wnd")
        execute(nested_program, "11")
        write(copy / "helpers.wnd", "func.number() -> int { return 22 }\n")
        assert "already selected" in install(copy, cwd=project, status=1).stderr
        assert lock.read_bytes() == unchanged
        execute(nested_program, "11")

        other = work / "other"
        other.mkdir()
        write(other / "wind.toml", "schema = 1\n[package]\nname = 'project'\nversion = '0.1.0'\ntype = 'pure'\n")
        install(copy, cwd=other)
        other_program = program(other / "main.wnd")
        execute(other_program, "22")
        execute(standalone, "11")
        other_digest = digest(other / "wind.lock")["sha256"]
        assert other_digest != g["sha256"]
        write(other / "helpers.wnd", "func.number() -> int { return 30 }\n")
        program(other_program, "use fixture as f\nuse helpers as h\nterminal.paste -> f.value() + h.number()\n")
        execute(other_program, "52")
        write(other / "fixture.wnd", "func.value() -> int { return 50 }\n")
        execute(other_program, "80")
        (other / "fixture.wnd").unlink()
        try:
            (other / "fixture.wnd").symlink_to("missing-legacy.wnd")
        except OSError:
            print("Dangling legacy symlink: skipped (platform denied symlink creation)")
        else:
            err = run(args.wind, "check", other_program, status=1).stderr
            assert "cannot read module 'fixture'" in err, err
            (other / "fixture.wnd").unlink()
            execute(other_program, "52")
        (store / "objects/sha256" / other_digest).rename(work / "missing")
        assert "Selected snapshot" in run(args.wind, "check", other_program, status=1).stderr

        empty_project = work / "empty"
        write(empty_project / "wind.lock", "schema = 1\n")
        missing = program(empty_project / "main.wnd")
        assert "W3001" in run(args.wind, "check", missing, status=1).stderr
        write(empty_project / "wind.lock", "schema = 1\nschema = 1\n")
        err = run(args.wind, "check", missing, status=1).stderr
        assert "key exists" in err, err
        write(empty_project / "wind.lock", "schema = 2\n")
        assert "unsupported" in run(args.wind, "check", missing, status=1).stderr
        write(empty_project / "fixture.wnd", "func.value() -> int { return 64 }\n")
        execute(missing, "64")

        manifest_source = work / "renamed-source"
        write(manifest_source / "wind.toml",
              'schema = 1\n[package]\nname = "declared"\nversion = "1.2.3-alpha.1"\ntype = "pure"\nentry = "src/mod.wnd"\n')
        write(manifest_source / "src/mod.wnd", "func.number() -> u32 { return u32(42) }\n")
        isolated = work / "isolated"
        isolated.mkdir()
        alternate = work / "alternate store"
        custom = dict(env, WNDPKG_STORE=str(alternate))
        install(manifest_source, "--local", "--path", alternate, cwd=isolated)
        assert digest(isolated / "wind.lock", "declared")["version"] == "1.2.3-alpha.1"
        fs = program(isolated / "main.wnd", "target freestanding\ntake number from declared\nexport func.entry() -> u32 { return number() }\n")
        run(args.wind, "check", "--target=x86_64-elf", fs, settings=custom)
        assert "Selected snapshot" in install(
            manifest_source, "--path", alternate, cwd=project, status=1
        ).stderr
        assert lock.read_bytes() == unchanged
        if sys.platform.startswith("linux") and os.uname().machine == "x86_64":
            run(args.wind, "build", "--target=x86_64-elf", "-o", isolated / "main.o", fs, settings=custom)
            symbols = subprocess.check_output(["nm", "-g", str(isolated / "main.o")], text=True)
            assert " T entry" in symbols, symbols

        bad = work / "bad"
        write(bad / "bad.wnd", "func.value() -> int { return 0 }\n")
        try:
            (bad / "alias.wnd").symlink_to(global_source / "fixture.wnd")
        except OSError:
            print("Symlink rejection: skipped (platform denied symlink creation)")
        else:
            install(bad, "--local", cwd=project, status=1)
            (bad / "alias.wnd").unlink()
            assert lock.read_bytes() == unchanged
        alias = work / "alias"
        try:
            alias.symlink_to(bad, target_is_directory=True)
        except OSError:
            print("Root symlink rejection: skipped (platform denied symlink creation)")
        else:
            for suffix in ("", "/", "/."):
                install(str(alias) + suffix, "--local", cwd=project, status=1)
            assert lock.read_bytes() == unchanged
        try:
            os.link(global_source / "fixture.wnd", bad / "hardlink.wnd")
        except OSError:
            print("Hard link rejection: skipped (platform denied link creation)")
        else:
            install(bad, "--local", cwd=project, status=1)
            (bad / "hardlink.wnd").unlink()
            assert lock.read_bytes() == unchanged
        write(bad / "bad.windbind", 'header <stdlib.h>\nlink "m"\n')
        write(bad / "wind.toml", 'schema = 1\n[package]\nname = "bad"\ntype = "pure"\n')
        assert "Pure Wind snapshots cannot contain WindBind" in install(bad, cwd=project, status=1).stderr
        assert lock.read_bytes() == unchanged

        rejected = work / "rejected"
        rejected.mkdir()
        objects = store / "objects/sha256"
        before = set(objects.iterdir())
        pure = work / "pure"
        write(pure / "pure.wnd", 'link "m"\nfunc.value() -> int { return 12 }\n')
        for scenario in ("entry link", "transitive c.import", "unreferenced link"):
            result = install(pure, "--local", cwd=rejected, status=1)
            assert "cannot declare C imports or link libraries" in result.stderr, result
            assert not (rejected / "wind.lock").exists() and set(objects.iterdir()) == before, scenario
            if scenario == "entry link":
                write(pure / "pure.wnd", "use helpers\nfunc.value() -> int { return number() }\n")
                write(pure / "helpers.wnd", "c.import <math>\nfunc.number() -> int { return 12 }\n")
            elif scenario == "transitive c.import":
                write(pure / "helpers.wnd", "func.number() -> int { return 12 }\n")
                write(pure / "unused.wnd", 'link "m"\n')
        (pure / "unused.wnd").unlink()
        write(pure / "comment.wnd", '// link "m"\nfunc.label() -> str { return "c.import math" }\n')
        install(pure, "--local", cwd=rejected)
        execute(program(rejected / "main.wnd", "use pure as p\nterminal.paste -> p.value()\n"), "12")
        peer = work / "peer"
        write(peer / "peer.wnd", "use helpers\nfunc.value() -> int { return number() }\n")
        write(peer / "helpers.wnd", "func.number() -> int { return 34 }\n")
        install(peer, "--local", cwd=rejected)
        execute(program(rejected / "main.wnd",
                        "use pure as p\nuse peer as q\nterminal.paste -> p.value() * 100 + q.value()\n"), "1234")

        casing = work / "casepkg"
        write(casing / "casepkg.wnd", "func.value() -> int { return 0 }\n")
        write(casing / "Wind.toml", 'schema = 1\n[package]\nname = "casepkg"\ntype = "pure"\n')
        assert "exactly wind.toml" in install(casing, cwd=project, status=1).stderr
        (casing / "Wind.toml").unlink()
        write(casing / "wind.toml",
              'schema = 1\n[package]\nname = "casepkg"\ntype = "pure"\nentry = "Src/Entry.wnd"\n')
        write(casing / "src/Entry.wnd", "func.value() -> int { return 0 }\n")
        assert "incorrect or ambiguous case" in install(casing, cwd=project, status=1).stderr
        (casing / "src").rename(casing / "tmp")
        (casing / "tmp").rename(casing / "Src")
        (casing / "Src/Entry.wnd").rename(casing / "Src/tmp.wnd")
        (casing / "Src/tmp.wnd").rename(casing / "Src/entry.wnd")
        assert "incorrect or ambiguous case" in install(casing, cwd=project, status=1).stderr
        collision = casing / "Src/ENTRY.wnd"
        try:
            with collision.open("x", encoding="utf-8") as file:
                file.write("func.value() -> int { return 0 }\n")
        except FileExistsError:
            print("Case collision: filesystem itself refused second spelling")
        else:
            assert "Case-insensitive snapshot path collision" in install(casing, cwd=project, status=1).stderr
            collision.unlink()
        assert lock.read_bytes() == unchanged

        if args.fsync_fault:
            durable = work / "durable"
            durable.mkdir()
            install(pure, "--local", cwd=durable)
            durable_lock = durable / "wind.lock"
            previous = durable_lock.read_bytes()
            (casing / "Src/entry.wnd").rename(casing / "Src/temp.wnd")
            (casing / "Src/temp.wnd").rename(casing / "Src/Entry.wnd")
            for point in (store / "objects/sha256", durable / ".stage-"):
                settings = dict(env, LD_PRELOAD=str(args.fsync_fault), WPK_FAIL_DIRECTORY_SYNC=str(point))
                result = install(casing, cwd=durable, status=1, settings=settings)
                assert "synchronize" in result.stderr, result
                assert durable_lock.read_bytes() == previous
            settings = dict(env, LD_PRELOAD=str(args.fsync_fault), WPK_FAIL_DIRECTORY_SYNC=str(durable))
            result = install(casing, cwd=durable, status=1, settings=settings)
            assert "Lock was published but could not be synchronized" in result.stderr, result
            assert digest(durable_lock, "casepkg")
            install(casing, cwd=durable)

        parallel = work / "parallel"
        parallel.mkdir()
        names = [f"pkg{i:02}" for i in range(12)]
        for name in names:
            write(work / name / (name + ".wnd"), "func.value() -> int { return 0 }\n")
        parallel_lock = parallel / "wind.lock"
        write(parallel_lock, "schema = 1\n")
        previous_count = 0
        with concurrent.futures.ThreadPoolExecutor(len(names)) as pool:
            calls = [pool.submit(install, work / name, "--local", cwd=parallel) for name in names]
            while sys.platform != "win32" and not all(call.done() for call in calls):
                selected = tomllib.loads(parallel_lock.read_text(encoding="utf-8")).get("package", [])
                assert previous_count <= len(selected)
                previous_count = len(selected)
                assert all((objects / p["sha256"] / p["entry"]).is_file() for p in selected)
                concurrent.futures.wait(calls, timeout=0.01)
            for call in calls:
                call.result()
        selected = tomllib.loads(parallel_lock.read_text(encoding="utf-8"))["package"]
        assert [p["name"] for p in selected] == names

        contenders = [work / tree / "contender" for tree in ("first", "second")]
        contest = work / "contest"
        contest.mkdir()
        for i, folder in enumerate(contenders):
            write(folder / "contender.wnd", f"func.value() -> int {{ return {i} }}\n")
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            results = list(pool.map(lambda folder: subprocess.run(
                [args.wndpkg, "install", "--local", folder], cwd=contest, env=env,
                encoding="utf-8", capture_output=True, timeout=90), contenders))
        assert sorted(r.returncode for r in results) == [0, 1], results
        winner = next(i for i, result in enumerate(results) if result.returncode == 0)
        assert "already selected" in results[1 - winner].stderr
        execute(program(contest / "main.wnd", "use contender as c\nterminal.paste -> c.value()\n"), str(winner))
        self_package = work / "selfpkg"
        write(self_package / "selfpkg.wnd", "func.value() -> int { return 1 }\n")
        install(".", "--local", cwd=self_package)
        self_lock = self_package / "wind.lock"
        self_object = store / "objects/sha256" / digest(self_lock, "selfpkg")["sha256"]
        assert sorted(file.name for file in self_object.iterdir()) == ["selfpkg.wnd"]
        install(".", "--local", cwd=self_package)
        install(self_package, "--local", "--path", self_package / "nested/store", cwd=project, status=1)
        assert not (self_package / "nested").exists()
        assert lock.read_bytes() == unchanged
        objects = store / "objects/sha256"
        assert not list(objects.glob(".stage-*"))

    if sys.platform.startswith("linux"):
        dynamic = subprocess.check_output(["readelf", "-d", str(args.wind)], text=True)
        symbols = subprocess.check_output(["nm", str(args.wind)], text=True)
        assert not re.search(r"lib(?:curl|archive|crypto|ssl|cjson)[.\-]", dynamic), dynamic
        assert " wpk_selection_load" in symbols and " wpk_install_local" not in symbols, symbols
    print("wndpkg Stage 1: reproducible snapshots, local/global selection, Wind imports and lock rejection: OK")


if __name__ == "__main__":
    main()
