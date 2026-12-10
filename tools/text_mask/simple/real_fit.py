"""Nets against a real bank's own stroke labels (Gemini's review of 12-08: strokes, not box cells), with the
host's corner rule and two rules it proposed, each alone and both:
  gate  a wordless unit kept in the corner zone needs a mean unit answer of GATE over its cells
  hyst  inside a kept unit, opacity from WEAK up that hangs together with opacity of STRONG counts as protected
Per net and rule: the 'yes' strokes' pixels protected; the elements whole (>= 90% of their pixels), in part,
missed (< 10%); protected pixels where the labels say 'no' (per thousand) and frames with a blob of them.
Frames in two groups: those of the videos once held out for the test, and the others.
real_fit.py <bank dir with s27> <name>=<net.pt> ..."""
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

GATE, WEAK, STRONG = .75, 16, 50
BESIDE = 6
E = V.E
bank = Path(sys.argv[1]) / 's27'
dev = torch.device('cuda')
nets = {a.split('=')[0]: model2.load(torch.load(a.split('=')[1], map_location=dev, weights_only=True), dev)
        for a in sys.argv[2:]}
index = json.loads((bank / 'index.json').read_text(encoding='utf-8'))
held = {f.split('/')[0] for f in json.loads((paths.p1() / 'real_tier/real.json')
                                            .read_text(encoding='utf-8'))}
RULES = ('host', 'gate', 'hyst', 'both')


FRAMES = Path(json.loads((bank / 'manifest.json').read_text(encoding='utf-8'))['real']['frames'])


def native(k, source, stem):
    """The frame at its own size (the host's native pass runs there; Gemini's review of 12-09: the bank's picture
    is the network's, and the pass read it as if it were the frame) and the bank's network picture of it."""
    nat = cv2.imdecode(np.fromfile(str(FRAMES / source / f'{stem}.png'), np.uint8), cv2.IMREAD_COLOR)
    return nat[..., ::-1].copy(), cv2.imread(str(bank / f'{k:06d}.png'))[..., ::-1].copy()


def run(m, nat, band):
    """{rule: protected at the network's size}."""
    hh, ww = nat.shape[:2]
    op, cells = m.predict_native(torch.from_numpy(nat).to(dev), band_u8=torch.from_numpy(band).to(dev),
                                 skip=min(V.SKIP, WEAK / 255))
    ch, cw = cells.shape
    comp = V.components(cells)
    w = m.last_wordless >= .5
    drop, wordless, beside = V.host_drop(comp, w, nat)
    k = len(drop)
    size = np.bincount(comp.ravel(), minlength=k)
    sure = np.bincount(comp.ravel(), cells.ravel(), minlength=k) / np.maximum(size, 1) >= GATE
    out = {}
    for rule in RULES:
        d = drop | (wordless & ~beside & ~sure) if rule in ('gate', 'both') else drop.copy()
        d[0] = False
        kept = V.grouped(op > 0, np.where(d[comp], 0, comp))[0]
        o = op
        if rule in ('hyst', 'both'):
            n, lab = cv2.connectedComponents((kept & (op >= WEAK)).astype(np.uint8), connectivity=8)
            strong = np.zeros(n, bool)
            strong[np.unique(lab[kept & (op >= STRONG)])] = True
            strong[0] = False
            o = np.where(strong[lab], np.maximum(op, 128), op)
        out[rule] = V._to_net(kept, o)
    return out


tally = {(name, rule, g): dict(pos=0, hit=0, whole=0, part=0, missed=0, neg=0, out=0, big=0, frames=0)
         for name in nets for rule in RULES for g in ('held', 'other')}
for k, source, stem in index:
    z = np.load(bank / f'{k:06d}.npz')
    nat, band = native(k, source, stem)
    yes, no = z['stroke'] >= E.CUT, (z['ignore'] == 0) & (z['stroke'] <= 5)
    for name, m in nets.items():
        for rule, prot in run(m, nat, band).items():
            t = tally[name, rule, 'held' if source in held else 'other']
            t['frames'] += 1
            t['pos'] += int(yes.sum())
            t['hit'] += int((prot & yes).sum())
            for e in np.unique(z['element'][yes]):
                own = yes & (z['element'] == e)
                if e > 0:
                    share = (prot & own).sum() / own.sum()
                    t['whole' if share >= .9 else 'missed' if share < .1 else 'part'] += 1
            fa = prot & no
            sz = V.blobs(fa)
            t['neg'] += int(no.sum())
            t['out'] += int(fa.sum())
            t['big'] += bool(len(sz) and sz.max() >= V.BLOB)
for (name, rule, g), t in tally.items():
    n = max(1, t['whole'] + t['part'] + t['missed'])
    print(f"{name:6s} {rule:5s} {g:5s} frames {t['frames']:3d} strokes {100 * t['hit'] / max(1, t['pos']):5.1f}% "
          f"elements whole {100 * t['whole'] / n:5.1f}% part {100 * t['part'] / n:4.1f}% missed "
          f"{100 * t['missed'] / n:4.1f}% false {1000 * t['out'] / max(1, t['neg']):5.2f} per thousand, "
          f"blob frames {100 * t['big'] / max(1, t['frames']):4.1f}%", flush=True)
