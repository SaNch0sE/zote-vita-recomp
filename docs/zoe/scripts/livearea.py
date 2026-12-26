#!/usr/bin/env python3
"""Makes tree/vita/zoe/livearea/*.png (8-bit palette, as the LiveArea wants them) from livearea.c. Needs cc and Pillow."""
import io
import os
import subprocess
import sys
import tempfile

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
sys.path.insert(0, ROOT)
from ps2rc_vita import package  # noqa: E402

OUT = os.path.join(ROOT, "tree", "vita", "zoe", "livearea")
os.makedirs(OUT, exist_ok=True)
with tempfile.TemporaryDirectory() as tmp:
    exe = os.path.join(tmp, "livearea")
    subprocess.check_call(["cc", "-O2", "-o", exe, os.path.join(HERE, "livearea.c")])
    for slot in package.SIZES:
        im = Image.open(io.BytesIO(subprocess.check_output([exe, slot]))).convert("RGB")
        im = im.quantize(256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
        pal = (im.getpalette() + [0] * 768)[:768]
        path = os.path.join(OUT, slot + ".png")
        package.png8(path, im.width, im.height, [tuple(pal[i:i + 3]) for i in range(0, 768, 3)], im.tobytes())
        package.check_png(path, slot)
        print("%s: %dx%d, %d bytes" % (slot, im.width, im.height, os.path.getsize(path)))
