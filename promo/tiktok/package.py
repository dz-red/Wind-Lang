from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

from PIL import Image, ImageDraw, ImageFont

root = Path(__file__).resolve().parent
slides = sorted((root / "slides").glob("*.png"))
expected = ["01-cover", "02-about", "03-syntax", "04-compiler",
            "05-wgc", "06-diagnostics", "07-features", "08-goal"]
if [slide.stem for slide in slides] != expected:
    raise SystemExit("Ожидаются восемь слайдов в папке slides/")

tiles = 285, 507
left, top, gap = 41, 138, 22
sheet = Image.new("RGB", (left * 2 + tiles[0] * 4 + gap * 3,
                          top + tiles[1] * 2 + gap + 41), "#1c2024")
draw = ImageDraw.Draw(sheet)
title = ImageFont.truetype(str(root / "assets/inter.ttf"), 42)
title.set_variation_by_axes([20, 730])
small = ImageFont.truetype(str(root / "assets/jetbrains-mono.ttf"), 20)
draw.text((left, 31), "Wind / фотокарусель", fill="#f2f4f5", font=title)
draw.text((left, 90), "01–08  /  TikTok  /  1080 × 1920", fill="#29decc", font=small)

for i, path in enumerate(slides):
    with Image.open(path) as image:
        if image.size != (1080, 1920):
            raise SystemExit(f"Неверный размер: {path.name} {image.size}")
        thumb = image.convert("RGB").resize(tiles, Image.Resampling.LANCZOS)
    x = left + i % 4 * (tiles[0] + gap)
    y = top + i // 4 * (tiles[1] + gap)
    sheet.paste(thumb, (x, y))
    draw.rectangle((x - 1, y - 1, x + tiles[0], y + tiles[1]), outline="#353c43")

sheet.save(root / "preview.png", optimize=True)
with ZipFile(root / "wind-tiktok-slides.zip", "w", ZIP_DEFLATED, compresslevel=9) as archive:
    for slide in slides:
        archive.write(slide, slide.name)
