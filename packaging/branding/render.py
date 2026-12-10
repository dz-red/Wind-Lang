#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import sys
from pathlib import Path
from PIL import Image, ImageDraw

root = Path(__file__).resolve().parents[2]
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
logo = Image.open(root / 'logos/wind_1024x1024.png').convert('RGBA')
logo = logo.crop(logo.getbbox())
dark = '#092825'
teal = '#00a991'


def badge(size, background, width):
    canvas = Image.new('RGBA', size, background)
    emblem = logo.copy()
    emblem.thumbnail((width, width), Image.Resampling.LANCZOS)
    canvas.alpha_composite(emblem, ((size[0] - emblem.width) // 2, (size[1] - emblem.height) // 2))
    return canvas


badge((256, 256), (0, 0, 0, 0), 224).save(out / 'wind.ico', sizes=[(i, i) for i in (16, 24, 32, 48, 64, 128, 256)])
sidebar = badge((164, 314), dark, 124)
draw = ImageDraw.Draw(sidebar)
draw.rectangle((0, 303, 163, 313), fill=teal)
sidebar.convert('RGB').save(out / 'wizard.bmp')
badge((55, 55), '#ffffff', 43).convert('RGB').save(out / 'wizard-small.bmp')
