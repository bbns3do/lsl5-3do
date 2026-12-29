#!/usr/bin/env python3
"""Title card for the 3DO boot: tools/bbns_lsl5.png (320x240) -> data/BBNS.555
(raw big-endian RGB555, shown and faded by splash() in 3do/plat_3do.c)."""
import sys
import numpy as np
from PIL import Image
src = sys.argv[1] if len(sys.argv) > 1 else 'tools/bbns_lsl5.png'
dst = sys.argv[2] if len(sys.argv) > 2 else 'data/BBNS.555'
a = np.array(Image.open(src).convert('RGB').resize((320, 240))).astype(np.uint16)
v = ((a[..., 0] >> 3) << 10) | ((a[..., 1] >> 3) << 5) | (a[..., 2] >> 3)
open(dst, 'wb').write(v.astype('>u2').tobytes())
