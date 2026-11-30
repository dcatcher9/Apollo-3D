"""Prepare the cut drawn/flat frames (film_frames.py) as training backgrounds.

Usage: python -I film_plates.py <frames-dir> <out-dir>

Each PNG is decoded (anything that does not decode as an RGB picture is skipped), the black bars of
letterboxed or pillarboxed films are cut away, blank frames and repeats of the shot before are
dropped, and the picture is written at 1920 wide (q95), as plates.py writes its frames. Contact
sheets of the whole kept frames, labelled by name, are written so frames with text of any kind can
be found by eye and listed in <out-dir>/drop.txt.
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
plates = dst / 'plates'
plates.mkdir(parents=True, exist_ok=True)
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 20)
Image.MAX_IMAGE_PIXELS = 4096 * 4096


def content_box(a):
    """Rows and columns that are not part of a dark, flat bar at the edge."""
    g = a.mean(2)
    row_dark = (g.mean(1) < 10) & (g.std(1) < 6)
    col_dark = (g.mean(0) < 10) & (g.std(0) < 6)
    ys = np.where(~row_dark)[0]
    xs = np.where(~col_dark)[0]
    if len(ys) < 50 or len(xs) < 50:
        return None
    return ys[0], ys[-1] + 1, xs[0], xs[-1] + 1


kept, skipped = [], []
prev = {}
for f in sorted(src.glob('*.png')):
    try:
        with Image.open(f) as im:
            if im.format != 'PNG':
                raise ValueError(im.format)
            a = np.asarray(im.convert('RGB'))
    except Exception as e:  # noqa: BLE001 - untrusted input: skip anything that does not decode
        skipped.append((f.name, f'decode {e}'))
        continue
    box = content_box(a)
    if box is None:
        skipped.append((f.name, 'blank'))
        continue
    y0, y1, x0, x1 = box
    a = a[y0:y1, x0:x1]
    small = np.asarray(Image.fromarray(a).resize((64, 36))).astype(np.float32)
    key = f.name.rsplit('_', 1)[0]
    if small.std() < 6:
        skipped.append((f.name, 'flat'))
        continue
    if key in prev and np.abs(small - prev[key]).mean() < 2.5:
        skipped.append((f.name, 'same shot'))
        continue
    prev[key] = small
    h, w = a.shape[:2]
    out = Image.fromarray(a).resize((1920, max(1, round(h * 1920 / w))), Image.BICUBIC if w < 1920 else Image.LANCZOS)
    name = f'drawn_{f.stem}.jpg'
    out.save(plates / name, quality=95)
    kept.append((name, f'{w}x{h}'))

(dst / 'prepare.json').write_text(json.dumps({'kept': kept, 'skipped': skipped}, indent=1))
print(len(kept), 'kept;', len(skipped), 'skipped')
for s in skipped:
    print('  skipped', *s)

# Contact sheets: 3 x 4 whole frames a sheet, so text anywhere in a frame can be seen.
names = [k for k, _ in kept]
for s in range(0, len(names), 12):
    tiles = []
    for n in names[s:s + 12]:
        im = Image.open(plates / n)
        im.thumbnail((640, 360))
        c = Image.new('RGB', (640, 392), (20, 20, 20))
        c.paste(im, (0, 32))
        ImageDraw.Draw(c).text((6, 4), n, font=font, fill=(240, 240, 240))
        tiles.append(np.asarray(c))
    while len(tiles) % 3:
        tiles.append(np.zeros_like(tiles[0]))
    rows = [np.concatenate(tiles[i:i + 3], 1) for i in range(0, len(tiles), 3)]
    Image.fromarray(np.concatenate(rows, 0)).save(dst / f'sheet_{s // 12:02d}.jpg', quality=85)
