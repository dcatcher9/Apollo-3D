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

import numpy as np

EMPTY = 1500
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
from simple_bank import clear_text, finish_bank, ignore_strokes, label_digest, read_bank  # noqa: E402


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != 'nl'):
        raise SystemExit('usage: teach_mix.py <out> [nl]')

    B = (paths.p1() / 'teach_all/s27')
    A = paths.SIMPLE_LABELS / 'teach_audit'
    out = Path(sys.argv[1]) / 's27'
    NL = sys.argv[2:] == ['nl']
    man, index = read_bank(B)
    stats = json.loads((B / 'stats.json').read_text(encoding='utf-8'))
    if len(stats) != len(index):
        raise ValueError('teacher statistics and index have different lengths')
    wrong, mixed, seen = set(), set(), 0
    for f in sorted(A.glob('part_*.json')):
        p = json.loads(f.read_text(encoding='utf-8'))
        wrong |= set(p['wrong'])
        mixed |= set(p['mixed'])
        seen += p['seen']
    text = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] > 0]
    # no picture of a test set trains (found 12-09: the 90 test photos and 9 sorted anime backgrounds were in the mine)
    R = paths.research()
    free = json.loads((paths.p1() / 'eval2_tier/free.json').read_text(encoding='utf-8'))
    tests = {Path(r['file'].replace('\\', '/')).name for r in free}
    tests |= {p.name for d in ('fp-test-20261130', 'fp-test2-20261130', 'overlay-test-20261201', 'real-titles-20261201')
              for p in (R / d).rglob('*.*')}
    sorted_ = {p.stem.split('-')[1] for p in (R / 'mined-sorted-20261201').rglob('animebg-*.jpg')}
    test = {k for k, s in enumerate(stats) if s['kind'] != 'real' and (
        index[k][2] in tests or (s['kind'] == 'anime' and Path(index[k][2]).stem[-5:] in sorted_))}
    print('test pictures left out', len(test))
    if seen != len(text) or not (wrong | mixed) <= set(text) or wrong & mixed:
        raise ValueError(f'teacher audit does not match bank ({seen} reviewed, {len(text)} marked)')
    text = [k for k in text if k not in test]
    hard = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] == 0 and s['simple'][1] >= 125
            and k not in test]
    rest = [k for k, s in enumerate(stats) if s['kind'] != 'real' and s['text'] == 0 and s['simple'][1] < 125
            and k not in test]
    random.Random(27).shuffle(rest)
    keep = [k for k, s in enumerate(stats) if s['kind'] == 'real'] + text + hard + rest[:EMPTY]
    random.Random(28).shuffle(keep)
    new_index, shapes, kinds = [], [], Counter()
    out.mkdir(parents=True)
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
                clear_text(z)
            elif kind == 'mixed':
                ignore_strokes(z, z['stroke'] > 5)
                z['element'][:] = 0
            np.savez_compressed(out / f'{n:06d}.npz', **z)
        new_index.append([n, index[k][1] + '/' + kind, index[k][2]])
        shapes.append(man['shapes'][k])
    man.update(n=len(keep), shapes=shapes, mix=dict(kinds))
    finish_bank(out, man, new_index, no_lines=NL, audit_sha256=label_digest([sorted(wrong), sorted(mixed)]))
    print(dict(kinds), 'total', len(keep))
    print('shapes', sorted(Counter(shapes).items()))


if __name__ == '__main__':
    main()
