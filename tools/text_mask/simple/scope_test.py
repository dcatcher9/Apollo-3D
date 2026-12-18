"""How much out-of-scope text a net still protects: on the test pictures of scope_split.py (stills whose only text
is a signature, a copyright line or a watermark; the teacher's strokes mark it), the share of that text's pixels the
net protects, the share of pictures where it protects any of it (BLOB pixels or more), and its protected area per
thousand. Protected: what the host protects, the text answer or the line answer (simple.Simple.shown_native;
until 11 December 2026 the text answer alone). Run: simple.py run scope_test.py name=net.pt ..."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
import evaluate2 as V  # noqa: E402
from scoring_nets import named_nets  # noqa: E402

BLOB = 50


def main():
    B = (paths.p1() / 'teach_mix2_nl/s27')
    test = json.loads((paths.SIMPLE_LABELS / 'scope_test.json').read_text())
    dev = torch.device('cuda')
    for name, m in named_nets(sys.argv[1:], dev):
        text = hit = pics = area = total = 0
        for n in test:
            im = cv2.imread(str(B / f'{n:06d}.png'))[..., ::-1].copy()
            yes = np.load(B / f'{n:06d}.npz')['stroke'] >= V.E.CUT
            shown = m.shown_native(torch.from_numpy(im).to(dev))
            p = V._to_net(shown > 0, shown)
            assert p.shape == yes.shape, (p.shape, yes.shape)
            text += int(yes.sum())
            hit += int((p & yes).sum())
            pics += int((p & yes).sum() >= BLOB)
            area += int(p.sum())
            total += p.size
        print(f'{name:9s} out-of-scope text: {100 * hit / text:5.1f}% of its pixels protected, '
              f'in {100 * pics / len(test):5.1f}% '
              f'of {len(test)} pictures; protected area {1000 * area / total:.2f} per thousand')


if __name__ == '__main__':
    main()
