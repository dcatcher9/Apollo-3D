"""Second pass over the background frames that were kept: drop those the newer model still finds text in.
Usage: plate_text2.py <checkpoint.pt>"""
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
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(sys.argv[1], map_location=dev, weights_only=True)['model'])
old = json.loads(paths.PLATES_WITH_TEXT.read_text())
gone, new = set(old['drop']), {}
for f in sorted((paths.work() / 'plates').glob('*.jpg')):
    if f.name in gone:
        continue
    im = cv2.cvtColor(cv2.imread(str(f)), cv2.COLOR_BGR2RGB)
    new[f.name] = sum(int((m.predict(torch.from_numpy(np.ascontiguousarray(im[y:y + 320])).to(dev))[0] >= 38).sum()) for y in (0, 380, 760))
v = np.array(list(new.values()))
print('kept plates', len(v), 'median', int(np.median(v)), 'over 150:', int((v > 150).sum()), 'over 600:', int((v > 600).sum()))
more = sorted(k for k, n in new.items() if n > 150)
old['drop'] = sorted(gone | set(more))
old['second_pass'] = new
paths.PLATES_WITH_TEXT.write_text(json.dumps(old, indent=0))
print('dropped now', len(old['drop']), 'left', len(gone) + len(new) - len(old['drop']))
pick = sorted(new, key=new.get)[-6:]
tiles = [cv2.resize(cv2.imread(str(paths.work() / 'plates' / k)), (640, 360)) for k in pick]
cv2.imwrite(str(paths.work() / 'preview' / 'plates_second.jpg'), np.concatenate([np.concatenate(tiles[:3], 1), np.concatenate(tiles[3:], 1)], 0))
