#!/usr/bin/env python3
"""crops.py <out dir> <ppm>...: 600 small PPM and PGM files: random crops of the given pictures, noise and flat areas of odd sizes."""
import os, random, sys
def read(p):
    b = open(p, 'rb').read(); f = b.split(None, 4)
    return int(f[1]), int(f[2]), b[-int(f[1]) * int(f[2]) * 3:]
random.seed(1); out = sys.argv[1]; os.makedirs(out, exist_ok=True); src = [read(p) for p in sys.argv[2:]]
for i in range(600):
    w, h = random.choice([1, 7, 8, 9, 16, 17, 33, 64, random.randint(1, 260)]), random.choice([1, 8, 15, 16, 31, 64, random.randint(1, 200)])
    if i % 3: # a crop, sometimes with the contrast stretched
        W, H, d = random.choice(src); w = min(w, W); h = min(h, H); x = random.randint(0, W - w); y = random.randint(0, H - h)
        p = b''.join(d[3 * ((y + r) * W + x):3 * ((y + r) * W + x + w)] for r in range(h))
        if i % 9 == 1: p = bytes(max(0, min(255, (v - 128) * 6 + 128)) for v in p)
    elif i % 2: p = random.randbytes(3 * w * h)
    else: a, b = random.randrange(256), random.randrange(256); p = bytes(random.choice((a, b)) if random.random() < .05 else a for _ in range(3 * w * h))
    grey = i % 4 == 0
    open(f'{out}/{i:03d}.' + ('pgm' if grey else 'ppm'), 'wb').write(b'P%d\n%d %d\n255\n' % (5 if grey else 6, w, h) + (p[::3] if grey else p))
