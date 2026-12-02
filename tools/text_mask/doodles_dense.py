"""Compose denser line-drawing backgrounds from Quick, Draw! doodles (CC BY 4.0, Google): the kind of
drawing the first composed set (doodles.py) lacks.

Usage: python -I doodles_dense.py <download-dir> <out-dir> [count] [columns]

With `columns` the rows stand upright instead: doodles of 60-170 px piled one above the other, as a
stack of things or a standing crowd, negatives for the column part of the protect region (MASK_AXES);
written to composed3/ as qd3_*.jpg.

Besides scattered doodles as before, each picture has one to three of:
  rows     doodles of 60-170 px (taller than caption letters) packed side by side in a horizontal row, as a crowd or a shelf,
           often across the line 30% above the bottom (the top of the host's 16:9 band);
  fills    closed strokes filled solid with the ink;
  hatching parallel lines inside the closed strokes of a doodle.
Strokes are 2-10 px wide. The parsing of the untrusted .bin files is the same as doodles.py.
"""
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFont

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
count = int(sys.argv[3]) if len(sys.argv) > 3 else 300
columns = len(sys.argv) > 4 and sys.argv[4] == 'columns'
# A fifth argument is a seed of a held-out test set: its pictures go to test2/ or test3/ as qdt2_/qdt3_*.jpg.
test_seed = int(sys.argv[5]) if len(sys.argv) > 5 else None
out = dst / (('test3' if columns else 'test2') if test_seed is not None else 'composed3' if columns else 'composed2')
prefix = ('qdt3' if columns else 'qdt2') if test_seed is not None else 'qd3' if columns else 'qd2'
out.mkdir(parents=True, exist_ok=True)


def read(path):
    data = path.read_bytes()
    pos, drawings = 0, []
    while True:
        head = 8 + 2 + 1 + 4 + 2
        if pos + head > len(data):
            break
        recognized = data[pos + 10]
        (n_strokes,) = struct.unpack_from('<H', data, pos + 15)
        pos += head
        strokes, ok = [], True
        for _ in range(n_strokes):
            if pos + 2 > len(data):
                ok = False
                break
            (n,) = struct.unpack_from('<H', data, pos)
            pos += 2
            if pos + 2 * n > len(data):
                ok = False
                break
            x = np.frombuffer(data, np.uint8, n, pos).astype(np.float32)
            y = np.frombuffer(data, np.uint8, n, pos + n).astype(np.float32)
            pos += 2 * n
            strokes.append(np.stack([x, y], 1))
        if not ok:
            break
        if recognized and strokes and len(strokes) <= 60:
            drawings.append(strokes)
    return drawings


library = {f.stem: read(f) for f in sorted(src.glob('*.bin'))}
cats = [c for c in library if library[c]]
rng = np.random.default_rng(test_seed if test_seed is not None else 20261202 if columns else 20261201)
S = 2
W, H = 1920 * S, 1080 * S
BAND_TOP = (1080 - 320) * S


def paper():
    k = rng.random()
    if k < .65:
        c = np.full(3, rng.integers(238, 256)) if rng.random() < .6 else rng.integers(232, 256, 3)
        a = np.ones((H, W, 3), np.float32) * c
    elif k < .85:
        a = np.ones((H, W, 3), np.float32) * rng.integers(170, 250, 3)
    else:
        top, bottom = rng.integers(200, 256, 3), rng.integers(200, 256, 3)
        t = np.linspace(0, 1, H, dtype=np.float32)[:, None, None]
        a = np.broadcast_to(top * (1 - t) + bottom * t, (H, W, 3)).copy()
        a += rng.normal(0, 2.5, a.shape).astype(np.float32)
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))


def place(strokes, cx, cy, size, flip):
    scale = size / 255
    res = []
    for s in strokes:
        p = np.empty_like(s)
        p[:, 0] = cx + flip * (s[:, 0] - 127.5) * scale
        p[:, 1] = cy + (s[:, 1] - 127.5) * scale
        res.append([tuple(map(float, q)) for q in p])
    return res


def closed(pts, size):
    if len(pts) < 4:
        return False
    a, b = np.array(pts[0]), np.array(pts[-1])
    return np.hypot(*(a - b)) < .2 * size


