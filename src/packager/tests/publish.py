# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

manager = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    archive = Path(tmp) / "answer.zip"
    for version in ["1.0.0", "invalid"]:
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("wind.toml", 'schema=1\n[package]\nname="answer"\ntype="pure"\n'
                       f'version="{version}"\n')
            z.writestr("answer.wnd", "func.number() -> int { return 42 }\n")
        sha = hashlib.sha256(archive.read_bytes()).hexdigest()
        for path in [sha, "latest"]:
            url = f"https://example.invalid/{path}/answer.zip"
            p = subprocess.run([manager, "publish", archive, url], cwd=tmp, capture_output=True, text=True)
            assert list(Path(tmp).iterdir()) == [archive]
            if path != sha or version == "invalid":
                assert p.returncode and not p.stdout, p
            else:
                assert not p.returncode, p
                data = json.loads(p.stdout)
                assert len(data.pop("snapshot")) == 64
                assert data == dict(name="answer", version=version, entry="answer.wnd", archive=url,
                                    sha256=sha, target="any", dependencies={})
    print("Offline publication preview OK")
