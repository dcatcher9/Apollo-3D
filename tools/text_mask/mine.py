"""Mine a checkpoint's false protection on new text-free-looking pictures (owner, 1 December 2026: the
model finds errors, they are checked by eye). Every picture with 500 or more protected pixels at the
cutoff is a hit: its protected regions go to regions.json and to contact sheets of crops (picture crop,
protected pixels tinted green, the region's number over each tile). mine_pictures.py then makes the
per-picture sheets the eye check reads.

Sources: anime-bg tars (read by the offsets of their bg-NN.json, no extraction), or a folder of pictures.
Pictures are downloaded, untrusted: decoded only by PIL, run with python -I.

The candidate's data was mined with round h4's step 6000 at cutoff 45 ($TEXT_MASK_MINE/<source>).
Usage: MASK_GH=544 MASK_AXES=1 MASK_LOGO_SEP=1 MASK_BRANCH=1 MASK_LOGO_ZONE=.28 python -I mine.py
       <checkpoint> <cut> <out-dir> animebg:<download-dir> | dir:<folder>
"""
import io
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) != 5:
    raise SystemExit(__doc__)

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402
from scipy import ndimage  # noqa: E402

from model import Mask  # noqa: E402

ckpt, cut, out = sys.argv[1], int(sys.argv[2]), Path(sys.argv[3])
src = sys.argv[4]
MIN = 500  # protected pixels that make a picture a hit
out.mkdir(parents=True, exist_ok=True)
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])


def pictures():
    kind, path = src.split(':', 1)
    path = Path(path)
    if kind == 'animebg':
        for idx in sorted(path.glob('bg-*.json')):
            tar = idx.with_suffix('.tar')
            files = json.loads(idx.read_text(encoding='utf8'))['files']
            with open(tar, 'rb') as f:
                for name, e in sorted(files.items()):
                    f.seek(e['offset'])
                    yield f'{tar.name}/{name}', io.BytesIO(f.read(e['size']))
    else:
        files = sorted(p for p in path.rglob('*') if p.suffix.lower() in ('.png', '.jpg', '.jpeg', '.webp'))
        for p in files:
            yield str(p.relative_to(path)), p


def load(f):
    im = Image.open(f)
    im.draft('RGB', (1920, 1920))
    im = im.convert('RGB')
    if max(im.size) > 1920:  # the size of an ordinary frame
        s = 1920 / max(im.size)
        im = im.resize((round(im.width * s), round(im.height * s)), Image.BILINEAR)
    return np.asarray(im)


regions, tiles, n = [], [], 0
seen = hit = 0
for name, f in pictures():
    try:
        im = load(f)
    except Exception as e:  # noqa: BLE001 (a broken download is skipped, not fatal)
        print('skip', name, e)
        continue
    seen += 1
    with torch.no_grad():
        z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0])
    p = z >= cut
    if p.sum() < MIN:
        continue
    hit += 1
    h, w = p.shape
    lab, k = ndimage.label(ndimage.binary_dilation(p, iterations=6))
    for i, sl in enumerate(ndimage.find_objects(lab)):
        px = int(p[sl].sum())
        if px < 100:
            continue
        y0, y1, x0, x1 = sl[0].start, sl[0].stop, sl[1].start, sl[1].stop
        my, mx = max(20, (y1 - y0) // 3), max(20, (x1 - x0) // 3)
        y0, y1, x0, x1 = max(0, y0 - my), min(h, y1 + my), max(0, x0 - mx), min(w, x1 + mx)
        crop = im[y0:y1, x0:x1].copy()
        pp = p[y0:y1, x0:x1]
        tint = crop.copy()
        tint[pp] = (tint[pp] * .45 + np.array([40, 235, 40]) * .55).astype(np.uint8)
        t = Image.fromarray(np.concatenate([crop, tint], 1))
        t.thumbnail((460, 200))
        c = Image.new('RGB', (460, 222), (25, 25, 25))
        c.paste(t, (0, 22))
        ImageDraw.Draw(c).text((4, 4), f'{n}  {px}px  {name[-28:]}', fill=(255, 255, 0))
        tiles.append(np.asarray(c))
        regions.append(dict(n=n, picture=name, box=[x0, y0, x1, y1], px=px, size=[w, h]))
        n += 1
    if seen % 200 == 0:
        print(f'{seen} pictures, {hit} with protection, {n} regions', flush=True)

(out / 'regions.json').write_text(json.dumps(dict(checkpoint=ckpt, cut=cut, source=src, pictures=seen,
                                                  hit=hit, regions=regions), indent=0))
for s in range(0, len(tiles), 48):
    part = tiles[s:s + 48]
    part += [np.zeros_like(tiles[0])] * (-len(part) % 4)
    Image.fromarray(np.concatenate([np.concatenate(part[r:r + 4], 1) for r in range(0, len(part), 4)], 0)).save(
        out / f'sheet_{s // 48:03d}.jpg', quality=82)
print(f'done: {seen} pictures, {hit} with >= {MIN} protected px at cut {cut}, {n} regions, '
      f'{-(-len(tiles) // 48)} sheets in {out}')
