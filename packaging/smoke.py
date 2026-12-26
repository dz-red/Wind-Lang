#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import json
import os
import subprocess
import sys
from contextlib import chdir
from pathlib import Path
from shutil import copy2, copytree
from tempfile import TemporaryDirectory

wind = Path(sys.argv[1]).resolve(strict=True)
cc = sys.argv[2]
modes = sys.argv[3:]
windows = os.name == "nt"
app = "app.exe" if windows else "app"
version = (Path(__file__).resolve().parents[1] / "VERSION").read_text().strip()


def run(*args, expected=0, source=None):
    raw = subprocess.run([wind, *args], input=source, encoding="utf-8",
                         errors="replace", capture_output=True, timeout=60)
    assert raw.returncode == expected, (args, raw.returncode, raw.stdout, raw.stderr)
    return raw


with TemporaryDirectory(prefix="wind work ") as temp, chdir(temp):
    source = "проба with spaces.wnd"
    Path(source).write_text('''file.write("данные file.txt", "Wind")
file.append("данные file.txt", "!")
console.print(file.read("данные file.txt"))
''', encoding="utf-8")
    assert run("--version").stdout.strip() == f"Wind {version}"
    assert "Usage:" in run("--help").stdout
    assert run("ast", source).stdout == run("--ast", source).stdout
    assert "unknown command" in run("buid", expected=1).stderr
    run("run", source, "another.wnd", expected=1)
    run("build", "--check", source, expected=1)
    run("build", "--wgc", "--boehm", source, expected=1)
    run("check", "--cc=wind-no-such-compiler", source)
    for mode in ("check", "--check"):
        check = run(mode, "--stdin", "--diag-json", source, expected=1,
                    source="console.print(42\n")
        diagnostic, = map(json.loads, check.stderr.splitlines())
        assert not check.stdout and diagnostic["code"] == "W1002" and diagnostic["file"] == source
    assert not Path(app).exists() and not Path("output_ast.c").exists()
    run("build", "--cc=wind-no-such-compiler", source, expected=1)
    run("test", expected=1)
    manifest = Path("Windtests")
    manifest.write_text("# no tests\n", encoding="utf-8")
    run("test", expected=1)
    Path("objects.wnd").write_text('''interface.Measure { func.get() -> int }
class.Box : Measure {
    int.n
    constructor(int.n) { self.n = n }
    func.get() -> int { return self.n }
}
Measure.box = Box(42)
console.print(box.get())
''', encoding="utf-8")
    Path("seed.wnd").write_text('''global int.digit = 1
func.mark(int.next) -> int {
    digit = digit * 10 + next
    return digit
}
''', encoding="utf-8")
    for arm, digit in (("left", 2), ("right", 3)):
        Path(f"{arm}.wnd").write_text(f"use seed as s\nglobal int.value = s.mark({digit})\n", encoding="utf-8")
    leaves = [f"leaf{i}" for i in range(20)]
    for leaf in leaves:
        Path(f"{leaf}.wnd").write_text("// No declarations\n", encoding="utf-8")
    imports = "use left as l\n" + "".join(f"use {leaf}\n" for leaf in leaves)
    Path("order.wnd").write_text(imports + '''use right as r
use seed as s
global int.last = s.mark(4)
console.print(l.value)
console.print(r.value)
console.print(last)
''', encoding="utf-8")
    for gc in modes:
        Path("output_ast.c").unlink(missing_ok=True)
        assert run("run", f"--cc={cc}", gc, source).stdout.strip() == "Wind!"
        assert run("run", f"--cc={cc}", gc, "objects.wnd").stdout.strip() == "42"
        assert run("run", f"--cc={cc}", gc, "order.wnd").stdout.splitlines() == ["12", "123", "1234"]
        assert not Path("output_ast.c").exists()
    manifest.write_text(f"# tests\n{source}\n", encoding="utf-8")
    assert "1 passed, 0 failed" in run("test").stderr
    manifest.write_text(f"missing.wnd\n{source}\n", encoding="utf-8")
    assert "1 passed, 1 failed" in run("test", expected=1).stderr
    run(f"--cc={cc}", source)
    run("build", f"--cc={cc}", source)
    assert Path(app).is_file() and Path("output_ast.c").is_file()
    emitted = Path("output_ast.c").read_text(encoding="utf-8")
    assert "Wind-Output-and-Runtime-Exception.txt" in emitted
    assert "#include <windows.h>" not in emitted and "#include <winsock2.h>" not in emitted
    if windows:
        runtime = next(path for path in (wind.parent / "../share/wind/runtime", wind.parent / "runtime")
                       if (path / "hosted.c").is_file())
        local = Path("modified runtime")
        local.mkdir()
        copy2(wind, local / wind.name)
        copytree(runtime, local / "runtime")
        with (local / "runtime" / "hosted.c").open("a", encoding="utf-8") as file:
            file.write("\n#error WIND_RUNTIME_CHANGED\n")
        fallback = subprocess.run([local.resolve() / wind.name, "build", f"--cc={cc}", source],
                                  encoding="utf-8", errors="replace", capture_output=True, timeout=60)
        assert fallback.returncode == 1 and "WIND_RUNTIME_CHANGED" in fallback.stderr, fallback
    assert run("-s", f"--cc={cc}", source).stdout.strip() == "Wind!"

    Path("exit.wnd").write_text("return 23\n", encoding="utf-8")
    for gc in modes:
        run("run", f"--cc={cc}", gc, "exit.wnd", expected=23)
    manifest.write_text(f"exit.wnd\n{source}\n", encoding="utf-8")
    assert "1 passed, 1 failed" in run("test", expected=1).stderr

    helper = Path("compiler with spaces" + (".exe" if windows else "")).resolve()
    Path("argv_probe.c").write_text(r'''
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <wchar.h>
#define TEXT(s) L##s
#define STR wchar_t
#define EQ(a, b) (!wcscmp(a,b))
#define OPEN _wfopen
#define MAIN wmain
#else
#include <sys/stat.h>
#define TEXT(s) s
#define STR char
#define EQ(a, b) (!strcmp(a,b))
#define OPEN fopen
#define MAIN main
#endif
int MAIN(int argc, STR **argv) {
    if (argc > 2 && EQ(argv[1], TEXT("-O2"))) {
        for (int i = 2; i + 1 < argc; i++) {
            if (!EQ(argv[i], TEXT("-o"))) continue;
            FILE *src = OPEN(argv[0], TEXT("rb"));
            FILE *dst = OPEN(argv[i + 1], TEXT("wb"));
            if (!src || !dst) return 2;
            int c;
            while ((c = fgetc(src)) != EOF) if (fputc(c, dst) == EOF) return 3;
            if (ferror(src) || fclose(dst)) return 4;
            fclose(src);
#ifndef _WIN32
            if (chmod(argv[i + 1], 0700)) return 5;
#endif
            return 0;
        }
        return 6;
    }
    return argc == 6 && EQ(argv[1], TEXT("")) && EQ(argv[2], TEXT("with space")) &&
           EQ(argv[3], TEXT("\"quote\"\\")) && EQ(argv[4], TEXT("--help")) &&
           EQ(argv[5], TEXT("\u0416")) ? 37 : 8;
}
''', encoding="utf-8")
    subprocess.run([cc, *(["-municode"] if windows else []), "argv_probe.c", "-o", helper], check=True)
    run("run", f"--cc={helper}", source, "--", "", "with space", '"quote"\\', "--help", "Ж", expected=37)

print("Wind distribution smoke: OK")
