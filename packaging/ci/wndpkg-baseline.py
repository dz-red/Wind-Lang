#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import os
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description="Check Wind module resolution and removed syntax")
    parser.add_argument("wind", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--boehm", action="store_true")
    args = parser.parse_args()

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
        write(module, "use middle as m\ntake number as local from leaf\nconsole.print(m.double() + local())\n")
        assert hosted(module) == "60"
        write(module, "use absent_wndpkg_baseline\n")
        diagnostic(module, "W3001", "absent_wndpkg_baseline.wnd")
        print("Source modules: use/take, alias, transitive entry-relative lookup and diagnostic: OK")

        for directory in (project / "bindings", xdg / "wind/bindings", home / ".local/share/wind/bindings"):
            write(directory / "decoy.windbind", "invalid")
        write(module, "use decoy\n")
        diagnostic(module, "W3001", "decoy.wnd")
        for removed in ('link "m"', 'c.import <decoy>'):
            write(module, removed + "\n")
            assert wind("check", module, status=1).stderr
        write(module, "int.link = 42\nconsole.print(link)\n")
        assert hosted(module) == "42"


if __name__ == "__main__":
    main()
