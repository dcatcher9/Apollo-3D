"""Export the pictures of a mining run that the eye check found free of text (every picture on a checked
sheet that the check files do not list as text; mine_pictures.py says their form) as JPEGs, long side at
most 1920, into one folder ($TEXT_MASK_MINED/<source>: hard backgrounds, read by build_pools.py). Writes
kept.json there (number, picture, protected px).

Usage: python -I mine_export.py <mine-out-dir> animebg:<download-dir> | dir:<folder> <out-dir> <check.jsonl>...
"""
import io
import json
import sys
from pathlib import Path

from PIL import Image

if len(sys.argv) < 5:
    raise SystemExit(__doc__)
out, src, dst = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
kind, base = src.split(':', 1)
base = Path(base)
text = set()
sheets = set()
for c in sys.argv[4:]:
    for line in Path(c).read_text(encoding='utf8').splitlines():
        if line.strip():
            r = json.loads(line)
            sheets.add(r['sheet'])
            text.update(int(n) for n in r['text'])
pics = json.loads((out / 'pictures.json').read_text(encoding='utf8'))
checked = [p for p in pics if f"p{p['n'] // 12:03d}" in sheets]
keep = [p for p in checked if p['n'] not in text]
print(f'{len(pics)} pictures, {len(checked)} on checked sheets, {len(text)} with text, {len(keep)} kept')
index = {}
if kind == 'animebg':
    for idx in base.glob('bg-*.json'):
        for name, e in json.loads(idx.read_text(encoding='utf8'))['files'].items():
            index[f'{idx.stem}.tar/{name}'] = (idx.with_suffix('.tar'), e)
dst.mkdir(parents=True, exist_ok=True)
for p in keep:
    if kind == 'animebg':
        tar, e = index[p['picture']]
        with open(tar, 'rb') as f:
            f.seek(e['offset'])
            im = Image.open(io.BytesIO(f.read(e['size'])))
    else:
        im = Image.open(base / p['picture'])
    im.draft('RGB', (1920, 1920))
    im = im.convert('RGB')
    if max(im.size) > 1920:
        s = 1920 / max(im.size)
        im = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS)
    im.save(dst / f"{out.name}-{p['n']:05d}.jpg", quality=92)
(dst / 'kept.json').write_text(json.dumps(keep))
print('wrote', len(keep), 'to', dst)
