"""The mask's errors where they would show (owner 12-09, his own wording: look at the depth AROUND the protected
pixels, outside them; a smooth background there shows nothing). For each protected piece (and each text element)
the ring around it: from GAP to GAP+RING network pixels away, less everything protected or text. The piece "shows"
when the depth's 5th-95th percentile range in its ring reaches T (depth 0..1 between the picture's 2nd and 98th
percentile). Protected: what the host protects, the text answer or the line answer (simple.Simple.shown_native;
until 11 December 2026 the text answer alone). depth_ring.py <name>=<net> ..."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
import evaluate2 as V  # noqa: E402
import model2  # noqa: E402

E = V.E
TS, GAP, RING = (.03, .05, .1, .2), 2, 8
C = (paths.simple_work() / 'depth_cache')
dev = torch.device('cuda')
nets = {a.split('=')[0]: model2.load(torch.load(a.split('=')[1], map_location=dev, weights_only=True), dev)
        for a in sys.argv[1:]}
INNER = np.ones((2 * GAP + 1, 2 * GAP + 1), np.uint8)
OUTER = np.ones((2 * (GAP + RING) + 1, 2 * (GAP + RING) + 1), np.uint8)


def unit(d):
    d = d.astype(np.float32)
    lo, hi = np.percentile(d, (2, 98))
    return np.clip((d - lo) / max(hi - lo, 1e-6), 0, 1)


def spread(piece, taken, d):
    """The depth's range in the ring of piece (bool), outside taken (bool)."""
    ys, xs = np.nonzero(piece)
    y0, y1 = max(0, ys.min() - GAP - RING), ys.max() + GAP + RING + 1
    x0, x1 = max(0, xs.min() - GAP - RING), xs.max() + GAP + RING + 1
    q = piece[y0:y1, x0:x1].astype(np.uint8)
    ring = (cv2.dilate(q, OUTER) > 0) & ~(cv2.dilate(q, INNER) > 0) & ~taken[y0:y1, x0:x1]
    if ring.sum() < 8:
        return 0.
    lo, hi = np.percentile(d[y0:y1, x0:x1][ring], (5, 95))
    return float(hi - lo)


def prot(m, nat, band=None):
    shown = m.shown_native(torch.from_numpy(nat).to(dev), band_u8=None if band is None else
                           torch.from_numpy(band).to(dev))
    return V._to_net(shown > 0, shown)


def pieces(false, taken, d):
    """[(area, depth range around)] of the false pieces."""
    n, lab, stats, _ = cv2.connectedComponentsWithStats(false.astype(np.uint8), connectivity=8)
    # Work in each component's bounding box with its complete ring. Scanning the
    # entire label image for each speck dominates frames with repeated patterns.
    result = []
    margin = GAP + RING
    for i in range(1, n):
        x, y, w, h, area = stats[i]
        region = np.s_[max(0, y - margin):y + h + margin, max(0, x - margin):x + w + margin]
        result.append((int(area), spread(lab[region] == i, taken[region], d[region])))
    return result


FREE = (paths.p1() / 'eval2_tier')
rows = json.loads((FREE / 'free.json').read_text(encoding='utf-8'))
groups = ['all'] + sorted({r['group'] for r in rows})
t = {n: {g: np.zeros((len(TS) + 1, 2)) for g in groups} for n in nets}
pixels = dict.fromkeys(groups, 0)
for j, r in enumerate(rows):
    nat = V._native(FREE, 'free', j)
    d = unit(np.load(C / 'free' / f'{j}.npy'))
    pixels['all'] += d.size
    pixels[r['group']] += d.size
    for n, m in nets.items():
        p = prot(m, nat)
        ps = pieces(p, p, d)
        for i, T in enumerate((0,) + TS):
            shown = [a for a, s in ps if s >= T]
            for g in ('all', r['group']):
                t[n][g][i] += [sum(shown), bool(shown and max(shown) >= V.BLOB)]
print('== text-free pictures: false area that would show, per thousand of all pixels / pictures with a blob that shows')
print('   (T: the depth range in the ring around the piece, of the picture\'s range; 0 = every piece, as before)')
for g in groups:
    k = sum(1 for r in rows if g in ('all', r['group']))
    px = pixels[g]
    for n in nets:
        print(f'  {g:12s} {k:4d} {n:8s} ' + '   '.join(f'T{T}: {1000 * a[0] / px:5.2f} / {100 * a[1] / k:4.1f}%'
                                                       for T, a in zip((0,) + TS, t[n][g])))
bank = (paths.p1() / 'real_bank_test_sc2/s27')  # the owner's scope applied (scope_apply.py, 12-10)
FRAMES = Path(json.loads((bank / 'manifest.json').read_text(encoding='utf-8'))['real']['frames'])
index = json.loads((bank / 'index.json').read_text(encoding='utf-8'))
h = {n: np.zeros((len(TS) + 1, 6)) for n in nets}   # elements, whole, missed, false area, negatives, blob frames
for k, source, stem in index:
    z = np.load(bank / f'{k:06d}.npz')
    nat = cv2.imdecode(np.fromfile(str(FRAMES / source / f'{stem}.png'), np.uint8), cv2.IMREAD_COLOR)[..., ::-1].copy()
    band = cv2.imread(str(bank / f'{k:06d}.png'))[..., ::-1].copy()
    d = unit(np.load(C / 'held' / f'{k}.npy'))
    stroke, element = z['stroke'], z['element']
    yes, no = stroke >= E.CUT, (z['ignore'] == 0) & (stroke <= 5)
    negatives = int(no.sum())
    text = ~no
    around = {}
    for e in np.unique(element[yes]):
        if e > 0:
            own = yes & (element == e)
            around[e] = (spread(own, text, d), np.flatnonzero(own))
    for n, m in nets.items():
        p = prot(m, nat, band)
        ps = pieces(p & no, p | text, d)
        shares = [(s, p.ravel()[indices].mean()) for s, indices in around.values()]
        for i, T in enumerate((0,) + TS):
            for s, share in shares:
                if s >= T:
                    h[n][i] += [1, share >= .9, share < .1, 0, 0, 0]
            shown = [a for a, s in ps if s >= T]
            h[n][i] += [0, 0, 0, sum(shown), negatives, bool(shown and max(shown) >= V.BLOB)]
print('== held-out videos: the text elements whose surroundings have depth, and the false area that would show')
for n in nets:
    for T, a in zip((0,) + TS, h[n]):
        print(f'  {n:8s} T{T}: elements {int(a[0]):5d} whole {100 * a[1] / max(1, a[0]):5.1f}% missed '
              f'{100 * a[2] / max(1, a[0]):4.1f}%   false {1000 * a[3] / max(1, a[4]):5.2f} per thousand, '
              f'blob frames {100 * a[5] / len(index):4.1f}%')
