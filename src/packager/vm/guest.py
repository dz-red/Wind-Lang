# SPDX-License-Identifier: GPL-3.0-only
"""Provision in the immutable guest image, never load from the package."""
import base64
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile


def check(condition):
    if not condition:
        raise SystemExit(1)


def emit(data):
    check(0 < len(data) <= 256 * 1024**2)
    print(base64.b64encode(data).decode("ascii"))


def main(job):
    settings = json.loads(Path(__file__).with_name("guest.json").read_text())
    windows = sys.platform == "win32"
    cpu = platform.machine().lower()
    check(cpu in ("amd64", "x86_64", "arm64", "aarch64"))
    arch = "aarch64" if cpu in ("aarch64", "arm64") else "x86_64"
    check(sys.platform in ("win32", "darwin") and
          job["target"] == arch + ("-windows-ucrt" if windows else "-apple-darwin"))
    source = Path(settings["source"])
    check(source.is_absolute() and Path(settings["cc"]).is_absolute())
    check(not os.access(settings["cc"], os.W_OK))
    check(all(Path(p).is_absolute() and not os.access(p, os.W_OK)
              for p in settings["path"].split(os.pathsep)))
    if windows:
        import ctypes
        check(not ctypes.windll.shell32.IsUserAnAdmin())
    else:
        check(os.geteuid() != 0 and not os.access(settings["sdk"], os.W_OK))
    if job["action"] == "doctor":
        emit(b"1")
        return
    check(source.is_dir())
    try:
        with (source / ".wind-write-probe").open("xb"):
            pass
    except OSError as e:
        check(e.errno in (13, 30))
    else:
        raise SystemExit(1)
    with tempfile.TemporaryDirectory() as work:
        env = dict(PATH=settings["path"], HOME=work, TEMP=work, TMP=work, TMPDIR=work,
                   CC=settings["cc"], LC_ALL="C", SOURCE_DATE_EPOCH="0")
        if windows:
            env["SystemRoot"] = os.environ["SystemRoot"]
        else:
            env["SDKROOT"] = settings["sdk"]
        def run(*cmd, cwd=work):
            return subprocess.check_output(cmd, cwd=cwd, env=env, timeout=100, stdin=subprocess.DEVNULL)

        if job["action"] == "build":
            if job["system"] == "make":
                run("make", "-f", source / "Makefile", "VPATH=" + source.as_posix(), "CC=" + settings["cc"])
            elif job["system"] == "cmake":
                run("cmake", "-S", source, "-B", work, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release")
                run("cmake", "--build", work)
            elif job["system"] == "meson":
                run("meson", "setup", work, source, "--buildtype=release")
                run("meson", "compile", "-C", work)
            else:
                raise SystemExit(1)
            names = [job["output"]]
            if names[0].endswith(".dll"):
                names.append(names[0] + ".a")
            for name in names:
                path = Path(work).resolve() / name
                check(path.resolve(strict=True) == path and path.is_relative_to(Path(work).resolve())
                      and path.is_file() and path.stat().st_nlink == 1 and path.stat().st_size <= 256 * 1024**2)
                if path.suffix == ".dylib":
                    run("/usr/bin/codesign", "--verify", "--strict", path)
                emit(path.read_bytes())
            return
        probe = source / job["probe"]
        args = job["args"]
        first, last = args.index("--libs"), args.index("--symbols")
        artifacts = [source / path for path in args[:first]]
        symbols = args[last+1:]
        if job["action"] == "reader":
            emit(run(settings["reader"], "package", probe.as_posix(), job["target"], *symbols, cwd=source))
            return
        check(job["action"] == "probe")
        cc = settings["cc"]
        for path in artifacts:
            if path.suffix == ".dylib":
                run("/usr/bin/codesign", "--verify", "--strict", path)
            if path.suffix == ".dll":
                archive = Path(str(path) + ".a")
                check(archive in artifacts)
                check(run("dlltool", "-I", archive).decode().strip() == path.name)
        run(cc, "-std=gnu11", "-Werror", "-fno-lto", "-I", source / "include", "-c", probe, "-o", "probe.o")
        refs = run("nm", "-u", "probe.o").decode().split()
        for symbol in symbols:
            check((symbol if windows else "_" + symbol) in refs or (windows and "__imp_" + symbol in refs))
        run(cc, "probe.o", "-o", "probe.exe", *(p for p in artifacts if p.suffix != ".dll"),
            *("-l" + name for name in args[first+1:last]))
        if windows:
            imports = run("objdump", "-p", "probe.exe").decode()
            for path in artifacts:
                if path.suffix != ".dll":
                    continue
                block = next((b for b in imports.split("DLL Name: ")[1:] if b.split()[0] == path.name), "")
                if not block:
                    continue
                exports = run("objdump", "-p", path).decode()
                names = set(re.findall(r"(?m)^\s*\[\s*\d+\]\s+(\w+)\s*$", exports))
                for symbol in symbols:
                    if symbol in block.split():
                        check(symbol in names)
        emit(b"1")


if __name__ == "__main__":
    main(json.loads(base64.urlsafe_b64decode(sys.argv[1])))
