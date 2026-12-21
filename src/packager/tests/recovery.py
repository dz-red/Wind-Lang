# SPDX-License-Identifier: GPL-3.0-only
import os
from pathlib import Path
import subprocess
import sys
import tempfile

manager = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    client = root / "client"
    client.mkdir()
    env = dict(os.environ, HOME=tmp, WNDPKG_STORE=str(root / "store"))

    def run(*args, expected=0, settings=env):
        p = subprocess.run([manager, *args], cwd=client, env=settings, capture_output=True, timeout=60)
        assert p.returncode == expected, p
        return p.stderr

    def install(name, **kwargs):
        package = root / name
        package.mkdir(exist_ok=True)
        (package / f"{name}.wnd").write_text("func.answer() -> int { return 42 }\n")
        return run("install", "--offline", "--local", package, **kwargs)

    install("first")
    lock = client / "wind.lock"
    previous = lock.read_bytes()
    for action, expected in [("space", 1), ("crash", 73)]:
        install("second", expected=expected, settings=dict(env, LD_PRELOAD=str(Path(sys.argv[2]).resolve()),
                WIND_FAULT_LOCK=str(lock), WIND_FAULT_ACTION=action))
        assert lock.read_bytes() == previous
        run("doctor", "--recover")
        assert lock.read_bytes() == previous
    install("second")
    assert b"second" in lock.read_bytes()
    run("doctor")
    print("ENOSPC and interrupted activation: lock preserved, recovery and retry OK")
