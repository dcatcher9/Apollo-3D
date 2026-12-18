"""The owner's scope (12-09: find subtitles, captions and titles, their decoration and corner logos; other overlay
text is ignore) written into a bank of real items: the elements the readers put out of scope become ignore (their
strokes between 'no' and the cut, the ignore map over them, no element, their native points ignored). Unchanged
items are hard links. scope_apply.py held|train <bank in> <bank out>"""
import os
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
from simple_bank import finish_bank, ignore_strokes, label_digest, read_bank, scope_exclusions  # noqa: E402


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in ('train', 'held'):
        raise SystemExit('usage: scope_apply.py held|train <bank in> <bank out>')
    mode, B, out = sys.argv[1], Path(sys.argv[2]) / 's27', Path(sys.argv[3]) / 's27'
    man, index = read_bank(B)
    drop = scope_exclusions(paths.SIMPLE_LABELS, mode, man['n'])
    out.mkdir(parents=True)
    items = elements = 0
    for n in range(man['n']):
        os.link(B / f'{n:06d}.png', out / f'{n:06d}.png')
        if n not in drop:
            os.link(B / f'{n:06d}.npz', out / f'{n:06d}.npz')
            continue
        z = dict(np.load(B / f'{n:06d}.npz'))
        have = {int(i) for i in np.unique(z['element']) if i > 0}
        ids = have if drop[n] == 'all' else {int(i) for i in drop[n]}
        if ids - have:
            raise ValueError(f'{B}: item {n} lacks annotated elements {sorted(ids - have)}')
        marked = np.isin(z['element'], list(ids))
        if drop[n] == 'all':
            marked |= z['stroke'] > 5
        ignore_strokes(z, marked)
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
    finish_bank(out, man, index, scope=dict(mode=mode, exclusions_sha256=label_digest(drop)))
    print(f'{mode}: {items} items changed, {elements} elements to ignore')


if __name__ == '__main__':
    main()
