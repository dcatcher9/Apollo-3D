"""Two checkpoints on a labelled test (overlay_recall layout), each at its own dev-98% cutoff: the frames
where A covers the label most and B least, side by side (picture | A's protection | B's protection; label
pixels missed are red), with the per-frame coverages. Says what one model protects that the other misses.

Usage: (model env) python -I pair_diff.py <test-dir> <kind> <out.jpg> <A ckpt,curve> <B ckpt,curve> [N]
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) not in (6, 7):
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

from model import Mask  # noqa: E402

root, kind, out = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
specs = [sys.argv[4].split(','), sys.argv[5].split(',')]
N = int(sys.argv[6]) if len(sys.argv) > 6 else 6
dev = torch.device('cuda')
items = [r for r in json.loads((root / 'index.json').read_text()) if r['kind'] == kind]
preds = []
for ckpt, curve in specs:
    c = json.loads(Path(curve).read_text())['curve']
    dv = np.array([r['dev'] for r in c])
    k = np.argsort(dv)
    cut = int(round(float(np.interp(98, dv[k], np.array([r['cut'] for r in c])[k]))))
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
    ps = []
    for r in items:
        im = np.asarray(Image.open(root / kind / f"{r['n']:04d}.png").convert('RGB'))
        with torch.no_grad():
            ps.append(np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0]) >= cut)
    preds.append(ps)
    del m
rows = []
for j, r in enumerate(items):
    lab = np.asarray(Image.open(root / kind / f"{r['n']:04d}_label.png")) > 127
    a, b = preds[0][j][lab].mean(), preds[1][j][lab].mean()
    rows.append((a - b, j, a, b, lab))
rows.sort(key=lambda x: -x[0])
tiles = []
for d, j, a, b, lab in rows[:N]:
    r = items[j]
    im = np.asarray(Image.open(root / kind / f"{r['n']:04d}.png").convert('RGB'))
    views = [im]
    for p in (preds[0][j], preds[1][j]):
        v = im.copy()
        v[p] = (v[p] * .3 + np.array([40, 235, 40]) * .7).astype(np.uint8)
        miss = lab & ~p
        v[miss] = (v[miss] * .2 + np.array([255, 30, 30]) * .8).astype(np.uint8)
        views.append(v)
    t = Image.fromarray(np.concatenate(views, 1))
    t.thumbnail((1500, 230))
    c = Image.new('RGB', (1500, 245), (20, 20, 20))
    c.paste(t, (0, 15))
    ImageDraw.Draw(c).text((4, 2), f"{r.get('frame', r['n'])}: A {100 * a:.0f}%  B {100 * b:.0f}%", fill=(255, 255, 0))
    tiles.append(np.asarray(c))
Image.fromarray(np.concatenate(tiles, 0)).save(out, quality=85)
print('mean A %.1f%%  B %.1f%%' % (100 * np.mean([x[2] for x in rows]), 100 * np.mean([x[3] for x in rows])))
