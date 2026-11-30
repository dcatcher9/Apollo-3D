"""Score the logo mask of a checkpoint.  Usage: logo_eval.py <checkpoint.pt> <out-dir>

1. Generated corner logos the training never saw: how much of each is in the logo mask, and how
   much of it leaks into the text mask.
2. The same kind of mark away from the corners (a graphic of the scene): what the logo mask takes.
3. The study's frames: the real player logo, the frames with scene graphics, and all captions and
   caption-free frames of the development and diagnostic panels (pixels the logo mask takes)."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import paths  # noqa: E402

LAB = paths.study()

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402

import synth  # noqa: E402
from model import Mask  # noqa: E402

out = Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(sys.argv[1], map_location=dev, weights_only=True)['model'])


def both(rgb):
    t = torch.from_numpy(np.ascontiguousarray(rgb)).to(dev)
    return m.predict(t)[0] >= 38, m.predict(t, logo=True)[0] >= 38


ds = synth.Bands(1, seed=999)
res = {}
shown = []
for place in ('corner', 'scene'):
    hit = tot = whole = leak = n = extra = 0
    for i in range(120):
        rng = np.random.default_rng([9090, i])
        W = [1920, 1920, 3840][i % 3]
        H = -(-W // 6)
        plate = ds.plate(rng, W, H)
        before = plate.copy()
        alpha, shape = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
        if place == 'corner':
            synth.logo(rng, W, H, plate, alpha, shape)
        else:  # the generator draws the mark away from the corners when it is handed no label
            synth.logo(rng, W, H, plate, None)
        rgb = np.clip(plate, 0, 255).astype(np.uint8)
        changed = np.abs(plate - before).max(2) > 8
        ink = synth.visible(shape, plate, before, max(1, round(W / 960))) >= .5 if place == 'corner' else changed
        if ink.sum() < 50:
            continue
        text, mark = both(rgb)
        n += 1
        if place == 'corner':
            h = int((mark & ink).sum())
            hit, tot, whole = hit + h, tot + int(ink.sum()), whole + (h >= .9 * ink.sum())
            leak += int((text & ink).sum())
            extra += int((mark & ~ink).sum())
            if len(shown) < 6 and i % 7 == 0:
                ys, xs = np.where(ink)
                y0, y1, x0, x1 = max(0, ys.min() - 20), min(H, ys.max() + 21), max(0, xs.min() - 30), min(W, xs.max() + 31)
                o = (rgb[y0:y1, x0:x1] * .4).astype('u1')
                o[mark[y0:y1, x0:x1]] = (60, 220, 60)
                o[text[y0:y1, x0:x1]] = (255, 60, 60)
                t = np.concatenate([rgb[y0:y1, x0:x1], o], 1)
                s = 110 / t.shape[0]
                shown.append(np.asarray(Image.fromarray(t).resize((max(1, int(t.shape[1] * s)), 110))))
        else:
            hit += int((mark & ink).sum())
            tot += int(ink.sum())
            leak += int((text & ink).sum())
    res[place] = dict(marks=n, pixels=tot, in_logo_mask=hit, whole=whole, in_text_mask=leak, logo_mask_elsewhere=extra)
c, s = res['corner'], res['scene']
print(f"corner logos {c['marks']}: {100 * c['in_logo_mask'] / c['pixels']:.1f}% of their pixels in the logo mask, {c['whole']} whole (90% or more); {100 * c['in_text_mask'] / c['pixels']:.1f}% in the text mask; logo mask off the logo: {c['logo_mask_elsewhere']} pixels")
print(f"the same marks away from the corners {s['marks']}: {100 * s['in_logo_mask'] / s['pixels']:.1f}% of their pixels in the logo mask, {100 * s['in_text_mask'] / s['pixels']:.1f}% in the text mask")
if shown:
    w = max(t.shape[1] for t in shown)
    Image.fromarray(np.concatenate([np.pad(t, ((0, 0), (0, w - t.shape[1]), (0, 0))) for t in shown], 0)).save(out / 'logos.jpg', quality=90)

floor = paths.floor()
row = next(r for r in json.loads((floor / 'literal-inputs/frames.json').read_bytes()) if 66 in r['review'])
h, w, key = row['h'], row['w'], row['key']
rgb = np.rint(np.fromfile(floor / 'literal-inputs' / key / 'source.bin', '<f2').reshape(h, w, 4)[:, :, :3].astype('f4').clip(0, 1) * 255).astype('u1')
text, mark = both(rgb)
x0, x1, y0, y1 = int(w * .925), int(w * .985), int(h * .50), int(h * .78)
res['player_logo'] = dict(logo_mask_in_box=int(mark[y0:y1, x0:x1].sum()), text_mask_in_box=int(text[y0:y1, x0:x1].sum()), logo_mask_elsewhere=int(mark.sum() - mark[y0:y1, x0:x1].sum()))
print('real player logo:', res['player_logo'])
frames = [('layout-heldout', 'sita-7-0', 'flowers on a vine'), ('edge-registered', 'hdtvs15-0-0', 'necklace and microphone'), ('film-zh-heldout', 'wikizero-4-0', 'ornament on a page'),
          ('layout-heldout', 'sita-2-0', 'cloud curls'), ('stroke-field-heldout', 'glasshalf-1-0', 'corner ornaments'), ('layout-heldout', 'walkthrough-1-0', 'silhouette and button')]
FIT = set(json.loads((LAB / 'stroke_field_protocol.json').read_text())['fit'])
total = dict(captions=0, logo_px=0, logo_on_ink=0, blank=0, blank_px=0)
named = {}
for dsn in ['bitmap-real', 'edge-registered', 'material-player', 'union-zh-player', 'film-zh-heldout', 'film-broadcast-heldout', 'layout-heldout', 'stroke-field-heldout', 'stroke-jp-heldout', 'stroke-embedded-heldout']:
    for row in json.loads((LAB / dsn / 'alignment.json').read_text(encoding='utf8')):
        if row['source'] in FIT:
            continue
        k, t, fd = row['key'], row['time'], LAB / dsn / row['film']
        im = np.asarray(Image.open(fd / f'caption-{t}.png').convert('RGB'))[-320:]
        _, mark = both(im)
        vis = np.load(LAB / dsn / 'visible' / (k + '.npz'))['visible']
        total['captions'] += 1
        total['logo_px'] += int(mark.sum())
        total['logo_on_ink'] += int((mark & vis).sum())
        for a, b, what in frames:
            if (a, b) == (dsn, k):
                named[what] = int(mark.sum())
        clean = fd / f'clean-{t}.png'
        if clean.exists():
            _, mk = both(np.asarray(Image.open(clean).convert('RGB'))[-320:])
            total['blank'] += 1
            total['blank_px'] += int(mk.sum())
res['study'] = dict(total, frames=named)
print('logo mask on the study frames:', named)
print(f"over {total['captions']} captions: {total['logo_px']} logo-mask pixels, {total['logo_on_ink']} of them on caption ink; over {total['blank']} caption-free frames: {total['blank_px']}")
(out / 'logo.json').write_text(json.dumps(res, indent=1, default=int))
