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
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from review_files import save_json  # noqa: E402
from mining import Pictures, classifications, read_index  # noqa: E402


def main():
    if len(sys.argv) < 6 or sys.argv[4] not in ('0', '1'):
        raise SystemExit(__doc__)
    out, src, dst, hold = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3]), sys.argv[4] == '1'
    pics = read_index(out)
    rows = classifications(sys.argv[5:], len(pics), {'scene', 'none', 'overlay', 'both', 'unclear'})
    scene = sorted(n for n, r in rows.items() if r['kind'] == 'scene')
    random.Random(3).shuffle(scene)
    test_scene = set(scene[::2]) if hold else set()
    groups = {'train': [], 'test-scene': [], 'test-overlay': []}
    for n, r in sorted(rows.items()):
        if r['kind'] in ('scene', 'none'):
            groups['test-scene' if n in test_scene else 'train'].append(n)
        elif r['kind'] == 'overlay' and not r.get('tilted'):
            groups['test-overlay'].append(n)
    Pictures(src).export(out, {dst / g: [pics[n] for n in ns] for g, ns in groups.items()})
    for g, ns in groups.items():
        print(g, len(ns))
    save_json(dst / 'sort.json', {g: [dict(rows[n], picture=pics[n]['picture']) for n in ns]
                                  for g, ns in groups.items()})


if __name__ == '__main__':
    main()
