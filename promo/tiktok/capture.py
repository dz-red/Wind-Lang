import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parent
wind = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root.parents[1] / "wind"
env = dict(os.environ, LC_ALL="C", NO_COLOR="1")

with TemporaryDirectory(prefix="wind-carousel-") as scratch:
    for name in ("square.wnd", "demo.wnd"):
        shutil.copyfile(root / "examples" / name, Path(scratch) / name)
    good = subprocess.run([wind, "-s", "square.wnd"], cwd=scratch, env=env,
                          text=True, capture_output=True, check=True)
    if not good.stdout.strip():
        raise SystemExit("Программа не вывела результат")
    bad = subprocess.run([wind, "--check", "--diag=learn", "demo.wnd"],
                         cwd=scratch, env=env, text=True, capture_output=True)
    if bad.returncode != 1 or "EXPLANATION" not in bad.stderr or "SUGGESTIONS" not in bad.stderr:
        raise SystemExit(f"Expected learning diagnostic: {bad.stderr}")

data = {
    "code": (root / "examples/square.wnd").read_text().rstrip("\n"),
    "result": good.stdout.strip(),
    "diagnostic": bad.stderr.rstrip("\n"),
}
(root / "captures.js").write_text("window.windCaptures = " + json.dumps(data, ensure_ascii=False, indent=2) + ";\n",
                                 encoding="utf-8")
