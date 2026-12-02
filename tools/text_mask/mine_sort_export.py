"""Export the sorted text pictures of a mining run (owner, 1 December 2026: the pictures with text, sorted
by eye on mine_pictures.py's pictures-text/ sheets; one jsonl line per picture, {"n": 12, "kind":
"scene" | "overlay" | "both" | "none" | "unclear", "what": [...], "tilted": false}) as JPEGs, long side at
most 1920, into $TEXT_MASK_SORTED/<source>:
  train/  - text of the scene only and no text after all: whole pictures, nothing protected (hard backgrounds)
  test-scene/  - every second scene-only picture (seed 3 order) held out: a real scene-text test group
  test-overlay/  - overlay-only pictures whose overlay text is level: a real overlay test group
'both' and 'unclear' are left out. Writes sort.json there.

Usage: python -I mine_sort_export.py <mine-out-dir> animebg:<dir> | dir:<dir> <out-dir> <hold-out scene: 1|0> <sort.jsonl>...
"""
import io
import json
import random
import sys
from pathlib import Path

from PIL import Image

if len(sys.argv) < 6:
    raise SystemExit(__doc__)
out, src, dst, hold = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3]), sys.argv[4] == '1'
kind, base = src.split(':', 1)
base = Path(base)
rows = {}
for c in sys.argv[5:]:
    for line in Path(c).read_text(encoding='utf8').splitlines():
        if line.strip():
            r = json.loads(line)
            rows[int(r['n'])] = r
pics = {p['n']: p for p in json.loads((out / 'pictures.json').read_text(encoding='utf8'))}
scene = sorted(n for n, r in rows.items() if r['kind'] == 'scene')
random.Random(3).shuffle(scene)
test_scene = set(scene[::2]) if hold else set()
groups = {'train': [], 'test-scene': [], 'test-overlay': []}
for n, r in sorted(rows.items()):
    if r['kind'] in ('scene', 'none'):
        groups['test-scene' if n in test_scene else 'train'].append(n)
    elif r['kind'] == 'overlay' and not r.get('tilted'):
        groups['test-overlay'].append(n)
index = {}
if kind == 'animebg':
    for idx in base.glob('bg-*.json'):
        for name, e in json.loads(idx.read_text(encoding='utf8'))['files'].items():
            index[f'{idx.stem}.tar/{name}'] = (idx.with_suffix('.tar'), e)
for g, ns in groups.items():
    d = dst / g
    d.mkdir(parents=True, exist_ok=True)
    for n in ns:
        name = pics[n]['picture']
        if kind == 'animebg':
            tar, e = index[name]
            with open(tar, 'rb') as f:
                f.seek(e['offset'])
                im = Image.open(io.BytesIO(f.read(e['size'])))
        else:
            im = Image.open(base / name)
        im.draft('RGB', (1920, 1920))
        im = im.convert('RGB')
        if max(im.size) > 1920:
            s = 1920 / max(im.size)
            im = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS)
        im.save(d / f'{out.name}-{n:05d}.jpg', quality=92)
    print(g, len(ns))
(dst / 'sort.json').write_text(json.dumps({g: [dict(rows[n], picture=pics[n]['picture']) for n in ns] for g, ns in groups.items()}))