def doodle(im, d, ink, width, cx, cy, size, fill=False, hatch=False):
    c = cats[int(rng.integers(len(cats)))]
    pts_all = place(library[c][int(rng.integers(len(library[c])))], cx, cy, size, -1 if rng.random() < .5 else 1)
    shapes = [p for p in pts_all if closed(p, size)]
    if (fill or hatch) and shapes:
        mask = Image.new('L', im.size, 0)
        md = ImageDraw.Draw(mask)
        for p in shapes:
            if rng.random() < .7:
                md.polygon(p, fill=255)
        if hatch:
            lines = Image.new('L', im.size, 0)
            ld = ImageDraw.Draw(lines)
            step = rng.uniform(6, 18) * S
            ang = rng.uniform(0, np.pi)
            dx, dy = np.cos(ang), np.sin(ang)
            r = size
            for o in np.arange(-r, r, step):
                px, py = cx - dy * o, cy + dx * o
                ld.line([(px - dx * r, py - dy * r), (px + dx * r, py + dy * r)], fill=255, width=max(S, width // 2))
            mask = ImageChops.multiply(mask, lines)
        im.paste(ink, mask=mask)
    for p in pts_all:
        if len(p) > 1:
            d.line(p, fill=ink, width=width, joint='curve')
        else:
            d.ellipse([p[0][0] - width / 2, p[0][1] - width / 2, p[0][0] + width / 2, p[0][1] + width / 2], fill=ink)


for i in range(count):
    im = paper()
    d = ImageDraw.Draw(im)
    dark = rng.random() < .85
    ink = tuple(int(v) for v in (rng.integers(0, 45, 3) if dark else rng.integers(20, 110, 3)))
    width = int(rng.integers(2, 11)) * S
    modes = set(rng.choice(['rows', 'fills', 'hatching'], int(rng.integers(1, 4)), replace=False))
    for _ in range(int(rng.integers(1, 6))):  # scattered doodles as before
        doodle(im, d, ink, width, rng.uniform(-.05, 1.05) * W, rng.uniform(-.05, 1.05) * H, rng.uniform(120, 620) * S,
               fill='fills' in modes and rng.random() < .5, hatch='hatching' in modes and rng.random() < .5)
    if 'rows' in modes and columns:
        for _ in range(int(rng.integers(1, 4))):
            size = rng.uniform(60, 170) * S
            x = rng.uniform(.03, .97) * W
            y = rng.uniform(-.1, .5) * H
            end = y + rng.uniform(.25, .8) * H
            w_row = max(S, int(width * rng.uniform(.4, 1.)))
            while y < end:
                doodle(im, d, ink, w_row, x + rng.uniform(-.15, .15) * size, y, size * rng.uniform(.8, 1.2),
                       fill='fills' in modes and rng.random() < .4, hatch='hatching' in modes and rng.random() < .4)
                y += size * rng.uniform(.45, 1.0)
    elif 'rows' in modes:
        for _ in range(int(rng.integers(1, 3))):
            size = rng.uniform(60, 170) * S
            y = BAND_TOP + rng.uniform(-.6, .5) * size if rng.random() < .6 else rng.uniform(.1, 1.0) * H
            x = rng.uniform(-.1, .6) * W
            end = x + rng.uniform(.2, .8) * W
            w_row = max(S, int(width * rng.uniform(.4, 1.)))
            while x < end:
                doodle(im, d, ink, w_row, x, y + rng.uniform(-.15, .15) * size, size * rng.uniform(.8, 1.2),
                       fill='fills' in modes and rng.random() < .4, hatch='hatching' in modes and rng.random() < .4)
                x += size * rng.uniform(.45, 1.0)
    im.resize((1920, 1080), Image.LANCZOS).save(out / f'{prefix}_{i:04d}.jpg', quality=95)

font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 20)
names = sorted(p.name for p in out.glob('*.jpg'))
for s in range(0, len(names), 12):
    tiles = []
    for n in names[s:s + 12]:
        t = Image.open(out / n)
        t.thumbnail((640, 360))
        c = Image.new('RGB', (640, 392), (20, 20, 20))
        c.paste(t, (0, 32))
        ImageDraw.Draw(c).text((6, 4), n, font=font, fill=(240, 240, 240))
        tiles.append(np.asarray(c))
    while len(tiles) % 3:
        tiles.append(np.zeros_like(tiles[0]))
    rows = [np.concatenate(tiles[k:k + 3], 1) for k in range(0, len(tiles), 3)]
    Image.fromarray(np.concatenate(rows, 0)).save(dst / f'sheet2_{s // 12:02d}.jpg', quality=85)
print(count, 'composed')
