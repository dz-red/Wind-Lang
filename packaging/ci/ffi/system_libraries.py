#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Install and run the Wind examples against Linux system libraries."""
import argparse
import errno
import fcntl
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import pty
import select
import shutil
import struct
import subprocess
import tempfile
import termios
from threading import Thread
import time


EXAMPLES = Path(__file__).resolve().parents[3] / "examples/ffi/system-libraries"
EXPECTED = {
    "sdl2": b"SDL2 0 true true 1 0",
    "ncursesw": b"ncursesw 80 24 0 0 0 0",
    "sqlite3": b"SQLite3 0 1 0 0\nSQL rows 101 0 0 101 0 100 42 101 0 0 0",
    "curl": b"libcurl 0 true true\nHTTP 200 4 402",
    "openssl": b"OpenSSL 1 72 1",
    "zlib": b"zlib 16 0 16 0 0 0 123456789 -1 42",
    "libuv": b"libuv 0 0 0 3 6",
}
UNSUPPORTED = {
    "sdl2": ("SDL_PollEvent", "argument 1"),
    "sqlite3": ("sqlite3_exec", "argument 3"),
    "curl": ("curl_easy_setopt", "variadic functions"),
    "zlib": ("compress2", "argument 2"),
    "libuv": ("uv_walk", "argument 2"),
}


def check_conflicting_owner(root, project, options, env):
    duplicate = root / "alternatecurses"
    duplicate.mkdir()
    (duplicate / "wind.toml").write_text('''schema = 2
[package]
name = "alternatecurses"
type = "native"
[native]
schema = 1
mode = "clang"
headers = ["ncursesw/curses.h"]
resources = [{name="screen", c_name="WINDOW", create="init", close="close"}]
functions = [{name="init", symbol="initscr"}, {name="close", symbol="delwin"}]
[[native.providers]]
kind = "system"
target = "x86_64-linux-gnu"
capability = "ncursesw"
''')
    lock = project / "wind.lock"
    saved = lock.read_bytes()
    rejected = subprocess.run([options.wndpkg, "install", "--offline", "--local", duplicate],
                              cwd=project, env=env, timeout=120, capture_output=True, text=True)
    if rejected.returncode != 1 or "Conflicting C symbol 'initscr'" not in rejected.stderr:
        raise AssertionError(rejected)
    if lock.read_bytes() != saved:
        raise AssertionError("Conflicting resource ownership changed wind.lock")


class WindResponse(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/wind":
            self.send_error(404)
            return
        body = b"Wind"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


def run_http(app, project, env):
    with ThreadingHTTPServer(("127.0.0.1", 0), WindResponse) as server:
        (project / "wind-http-url.txt").write_text(f"http://127.0.0.1:{server.server_port}/wind")
        worker = Thread(target=server.serve_forever)
        worker.start()
        try:
            return subprocess.check_output([app], cwd=project, env=env, timeout=30)
        finally:
            server.shutdown()
            worker.join()


def run_terminal(app, cwd, env):
    master, slave = pty.openpty()
    try:
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
        with subprocess.Popen([app], cwd=cwd, env=env, stdin=slave, stdout=slave, stderr=slave) as child:
            os.close(slave)
            slave = None
            chunks = []
            deadline = time.monotonic() + 30
            try:
                while time.monotonic() < deadline and select.select(
                    [master], [], [], max(0, deadline - time.monotonic())
                )[0]:
                    try:
                        chunk = os.read(master, 8192)
                    except OSError as error:
                        if error.errno != errno.EIO:
                            raise
                        break
                    if not chunk:
                        break
                    chunks.append(chunk)
                data = b"".join(chunks)
                if child.wait(timeout=1):
                    raise AssertionError(data)
                return data
            finally:
                if child.poll() is None:
                    child.kill()
    finally:
        os.close(master)
        if slave is not None:
            os.close(slave)


def verify(root, name, options):
    project = root / name
    project.mkdir()
    env = dict(os.environ, HOME=str(root), WNDPKG_STORE=str(root / "store"), WGC_STRESS="1",
               LC_ALL="C.UTF-8", TERM="xterm-256color")
    if name == "sdl2":
        env["SDL_VIDEODRIVER"] = "x11"
    package = root / "packages" / name
    shutil.copytree(EXAMPLES / name, package)
    shutil.copy2(EXAMPLES / f"{name}.wnd", project / "main.wnd")
    subprocess.run([options.wndpkg, "install", "--offline", "--local", package],
                   cwd=project, env=env, timeout=120, check=True)
    subprocess.run(["unshare", "--user", "--map-root-user", "--net",
                    options.wind, "build", f"--cc={options.cc}", f"--{options.gc}", "main.wnd"],
                   cwd=project, env=env, timeout=120, check=True)
    app = project / "app"
    if name == "ncursesw":
        output = run_terminal(app, project, env)
        if "Wind Ж".encode() not in output:
            raise AssertionError(output)
    elif name == "curl":
        output = run_http(app, project, env)
    else:
        output = subprocess.check_output([app], cwd=project, env=env, timeout=30)
    if EXPECTED[name] not in output:
        raise AssertionError((name, EXPECTED[name], output))
    if name == "ncursesw":
        check_conflicting_owner(root, project, options, env)
    if name in UNSUPPORTED:
        symbol, diagnostic = UNSUPPORTED[name]
        manifest = package / "wind.toml"
        item = '{name="unsupported", symbol="' + symbol + '"},'
        manifest.write_text(manifest.read_text().replace("functions = [", f"functions = [\n  {item}", 1))
        lock = project / "wind.lock"
        saved = lock.read_bytes()
        rejected = subprocess.run([options.wndpkg, "install", "--offline", "--local", package],
                                  cwd=project, env=env, timeout=120, capture_output=True, text=True)
        if rejected.returncode != 1 or symbol not in rejected.stderr or diagnostic not in rejected.stderr:
            raise AssertionError(rejected)
        if lock.read_bytes() != saved:
            raise AssertionError("Rejected package changed wind.lock")
    print(f"{name}: {options.cc}/{options.gc} OK", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wind", type=lambda p: Path(p).resolve())
    parser.add_argument("wndpkg", type=lambda p: Path(p).resolve())
    parser.add_argument("--cc", choices=("gcc", "clang"), default="gcc")
    parser.add_argument("--gc", choices=("wgc", "boehm"), default="wgc")
    parser.add_argument("--library", action="append", choices=EXPECTED)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wind-ffi-system-") as work:
        for name in options.library or EXPECTED:
            verify(Path(work), name, options)


if __name__ == "__main__":
    main()
