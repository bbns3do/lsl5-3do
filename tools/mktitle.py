#!/usr/bin/env python3
"""Make tools/bbns_lsl5.png from the KQ6 BBNS card (assets/BBNS_banner_kq6_4x.png,
a 4x nearest-neighbour upscale of 320x240): the "KING'S QUEST VI" line is
replaced by "LEISURE SUIT LARRY 5" in Cinzel 600 (assets/fonts), same place,
cap height and colour.  Then: python3 tools/mkbbns.py -> data/BBNS.555."""
import numpy as np
from PIL import Image, ImageDraw, ImageFont
src = Image.open('assets/BBNS_banner_kq6_4x.png').convert('RGB')
a = np.array(src.resize((320, 240), Image.NEAREST)).astype(np.float32)
y0, y1 = 194, 221                       # the old title's rows: blend the background over them
top, bot = a[y0 - 1, 30:290].copy(), a[y1, 30:290].copy()
for i, y in enumerate(range(y0, y1)):
    t = (i + 1) / (y1 - y0 + 1)
    a[y, 30:290] = top * (1 - t) + bot * t
S = 4
f = ImageFont.truetype('assets/fonts/cinzel-latin-600-normal.woff', 18 * S)
title = "LEISURE SUIT LARRY 5"
bb, cap = f.getbbox(title), f.getbbox("H")
mask = Image.new('L', (320 * S, 240 * S), 0)
ImageDraw.Draw(mask).text(((320 * S - (bb[2] - bb[0])) // 2 - bb[0], 200 * S - cap[1]), title, font=f, fill=255)
m = np.array(mask.resize((320, 240), Image.BOX)).astype(np.float32)[..., None] / 255
a = a * (1 - m) + np.array([232, 224, 204], np.float32) * m
Image.fromarray(a.clip(0, 255).astype(np.uint8)).save('tools/bbns_lsl5.png')
