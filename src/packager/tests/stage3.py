#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import hashlib
import http.server
import io
import json
import os
import shutil
import ssl
import subprocess
import tarfile
import threading
import time
import tomllib
import urllib.parse
import zipfile
from pathlib import Path
from tempfile import TemporaryDirectory


def snapshot(files):
    digest = hashlib.sha256(b"wndpkg-local-snapshot-v1\0")
    tree = {}
    for name, body in files.items():
        parts = name.split("/")
        directory = tree
        for part in parts[:-1]:
            directory = directory.setdefault(part, {})
        directory[parts[-1]] = body

    def visit(directory, prefix=""):
        for name, body in sorted(directory.items()):
            path = prefix + name
            key = path.encode("ascii")
            if isinstance(body, dict):
                digest.update(b"D" + len(key).to_bytes(2, "big") + key)
                visit(body, path + "/")
            else:
                digest.update(b"F" + len(key).to_bytes(2, "big") + key + hashlib.sha256(body).digest())

    visit(tree)
    return digest.hexdigest()


def git_backend(request, root):
    uri = urllib.parse.urlsplit(request.path)
    n = int(request.headers.get("Content-Length", "0"))
    env = dict(os.environ, GIT_PROJECT_ROOT=str(root), GIT_HTTP_EXPORT_ALL="1",
               PATH_INFO=uri.path.removeprefix("/git"), QUERY_STRING=uri.query,
               REQUEST_METHOD=request.command, CONTENT_TYPE=request.headers.get("Content-Type", ""),
               CONTENT_LENGTH=str(n), HTTP_GIT_PROTOCOL=request.headers.get("Git-Protocol", ""))
    response = subprocess.run(["git", "http-backend"], env=env, input=request.rfile.read(n),
                              capture_output=True, check=True, timeout=30).stdout
    header, separator, body = response.partition(b"\r\n\r\n")
    assert separator, response
    headers = [line.decode("ascii").split(": ", 1) for line in header.split(b"\r\n")]
    status = next((int(value.split()[0]) for name, value in headers if name.lower() == "status"), 200)
    request.send_response(status)
    for name, value in headers:
        if name.lower() not in ("status", "content-length"):
            request.send_header(name, value)
    request.send_header("Content-Length", str(len(body)))
    request.end_headers()
    request.wfile.write(body)


