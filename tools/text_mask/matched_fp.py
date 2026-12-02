"""Real-title coverage at matched false protection: for each checkpoint, the coverage of a labelled test
(overlay_recall layout) at every cutoff of curve.py's CUTS, beside the curve's headline px/MP at the same
cutoff, then both interpolated at the given px/MP. Says whether a round's lower title coverage at the
dev-98% cutoff is a worse model or only a more cautious operating point.

Usage: (model env) python -I matched_fp.py <test-dir> <px/MP> <name>=<checkpoint>,<curve.json> ...
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) < 4:
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402

from model import Mask  # noqa: E402

root, target = Path(sys.argv[1]), float(sys.argv[2])
dev = torch.device('cuda')
index = json.loads((root / 'index.json').read_text())
for spec in sys.argv[3:]:
    name, rest = spec.split('=', 1)
    ckpt, curve = rest.split(',')
    c = json.loads(Path(curve).read_text())['curve']
    cuts = [r['cut'] for r in c]
    pxmp = np.array([r['pxmp'] for r in c])
    dvc = np.array([r['dev'] for r in c])
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
    cov = {k: np.zeros(len(cuts)) for k in ('real-scene', 'real-dark')}
    cnt = {k: 0 for k in cov}
    for r in index:
        im = np.asarray(Image.open(root / r['kind'] / f"{r['n']:04d}.png").convert('RGB'))
        lab = np.asarray(Image.open(root / r['kind'] / f"{r['n']:04d}_label.png")) > 127
        with torch.no_grad():
            z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0])[lab]
        cov[r['kind']] += np.array([(z >= t).mean() for t in cuts])
        cnt[r['kind']] += 1
    k = np.argsort(pxmp)
    at = {kd: float(np.interp(target, pxmp[k], (100 * cov[kd] / cnt[kd])[k])) for kd in cov}
    d98 = float(np.interp(target, pxmp[k], dvc[k]))
    print(f'{name:6s} at {target:.0f} px/MP: real-scene {at["real-scene"]:5.1f}%  real-dark {at["real-dark"]:5.1f}%  dev {d98:5.2f}%', flush=True)
