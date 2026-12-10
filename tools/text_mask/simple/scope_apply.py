"""The owner's scope (12-09: find subtitles, captions and titles, their decoration and corner logos; other overlay
text is ignore) written into a bank of real items: the elements the readers put out of scope become ignore (their
strokes between 'no' and the cut, the ignore map over them, no element, their native points ignored). Unchanged
items are hard links. scope_apply.py held|train <bank in> <bank out>"""
import json
import os
import sys
from pathlib import Path

import cv2
import numpy as np

mode, B, out = sys.argv[1], Path(sys.argv[2]) / 's27', Path(sys.argv[3]) / 's27'
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
from elements import CUT  # noqa: E402

# An ignored stroke's value: over 'no' (5 and under) and under the cut. The final audit of 12-10 found 60 written
# here, which is over the cut (38): 'ignore' was being taught as text.
IGNORED = CUT // 2
assert 5 < IGNORED < CUT

M = paths.SIMPLE_LABELS
drop = {}
if mode == 'held':
    for f in sorted((M / 'scope_held').glob('part_*.json')):
        for k, v in json.loads(f.read_text(encoding='utf-8'))['frames'].items():
            if v['ignore']:
                drop[int(k)] = v['ignore']
else:
    for f in sorted((M / 'scope_train').glob('part_*.json')):
        for k, v in json.loads(f.read_text(encoding='utf-8'))['ignore'].items():
            drop[int(k)] = v
out.mkdir(parents=True)
man = json.loads((B / 'manifest.json').read_text(encoding='utf-8'))
K = np.ones((5, 5), np.uint8)
items = elements = bad = 0
for n in range(man['n']):
    os.link(B / f'{n:06d}.png', out / f'{n:06d}.png')
    if n not in drop:
        os.link(B / f'{n:06d}.npz', out / f'{n:06d}.npz')
        continue
    z = dict(np.load(B / f'{n:06d}.npz'))
    have = {int(i) for i in np.unique(z['element']) if i > 0}
    ids = have if drop[n] == 'all' else {int(i) for i in drop[n]}
    bad += len(ids - have)
    ids &= have
    marked = np.isin(z['element'], list(ids))
    if drop[n] == 'all':
        marked |= z['stroke'] > 5
    for key in ('stroke', 'lo', 'hi'):
        z[key][marked] = IGNORED
    z['ignore'] = np.maximum(z['ignore'], cv2.dilate(marked.astype(np.uint8), K))
    for key in ('element', 'icon', 'lone'):
        z[key][marked] = 0
    h, w = marked.shape  # the cells of the ignored text are not asked either (unit labels: model2's)
    cells = marked.reshape(h // 4, 4, w // 4, 4).any((1, 3))
    z['in_unit'][cells & (z['in_unit'] == 1)] = 255
    pts = np.isin(z['point_element'], list(ids))
    z['ignored'] = z['ignored'] | pts
    z['point_element'][pts] = 0
    np.savez_compressed(out / f'{n:06d}.npz', **z)
    items += 1
    elements += len(ids)
for name in ('manifest.json', 'index.json'):
    if (B / name).exists():
        (out / name).write_bytes((B / name).read_bytes())
print(f'{mode}: {items} items changed, {elements} elements to ignore, {bad} numbers not in their item')
