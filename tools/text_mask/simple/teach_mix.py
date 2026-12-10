"""The training mix of the teacher's labels after the readers' audit (teach_audit/part_*.json): the 848 real frames,
every unused picture the teacher marked text on, the pictures the teacher left empty where the simple net has a blob,
and EMPTY more empty ones drawn at random. Changes to the teacher's labels:
  a line on an unused picture     -> ignore (the sheets: lace, bridges, rails, and text taken for lines)
  text on a picture read 'wrong'  -> no    (scene signs, pattern, objects: the readers' label, not the teacher's)
  text on a picture read 'mixed'  -> ignore
Unchanged items are hard links (no space). With 'nl' every item asks nothing about lines (the mix the simple model
trains with: lines are taught by the drawn pictures alone, run teachnl of 12-09). teach_mix.py <out> [nl]"""
import json
import os
import random
import sys
from collections import Counter
from pathlib import Path

import cv2
import numpy as np

EMPTY = 1500
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
from elements import CUT  # noqa: E402

# An ignored stroke's value: over 'no' (5 and under) and under the cut. The final audit of 12-10 found 60 written
# here, which is over the cut (38): 'ignore' was being taught as text.
IGNORED = CUT // 2
assert 5 < IGNORED < CUT

B = (paths.p1() / 'teach_all/s27')
A = paths.SIMPLE_LABELS / 'teach_audit'
out = Path(sys.argv[1]) / 's27'
out.mkdir(parents=True)
NL = sys.argv[2:] == ['nl']
stats = json.load(open(B / 'stats.json'))
index = json.loads((B / 'index.json').read_text(encoding='utf-8'))
man = json.loads((B / 'manifest.json').read_text(encoding='utf-8'))
wrong, mixed, seen = set(), set(), 0
for f in sorted(A.glob('part_*.json')):
    p = json.loads(f.read_text(encoding='utf-8'))
    wrong |= set(p['wrong'])
    mixed |= set(p['mixed'])
    seen += p['seen']
text = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] > 0]
# no picture of a test set trains (found 12-09: the 90 test photos and 9 sorted anime backgrounds were in the mine)
R = paths.research()
tests = {Path(r['file']).name for r in json.load(open(R / 'p1/eval2_tier/free.json', encoding='utf-8'))}
tests |= {p.name for d in ('fp-test-20261130', 'fp-test2-20261130', 'overlay-test-20261201', 'real-titles-20261201')
          for p in (R / d).rglob('*.*')}
sorted_ = {p.stem.split('-')[1] for p in (R / 'mined-sorted-20261201').rglob('animebg-*.jpg')}
test = {k for k, s in enumerate(stats) if s['kind'] != 'real' and (
    index[k][2] in tests or (s['kind'] == 'anime' and Path(index[k][2]).stem[-5:] in sorted_))}
print('test pictures left out', len(test))
assert seen == len(text) and (wrong | mixed) <= set(text) and not wrong & mixed, (seen, len(text))
text = [k for k in text if k not in test]
hard = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] == 0 and s['simple'][1] >= 125
        and k not in test]
rest = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] == 0 and s['simple'][1] < 125
        and k not in test]
random.Random(27).shuffle(rest)
keep = [k for k, s in enumerate(stats) if s['kind'] == 'real'] + text + hard + rest[:EMPTY]
random.Random(28).shuffle(keep)
new_index, shapes, kinds = [], [], Counter()
K = np.ones((5, 5), np.uint8)
for n, k in enumerate(keep):
    os.link(B / f'{k:06d}.png', out / f'{n:06d}.png')
    s = stats[k]
    kind = ('real' if s['kind'] == 'real' else 'wrong' if k in wrong else 'mixed' if k in mixed else
            'text' if s['text'] else 'hard' if s['simple'][1] >= 125 else 'empty')
    kinds[kind] += 1
    if not NL and (kind == 'real' or (kind in ('hard', 'empty', 'text') and not s['lines'])):
        os.link(B / f'{k:06d}.npz', out / f'{n:06d}.npz')
    else:
        z = dict(np.load(B / f'{k:06d}.npz'))
        z['deco_ignore'] = np.maximum(z['deco_ignore'], (z['deco'] > 0).astype(np.uint8))
        if NL:
            z['deco_ignore'][:] = 1
        z['deco'][:] = 0
        z['deco_piece'][:] = 0
        if kind == 'wrong':
            for key in ('stroke', 'lo', 'hi', 'ignore', 'element', 'in_unit'):
                z[key][:] = 0
            z['wordless'][:] = 255
        elif kind == 'mixed':
            marked = z['stroke'] > 5
            for key in ('stroke', 'lo', 'hi'):
                z[key][marked] = IGNORED
            z['ignore'] = np.maximum(z['ignore'], cv2.dilate(marked.astype(np.uint8), K))
            z['element'][:] = 0
        np.savez_compressed(out / f'{n:06d}.npz', **z)
    new_index.append([n, index[k][1] + '/' + kind, index[k][2]])
    shapes.append(man['shapes'][k])
man.update(n=len(keep), shapes=shapes, mix=dict(kinds))
(out / 'manifest.json').write_text(json.dumps(man), encoding='utf-8')
(out / 'index.json').write_text(json.dumps(new_index, ensure_ascii=False), encoding='utf-8')
print(dict(kinds), 'total', len(keep))
print('shapes', sorted(Counter(shapes).items()))
