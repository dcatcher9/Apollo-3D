"""Smoke test of the balanced sampler (MASK_QUOTA): the shares over the first N items, seconds per item,
and a contact sheet of items (picture | protected green, not-protected text orange, logo blue).

Usage: (training env + MASK_QUOTA=...) python -I quota_preview.py <out.jpg> [N] [seed]
"""
import collections
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) not in (2, 3, 4):
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
from PIL import Image  # noqa: E402

import full_synth as fs  # noqa: E402

out = Path(sys.argv[1])
N = int(sys.argv[2]) if len(sys.argv) > 2 else 60
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 27
ds = fs.Pictures(6, seed=seed)
cnt = collections.Counter()
tiles, t0 = [], time.time()
for i in range(N):
    d, r = fs._slot(fs.DOMAIN_SLOTS, seed, i, 51), fs._slot(fs.RECIPE_SLOTS, seed, i, 52)
    s = fs._slot(fs.SHAPE_SLOTS, seed, i // 6, 50)
    cnt['domain ' + d] += 1
    cnt['recipe ' + r] += 1
    cnt['shape ' + s] += 1
    item = ds[i]
    rgb, a, kind, t = item[:4]
    lg = item[-1]
    if len(tiles) < 24:
        show = rgb.copy()
        prot = (a.astype(np.int16) - t >= 38) | (lg >= 38)
        show[prot] = (show[prot] * .3 + np.array([40, 235, 40]) * .7).astype(np.uint8)
        show[t >= 38] = (show[t >= 38] * .3 + np.array([255, 160, 40]) * .7).astype(np.uint8)
        side = Image.fromarray(np.concatenate([rgb, show], 1))
        side.thumbnail((640, 300))
        c = Image.new('RGB', (640, 320), (20, 20, 20))
        c.paste(side, (0, 20))
        from PIL import ImageDraw
        ImageDraw.Draw(c).text((4, 3), f'{i} {d} {r} {rgb.shape[1]}x{rgb.shape[0]}', fill=(255, 255, 0))
        tiles.append(np.asarray(c))
dt = (time.time() - t0) / N
for k in sorted(cnt):
    print(f'{k:20s} {cnt[k]:4d}  {100 * cnt[k] / (N if not k.startswith("shape") else N):5.1f}%')
print(f'{dt:.2f} s per item')
Image.fromarray(np.concatenate([np.concatenate(tiles[r:r + 3], 1) for r in range(0, len(tiles) - 2, 3)], 0)).save(out, quality=85)
