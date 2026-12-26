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
    fault = dict(env, LD_PRELOAD=str(Path(sys.argv[2]).resolve()))
    for settings in (
        dict(fault, WIND_FAULT_INPUT=str(root / "second/second.wnd")),
        dict(fault, WIND_FAULT_STAGED_WRITE=str(root / "store/objects/sha256/.stage-")),
    ):
        assert b"copy or hash snapshot" in install("second", expected=1, settings=settings)
        assert lock.read_bytes() == previous
        run("doctor", "--recover")

    objects = root / "store/objects/sha256"
    if len(sys.argv) > 3:
        sync = dict(env, LD_PRELOAD=str(Path(sys.argv[3]).resolve()))
        for point in (objects / ".stage-", objects, root / "store/.stage-", client / ".stage-"):
            install("second", expected=-9, settings=dict(sync, WPK_KILL_DIRECTORY_SYNC=str(point)))
            assert lock.read_bytes() == previous
            run("doctor", "--recover")
            for directory in (objects, root / "store", client):
                assert not list(directory.glob(".stage-*"))

    for action, expected in [("space", 1), ("crash", 73)]:
        install("second", expected=expected, settings=dict(fault,
                WIND_FAULT_LOCK=str(lock), WIND_FAULT_ACTION=action))
        assert lock.read_bytes() == previous
        run("doctor", "--recover")
        assert lock.read_bytes() == previous
    if len(sys.argv) > 3:
        install("second", expected=-9, settings=dict(sync, WPK_KILL_DIRECTORY_SYNC=str(client)))
        assert b"second" in lock.read_bytes()
        run("doctor", "--recover")
    install("second")
    assert b"second" in lock.read_bytes()
    run("doctor")
    print("Read/short-write errors and interrupted publication: recovery and retry OK")
