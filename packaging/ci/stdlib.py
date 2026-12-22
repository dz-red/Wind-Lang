#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("wind", type=lambda p: Path(p).resolve())
parser.add_argument("cc")
parser.add_argument("gc", choices=("wgc", "boehm"))
args = parser.parse_args()

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp).resolve()
    env = dict(os.environ, WNDPKG_STORE=str(root / "store"), WGC_STRESS="1")
    source = root / "main.wnd"
    source.write_text('''use math as m
console.print(m.clamp(45, 0, 42))
console.print(time.now() > 0)
int.n = random.int_below(17)
console.print(n >= 0 && n < 17)
console.print(strings.contains("wind language", "language"))
console.print(strings.slice("wind", 1, 2))
str.p = path.join("data", "hello.txt")
console.print(fs.mkdir("data"))
console.print(fs.is_dir("data"))
io.write_text(p, "abc")
io.append_text(p, "d")
console.print(io.read_text(p))
console.print(fs.exists(p))
console.print(path.basename(p))
console.print(fs.remove_file(p))
console.print(fs.exists(p))
console.print(strings.size(os.cwd()) > 0)
console.print(strings.size(os.platform()) > 0)
console.print(json.parse("{\\"answer\\":42}").get("answer").int())
console.print(terminal.is_tty())
console.print(thread.cpu_count() > 0)
thread.yield()
console.print(bytes.at("Wind", 0))
console.print(bytes.hex("Wind"))
''', encoding="utf-8")

    def run(*options):
        return subprocess.run([args.wind, *options, source], cwd=root, capture_output=True,
                              text=True, timeout=90, env=env)

    p = run("run", f"--cc={args.cc}", f"--{args.gc}")
    assert p.returncode == 0, p.stderr
    expected = ["42", "true", "true", "true", "in", "true", "true", "abcd", "true", "hello.txt",
                "true", "false", "true", "true", "42", "false", "true", "87", "57696e64"]
    assert p.stdout.splitlines() == expected, p.stdout
    for code in ('strings.slice("x", "bad", 1)', 'thread.cpu_count(1)'):
        source.write_text(f"console.print({code})\n")
        p = run("check")
        assert p.returncode == 1 and ("expects" in p.stderr or "expected" in p.stderr), p
    source.write_text('console.print(bytes.at("x", 1))\n')
    p = run("run", f"--cc={args.cc}", f"--{args.gc}")
    assert p.returncode != 0 and "out of bounds" in p.stderr, p
    source.write_text('target freestanding\nuse math as m\n')
    p = run("check", "--target=x86_64-elf")
    assert p.returncode != 0, p
    package = root / "answer"
    package.mkdir()
    (package / "answer.wnd").write_text("use math as m\nfunc.answer() -> int { return m.max(21, 42) }\n")
    manager = args.wind.with_name("wndpkg" + args.wind.suffix)
    p = subprocess.run([manager, "install", "--offline", "--local", package], cwd=root,
                       env=env, text=True, capture_output=True, timeout=90)
    assert p.returncode == 0, p.stderr
    source.write_text("use answer as a\nconsole.print(a.answer())\n")
    p = run("run", f"--cc={args.cc}", f"--{args.gc}")
    assert p.returncode == 0 and p.stdout.strip() == "42", p

print(f"Hosted stdlib: {args.cc}/{args.gc} OK")
