#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise WindFetch's glibc packages and isolated adapter with fixed inputs."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3] / "examples/WindFetch"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("wind", type=lambda s: Path(s).resolve())
parser.add_argument("wndpkg", type=lambda s: Path(s).resolve())
parser.add_argument("--cc", default="gcc")
parser.add_argument("--boehm", action="store_true")
args = parser.parse_args()

with tempfile.TemporaryDirectory(prefix="wind fetch ") as tmp:
    work = Path(tmp)
    env = dict(os.environ, HOME=tmp, WNDPKG_STORE=str(work / "store"), WGC_STRESS="1")

    def run(*cmd, status=0):
        p = subprocess.run(cmd, cwd=work, env=env, capture_output=True, text=True, timeout=60)
        assert p.returncode == status, p
        return p

    for package in ("fetchio", "fetchcmd", "fetchsys", "native"):
        run(args.wndpkg, "install", "--local", "--offline", root / package)
    (work / "db/pkg").mkdir(parents=True)
    (work / "db/pkg/desc").write_text("A")
    src = work / "main.wnd"
    imports = "use fetchio\nuse fetchcmd\nuse fetchsys\nuse fetchnative\n"
    src.write_text(imports + '''var f = fetchio.fopen("db/pkg/desc", "r")
fetchio.putchar(fetchio.fgetc(f))
console.print(fetchio.fgetc(f))
console.print(fetchio.ferror(f))
console.print(fetchio.fclose(f))
var p = fetchcmd.popen("printf B; exit 7", "r")
fetchio.putchar(fetchcmd.fgetc(p))
console.print(fetchcmd.fgetc(p))
console.print(fetchcmd.ferror(p))
console.print(fetchcmd.pclose(p))
console.print(fetchsys.threads() > 0)
console.print(fetchnative.packages("db"))
console.print(fetchnative.packages("missing"))
str.disk = fetchnative.disk("/")
console.print(fetchnative.disk("missing"))
console.print(disk != "unknown")
''')
    cmd = (args.wind, "run", "--cc=" + args.cc, "--boehm" if args.boehm else "--wgc", src)
    result = run(*cmd)
    assert result.stdout == "A-1\n0\n0\nB-1\n0\n1792\ntrue\n1\n-1\nunknown\ntrue\n", result
    src.write_text(imports + 'var f = fetchio.fopen("missing", "r")\n')
    assert "constructor returned NULL" in run(*cmd, status=1).stderr
    src.write_text(imports + 'var f = fetchio.fopen("db/pkg/desc", "r")\nfetchcmd.fgetc(f)\n')
    assert "pipe" in run(args.wind, "check", src, status=1).stderr
    print("WindFetch: file, pipe, EOF, close status, resource identity, threads, packages and disk OK")
