#!/usr/bin/env python3
"""sheet.py <run dir> <out prefix>: the screenshots of a run, eight on a sheet, to look at (needs Pillow)."""
import glob
import sys

from PIL import Image

f = sorted(glob.glob(sys.argv[1] + "/[0-9]*.png"))
for part in range(0, len(f), 8):
    im = Image.new("RGB", (1930, 1920))
    for i, p in enumerate(f[part:part + 8]):
        im.paste(Image.open(p).convert("RGB").resize((955, 468)), ((i % 2) * 965, (i // 2) * 480))
    im.save(f"{sys.argv[2]}{part // 8}.png")
