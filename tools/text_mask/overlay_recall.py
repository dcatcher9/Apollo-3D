"""Score a checkpoint on the overlay test (make_overlay_test.py) at the cutoff where its curve (curve.py's
JSON) reaches 98% dev caption coverage: per kind, the share of label pixels protected (for 'tilted' the
share wrongly protected, lower is better), and the share of pictures whose overlay is half protected.
Writes the result beside the curve as <curve>-overlay.json.

Usage: (model env) python -I overlay_recall.py <checkpoint> <curve.json> <overlay-test-dir>
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) != 4:
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402

from model import Mask  # noqa: E402

ckpt, curve, root = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
c = json.loads(curve.read_text())['curve']
dv = np.array([r['dev'] for r in c])
k = np.argsort(dv)
cut = int(round(float(np.interp(98, dv[k], np.array([r['cut'] for r in c])[k]))))
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
res = {}
for r in json.loads((root / 'index.json').read_text()):
    im = np.asarray(Image.open(root / r['kind'] / f"{r['n']:04d}.png").convert('RGB'))
    lab = np.asarray(Image.open(root / r['kind'] / f"{r['n']:04d}_label.png")) > 127
    with torch.no_grad():
        z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0])
    got = (z[lab] >= cut).mean()
    s = res.setdefault(r['kind'], dict(px=0., n=0, half=0))
    s['px'] += got
    s['n'] += 1
    s['half'] += got >= .5
    if 'film' in r:  # the larger real-title test: also by film
        f = res.setdefault(f"{r['kind']}:{r['film']}", dict(px=0., n=0, half=0))
        f['px'] += got
        f['n'] += 1
        f['half'] += got >= .5
out = {kd: dict(coverage=100 * s['px'] / s['n'], half=100 * s['half'] / s['n'], n=s['n']) for kd, s in res.items()}
curve.with_name(curve.stem + '-overlay.json').write_text(json.dumps(dict(cut=cut, kinds=out), indent=1))
print(ckpt, 'cut', cut)
for kd, s in out.items():
    print(f'  {kd:7s} coverage {s["coverage"]:5.1f}%  half-protected {s["half"]:5.1f}%  ({s["n"]})')
