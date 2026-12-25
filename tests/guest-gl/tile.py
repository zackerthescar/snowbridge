#!/usr/bin/env python3
"""tile.py OUT X0,Y0,X1,Y1 SCALE IN... : crop the same rectangle from each screenshot and stack them vertically."""
import sys
from PIL import Image
out, box, scale, files = sys.argv[1], tuple(map(int, sys.argv[2].split(","))), float(sys.argv[3]), sys.argv[4:]
crops = [Image.open(f).convert("RGB").crop(box) for f in files]
w, h = crops[0].size
m = Image.new("RGB", (w, h * len(crops)))
for i, c in enumerate(crops):
    m.paste(c, (0, h * i))
m.resize((int(w * scale), int(h * len(crops) * scale))).save(out)
