"""Sheets for the scope labelling of the training mix (owner 12-09: four classes to find, the rest of the overlay
text is ignore): every 'real' and 'text' item of teach_mix_nl with its elements boxed and numbered, four to a sheet.
-> scope_train/sheet_NNN.jpg and scope_train/sheets.json (sheet -> item numbers)."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402

B = (paths.p1() / 'teach_mix2_nl/s27')
D = (paths.simple_work() / 'scope_train')
D.mkdir(exist_ok=True)
idx = json.loads((B / 'index.json').read_text(encoding='utf-8'))
items = [i[0] for i in idx if i[1].rsplit('/', 1)[-1] in ('real', 'text')]
W, H = 960, 544
sheets, count = {}, 0
for s in range(0, len(items), 4):
    sheet = np.zeros((2 * (H + 30), 2 * W, 3), np.uint8)
    for j, n in enumerate(items[s:s + 4]):
        im = cv2.imread(str(B / f'{n:06d}.png'))
        h, w = im.shape[:2]
        e = np.load(B / f'{n:06d}.npz')['element']
        k = min(W / w, H / h)
        v = cv2.resize(im, (int(w * k), int(h * k)), interpolation=cv2.INTER_AREA)
        ids = [int(i) for i in np.unique(e) if i > 0]
        count += len(ids)
        for i in ids:
            ys, xs = np.nonzero(e == i)
            x0, y0, x1, y1 = (int(a * k) for a in (xs.min() - 3, ys.min() - 3, xs.max() + 4, ys.max() + 4))
            cv2.rectangle(v, (x0, y0), (x1, y1), (0, 255, 0), 1)
            at = (max(0, x0 - 2), y0 - 3 if y0 > 16 else min(v.shape[0] - 2, y1 + 14))
            cv2.putText(v, str(i), at, cv2.FONT_HERSHEY_SIMPLEX, .5, (0, 0, 0), 3)
            cv2.putText(v, str(i), at, cv2.FONT_HERSHEY_SIMPLEX, .5, (0, 255, 255), 1)
        oy, ox = (j // 2) * (H + 30), (j % 2) * W
        cv2.putText(sheet, f'item {n}  elements {len(ids)}', (ox + 6, oy + 21), cv2.FONT_HERSHEY_SIMPLEX, .65,
                    (255, 255, 255), 2)
        sheet[oy + 30:oy + 30 + v.shape[0], ox:ox + v.shape[1]] = v
    cv2.imwrite(str(D / f'sheet_{s // 4:03d}.jpg'), sheet, [cv2.IMWRITE_JPEG_QUALITY, 88])
    sheets[s // 4] = items[s:s + 4]
(D / 'sheets.json').write_text(json.dumps(sheets))
print(len(items), 'items', count, 'elements', len(sheets), 'sheets')
