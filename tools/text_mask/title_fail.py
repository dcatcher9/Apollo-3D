"""Which overlay-test pictures of a kind a checkpoint fails: per picture the protected share of the label at
the model's dev-98% cut, the worst N on a sheet (picture | protection green, missed label red), and the
coverage by the label's height (small / medium / large thirds).

Usage: (model env) python -I title_fail.py <checkpoint> <curve.json> <overlay-test-dir> <kind> <out.jpg> [N]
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

ckpt, curve, root, kind, out = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4], sys.argv[5]
N = int(sys.argv[6]) if len(sys.argv) > 6 else 12
c = json.loads(curve.read_text())['curve']
dv = np.array([r['dev'] for r in c])
k = np.argsort(dv)
cut = int(round(float(np.interp(98, dv[k], np.array([r['cut'] for r in c])[k]))))
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
rows = []
for f in sorted((root / kind).glob('????.png')):
    im = np.asarray(Image.open(f).convert('RGB'))
    lab = np.asarray(Image.open(f.with_name(f.stem + '_label.png'))) > 127
    with torch.no_grad():
        z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0]) >= cut
    ys = np.nonzero(lab.any(1))[0]
    rows.append((float(z[lab].mean()), (ys.max() - ys.min() + 1) / im.shape[0], f, im, lab, z))
rows.sort(key=lambda r: r[0])
hs = np.array([r[1] for r in rows])
cov = np.array([r[0] for r in rows])
for lo, hi, name in ((0, 1 / 3, 'small'), (1 / 3, 2 / 3, 'medium'), (2 / 3, 1.01, 'large')):
    a, b = np.quantile(hs, lo), np.quantile(hs, min(hi, 1))
    sel = (hs >= a) & (hs <= b)
    print(f'{name:6s} label height {100 * a:4.1f}-{100 * b:4.1f}% of the picture: coverage {100 * cov[sel].mean():5.1f}%')
tiles = []
for cv, h, f, im, lab, z in rows[:N]:
    show = im.copy()
    show[z] = (show[z] * .35 + np.array([40, 235, 40]) * .65).astype(np.uint8)
    miss = lab & ~z
    show[miss] = (show[miss] * .3 + np.array([255, 40, 40]) * .7).astype(np.uint8)
    t = Image.fromarray(np.concatenate([im, show], 1))
    t.thumbnail((640, 200))
    cimg = Image.new('RGB', (640, 215), (20, 20, 20))
    cimg.paste(t, (0, 15))
    ImageDraw.Draw(cimg).text((4, 2), f'{f.name} coverage {100 * cv:.0f}%  height {100 * h:.0f}%', fill=(255, 255, 0))
    tiles.append(np.asarray(cimg))
tiles += [np.zeros_like(tiles[0])] * (-len(tiles) % 2)
Image.fromarray(np.concatenate([np.concatenate(tiles[i:i + 2], 1) for i in range(0, len(tiles), 2)], 0)).save(out, quality=85)
