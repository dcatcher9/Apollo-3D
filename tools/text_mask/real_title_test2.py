"""The larger real-title test (owner, 1 December 2026: widen the real-title test before tuning more): the
Sintel frames of real_title_test.py plus the titles and credits of the other six Blender films' heads and
tails, found by eye; and, from the six films of fetch_more.py, the real titles the training reads
(MASK_REAL_TITLES). The eye check writes, per film group, find_*.jsonl ({"frame", "where": "picture" |
"black", "clean": a partner frame or null, "text"}) and boxes_*.jsonl beside them ({"frame", "boxes":
[[x0, y0, x1, y1, "light" | "dark" | "red"], ...]}).
  real-scene  text over the picture with a clean partner frame (the same shot without the text): the label
              is what differs between them (|lum| > 20, small specks removed); a pair whose difference
              covers more than 12% of the frame (the camera moved) is dropped
  real-dark   text on black: the pixels brighter than 90, if at least 85% of the frame is black
  boxed       a frame with boxes is labelled by its boxes only: inside each, the pixels lighter (darker)
              than the box's median by more than Otsu's threshold of that difference (at least 15)
Writes <out>/<kind>/<n>.png, <n>_label.png and <out>/index.json (with the film of every item).
Usage: python -I real_title_test2.py <out-dir> <sintel-test-dir> <frames-dir>... -- <find.jsonl>...
       (the training set: an empty <sintel-test-dir>, its index.json holding [])
"""
import hashlib
import json
import shutil
import sys
from pathlib import Path

import cv2
import numpy as np
from PIL import Image

args = sys.argv[1:]
if '--' not in args or args.index('--') < 3:
    raise SystemExit(__doc__)
cut = args.index('--')
out, sintel, dirs, finds = Path(args[0]), Path(args[1]), [Path(a) for a in args[2:cut]], [Path(a) for a in args[cut + 1:]]


def frame(name):
    for d in dirs:
        f = d / f'{name}.png'
        if f.exists():
            return np.asarray(Image.open(f).convert('RGB'))
    raise FileNotFoundError(name)


index = []
counts = {'real-scene': 0, 'real-dark': 0}
for k in counts:
    (out / k).mkdir(parents=True, exist_ok=True)
# The Sintel items as they were.
for r in json.loads((sintel / 'index.json').read_text()):
    n = counts[r['kind']]
    for suf in ('', '_label'):
        shutil.copy(sintel / r['kind'] / f"{r['n']:04d}{suf}.png", out / r['kind'] / f'{n:04d}{suf}.png')
    index.append(dict(kind=r['kind'], n=n, frame=r['frame'], film='sintel'))
    counts[r['kind']] += 1
dropped = []
seen = set()
# Frames with boxes drawn by eye are labelled only by their boxes (12-01: a whole dark frame's bright pixels
# took in logos and pictures as text).
boxed = {json.loads(ln)['frame'] for bpath in {p.parent for p in finds} for bf in bpath.glob('boxes_*.jsonl')
         for ln in bf.read_text(encoding='utf-8').splitlines() if ln.strip()}
hashes = set()
for fpath in finds:
    for line in fpath.read_text(encoding='utf-8').splitlines():
        if not line.strip():
            continue
        r = json.loads(line)
        name = r['frame']
        if name in seen or name in boxed:  # a boxed frame is labelled by its boxes below
            continue
        seen.add(name)
        try:
            im = frame(name)
        except FileNotFoundError:
            dropped.append((name, 'missing'))
            continue
        lum = im.astype(np.float32).mean(2)
        if r['where'] == 'black':
            if (lum < 30).mean() < .85:
                dropped.append((name, 'not black'))
                continue
            lab = lum > 90
            kind = 'real-dark'
        else:
            if not r.get('clean'):
                dropped.append((name, 'no partner'))
                continue
            try:
                other = frame(r['clean']).astype(np.float32).mean(2)
            except FileNotFoundError:
                dropped.append((name, 'partner missing'))
                continue
            if other.shape != lum.shape:
                dropped.append((name, 'partner size'))
                continue
            d = np.abs(lum - other) > 20
            d = cv2.morphologyEx(d.astype(np.uint8), cv2.MORPH_OPEN, np.ones((2, 2), np.uint8)) > 0
            if d.mean() > .12:
                dropped.append((name, f'moved {100 * d.mean():.0f}%'))
                continue
            lab = d
            kind = 'real-scene'
        if lab.sum() < 50:
            dropped.append((name, 'no text pixels'))
            continue
        n = counts[kind]
        Image.fromarray(im).save(out / kind / f'{n:04d}.png')
        Image.fromarray(lab.astype(np.uint8) * 255).save(out / kind / f'{n:04d}_label.png')
        index.append(dict(kind=kind, n=n, frame=name, film=name.split('_')[0], text=r.get('text', '')))
        counts[kind] += 1
# Boxed frames (boxes_*.jsonl beside the find files: frame, boxes [x0, y0, x1, y1, light|dark] drawn by eye):
# inside each box the text is the pixels lighter (darker) than the box's median by more than Otsu's
# threshold of that difference (at least 15). A box on a near-black panel makes the frame real-dark.
for bpath in sorted({p.parent for p in finds}):
    for bf in sorted(bpath.glob('boxes_*.jsonl')):
        for line in bf.read_text(encoding='utf-8').splitlines():
            if not line.strip():
                continue
            r = json.loads(line)
            if not r['boxes']:
                dropped.append((r['frame'], 'no boxes'))
                continue
            im = frame(r['frame'])
            h = hashlib.md5(im.tobytes()).hexdigest()
            if h in hashes:  # the same picture under another name (a short film's head and tail overlap)
                dropped.append((r['frame'], 'duplicate'))
                continue
            hashes.add(h)
            lum = im.astype(np.float32).mean(2)
            H, W = lum.shape
            lab = np.zeros((H, W), bool)
            meds = []
            for x0, y0, x1, y1, pol in r['boxes']:
                x0, y0, x1, y1 = max(0, int(x0)), max(0, int(y0)), min(W, int(x1)), min(H, int(y1))
                if x1 - x0 < 4 or y1 - y0 < 4:
                    continue
                box = lum[y0:y1, x0:x1]
                med = float(np.median(box))
                meds.append(med)
                if pol == 'red':  # red letters on a pink sky (Sprite Fright's title): by colour, not light
                    rb = im[y0:y1, x0:x1, 0].astype(np.float32) - im[y0:y1, x0:x1, 2]
                    lab[y0:y1, x0:x1] |= rb > 90
                    continue
                s = np.clip((box - med) * (1 if pol == 'light' else -1), 0, 255).astype(np.uint8)
                t, _ = cv2.threshold(s, 0, 255, cv2.THRESH_BINARY + cv2.THRESH_OTSU)
                lab[y0:y1, x0:x1] |= s > max(15., t)
            if lab.sum() < 50:
                dropped.append((r['frame'], 'no text pixels in boxes'))
                continue
            kind = 'real-dark' if meds and max(meds) < 35 else 'real-scene'
            n = counts[kind]
            Image.fromarray(im).save(out / kind / f'{n:04d}.png')
            Image.fromarray(lab.astype(np.uint8) * 255).save(out / kind / f'{n:04d}_label.png')
            index.append(dict(kind=kind, n=n, frame=r['frame'], film=r['frame'].split('_')[0], boxed=True))
            counts[kind] += 1
(out / 'index.json').write_text(json.dumps(index, indent=0))
print(counts)
for d in dropped:
    print('dropped', *d)
