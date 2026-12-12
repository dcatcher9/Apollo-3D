"""Every unused picture the teacher marked text on, for a reader's audit (overlay or scene?): 8 to a sheet, each the
picture and the picture with the teacher's 'yes' in yellow (a 3 px outline as well, so small marks show)."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
from elements import CUT  # noqa: E402

B = (paths.p1() / 'teach_all/s27')
out = (paths.simple_work() / 'teach_audit')
out.mkdir(parents=True, exist_ok=True)
stats = json.loads((B / 'stats.json').read_text(encoding='utf-8'))
ks = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] > 0]


def tile_for(k):
    im = cv2.imread(str(B / f'{k:06d}.png'))
    yes = np.load(B / f'{k:06d}.npz')['stroke'] >= CUT
    v = im.copy()
    v[cv2.dilate(yes.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0] = (0, 255, 255)
    v[yes] = (0, 0, 255)
    pair = np.hstack((im, v))
    s = min(960 / pair.shape[1], 296 / pair.shape[0])
    pair = cv2.resize(pair, (int(pair.shape[1] * s), int(pair.shape[0] * s)), interpolation=cv2.INTER_AREA)
    tile = np.zeros((320, 960, 3), np.uint8)
    tile[24:24 + pair.shape[0], :pair.shape[1]] = pair
    cv2.putText(tile, f'#{k}', (4, 19), cv2.FONT_HERSHEY_SIMPLEX, .65, (255, 255, 255), 2)
    return tile


for start in range(0, len(ks), 8):
    part = [tile_for(k) for k in ks[start:start + 8]]
    if len(part) % 2:
        part.append(np.zeros_like(part[0]))
    sheet = np.vstack([np.hstack(part[i:i + 2]) for i in range(0, len(part), 2)])
    path = out / f'sheet_{start // 8:03d}.jpg'
    if not cv2.imwrite(str(path), sheet, [cv2.IMWRITE_JPEG_QUALITY, 85]):
        raise OSError(f'cannot write {path}')
print(len(ks), 'pictures,', (len(ks) + 7) // 8, 'sheets')
