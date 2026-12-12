"""The background pools' train/test split (audit 2 D6, owner 12-04): synth2.Pictures2 draws the training bank's
pictures from 'train' and the synthetic test's from 'test', so the test never shows a background training saw.

  split_pools.py <text-free test manifest.json> [more manifests...]

Reads build_pools.py's pools.json (TEXT_MASK_POOLS), the film plates (TEXT_MASK_WORK/plates, less
plates_with_text.json) and the clip art (TEXT_MASK_CLIPART/keep.json); writes TEXT_MASK_POOLS/pools_split.json:
{"train": {pool: [paths]}, "test": {...}, "dropped": [paths], "threshold": T}. Pools: the domains of pools.json,
'plates' and 'clips'.
- A background that is a near-copy of a text-free test picture (thumbnail max difference under T grey levels, the
  test's own repeat rule widened from 12 to 30) is dropped from both sides: the test pictures stay as they are.
- Near-copies across all picture pools (the same picture recoloured, frames of one shot) are grouped and kept on one side; a
  group goes to 'test' when the hash of its first path falls in the lowest TEST_SHARE. Clip art is split by name
  (its pieces are composed into scenes, not shown whole).
"""
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402

import paths  # noqa: E402
from review_files import save_json  # noqa: E402
from picture_similarity import matches, read_rgb, thumbnail  # noqa: E402

T = 30.
TEST_SHARE = .1


def groups(th):
    """Union of thumbnails closer than T: a group id per thumbnail."""
    n = len(th)
    parent = list(range(n))

    def root(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    for i, look in enumerate(th):
        neighbours, _ = matches(look, th[:i], T)
        for j in neighbours:
            parent[root(i)] = root(int(j))
    return [root(i) for i in range(n)]


def side(name):
    h = int(hashlib.sha1(name.lower().encode('utf-8')).hexdigest()[:8], 16) / 0xFFFFFFFF
    return 'test' if h < TEST_SHARE else 'train'


def main():
    test_files = []
    for m in sys.argv[1:]:
        groups_ = json.loads(Path(m).read_text(encoding='utf-8'))
        test_files += [f for v in groups_.values() for f in v]
    if not test_files:
        raise SystemExit('split_pools requires a nonempty text-free test manifest')
    test_th = np.stack([thumbnail(read_rgb(f)) for f in sorted(set(test_files))])
    pools = {k: [str(p) for p in v] for k, v in
             json.loads((paths.pools() / 'pools.json').read_text(encoding='utf-8')).items()}
    plates = sorted((paths.work() / 'plates').glob('*.jpg'))
    if paths.PLATES_WITH_TEXT.exists():
        gone = set(json.loads(paths.PLATES_WITH_TEXT.read_text())['drop'])
        plates = [f for f in plates if f.name not in gone]
    pools['plates'] = [str(f) for f in plates]
    clip_dir = paths.outside('TEXT_MASK_CLIPART', 'the clip art folder with keep.json')
    clips = [str(clip_dir / n) for n in json.loads((clip_dir / 'keep.json').read_text(encoding='utf-8'))]
    out = {'train': {}, 'test': {}, 'dropped': [], 'threshold': T}
    # A frame may occur in more than one pool under different filenames.
    kept, looks = [], []
    for k, files in pools.items():
        out['train'][k], out['test'][k] = [], []
        for f in files:
            look = thumbnail(read_rgb(f))
            if len(matches(look, test_th, T)[0]):
                out['dropped'].append(f)
            else:
                kept.append((k, f))
                looks.append(look)
    # Use the first filename for an entire connected component, even across pools.
    assigned = {}
    components = groups(np.stack(looks)) if looks else []
    for (k, f), root in zip(kept, components):
        if root not in assigned:
            assigned[root] = side(Path(f).name)
        out[assigned[root]][k].append(f)
    for k, files in pools.items():
        train, test = len(out['train'][k]), len(out['test'][k])
        print(f'{k}: {len(files)} files, {len(files) - train - test} near test pictures dropped, '
              f'train {train}, test {test}', flush=True)
    for s in ('train', 'test'):
        out[s]['clips'] = [f for f in clips if side(Path(f).name) == s]
    print(f'clips: train {len(out["train"]["clips"])}, test {len(out["test"]["clips"])}')
    save_json(paths.pools() / 'pools_split.json', out, indent=1)


if __name__ == '__main__':
    main()
