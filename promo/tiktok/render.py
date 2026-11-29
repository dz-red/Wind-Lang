import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from PIL import Image, ImageChops

root = Path(__file__).resolve().parent
names = ("01-cover", "02-about", "03-syntax", "04-compiler",
         "05-wgc", "06-diagnostics", "07-features", "08-goal")
width, height = 1080, 1920
output = root / "slides"
output.mkdir(exist_ok=True)

with TemporaryDirectory(prefix="wind-carousel-") as workdir:
    profile = Path(workdir) / "firefox"
    profile.mkdir()
    for i, name in enumerate(names, 1):
        png = Path(workdir) / f"{name}.png"
        subprocess.run([os.environ.get("FIREFOX", "firefox"), "--headless", "--no-remote",
                        "--profile", profile, "--screenshot", png, "--window-size",
                        f"{width},{height}", (root / "index.html").as_uri() + f"?slide={i}"],
                       check=True, timeout=30)
        with Image.open(png) as image:
            if image.size != (width, height):
                raise SystemExit(f"{name}: {image.size}")
            diff = ImageChops.difference(image.convert("RGB"), Image.new("RGB", image.size, "#121416"))
            bbox = diff.getbbox()
            if not bbox or bbox[0] < 78 or bbox[1] < 146 or bbox[2] > 924 or bbox[3] > 1534:
                raise SystemExit(f"{name}: выход за безопасную зону: {bbox}")
            if diff.crop((0, 1443, width, 1464)).getbbox():
                raise SystemExit(f"{name}: содержимое слишком близко к нижней навигации")
        (output / png.name).write_bytes(png.read_bytes())
        print(f"{png.name} — {width}×{height}", flush=True)
