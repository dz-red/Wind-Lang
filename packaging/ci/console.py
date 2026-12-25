#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Hosted console regression suite; no package manager or C interface is required."""
import argparse
import os
from pathlib import Path
import select
import shutil
import subprocess as sp
import tempfile


def verify(work, options):
    wind = work / "wind"
    shutil.copy2(options.wind, wind)
    shutil.copytree(options.wind.parent / "runtime", work / "runtime")
    env = dict(os.environ, HOME=str(work), WGC_STRESS="1", PATH="/usr/bin:/bin", TERM="xterm")
    if options.sanitize:
        wrapper = work / options.cc
        wrapper.write_text(f'#!/bin/sh\nexec /usr/bin/{options.cc} -fsanitize=address,undefined '
                           '-fno-sanitize-recover=all -fno-omit-frame-pointer -no-pie "$@"\n')
        wrapper.chmod(0o700)
        env["PATH"] = str(work) + ":" + env["PATH"]
    app = work / "app"

    def build(source, error=None):
        (work / "test.wnd").write_text(source + "\n")
        args = ["check"] if error else ["build", "--cc=" + options.cc, "--boehm" if options.boehm else "--wgc"]
        r = sp.run([wind, *args, "test.wnd"], cwd=work, env=env, capture_output=True, text=True, timeout=90)
        assert r.returncode == int(bool(error)) and (not error or error in r.stderr), (source, r)
        assert "Sanitizer:" not in r.stderr and "runtime error:" not in r.stderr

    def run(data, expected, err=b"", **kwargs):
        r = sp.run([app], input=data, env=env, cwd=work, capture_output=True, timeout=30, **kwargs)
        assert r.returncode == 0 and r.stdout == expected and r.stderr == err, (r.returncode, r.stdout[:200], r.stderr[:500])

    build('''console.clear()
console.write("100% ")
console.write(true)
console.print(false)
console.print()
console.print(-42)
console.print(1.25)
i32.x = -32
u32.y = 4294967295
u8.z = 255
console.print(x)
console.print(y)
console.print(z)
console.error("ошибка")
console.error(z)
console.flush()''')
    run(b"", b"100% truefalse\n\n-42\n1.25\n-32\n4294967295\n255\n", "ошибка\n255\n".encode())
    if os.name == "posix":
        import pty
        master, slave = pty.openpty()
        try:
            for term, ansi in [("xterm", True), ("dumb", False)]:
                sp.run([app], stdout=slave, stderr=sp.PIPE, env=dict(env, TERM=term), check=True, timeout=10)
                assert select.select([master], [], [], 3)[0]
                assert os.read(master, 4096).startswith(b"\033[2J\033[H") == ansi
        finally:
            os.close(slave)
            os.close(master)
    build('''console.write("ready")
console.flush()
str.a = console.input()
str.b = console.input("имя: ")
str.c = console.input()
str.d = console.input()
console.print("${a}|${b}|${c}|${d}")
try { console.input() } catch e { console.error(e) }''')
    with sp.Popen([app], cwd=work, env=env, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE) as child:
        for prompt in (b"ready", "имя: ".encode()):
            assert select.select([child.stdout], [], [], 5)[0], "prompt was not flushed"
            assert child.stdout.read(len(prompt)) == prompt
            if prompt == b"ready":
                child.stdin.write(b"\r\n")
                child.stdin.flush()
        long = b"x" * 1048577
        out, err = child.communicate("Ветер 🌿\r\n".encode() + long + b"\nlast", timeout=30)
        assert child.returncode == 0 and out == "|Ветер 🌿|".encode() + long + b"|last\n", (out[:80], err[:500])
        assert err == b"console.input: end of file\n", err
    build('''repeat 3 {
    try { console.print(console.input()) } catch e { console.error(e) }
}''')
    run(b"bad\0input\n\nok\r", b"\nok\r\n", b"console.input: embedded NUL\n")
    run(b"", b"", b"console.input: end of file\n" * 3)
    if os.name == "posix":
        fd = os.open(work, os.O_RDONLY)
        try:
            run(None, b"", b"console.input: read failed\n" * 3, stdin=fd)
        finally:
            os.close(fd)
    build('''func.greet(str.name) -> str {
    return "Привет, ${name}!"
}
str.name = console.input("Ввод: ")
str.result = greet(name)
console.print(result)
console.print(result.len)
console.print(name.len)''')
    pumpkins = "🎃" * 5
    run((pumpkins + "\n").encode(), f"Ввод: Привет, {pumpkins}!\n35\n20\n".encode())
    build('''func.read() -> str { return console.input() }
str.saved = read()
console.print(int(console.input()) + 1)
console.print(frac(console.input()) + 0.5)
try { console.print(int(console.input())) } catch e { console.print(e) }
repeat 500 {
    str.tmp = console.input()
    str.extra = "${tmp}${saved}"
}
console.print(saved)''')
    run(b"saved\n41\n2.25\nbad\n" + b"temp\n"*500,
        b"42\n2.75\ninvalid or out-of-range integer string\nsaved\n")
    for expr in ("print(1, 2)", "write()", "input(1)", "input(\"\", \"\")", "error()", "clear(1)", "flush(1)", "bad()"):
        build("console." + expr, "console")
    build("int.n = console.input()", "found `str`")
    build("int.list.values = [1]\nconsole.print(values)", "printable scalar")
    build("console.print(console.flush())", "printable scalar")
    build("terminal" + ".paste -> 1", "W1002")
    for expr in ('print(1)', 'write(1)', 'input()', 'error(1)', 'flush()', 'clear()'):
        build("target freestanding\nexport func.test() -> i32 { console." + expr + "\nreturn 0 }",
              "console requires the hosted target")
    print("console: scalars, pipes, TTY, EOF, errors, GC, conversions and diagnostics OK")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("wind", type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("--cc", choices=["gcc", "clang"], default="gcc")
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--sanitize", action="store_true")
    with tempfile.TemporaryDirectory(prefix="wind console ") as tmp:
        verify(Path(tmp), parser.parse_args())
