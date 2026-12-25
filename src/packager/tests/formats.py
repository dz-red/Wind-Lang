# SPDX-License-Identifier: GPL-3.0-only
"""Offline format checks only. No target execution."""
from pathlib import Path
import subprocess
import sys
import tempfile

checker = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / "lib").mkdir()

    def run(*cmd, status=0):
        result = subprocess.run(cmd, cwd=root, timeout=30)
        assert result.returncode == status, (cmd, result.returncode)

    def verify(target, file):
        data = (root / file).read_bytes()
        run(checker, target, file)
        other = "x86_64-windows-ucrt" if "apple" in target else "aarch64-apple-darwin"
        run(checker, other, file, status=1)
        for n in (0, 7, 31, 128, len(data)//3):
            (root / file).write_bytes(data[:n])
            run(checker, target, file, status=1)
        (root / file).write_bytes(data)
        print(target, file, "OK")

    (root / "a.c").write_text("int scale(int n){return 2*n;}\n")
    for cpu in ("x86_64", "arm64"):
        target = ("aarch64" if cpu == "arm64" else cpu) + "-apple-darwin"
        run("clang", "-target", cpu + "-apple-macos13", "-c", "a.c", "-o", "a.o")
        run("llvm-ar", "--format=darwin", "rcs", "lib/a.a", "a.o")
        verify(target, "lib/a.a")
        (root / "lib/a.a").unlink()
        run("ld64.lld", "-arch", cpu, "-platform_version", "macos", "13", "13", "-dylib",
            "-adhoc_codesign", "-install_name", "@rpath/libscale.dylib", "a.o", "-o", "lib/libscale.dylib")
        verify(target, "lib/libscale.dylib")
    target = "x86_64-windows-ucrt"
    run("clang", "-target", "x86_64-w64-windows-gnu", "-c", "a.c", "-o", "a.obj")
    run("llvm-ar", "rcs", "lib/a.a", "a.obj")
    verify(target, "lib/a.a")
    (root / "sys.def").write_text("LIBRARY KERNEL32.dll\nEXPORTS\nGetCurrentProcessId\n")
    run("llvm-dlltool", "-m", "i386:x86-64", "-d", "sys.def", "-l", "sys.lib")
    (root / "b.c").write_text("__declspec(dllimport) unsigned GetCurrentProcessId(void);\n"
                              "int identity(void){return GetCurrentProcessId();}\n")
    run("clang", "-target", "x86_64-w64-windows-gnu", "-c", "b.c", "-o", "b.obj")
    run("lld-link", "/dll", "/noentry", "/nodefaultlib", "/export:identity",
        "/out:lib/libscale.dll", "b.obj", "sys.lib")
    verify(target, "lib/libscale.dll")
