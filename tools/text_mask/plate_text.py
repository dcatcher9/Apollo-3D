"""Find background frames that already carry text (titles, burned-in captions): they must not be
used as pictures 'without ink'.  Usage: plate_text.py <checkpoint.pt> [more checkpoints]
Writes plates_with_text.json: the file names whose strips the model protects more than a little."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402

import paths  # noqa: E402
from model import Mask  # noqa: E402

dev = torch.device('cuda')
models = []
for c in sys.argv[1:]:
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(c, map_location=dev, weights_only=True)['model'])
    models.append(m)
counts = {}
for f in sorted((paths.work() / 'plates').glob('*.jpg')):
    im = cv2.cvtColor(cv2.imread(str(f)), cv2.COLOR_BGR2RGB)
    n = 0
    for y in (0, 380, 760):
        t = torch.from_numpy(np.ascontiguousarray(im[y:y + 320])).to(dev)
        n += max(int((m.predict(t)[0] >= 38).sum()) for m in models)
    counts[f.name] = n
v = np.array(list(counts.values()))
print('plates', len(v), 'protected pixels per plate: median', int(np.median(v)), 'over 300:', int((v > 300).sum()), 'over 1500:', int((v > 1500).sum()), 'over 6000:', int((v > 6000).sum()))
bad = sorted(k for k, n in counts.items() if n > 300)
paths.PLATES_WITH_TEXT.write_text(json.dumps(dict(counts=counts, drop=bad), indent=0))
by = {}
for k in bad:
    by[k.rsplit('_', 1)[0]] = by.get(k.rsplit('_', 1)[0], 0) + 1
print('dropped by video:', by)
