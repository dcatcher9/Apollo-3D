"""Turn rough labeller boxes into region-grid label maps (round "real", owner 12-02).

THE RULE (owner 12-02: three labels, simple and the same everywhere: real labels, synthetic data and tests):
- POSITIVE: text laid over the picture that you can read: subtitles, captions, titles and title logos, notices
  ("剧情虚构 仅供娱乐"), name cards, channel and uploader names, credits, lists, chapter bars, the text of pasted
  screenshots, slides and inserted panels; any size, any angle, any corner. The decorations that belong to such
  text are part of it, in its direction (owner 12-03): lines (a divider beside a title column, a card's border, a
  bar under a title) and small ornaments (stickers, ribbons, brush wisps around a title). Box the decoration
  itself, not the card it borders: a box's inside is not positive, only its ink (see Mechanics).
- LOGO: a channel's or broadcaster's mark laid on the picture near a corner (in the outer quarter of the width and
  of the height), a drawing with or without letters; the letters that are part of the mark (a wordmark) are the
  logo's, a name written beside it is POSITIVE (owner 12-03: logos are protected). The corner logo branch protects
  it; the text region is not asked about it, in real labels and synthetic data alike (train.py),
  and the scores count its protection as right. Away from the corners a drawing is not a logo: NEGATIVE (its
  letters, if any, POSITIVE).
- IGNORE: what you cannot decide: overlay text or a logo you can barely see (see-through watermarks, blurred or
  cut-off text; the synthetic data draws this line at 75% opacity: the model is free to protect it), and anything
  else you are unsure of. An icon of the scene stays negative however faint (owner 12-03).
- NEGATIVE: everything else: text belonging to the filmed or drawn scene (clothing, signs, books, screens and
  papers in the scene) and everything that is not text (lines of the scene, icons of the scene, player buttons,
  jewellery, textures).

Labels: <frames>/_prelabel/labels/<source>.json = {"<stem>": [{"kind": "pos" | "logo" | "ignore", "box": [x0, y0,
x1, y1]}, ...], ...}, boxes in percent of the frame (0..100), one entry for EVERY frame (an empty list = all
negative; a missing frame is not used). Unboxed = negative. Older labels say "row" or "col" instead of "pos": the
same positive with its direction given; for "pos" a box more than 1.5 times as tall as wide (in region cells) is a
column, else a row (model.py's region axes). An optional "why" says where a box came from. A decoration's box carries
"deco": true and its text's direction ("row" or "col"); real_data.py gives it no unit and a normal line's weight.
Mechanics, not rules: in a positive box only the ink cells (prelabel.py) are positive; its other cells and a ring of
2 cells around it are ignored, so a rough box never makes the overlay's own strokes negative. A logo box is logo in
whole (the logo's drawing is not ink), with the same ring. Snapping to whole ink pieces was tried and failed: at the
region grid a subtitle, the shirt text behind it and a vertical title above it are one piece.
The positives can only be where the prelabel model saw ink: a positive box whose ink covers under LOW_INK of its
cells is listed in <frames>/_prelabel/low_ink.json (text that model misses, to look at by eye).

Out: <frames>/_prelabel/maps/<source>/<stem>.png at the region grid: 0 negative, 1 row, 2 column, 3 logo, 255
ignore; <frames>/_prelabel/check/<source>/<stem>.jpg: the frame with row cells green, column cells blue, logo cells
orange, ignored grey.
Usage: python -I apply_labels.py <frames dir> [source ...]
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage

KIND = {'row': 1, 'col': 2}
LOGO = 3
LOW_INK = .1  # a positive box whose ink covers less of its cells is listed for an eye check


def label_map(ink, boxes):
    """-> (the label map, the indices of the positive boxes with little ink)."""
    gh, gw = ink.shape
    out = np.zeros((gh, gw), np.uint8)
    ring = np.zeros_like(ink)
    low = []
    for i, b in enumerate(boxes):
        x0, y0, x1, y1 = b['box']
        c0, c1 = int(np.floor(min(x0, x1) / 100 * gw)), int(np.ceil(max(x0, x1) / 100 * gw))
        r0, r1 = int(np.floor(min(y0, y1) / 100 * gh)), int(np.ceil(max(y0, y1) / 100 * gh))
        inside = np.zeros_like(ink)
        inside[max(r0, 0):r1, max(c0, 0):c1] = True
        if b['kind'] == 'ignore':
            out[inside & (out == 0)] = 255
            continue
        if b['kind'] == 'logo':  # whole: positives of text win where they cross it
            out[inside & ((out == 0) | (out == 255))] = LOGO
        else:
            kind = b['kind'] if b['kind'] != 'pos' else ('col' if r1 - r0 > 1.5 * (c1 - c0) else 'row')
            out[inside & ink] = KIND[kind]
            out[inside & ~ink & (out == 0)] = 255
            if inside.any() and (inside & ink).sum() < LOW_INK * inside.sum():
                low.append(i)
        ring |= ndimage.binary_dilation(inside, np.ones((5, 5), bool)) & ~inside
    out[ring & (out == 0)] = 255
    return out, low


def check_picture(rgb, lab, out):
    im = np.asarray(Image.fromarray(rgb).resize((1600, round(rgb.shape[0] * 1600 / rgb.shape[1])))).astype(np.float32)
    big = np.asarray(Image.fromarray(lab).resize((im.shape[1], im.shape[0]), Image.NEAREST))
    for v, c in ((1, (0, 255, 0)), (2, (0, 128, 255)), (LOGO, (255, 140, 0)), (255, (128, 128, 128))):
        sel = big == v
        im[sel] = .45 * im[sel] + .55 * np.array(c, np.float32)
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(im.astype(np.uint8)).save(out, quality=85)


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    frames = Path(sys.argv[1])
    root = frames / '_prelabel'
    files = sorted((root / 'labels').glob('*.json'))
    if len(sys.argv) > 2:
        files = [f for f in files if f.stem in sys.argv[2:]]
    low_p = root / 'low_ink.json'
    low_all = json.loads(low_p.read_text(encoding='utf-8')) if low_p.exists() else {}
    for f in files:
        labels = json.loads(f.read_text(encoding='utf-8'))
        counts = np.zeros(5, np.int64)
        low_all = {k: v for k, v in low_all.items() if not k.startswith(f'{f.stem}/')}  # this source's list is redone
        for stem, boxes in labels.items():
            rel = f'{f.stem}/{stem}'
            ink = np.asarray(Image.open(root / 'ink' / f'{rel}.png')) > 127
            lab, low = label_map(ink, boxes)
            if low:
                low_all[rel] = [boxes[i] for i in low]
            p = root / 'maps' / f'{rel}.png'
            p.parent.mkdir(parents=True, exist_ok=True)
            Image.fromarray(lab).save(p)
            rgb = np.asarray(Image.open(frames / f'{rel}.png').convert('RGB'))
            check_picture(rgb, lab, root / 'check' / f'{rel}.jpg')
            counts += [(lab == 0).sum(), (lab == 1).sum(), (lab == 2).sum(), (lab == LOGO).sum(), (lab == 255).sum()]
        n_low = sum(len(v) for k, v in low_all.items() if k.startswith(f'{f.stem}/'))
        print(f'{f.stem}: {len(labels)} frames; cells row {counts[1]}, column {counts[2]}, logo {counts[3]}, '
              f'ignored {counts[4]}; positive boxes with little ink {n_low}')
    low_p.write_text(json.dumps(low_all, ensure_ascii=False, indent=1), encoding='utf-8')


if __name__ == '__main__':
    sys.exit(main())
