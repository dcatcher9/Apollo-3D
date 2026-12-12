"""Nets against a real bank's own stroke labels (Gemini's review of 12-08: strokes, not box cells), two readings:
  host  what the host protects: the text answer or the line answer where a line is the likelier half, each at the
        cut (simple.Simple.shown_native; Codex's review of 12-11: the scorers read the text answer alone)
  text  the text answer alone inside the cells' blocks, the reading of every figure before 11 December 2026
Per net and reading: the 'yes' strokes' pixels protected; the elements whole (>= 90% of their pixels), in part,
missed (< 10%); protected pixels where the labels say 'no' (per thousand) and frames with a blob of them. The real
banks hold no line labels (every line pixel 'ignore'), so a line the host protects over a 'no' text pixel is false.
Frames in two groups: those of the videos once held out for the test, and the others.
real_fit.py <bank dir with s27> <name>=<net.pt> ... [--host-only]"""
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
HOST_ONLY = "--host-only" in sys.argv[2:]
bank = Path(sys.argv[1]) / 's27'
dev = torch.device('cuda')
nets = {a.split('=')[0]: model2.load(torch.load(a.split('=')[1], map_location=dev, weights_only=True), dev)
        for a in sys.argv[2:] if a != "--host-only"}
index = json.loads((bank / 'index.json').read_text(encoding='utf-8'))
tier = json.loads((paths.p1() / 'real_tier/real.json').read_text(encoding='utf-8'))
held = {f.replace('\\', '/').split('/')[0] for f in tier}
RULES = ('host',) if HOST_ONLY else ('host', 'text')


FRAMES = Path(json.loads((bank / 'manifest.json').read_text(encoding='utf-8'))['real']['frames'])


def native(k, source, stem):
    """The frame at its own size (the host's native pass runs there; Gemini's review of 12-09: the bank's picture
    is the network's, and the pass read it as if it were the frame) and the bank's network picture of it."""
    nat = cv2.imdecode(np.fromfile(str(FRAMES / source / f'{stem}.png'), np.uint8), cv2.IMREAD_COLOR)
    if HOST_ONLY:
        return nat[..., ::-1].copy(), None
    return nat[..., ::-1].copy(), cv2.imread(str(bank / f'{k:06d}.png'))[..., ::-1].copy()


@torch.no_grad()
def run(m, nat, band):
    """{reading: protected at the network's size}."""
    t_nat = torch.from_numpy(nat).to(dev)
    shown = m.shown_native(t_nat)
    if HOST_ONLY:
        return {'host': V._to_net(shown > 0, shown)}
    t_band = torch.from_numpy(band).to(dev)
    op, cells = m.predict_native(t_nat, band_u8=t_band, skip=V.SKIP)
    comp = V.components(cells)
    drop = V.host_drop(comp, m.last_wordless >= .5, nat)[0]
    drop[0] = False
    text = V.grouped(op > 0, np.where(drop[comp], 0, comp))[0]
    return {'host': V._to_net(shown > 0, shown), 'text': V._to_net(text, op)}


tally = {(name, rule, g): dict(pos=0, hit=0, whole=0, part=0, missed=0, neg=0, out=0, big=0, frames=0)
         for name in nets for rule in RULES for g in ('held', 'other')}
for k, source, stem in index:
    z = np.load(bank / f'{k:06d}.npz')
    nat, band = native(k, source, stem)
    stroke, element = z['stroke'], z['element']
    yes, no = stroke >= E.CUT, (z['ignore'] == 0) & (stroke <= 5)
    # Count only labelled strokes, once per frame. Element IDs can be sparse after scoping.
    labelled = yes & (element > 0)
    ids = element[labelled]
    counts = np.bincount(ids)
    labels = counts.nonzero()[0]
    for name, m in nets.items():
        for rule, prot in run(m, nat, band).items():
            t = tally[name, rule, 'held' if source in held else 'other']
            t['frames'] += 1
            t['pos'] += int(yes.sum())
            t['hit'] += int((prot & yes).sum())
            hits = np.bincount(ids[prot[labelled]], minlength=len(counts))
            shares = hits[labels] / counts[labels]
            t['whole'] += int((shares >= .9).sum())
            t['missed'] += int((shares < .1).sum())
            t['part'] += int(((shares >= .1) & (shares < .9)).sum())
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
