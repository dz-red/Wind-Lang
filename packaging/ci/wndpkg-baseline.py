#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description="Check legacy Wind import and binding compatibility")
    parser.add_argument("wind", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--skip-auto", action="store_true", help="omit the example requiring libclang and zlib")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[2]

    with TemporaryDirectory(prefix="wind import baseline ") as directory:
        work = Path(directory)
        project = work / "project"
        project.mkdir()
        home, xdg = work / "home", work / "xdg"
        env = dict(os.environ, HOME=str(home), XDG_DATA_HOME=str(xdg), WGC_STRESS="1")

        def write(path, text):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")

        def wind(*argv, status=0):
            run = subprocess.run([args.wind, *argv], cwd=work, env=env, encoding="utf-8",
                                 capture_output=True, timeout=90)
            if run.returncode != status:
                raise AssertionError((argv, status, run.returncode, run.stdout, run.stderr))
            return run

        def hosted(source):
            collector = "--boehm" if args.boehm else "--wgc"
            return wind("run", collector, f"--cc={args.cc}", source).stdout.strip()

        def diagnostic(source, code, message, *flags):
            err = wind("check", "--diag=learn", *flags, source, status=1).stderr
            assert code in err and message in err, err
            return err

        write(work / "leaf.wnd", "func.number() -> int { return 100 }\n")
        write(project / "leaf.wnd", "func.number() -> int { return 20 }\n")
        write(project / "middle.wnd", "use leaf as n\nfunc.double() -> int { return n.number() * 2 }\n")
        module = project / "modules.wnd"
        write(module, "use middle as m\ntake number as local from leaf\nterminal.paste -> m.double() + local()\n")
        assert hosted(module) == "60"
        write(module, "use absent_wndpkg_baseline\n")
        diagnostic(module, "W3001", "absent_wndpkg_baseline.wnd")
        print("Source modules: use/take, alias, transitive entry-relative lookup and diagnostic: OK")

        binding = "wndpkg_baseline_math"
        entry = project / "bindings.wnd"
        write(entry, f"c.import <{binding}>\nterminal.paste -> {binding}.value(20.25)\n")
        bind_name = f"{binding}.windbind"
        local_binding = project / "bindings" / bind_name
        xdg_binding = xdg / "wind/bindings" / bind_name
        home_binding = home / ".local/share/wind/bindings" / bind_name
        for path, symbol in ((local_binding, "sqrt"), (xdg_binding, "floor"), (home_binding, "ceil")):
            write(path, f'header <math.h>\nlink "m"\nfunc value(frac.x) -> frac = {symbol}\n')
        assert hosted(entry) == "4.5"
        write(local_binding, 'header <math.h>\nlink "lib/m"\n')
        diagnostic(entry, "W5002", bind_name)
        local_binding.unlink()
        if sys.platform == "win32":
            assert hosted(entry) == "21"
            home_binding.unlink()
            diagnostic(entry, "W5001", f"/usr/share/wind/bindings/{bind_name}")
            print("Explicit WindBind: local/HOME lookup, invalid local diagnostic, system path: OK")
        else:
            assert hosted(entry) == "20"
            xdg_binding.unlink()
            err = diagnostic(entry, "W5001", f"/usr/share/wind/bindings/{bind_name}")
            assert str(xdg_binding) in err and str(home_binding) not in err, err
            env["XDG_DATA_HOME"] = "relative-data"
            assert hosted(entry) == "21"
            print("Explicit WindBind: local/XDG/HOME lookup, invalid local diagnostic, system path: OK")

        freestanding = project / "freestanding.wnd"
        write(freestanding, f"target freestanding\nc.import <{binding}>\n")
        diagnostic(freestanding, "W6002", "requires the hosted target", "--target=x86_64-elf")
        print("Freestanding: c.import remains a Hosted-only feature: OK")

        if args.skip_auto:
            print("Automatic WindBind: skipped (--skip-auto)")
        else:
            output = hosted(repo / "examples/ffi/main.wnd")
            assert re.fullmatch(r"2\^8 = 256, zlib [0-9][^\n]*", output), output
            print(f"Automatic WindBind: {output}: OK")


if __name__ == "__main__":
    main()
