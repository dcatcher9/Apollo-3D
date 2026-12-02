"""Where model A protects text-free test frames that model B leaves alone (owner, 1 December 2026: where does
rcF27's extra false protection come from): each model at its own dev-98% cutoff over the test groups given,
per frame the protected pixels of each; the frames with the largest A - B, side by side (picture | A green |
B green), and the per-group sums.

Usage: (model env, FP_NEW=1) python -I fp_diff.py <out.jpg> <A ckpt,curve> <B ckpt,curve> <group>... [--n N]
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) < 5:
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

import test_fp_sets  # noqa: E402
from model import Mask  # noqa: E402

args = sys.argv[1:]
N = 12
if '--n' in args:
    N = int(args[args.index('--n') + 1])
    args = args[:args.index('--n')]
out, specs, groups = args[0], [args[1].split(','), args[2].split(',')], args[3:]
dev = torch.device('cuda')
frames = [(g, f) for g in groups for f in test_fp_sets.SETS[g]]
masks = []
for ckpt, curve in specs:
    c = json.loads(Path(curve).read_text())['curve']
    dv = np.array([r['dev'] for r in c])
    k = np.argsort(dv)
    cut = int(round(float(np.interp(98, dv[k], np.array([r['cut'] for r in c])[k]))))
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
    ms = []
    for g, f in frames:
        im = np.asarray(Image.open(f).convert('RGB'))
        with torch.no_grad():
            z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0]) >= cut
        if g == 'simpleshow':  # its watermark corner, as curve.py leaves it out
            h, w = z.shape
            z[:int(h * .15), int(w * .7):] = False
        ms.append(z)
    masks.append(ms)
    del m
rows = []
sums = {}
for j, (g, f) in enumerate(frames):
    a, b = int(masks[0][j].sum()), int(masks[1][j].sum())
    s = sums.setdefault(g, [0, 0])
    s[0] += a
    s[1] += b
    rows.append((a - b, j, a, b))
for g, (a, b) in sums.items():
    print(f'{g:20s} A {a:9d} px  B {b:9d} px  A-B {a - b:9d}')
rows.sort(key=lambda r: -r[0])
tiles = []
for d, j, a, b in rows[:N]:
    g, f = frames[j]
    im = np.asarray(Image.open(f).convert('RGB'))
    views = [im]
    for ms in masks:
        v = im.copy()
        p = ms[j]
        v[p] = (v[p] * .3 + np.array([40, 235, 40]) * .7).astype(np.uint8)
        views.append(v)
    t = Image.fromarray(np.concatenate(views, 1))
    t.thumbnail((1500, 230))
    c = Image.new('RGB', (1500, 245), (20, 20, 20))
    c.paste(t, (0, 15))
    ImageDraw.Draw(c).text((4, 2), f'{g} {Path(f).name}: A {a} px  B {b} px', fill=(255, 255, 0))
    tiles.append(np.asarray(c))
Image.fromarray(np.concatenate(tiles, 0)).save(out, quality=82)
