# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import io
import json
import os
from pathlib import Path
import random
import subprocess
import sys
import tarfile
import tempfile
import tomllib
import zipfile


MANIFEST = b'schema=1\n[package]\nname="sample"\ntype="pure"\nversion="1.0.0"\n'
SOURCE = b"func.answer() -> int { return 42 }\n"


def mutate(rng, data):
    p = rng.randrange(len(data))
    n = rng.randrange(1, min(12, len(data) - p + 1))
    return data[:p] + rng.randbytes(rng.randrange(12)) + data[p + n:]


def run(wind, manager, root):
    store = root / "store"
    env = dict(os.environ, HOME=str(root), LOCALAPPDATA=str(root),
               XDG_CONFIG_HOME=str(root / "config"), WNDPKG_STORE=str(store))

    def command(tool, *args, status=None):
        p = subprocess.run([tool, *args], cwd=root, env=env, capture_output=True, timeout=180)
        assert p.returncode in (0, 1) and (status is None or p.returncode == status), (args, p)
        assert b"Sanitizer" not in p.stderr and b"runtime error:" not in p.stderr, (args, p)
        return p

    pkg = root / "sample"
    pkg.mkdir()
    manifest = pkg / "wind.toml"
    manifest.write_bytes(MANIFEST)
    (pkg / "sample.wnd").write_bytes(b"use helper as h\nfunc.answer() -> int { return h.number() }\n")
    (pkg / "helper.wnd").write_bytes(b"func.number() -> int { return 42 }\n")
    args = ("install", "--offline", "--local", pkg)
    command(manager, *args, status=0)
    lock = root / "wind.lock"
    saved = lock.read_bytes()
    digest = tomllib.loads(saved.decode())["package"][0]["sha256"]
    obj = store / "objects" / "sha256" / digest
    member = obj / "helper.wnd"
    program = root / "main.wnd"
    program.write_text("use sample as s\nconsole.print(s.answer())\n", encoding="utf-8")
    command(wind, "check", program, status=0)
    original = member.read_bytes()
    member.write_bytes(original.replace(b"42", b"43"))
    assert b"snapshot digest mismatch" in command(wind, "check", program, status=1).stderr
    command(manager, "doctor", "--local", status=1)
    command(manager, *args, status=1)
    assert lock.read_bytes() == saved and member.read_bytes() != original
    member.write_bytes(original)
    command(wind, "check", program, status=0)
    command(manager, "doctor", "--local", status=0)

    boundaries = (
        (b"depth=" + b"[" * 65 + b"0" + b"]" * 65 + b"\n", b"nesting limit"),
        ((b"x." * 65) + b"x=1\n", b"nesting limit"),
        (b"wide=[" + b"0," * 4097 + b"]\n", b"item limit"),
        (b"# \xf0\x80\x80\x80\n", b"invalid UTF-8"),
        (b'"name\\u0000"="sample"\n', b"illegal ucs code"),
    )
    for metadata, reason in boundaries:
        manifest.write_bytes(metadata + MANIFEST)
        assert reason in command(manager, *args, status=1).stderr
        assert lock.read_bytes() == saved

    for entry in ("wind.lock.guard/entry.wnd", "CONOUT$/entry.wnd", "d/" * 25 + "entry.wnd"):
        manifest.write_bytes(MANIFEST + f'entry="{entry}"\n'.encode())
        assert b"Invalid package entry" in command(manager, *args, status=1).stderr
        assert lock.read_bytes() == saved

    rng = random.Random(0x71D51A)
    for _ in range(72):
        manifest.write_bytes(mutate(rng, MANIFEST))
        command(manager, "install", "--dry-run", "--offline", "--local", pkg)
        assert lock.read_bytes() == saved
        lock.write_bytes(mutate(rng, saved))
        command(manager, "doctor", "--local")
        lock.write_bytes(saved)
    manifest.write_bytes(MANIFEST)

    archive = root / "sample.archive"

    def preview(data, status=None):
        archive.write_bytes(data)
        sha = hashlib.sha256(data).hexdigest()
        p = command(manager, "publish", archive, f"https://example.invalid/{sha}/sample", status=status)
        assert not list(root.glob(".stage-*"))
        if p.returncode == 0:
            return json.loads(p.stdout)["snapshot"]
        return None

    files = {"wind.toml": MANIFEST, "sample.wnd": SOURCE, "data/nested/payload.txt": b"data"}
    seeds = []
    for archive_kind in ("tar", "zip"):
        buf = io.BytesIO()
        if archive_kind == "zip":
            with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as z:
                for name, content in files.items():
                    z.writestr(name, content)
        else:
            with tarfile.open(fileobj=buf, mode="w:gz") as t:
                for name, content in files.items():
                    entry = tarfile.TarInfo(name)
                    entry.size = len(content)
                    t.addfile(entry, io.BytesIO(content))
                entry = tarfile.TarInfo("data/")
                entry.type = tarfile.DIRTYPE
                t.addfile(entry)
        seeds.append(buf.getvalue())
    assert preview(seeds[0], 0) == preview(seeds[1], 0)
    for _ in range(72):
        preview(mutate(rng, rng.choice(seeds)))

    if sys.platform.startswith("linux"):
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as z:
            for name, content in files.items():
                z.writestr(name, content)
            for i in range(780):
                subdirs = "/".join(f"d{part}" for part in range(22))
                z.writestr(f"a{i}/{subdirs}/file", b"")
        assert preview(buf.getvalue(), 1) is None

    print("Snapshot integrity, TOML limits and 216 seeded manifest/lock/archive mutations OK")


if __name__ == "__main__":
    wind, manager = (Path(p).resolve(strict=True) for p in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="wind hardening ") as tmp:
        run(wind, manager, Path(tmp).resolve())
