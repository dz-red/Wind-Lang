#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import json
import os
import subprocess
import sys
from contextlib import chdir
from pathlib import Path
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
terminal.paste -> file.read("данные file.txt")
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
                    source="terminal.paste 42\n")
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
terminal.paste -> box.get()
''', encoding="utf-8")
    for gc in modes:
        Path("output_ast.c").unlink(missing_ok=True)
        assert run("run", f"--cc={cc}", gc, source).stdout.strip() == "Wind!"
        assert run("run", f"--cc={cc}", gc, "objects.wnd").stdout.strip() == "42"
        assert not Path("output_ast.c").exists()
    manifest.write_text(f"# tests\n{source}\n", encoding="utf-8")
    assert "1 passed, 0 failed" in run("test").stderr
    manifest.write_text(f"missing.wnd\n{source}\n", encoding="utf-8")
    assert "1 passed, 1 failed" in run("test", expected=1).stderr
    run(f"--cc={cc}", source)
    run("build", f"--cc={cc}", source)
    assert Path(app).is_file() and Path("output_ast.c").is_file()
    assert "Wind-Output-and-Runtime-Exception.txt" in Path("output_ast.c").read_text(encoding="utf-8")
    assert run("-s", f"--cc={cc}", source).stdout.strip() == "Wind!"

    Path("bindings").mkdir()
    Path("bindings/fixture.windbind").write_text(
        'header <stdlib.h>\nlink "m"\nfunc stop(int.code) -> void = exit\n', encoding="utf-8")
    Path("exit.wnd").write_text("c.import <fixture>\nfixture.stop(23)\n", encoding="utf-8")
    for gc in modes:
        run("run", f"--cc={cc}", gc, "exit.wnd", expected=23)
    manifest.write_text(f"exit.wnd\n{source}\n", encoding="utf-8")
    assert "1 passed, 1 failed" in run("test", expected=1).stderr

    flags = ["-shared", "-fPIC", "-o", "libwindprobe.so"]
    if windows:
        flags = ["-shared", "-o", "windprobe.dll", "-Wl,--out-implib,libwindprobe.dll.a"]
    elif sys.platform == "darwin":
        dylib = Path("libwindprobe.dylib").resolve()
        flags = ["-dynamiclib", "-Xlinker", "-install_name", "-Xlinker", str(dylib), "-o", str(dylib)]
    Path("windprobe.h").write_text("int wind_probe(int);\n", encoding="utf-8")
    Path("windprobe.c").write_text("int wind_probe(int value) { return value + 1; }\n", encoding="utf-8")
    subprocess.run([cc, *flags, "windprobe.c"], check=True)
    Path("bindings/windprobe.windbind").write_text(
        'header <windprobe.h>\nlink "windprobe"\nfunc probe(int.value) -> int = wind_probe\n', encoding="utf-8")
    Path("shared.wnd").write_text("c.import <windprobe>\nterminal.paste -> windprobe.probe(41)\n", encoding="utf-8")
    native_env = os.environ.copy()
    work = str(Path.cwd())
    for key in ("CPATH", "LIBRARY_PATH", "PATH" if windows else "LD_LIBRARY_PATH"):
        os.environ[key] = work + (os.pathsep + native_env[key] if native_env.get(key) else "")
    try:
        for gc in modes:
            assert run("run", f"--cc={cc}", gc, "shared.wnd").stdout.strip() == "42"
    finally:
        for key in ("CPATH", "LIBRARY_PATH", "PATH" if windows else "LD_LIBRARY_PATH"):
            if key in native_env:
                os.environ[key] = native_env[key]
            else:
                os.environ.pop(key)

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
