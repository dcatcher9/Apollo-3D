"""The trade-off of a whole-picture checkpoint over the protect cutoff: caption coverage (the share of
the study's visible caption ink protected, dev and diag rows, bottom 320 rows of the whole frame, as
evaluate.py scores it) against false protection on the held-out text-free test set (test_fp_sets.py:
the share of frames with 500 or more protected pixels, 'marked', and protected pixels per megapixel,
'px/MP'). One prediction per picture; all cutoffs from its histogram.

The headline 'marked' and 'px/MP' are over the films, simpleshow and caminandes groups (px/MP the mean
of the groups); every group is also written on its own. Rounds are compared at the cutoff where dev
coverage is 98%, interpolated over the sorted dev values (README.md, "Scoring").
  FP_NEW=1       also the held-out groups of the balanced set ('new ...'), outside the headline
  FP_DOODLES=1   also the doodle groups ('doodle rows', 'doodle cols'), as errors, outside the headline
  FP_ALSO_BAND=1 also the curve with protection limited to the host's bottom band (<name>-band.json beside
                 out.json); the caption rows lie inside the band either way
  FP_QUICK=k     a screen: every k-th caption row and test frame only

Usage: (the model's switches: MASK_GH=544 MASK_AXES=1 MASK_LOGO_SEP=1 MASK_BRANCH=1 MASK_LOGO_ZONE=.28)
       python -I curve.py <checkpoint> <out.json>
"""
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) != 3:
    raise SystemExit(__doc__)

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402

import evaluate  # noqa: E402
import test_fp_sets  # noqa: E402
from model import GH, Mask  # noqa: E402

assert GH != 160, 'a whole-picture model: set MASK_GH=544'
CUTS = [12, 24, 38, 60, 90, 128, 170, 210, 240]
ckpt, out = sys.argv[1], Path(sys.argv[2])
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])


def predict(im):
    with torch.no_grad():
        return np.array(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0], np.uint8)


def band_rows(h, w):
    # The host's subtitle band: rows = min(H, max(ceil(W/6), ceil(8H/27))).
    return min(h, max(-(-w // 6), -(-8 * h // 27)))


# Captions: histograms of the prediction over each group's visible ink.
QUICK = int(os.environ.get('FP_QUICK', '1'))
cap = {g: np.zeros(256, 'i8') for g in ('dev', 'diag')}
seen = 0
for ds in evaluate.DEV + evaluate.DIAG:
    p = evaluate.LAB / ds
    for row in json.loads((p / 'alignment.json').read_text(encoding='utf8')):
        group = 'diag' if ds in evaluate.DIAG else 'fit' if row['source'] in evaluate.FIT else 'dev'
        if group == 'fit':
            continue
        seen += 1
        if (seen - 1) % QUICK:
            continue
        k, im, a, masks, gaps, h52, clean = evaluate.frame(p, row)
        z = predict(np.asarray(Image.open(p / row['film'] / f"caption-{row['time']}.png").convert('RGB')))[-320:]
        cap[group] += np.bincount(z[masks['visible']], minlength=256)

# The test set: per frame, the histogram of the prediction (watermark corner of simpleshow left out).
also_band = os.environ.get('FP_ALSO_BAND') == '1'
fp, fp_band = {}, {}
# The doodle rows and columns may be protected (owner, 30 November 2026), so they are scored only with
# FP_DOODLES=1 (owner 1 December 2026: drawings on paper must not pop out of it), outside the headline.
DOODLES = os.environ.get('FP_DOODLES') == '1'
for name, files in test_fp_sets.SETS.items():
    if name.startswith('doodle') and not DOODLES:
        continue
    hists, hists_band, area = [], [], 0
    for f in files[::QUICK]:
        im = np.asarray(Image.open(f).convert('RGB'))
        z = predict(im)
        if name == 'simpleshow':
            h, w = z.shape
            z[:int(h * .15), int(w * .7):] = 0
        hists.append(np.bincount(z.ravel(), minlength=256))
        if also_band:
            h, w = z.shape
            hists_band.append(np.bincount(z[h - band_rows(h, w):].ravel(), minlength=256))
        area += z.size
    fp[name] = (np.stack(hists), area)
    if also_band:
        fp_band[name] = (np.stack(hists_band), area)


def report(fp, out):
    res = []
    for c in CUTS:
        head = {g: v for g, v in fp.items() if not g.startswith('new ') and not g.startswith('doodle')}
        marked = sum(int((h[:, c:].sum(1) >= 500).sum()) for h, _ in head.values())
        frames = sum(len(h) for h, _ in head.values())
        pxmp = np.mean([h[:, c:].sum() / (a / 1e6) for h, a in head.values()])
        groups = {g: dict(marked=100 * float((h[:, c:].sum(1) >= 500).mean()), pxmp=float(h[:, c:].sum() / (a / 1e6))) for g, (h, a) in fp.items()}
        res.append(dict(cut=c, dev=100 * cap['dev'][c:].sum() / cap['dev'].sum(), diag=100 * cap['diag'][c:].sum() / cap['diag'].sum(),
                        marked=100 * marked / frames, pxmp=float(pxmp), groups=groups))
    out.write_text(json.dumps(dict(checkpoint=ckpt, curve=res), indent=1))
    print(ckpt, out.name)
    print(f"  {'cut':>4s} {'dev':>7s} {'diag':>7s} {'marked':>7s} {'px/MP':>7s}")
    for r in res:
        print(f"  {r['cut']:4d} {r['dev']:6.2f}% {r['diag']:6.2f}% {r['marked']:6.1f}% {r['pxmp']:7.0f}")


report(fp, out)
if also_band:
    report(fp_band, out.with_name(out.stem + '-band.json'))
