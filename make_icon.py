#!/usr/bin/env python3
"""The launcher icon: an engine lamp with a pulse in it, white on transparent, 140x140.  make_icon.py data/icon.png"""
import sys

from PIL import Image, ImageDraw

S = 560
im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(im)
W, w = (255, 255, 255, 255), 24
body = [(150, 180), (330, 180), (380, 235), (430, 235), (430, 200), (490, 200), (490, 400), (430, 400), (430, 360), (395, 360), (345, 430), (185, 430), (130, 370), (130, 330)]
d.line(body + [(130, 200), (150, 180), (170, 180)], fill=W, width=w, joint="curve")
d.line([(240, 180), (240, 130)], fill=W, width=w)
d.line([(180, 125), (300, 125)], fill=W, width=w)
d.line([(130, 290), (70, 290)], fill=W, width=w)
d.line([(70, 220), (70, 360)], fill=W, width=w)
d.line([(175, 310), (225, 310), (255, 245), (295, 370), (325, 310), (385, 310)], fill=W, width=20, joint="curve")
im.resize((140, 140), Image.LANCZOS).save(sys.argv[1])