def main():
    parser = argparse.ArgumentParser(description="Exercise signed offline and HTTPS package delivery")
    parser.add_argument("wind", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("wndpkg", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--boehm", action="store_true")
    parser.add_argument("--isolate-offline", action="store_true", help="Run offline CLI commands in a network namespace")
    parser.add_argument("--native-build", action="store_true", help="Build a signed native source fixture using bubblewrap")
    options = parser.parse_args()
    with TemporaryDirectory(prefix="wndpkg stage3 ") as tmp:
        work = Path(tmp).resolve()
        public = work / "fixtures"
        public.mkdir()
        home, store, git_root = (work / name for name in ("home", "store", "git"))
        git_root.mkdir()
        requests = []

        class Handler(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *args, **kwargs):
                super().__init__(*args, directory=public, **kwargs)

            def log_message(self, *_):
                pass

            def do_GET(self):
                requests.append(self.path)
                if self.path.startswith("/git/"):
                    git_backend(self, git_root)
                else:
                    super().do_GET()

            def do_POST(self):
                requests.append(self.path)
                if self.path.startswith("/git/"):
                    git_backend(self, git_root)
                else:
                    self.send_error(404)

        def tool(*args, cwd=work):
            return subprocess.check_output(args, cwd=cwd, stderr=subprocess.PIPE, timeout=40)

        cert, tls_key = (work / name for name in ("cert.pem", "tls-key.pem"))
        tool("openssl", "req", "-x509", "-nodes", "-newkey", "rsa:2048", "-keyout", tls_key,
             "-out", cert, "-days", "1", "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1")

        def public_key(name):
            secret = work / (name + ".pem")
            tool("openssl", "genpkey", "-algorithm", "Ed25519", "-out", secret)
            raw = tool("openssl", "pkey", "-in", secret, "-pubout", "-outform", "DER")
            assert len(raw) == 44
            return secret, raw[-32:].hex()

        first, key = public_key("first")
        second, rotated = public_key("rotated")
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(cert, tls_key)
        server.socket = tls.wrap_socket(server.socket, server_side=True)
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        base = f"https://127.0.0.1:{server.server_port}"
        env = dict(os.environ, HOME=str(home), LOCALAPPDATA=str(home), WNDPKG_STORE=str(store),
                   XDG_CONFIG_HOME=str(home / "config"), WNDPKG_CA_FILE=str(cert), NO_PROXY="127.0.0.1", WGC_STRESS="1")

        def call(binary, *args, cwd=work, settings=env, code=0):
            command = [binary, *args]
            if options.isolate_offline and "--offline" in args:
                command = ["bwrap", "--unshare-net", "--ro-bind", "/", "/", "--bind", work, work,
                           "--dev", "/dev", "--proc", "/proc", "--setenv", "TMPDIR", str(work), "--chdir", cwd, *command]
            outcome = subprocess.run(command, cwd=cwd, env=settings, encoding="utf-8",
                                     capture_output=True, timeout=90)
            assert outcome.returncode == code, (args, outcome)
            return outcome

        def pkg(*args, **kwargs):
            return call(options.wndpkg, *args, **kwargs)

        def project(name):
            folder = work / name
            folder.mkdir()
            return folder

        def entry(name, source, depends=None, kind="tar", extra=None):
            filename = name + (".zip" if kind == "zip" else ".tar.gz")
            files = {f"{name}.wnd": source.encode("ascii")}
            archive = public / filename
            if kind == "zip":
                with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
                    for file, body in files.items():
                        z.writestr(file, body)
            else:
                with tarfile.open(archive, "w:gz") as t:
                    for file, body in files.items():
                        member = tarfile.TarInfo(file)
                        member.size = len(body)
                        t.addfile(member, io.BytesIO(body))
                    if extra:
                        extra(t)
            result = dict(name=name, version="1.0.0", entry=f"{name}.wnd", target="any",
                          archive=base + "/" + filename, sha256=hashlib.sha256(archive.read_bytes()).hexdigest(),
                          snapshot=snapshot(files))
            if depends:
                result["dependencies"] = depends
            return result

        def sign(index, items, generation, *, registry="fixture", secret=first, expires=None, tail=b""):
            folder = public / registry
            folder.mkdir(exist_ok=True)
            payload = json.dumps(dict(id=registry, schema=1, generation=str(generation),
                                      expires=str(expires if expires is not None else int(time.time()) + 600),
                                      packages=items), sort_keys=True, separators=(",", ":")).encode() + tail
            index.write_bytes(payload)
            tool("openssl", "pkeyutl", "-sign", "-rawin", "-inkey", secret, "-in", index, "-out", folder / "index.sig")
            return payload

        def run(folder, expected):
            collector = "--boehm" if options.boehm else "--wgc"
            result = call(options.wind, "run", collector, f"--cc={options.cc}", folder / "main.wnd", cwd=folder)
            assert result.stdout.strip() == expected, result

        def unusual(tar, name, kind, link=None):
            item = tarfile.TarInfo(name)
            item.type = kind
            if link:
                item.linkname = link
            if kind == tarfile.REGTYPE:
                item.size = 1
                tar.addfile(item, io.BytesIO(b"x"))
            else:
                tar.addfile(item)

        try:
            dep = entry("base", "func.value() -> int { return 7 }\n", kind="zip")
            app = entry("answer", "use base as b\nfunc.value() -> int { return b.value() }\n", {"base": "^1.0.0"})
            traversal = entry("traversal", "func.value() -> int { return 0 }\n",
                              extra=lambda t: unusual(t, "../escape.wnd", tarfile.REGTYPE))
            symlink = entry("linked", "func.value() -> int { return 0 }\n",
                            extra=lambda t: unusual(t, "alias.wnd", tarfile.SYMTYPE, "linked.wnd"))
            collision = entry("collision", "func.value() -> int { return 0 }\n", extra=lambda t: (
                unusual(t, "One/a", tarfile.REGTYPE), unusual(t, "one/b", tarfile.REGTYPE)))
            bad_hash = entry("badhash", "func.value() -> int { return 0 }\n")
            bad_hash["sha256"] = "0" * 64
            bad_snapshot = entry("badimage", "func.value() -> int { return 0 }\n")
            bad_snapshot["snapshot"] = "f" * 64
            unavailable = entry("unavailable", "func.value() -> int { return 0 }\n")
            unavailable["archive"] = base + "/missing.tar.gz"
            local = project("local")
            source = project("sample")
            manifest = b'schema = 1\n[package]\nname = "sample"\nversion = "1.0.0"\ntype = "pure"\n'
            body = b"func.value() -> int { return 42 }\n"
            (source / "wind.toml").write_bytes(manifest)
            (source / "sample.wnd").write_bytes(body)
            pkg("install", "--local", source, cwd=local)
            forged = dict(entry("sample", body.decode()), name="different",
                          snapshot=snapshot({"sample.wnd": body, "wind.toml": manifest}))

            items = [app, dep, traversal, symlink, collision, bad_hash, bad_snapshot, unavailable, forged]
            native = None
            if options.native_build:
                ready = project("signed_math")
                spec = work / "math.toml"
                spec.write_text('[native]\nschema=1\nheaders=["math.h"]\nmode="manual"\n'
                                'functions=[{name="root",symbol="sqrt",params=["double"],result="double"}]\n'
                                'providers=[{target="x86_64-linux-gnu",kind="system",capability="libm"}]\n')
                pkg("ffi", "generate", "--target", "x86_64-linux-gnu", "--spec", spec, cwd=ready)
                files = {file.name: file.read_bytes() for file in ready.iterdir()}
                archive = public / "signed_math.zip"
                with zipfile.ZipFile(archive, "w") as z:
                    for file, body in files.items():
                        z.writestr(file, body)
                items.append(dict(name=ready.name, version="1.0.0", target="ffi",
                                  archive=base + "/" + archive.name, snapshot=snapshot(files),
                                  sha256=hashlib.sha256(archive.read_bytes()).hexdigest()))
                name = "signed_native"
                archive = public / (name + ".tar.gz")
                files = {
                    "wind.toml": (
                        f'schema = 2\n[package]\nname = "{name}"\nversion = "1.0.0"\ntype = "native"\n'
                        '[build]\nsystem = "make"\noutput = "libscaled.a"\n'
                        '[native]\nschema=1\nmode="manual"\nheaders=["scaled.h"]\n'
                        'functions=[{name="scale",symbol="scale",params=["int"],result="int"}]\n'
                        'providers=[{target="x86_64-linux-gnu",kind="source"}]\n'
                    ).encode(),
                    "include/scaled.h": b"int scale(int value);\n",
                    "scaled.c": b"int scale(int value) { return value * 2; }\n",
                    "Makefile": b"all:\n\t$(CC) -c /source/scaled.c -o scaled.o\n\tar rcs libscaled.a scaled.o\n",
                }
                with tarfile.open(archive, "w:gz") as tar:
                    for file, body in files.items():
                        member = tarfile.TarInfo(file)
                        member.size = len(body)
                        tar.addfile(member, io.BytesIO(body))
                native = dict(name=name, version="1.0.0", target="native",
                              build=dict(system="make", output="libscaled.a"), archive=base + "/" + archive.name,
                              sha256=hashlib.sha256(archive.read_bytes()).hexdigest(), snapshot=snapshot(files))
                items.append(native)
            index = public / "fixture/index.json"
            original = sign(index, items, 4)
            pkg("registry", "add", "fixture", base + "/fixture", key, "4")
            pkg("sync", "fixture", settings=dict(env, WNDPKG_CA_FILE=""), code=1)
            pkg("sync", "fixture", "--dry-run")
            sign(index, items, 3)
            err = pkg("sync", "fixture", code=1).stderr
            assert "rollback" in err, err
            original = sign(index, items, 4)
            index.write_bytes(original + b" ")
            assert "signature" in pkg("sync", "fixture", code=1).stderr
            index.write_bytes(original)
            pkg("sync", "fixture")
            assert "fixture/answer@1.0.0" in pkg("search", "ans", "--registry", "fixture").stdout
            assert app["snapshot"] in pkg("info", "answer", "--registry", "fixture").stdout
            if native:
                consumer = project("prepared-consumer")
                (consumer / "main.wnd").write_text("take root from signed_math\nconsole.print(root(1764.0))\n")
                pkg("install", "--local", "--registry", "fixture", ready.name, cwd=consumer)
                run(consumer, "42")
                pkg("install", "--offline", "--local", "--registry", "fixture", ready.name, cwd=consumer)
                pkg("uninstall", "--local", ready.name, cwd=consumer)
                pkg("install", "--offline", "--local", "--registry", "fixture", ready.name, cwd=consumer)
                run(consumer, "42")
                compiled = project("compiled-native")
                pkg("install", "--local", "--registry", "fixture", native["name"], cwd=compiled)
                lock_content = (compiled / "wind.lock").read_bytes()
                installed = tomllib.loads(lock_content.decode())["package"][0]
                assert installed["build"]["source"] == native["snapshot"]
                assert installed["sha256"] != native["snapshot"]
                (compiled / "main.wnd").write_text(
                    "use signed_native\nconsole.print(signed_native.scale(21))\n", encoding="utf-8")
                run(compiled, "42")
                shutil.rmtree(store / "objects" / "sha256" / installed["sha256"])
                seen = len(requests)
                pkg("install", "--local", "--offline", "--registry", "fixture", native["name"], cwd=compiled)
                assert len(requests) == seen and (compiled / "wind.lock").read_bytes() == lock_content
                run(compiled, "42")

            signed_state = (store / "registries/fixture/trust").read_bytes()
            sign(index, items, 5)
            index.write_bytes(index.read_bytes().replace(b'{"expires"', b'{"schema":1,"expires"', 1))
            tool("openssl", "pkeyutl", "-sign", "-rawin", "-inkey", first, "-in", index, "-out", public / "fixture/index.sig")
            assert "Invalid or ambiguous" in pkg("sync", "fixture", code=1).stderr
            sign(index, items, 4, tail=b"\n")
            assert "same generation" in pkg("sync", "fixture", code=1).stderr
            sign(index, [dict(p, snapshot="1" * 64) if p is app else p for p in items], 5)
            assert "published" in pkg("sync", "fixture", code=1).stderr
            assert (store / "registries/fixture/trust").read_bytes() == signed_state

            one = project("one")
            lock = one / "wind.lock"
            n = len(requests)
            pkg("--local", "--dry-run", "install", "--registry", "fixture", "answer", cwd=one)
            pkg("--local", "--dry-run", "--offline", "install", "--registry", "fixture", "answer", cwd=one, code=1)
            pkg("--local", "--offline", "install", "--registry", "fixture", "answer", cwd=one, code=1)
            assert len(requests) == n and not lock.exists()
            pkg("install", "--local", "--registry", "fixture", "answer", cwd=one)
            plan = tomllib.loads(lock.read_text(encoding="utf-8"))
            assert plan["roots"] == {"answer": "registry:fixture:latest"}
            assert {p["source"] for p in plan["package"]} == {
                f'registry:fixture:sha256:{x["sha256"]}' for x in (app, dep)}
            (one / "main.wnd").write_text("use answer as a\nconsole.print(a.value())\n", encoding="utf-8")
            run(one, "7")
            active = lock.read_bytes()
            for name, diagnostic in (("traversal", "Unsafe"), ("linked", "Unsafe"), ("collision", "Unsafe"),
                                     ("badhash", "archive SHA-256"), ("badimage", "snapshot SHA-256"),
                                     ("unavailable", "HTTPS request failed"), ("different", "manifest conflicts")):
                failed = pkg("install", name, "--registry", "fixture", cwd=one, code=1)
                assert diagnostic in failed.stderr and lock.read_bytes() == active, failed
            assert not (work / "escape.wnd").exists()
            assert not (store / "downloads/sha256" / bad_hash["sha256"]).exists()

            sign(index, items, 5, secret=second)
            assert "signature" in pkg("sync", "fixture", code=1).stderr
            pkg("registry", "rotate", "fixture", rotated, "3", "--confirm-key-rotation", code=1)
            pkg("registry", "rotate", "fixture", rotated, "4", code=1)
            pkg("registry", "rotate", "fixture", rotated, "4", "--confirm-key-rotation")
            pkg("sync", "fixture")

            other = public / "other/index.json"
            good_hash = dict(bad_hash, sha256=hashlib.sha256((public / "badhash.tar.gz").read_bytes()).hexdigest())
            sign(other, [app, dict(app, version="1.1.0"), dep, good_hash], 1, registry="other", secret=second)
            pkg("registry", "add", "other", base + "/other", rotated, "1")
            pkg("sync", "other")
            two = project("two")
            pkg("install", "--local", "--registry", "other", "answer", cwd=two)
            assert "registry:other:sha256:" in (two / "wind.lock").read_text()
            other_lock = tomllib.loads((two / "wind.lock").read_text())
            assert next(p for p in other_lock["package"] if p["name"] == "answer")["version"] == "1.1.0"
            assert "SHA-256 mismatch" in pkg("install", "badhash", "--registry", "fixture", cwd=two, code=1).stderr
            other_state = (store / "registries/other/trust").read_bytes()
            pkg("registry", "disable", "other")
            assert "disabled" in pkg("registry", "list").stdout
            assert "disabled" in pkg("sync", "other", code=1).stderr
            pkg("registry", "enable", "other")
            assert (store / "registries/other/trust").read_bytes() == other_state

            repo = project("repository")
            tool("git", "init", "-q", cwd=repo)
            (repo / "gitpkg.wnd").write_text("func.value() -> int { return 23 }\n", encoding="utf-8")
            (repo / "wind.toml").write_text('schema = 1\n[package]\nname = "gitpkg"\nversion = "1.0.0"\ntype = "pure"\n')
            tool("git", "add", ".", cwd=repo)
            tool("git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid", "commit", "-qm", "test fixture", cwd=repo)
            oid = tool("git", "rev-parse", "HEAD", cwd=repo).decode().strip()
            tool("git", "clone", "-q", "--bare", repo, git_root / "fixture.git")
            git_spec = base + "/git/fixture.git#" + oid
            pkg("install", "--offline", git_spec, cwd=one, code=1)
            pkg("install", base + "/git/fixture.git#main", cwd=one, code=1)
            pkg("install", git_spec, cwd=one)
            assert "git:" + git_spec in lock.read_text()
            before = len(requests)
            pkg("install", "--offline", git_spec, cwd=two)
            assert before == len(requests)
            (one / "main.wnd").write_text("use gitpkg as g\nconsole.print(g.value())\n")
            run(one, "23")
            (repo / ".gitmodules").write_text("# submodules are unsupported for delivery\n")
            tool("git", "add", ".", cwd=repo)
            tool("git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid", "commit", "-qm", "test submodules", cwd=repo)
            disallowed = tool("git", "rev-parse", "HEAD", cwd=repo).decode().strip()
            tool("git", "clone", "-q", "--bare", repo, git_root / "rejected.git")
            fresh = project("git-rejected")
            rejected = pkg("install", "--local", base + "/git/rejected.git#" + disallowed, cwd=fresh, code=1)
            assert "submodule" in rejected.stderr and not (fresh / "wind.lock").exists()

            (repo / ".gitmodules").unlink()
            (repo / ".gitattributes").write_text("gitpkg.wnd export-ignore\n")
            tool("git", "add", "-A", cwd=repo)
            tool("git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid", "commit", "-qm", "test altered export", cwd=repo)
            altered = tool("git", "rev-parse", "HEAD", cwd=repo).decode().strip()
            tool("git", "clone", "-q", "--bare", repo, git_root / "altered.git")
            rejected = pkg("install", "--local", base + "/git/altered.git#" + altered, cwd=fresh, code=1)
            assert "exact committed files" in rejected.stderr and not (fresh / "wind.lock").exists()

            expires = int(time.time()) + 3
            sign(index, items, 6, secret=second, expires=expires)
            pkg("sync", "fixture")
            time.sleep(max(0, expires + 0.1 - time.time()))
            three = project("three")
            before = len(requests)
            pkg("install", "--offline", "--local", "--registry", "fixture", "answer", cwd=three, code=1)
            shutil.rmtree(store / "objects" / "sha256" / app["snapshot"])
            pkg("install", "--offline", "--registry", "fixture", "answer", cwd=one)
            assert len(requests) == before
            (one / "main.wnd").write_text("use answer as a\nconsole.print(a.value())\n")
            run(one, "7")
            cached = store / "downloads" / "sha256" / app["sha256"]
            pkg("clean", "--offline", "--dry-run", cwd=one)
            assert cached.exists()
            pkg("clean", "--offline", cwd=one)
            assert not cached.exists()
            run(one, "7")
        finally:
            server.shutdown()
            server.server_close()
            worker.join()
    print("wndpkg Stage 3: local HTTPS, signatures, rollback, archives, pinned Git and offline cache: OK")


if __name__ == "__main__":
    main()
