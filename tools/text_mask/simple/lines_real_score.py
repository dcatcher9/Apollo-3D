"""Real test of lines (owner 12-10): on the frames of lines_test (readers' boxes round every overlaid line, bar and
bracket, lines_test/part_*.json), the share of each line's length a net marks. A line counts along its box's long
side. A position counts when the raw line answer (first number) or the projected host opacity (second number)
has a pixel in the box widened by PAD network pixels (the second number: what the host protects, the text
answer or the line answer, simple.Simple.shown_native; until 11 December 2026 the line answer or the text answer
inside the cells' blocks). Found: half its length or more. Frames of one clip share
their graphics, so the result is given by clip and kind, with two totals: the mean over those groups, and the
lines of the clips no training frame comes from (HELD), pooled.
Run: simple.py run lines_real_score.py name=net.pt ...   (writes lines_test/boxes.jpg once)"""
import json
import sys
from collections import defaultdict
from pathlib import Path

import cv2
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
import evaluate2 as V  # noqa: E402
from scoring_nets import named_nets  # noqa: E402

PAD = 3
HELD = ('c23', 'c24')  # of real-clips-test-20261208; the other clips gave the mix its real frames


def group(name, b):
    kind = b['kind'].lower()
    what = ('bracket' if 'bracket' in kind else 'dashed' if 'dash' in kind else 'accent bar' if 'accent' in kind else
            'hairline name|role' if 'hairline' in kind or name[:3] in ('c15', 'c11') else
            'separator bar' if b['dir'] == 'v' else 'level line' if b['dir'] == 'h' else 'drawn line')
    return f'{name[:3]} {what}'


def main():
    D = (paths.simple_work() / 'lines_test')
    boxes = {}
    for f in sorted((paths.SIMPLE_LABELS / 'lines_test').glob('part_*.json')):
        for k, v in json.loads(f.read_text(encoding='utf-8')).items():
            boxes.setdefault(k, [b for b in v if 'cursor' not in b['kind']])
    for k in ('c17_0040', 'c17_0090'):  # the clip's chapter strip is the same in every frame; two were not read
        boxes.setdefault(k, boxes['c17_0140'])

    dev = torch.device('cuda')
    sheet = not (D / 'boxes.jpg').exists()
    tiles = []
    for number, (name, m) in enumerate(named_nets(sys.argv[1:], dev)):
        res = defaultdict(list)
        for k in sorted(boxes):
            im = cv2.imread(str(D / 'full' / f'{k}.png'))
            rgb = torch.from_numpy(im[..., ::-1].copy()).to(dev)
            shown, ln = m.shown_native(rgb, return_lines=True)
            p = V._to_net(shown > 0, shown)
            assert ln.shape == p.shape, (ln.shape, p.shape)
            sy, sx = p.shape[0] / im.shape[0], p.shape[1] / im.shape[1]
            for b in boxes[k]:
                x0, y0, x1, y1 = b['box']
                a0, a1, b0, b1 = int(y0 * sy), int(np.ceil(y1 * sy)), int(x0 * sx), int(np.ceil(x1 * sx))
                s = np.s_[max(0, a0 - PAD):a1 + PAD, max(0, b0 - PAD):b1 + PAD]
                axis = 1 if (y1 - y0) >= (x1 - x0) else 0
                lo = (a0, b0)[1 - axis]  # the widening is not part of the line's length (a box may touch the edge)
                core = slice(lo - max(0, lo - PAD), lo - max(0, lo - PAD) + ((a1 - a0), (b1 - b0))[1 - axis])
                res[group(k, b)].append((ln[s].any(axis)[core].mean(), p[s].any(axis)[core].mean()))
            if sheet and number == 0 and len(tiles) < 12 and k[-1] in '05' and k[:3] not in {t[0] for t in tiles}:
                v = im.copy()
                for b in boxes[k]:
                    cv2.rectangle(v, tuple(b['box'][:2]), tuple(b['box'][2:]), (0, 0, 255), 2)
                tiles.append((k[:3], cv2.resize(v, (960, 540))))
        print(f'== {name}: line answer found / share of length;  host protects found / share   (lines)')
        tot = []
        for g, r in sorted(res.items()):
            r = np.array(r)
            row = ((r[:, 0] >= .5).mean(), r[:, 0].mean(), (r[:, 1] >= .5).mean(), r[:, 1].mean())
            tot.append(row)
            print(f'  {g:26s} {100 * row[0]:5.1f}% / {100 * row[1]:5.1f}%   {100 * row[2]:5.1f}% / {100 * row[3]:5.1f}%'
                  f'   ({len(r)})')
        held = np.array([x for g, r in res.items() if g[:3] in HELD for x in r])
        print(f'  {"held-out clips, pooled":26s} {100 * (held[:, 0] >= .5).mean():5.1f}% / '
              f'{100 * held[:, 0].mean():5.1f}%   '
              f'{100 * (held[:, 1] >= .5).mean():5.1f}% / {100 * held[:, 1].mean():5.1f}%   ({len(held)})')
        t = np.mean(tot, 0)
        print(f'  {"mean of the groups":26s} {100 * t[0]:5.1f}% / {100 * t[1]:5.1f}%   {100 * t[2]:5.1f}% / '
              f'{100 * t[3]:5.1f}%')
    if sheet and tiles:
        tiles = [t for _, t in tiles]
        tiles += [np.zeros_like(tiles[0])] * (len(tiles) % 2)
        cv2.imwrite(str(D / 'boxes.jpg'), np.vstack([np.hstack(tiles[i:i + 2]) for i in range(0, len(tiles), 2)]),
                    [cv2.IMWRITE_JPEG_QUALITY, 88])


if __name__ == '__main__':
    main()
