"""A real-title test from the test films' own titles and credits (owner, 1 December 2026: fix the titles),
in overlay_recall.py's layout, so it is scored like the overlay test.
  real-scene  title cards and credits over the picture (Sintel's opening credits over snow, its title,
              its end credits over the wooden board): a hand-drawn box per frame, the text inside it the
              pixels darker (or lighter) than the box's median by more than a margin
  real-dark   text on a near-black frame (end credits, a 'presents' card): the pixels brighter than 90;
              every third frame whose 480x270 copy is more than 93% black (under 30) and has 40 to
              30,000 pixels over 150 (stats.json, written beside the frames)
The frames are Sintel's and Spring's first 120 s and last 300 s at one frame a second
($TEXT_MASK_REAL_TITLES/frames, README.md); the boxes below were drawn by eye on their contact sheets.
Writes <out>/<kind>/<n>.png, <n>_label.png and <out>/index.json.
Usage: python -I real_title_test.py <frames-dir> <out-dir>
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    frames, out = Path(sys.argv[1]), Path(sys.argv[2])
    stats = frames.parent / 'stats.json'
    if not stats.exists():  # per frame: the share of black pixels and the number of bright ones, at 480x270
        rows = []
        for f in sorted(frames.glob('*.png')):
            small = np.asarray(Image.open(f).convert('L').resize((480, 270)), np.float32)
            rows.append((f.name, float((small < 30).mean()), int((small > 150).sum())))
        stats.write_text(json.dumps(rows))
    # frame: (box x0, y0, x1, y1 in the 1920-wide frame, polarity: -1 dark text, +1 light text)
    # (box, polarity, margin); polarity 0: the text is what differs from the same shot without it (margin's frame).
    BOXES = {
        'sintel_head_006': ((340, 350, 1570, 450), -1, 18),
        'sintel_head_011': ((440, 270, 1150, 340), -1, 18),
        'sintel_head_016': ((840, 570, 1560, 620), -1, 18),
        'sintel_head_095': ((520, 255, 1290, 485), 0, 'sintel_head_100'),
        'sintel_tail_290': ((660, 140, 1240, 700), +1, 70),
    }
    index = []
    (out / 'real-scene').mkdir(parents=True, exist_ok=True)
    (out / 'real-dark').mkdir(parents=True, exist_ok=True)
    for n, (name, ((x0, y0, x1, y1), pol, margin)) in enumerate(BOXES.items()):
        im = np.asarray(Image.open(frames / f'{name}.png').convert('RGB'))
        lum = im.astype(np.float32).mean(2)
        box = lum[y0:y1, x0:x1]
        med = np.median(box)
        if pol == 0:
            other = np.asarray(Image.open(frames / f'{margin}.png').convert('RGB'), np.float32).mean(2)[y0:y1, x0:x1]
            t = np.abs(box - other) > 20
        else:
            t = (box < med - margin) if pol < 0 else (box > med + margin)
        lab = np.zeros(lum.shape, np.uint8)
        lab[y0:y1, x0:x1] = t * 255
        Image.fromarray(im).save(out / 'real-scene' / f'{n:04d}.png')
        Image.fromarray(lab).save(out / 'real-scene' / f'{n:04d}_label.png')
        index.append(dict(kind='real-scene', n=n, frame=name))
    # Text on black: every third candidate frame (the credits roll slowly), the bright pixels as the text.
    cand = [s[0] for s in json.loads(stats.read_text()) if s[1] > .93 and 40 < s[2] < 30000][::3]  # black, not a dark scene
    for n, name in enumerate(cand):
        im = np.asarray(Image.open(frames / name).convert('RGB'))
        lab = (im.astype(np.float32).mean(2) > 90).astype(np.uint8) * 255
        if (lab > 0).sum() < 50:
            continue
        Image.fromarray(im).save(out / 'real-dark' / f'{n:04d}.png')
        Image.fromarray(lab).save(out / 'real-dark' / f'{n:04d}_label.png')
        index.append(dict(kind='real-dark', n=n, frame=name))
    (out / 'index.json').write_text(json.dumps(index))
    print({k: sum(1 for r in index if r['kind'] == k) for k in ('real-scene', 'real-dark')})


if __name__ == '__main__':
    main()
