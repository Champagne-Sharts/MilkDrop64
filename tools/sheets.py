#!/usr/bin/env python3
"""contact sheets + stats for build/all/p<i>/ renders"""
import os, sys, glob
import numpy as np
from PIL import Image, ImageDraw
names = {}
for l in open('build/allnames.txt'):
    i, st, fl, nm = l.rstrip('\n').split('\t'); names[int(i)] = (int(st), int(fl), nm)
lo, hi = int(sys.argv[1]), int(sys.argv[2])
stats = []
thumbs = []
for i in range(lo, hi):
    fs = sorted(glob.glob('build/all/p%d/*.ppm' % i))
    if len(fs) < 3: thumbs.append((i, None)); continue
    a = np.asarray(Image.open(fs[1])).astype(float); b = np.asarray(Image.open(fs[2])).astype(float)
    lum = b.mean(2)
    stats.append((i, lum.mean(), (lum > 24).mean(), np.abs(a - b).mean(), (lum > 245).mean()))
    thumbs.append((i, Image.open(fs[2]).resize((160, 120))))
cols = 8
for s in range(0, len(thumbs), 48):
    chunk = thumbs[s:s + 48]
    S = Image.new('RGB', (160 * cols, 120 * 6), (40, 0, 0))
    d = ImageDraw.Draw(S)
    for k, (i, im) in enumerate(chunk):
        x, y = (k % cols) * 160, (k // cols) * 120
        if im: S.paste(im, (x, y))
        d.rectangle([x, y, x + 26, y + 10], fill=(0, 0, 0)); d.text((x + 2, y), str(i), fill=(255, 255, 0))
    S.save('build/sheet_%03d.png' % chunk[0][0])
with open('build/stats_%d_%d.txt' % (lo, hi), 'w') as f:
    for t in stats: f.write("%d\t%.1f\t%.3f\t%.2f\t%.3f\t%s\n" % (t + (names[t[0]][2],)))
print(len(stats))
