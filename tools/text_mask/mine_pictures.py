"""Per-picture sheets of a mining run (mine.py's regions.json) for the eye check of whole pictures: each
tile is the whole picture (long side 512) with the protected regions boxed in green, its four largest
regions magnified below and the picture's number on top; 12 tiles a sheet (pictures/pNNN.jpg). Writes
pictures.json (number -> picture name, protected px) beside them.

The eye check writes one jsonl line per sheet, {"sheet": "p000", "text": [numbers of pictures with text]},
read by mine_export.py. With MINE_ONLY=<check.jsonl>;... only the pictures those lines list as text are
drawn, into pictures-text/ (the numbers stay those of the full run), for the second check that sorts them
(mine_sort_export.py).

Usage: [MINE_ONLY=...] python -I mine_pictures.py <mine-out-dir> animebg:<download-dir> | dir:<folder>
"""
import io
import json
import os
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

if len(sys.argv) != 3:
    raise SystemExit(__doc__)
out, src = Path(sys.argv[1]), sys.argv[2]
kind, base = src.split(':', 1)
base = Path(base)
reg = json.loads((out / 'regions.json').read_text(encoding='utf8'))['regions']
pics = {}
for r in reg:
    p = pics.setdefault(r['picture'], dict(picture=r['picture'], px=0, boxes=[], size=r['size']))
    p['px'] += r['px']
    p['boxes'].append(r['box'])
order = sorted(pics.values(), key=lambda p: p['picture'])
index = {}
if kind == 'animebg':
    for idx in base.glob('bg-*.json'):
        for name, e in json.loads(idx.read_text(encoding='utf8'))['files'].items():
            index[f'{idx.stem}.tar/{name}'] = (idx.with_suffix('.tar'), e)


def load(name):
    if kind == 'animebg':
        tar, e = index[name]
        with open(tar, 'rb') as f:
            f.seek(e['offset'])
            im = Image.open(io.BytesIO(f.read(e['size'])))
    else:
        im = Image.open(base / name)
    im.draft('RGB', (1024, 1024))
    return im.convert('RGB')


only = None
if os.environ.get('MINE_ONLY'):
    only = set()
    for c in os.environ['MINE_ONLY'].split(';'):
        for line in Path(c).read_text(encoding='utf8').splitlines():
            if line.strip():
                only.update(int(n) for n in json.loads(line)['text'])
tiles = []
for n, p in enumerate(order):
    p['n'] = n
    if only is not None and n not in only:
        continue
    full = load(p['picture'])
    w, h = p['size']
    kf = full.width / w
    s = 512 / max(full.size)
    im = full.resize((max(1, round(full.width * s)), max(1, round(full.height * s))), Image.BILINEAR)
    d = ImageDraw.Draw(im)
    k = im.width / w
    for x0, y0, x1, y1 in p['boxes']:
        d.rectangle([x0 * k, y0 * k, x1 * k, y1 * k], outline=(40, 255, 40), width=2)
    c = Image.new('RGB', (520, 680), (25, 25, 25))
    c.paste(im, (4, 24))
    # The four biggest boxes, magnified, under the picture: signatures and small titles are readable there.
    big = sorted(p['boxes'], key=lambda b: -(b[2] - b[0]) * (b[3] - b[1]))[:4]
    for j, (x0, y0, x1, y1) in enumerate(big):
        cr = full.crop((round(x0 * kf), round(y0 * kf), round(x1 * kf), round(y1 * kf)))
        cr.thumbnail((126, 126))
        if cr.width < 60 and cr.height < 60:
            cr = cr.resize((cr.width * 2, cr.height * 2), Image.NEAREST)
        c.paste(cr, (4 + j * 129, 548))
    ImageDraw.Draw(c).text((6, 5), f'#{n}', fill=(255, 255, 0))
    tiles.append(np.asarray(c))
if only is None:
    (out / 'pictures.json').write_text(json.dumps([dict(n=p['n'], picture=p['picture'], px=p['px']) for p in order]))
pd = out / ('pictures' if only is None else 'pictures-text')
pd.mkdir(exist_ok=True)
for s in range(0, len(tiles), 12):
    part = tiles[s:s + 12]
    part += [np.zeros_like(tiles[0])] * (-len(part) % 4)
    Image.fromarray(np.concatenate([np.concatenate(part[r:r + 4], 1) for r in range(0, len(part), 4)], 0)).save(
        pd / f'p{s // 12:03d}.jpg', quality=85)
print(len(tiles), 'pictures,', -(-len(tiles) // 12), 'sheets in', pd)
