"""Compose line-drawing backgrounds from Quick, Draw! doodles (CC BY 4.0, Google).

Usage: python -I quickdraw_compose.py <download-dir> <out-dir> [count]

The downloaded .bin files are the first MiB of each category file (fetch_quickdraw.sh), so the last
record of each is usually cut off. They are untrusted: parsed byte by byte with struct, every
length checked, and a record that runs past the end ends the file. Only drawings the game recognized
are used (players sometimes write the word instead of drawing it).

Each picture is 1920x1080: a white, light flat or light graded paper, and 3-12 doodles in dark
strokes 2-8 px wide, 120-620 px tall, more of them in the lower half where the host reads its band.
Drawn at twice the size and shrunk, so the strokes are smooth as a video's are. Written as JPEG q95
with contact sheets for the check by eye.
"""
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
count = int(sys.argv[3]) if len(sys.argv) > 3 else 300
out = dst / 'composed'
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


library = {}
for f in sorted(src.glob('*.bin')):
    library[f.stem] = read(f)
    print(f.stem, len(library[f.stem]))
cats = [c for c in library if library[c]]
rng = np.random.default_rng(20261130)
S = 2  # drawn at twice the size


def paper():
    k = rng.random()
    if k < .6:
        c = rng.integers(236, 256, 3) if rng.random() < .5 else np.full(3, rng.integers(238, 256))
        a = np.ones((1080 * S, 1920 * S, 3), np.float32) * c
    elif k < .85:
        a = np.ones((1080 * S, 1920 * S, 3), np.float32) * rng.integers(170, 250, 3)
    else:
        top, bottom = rng.integers(200, 256, 3), rng.integers(200, 256, 3)
        t = np.linspace(0, 1, 1080 * S, dtype=np.float32)[:, None, None]
        a = np.broadcast_to(top * (1 - t) + bottom * t, (1080 * S, 1920 * S, 3)).copy()
        a += rng.normal(0, 2.5, a.shape).astype(np.float32)
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))


for i in range(count):
    im = paper()
    d = ImageDraw.Draw(im)
    dark = rng.random() < .8
    ink = tuple(int(v) for v in (rng.integers(0, 50, 3) if dark else rng.integers(20, 110, 3)))
    width = int(rng.integers(2, 9)) * S
    for _ in range(int(rng.integers(3, 13))):
        c = cats[int(rng.integers(len(cats)))]
        strokes = library[c][int(rng.integers(len(library[c])))]
        size = rng.uniform(120, 620) * S
        scale = size / 255
        cx = rng.uniform(-.05, 1.05) * 1920 * S
        cy = (rng.uniform(.45, 1.1) if rng.random() < .65 else rng.uniform(-.05, 1.05)) * 1080 * S
        flip = -1 if rng.random() < .5 else 1
        for s in strokes:
            p = np.empty_like(s)
            p[:, 0] = cx + flip * (s[:, 0] - 127.5) * scale
            p[:, 1] = cy + (s[:, 1] - 127.5) * scale
            pts = [tuple(map(float, q)) for q in p]
            if len(pts) > 1:
                d.line(pts, fill=ink, width=width, joint='curve')
            else:
                d.ellipse([pts[0][0] - width / 2, pts[0][1] - width / 2, pts[0][0] + width / 2, pts[0][1] + width / 2], fill=ink)
    im.resize((1920, 1080), Image.LANCZOS).save(out / f'qd_{i:04d}.jpg', quality=95)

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
    Image.fromarray(np.concatenate(rows, 0)).save(dst / f'sheet_{s // 12:02d}.jpg', quality=85)
print(count, 'composed')
