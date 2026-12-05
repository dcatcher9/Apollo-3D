"""The background pools' train/test split (audit 2 D6, owner 12-04): synth2.Pictures2 draws the training bank's
pictures from 'train' and the synthetic test's from 'test', so the test never shows a background training saw.

  split_pools.py <text-free test manifest.json> [more manifests...]

Reads build_pools.py's pools.json (TEXT_MASK_POOLS), the film plates (TEXT_MASK_WORK/plates, less
plates_with_text.json) and the clip art (TEXT_MASK_CLIPART/keep.json); writes TEXT_MASK_POOLS/pools_split.json:
{"train": {pool: [paths]}, "test": {...}, "dropped": [paths], "threshold": T}. Pools: the domains of pools.json,
'plates' and 'clips'.
- A background that is a near-copy of a text-free test picture (thumbnail max difference under T grey levels, the
  test's own repeat rule widened from 12 to 30) is dropped from both sides: the test pictures stay as they are.
- Near-copies within a pool (the same picture recoloured, frames of one shot) are grouped and kept on one side; a
  group goes to 'test' when the hash of its first path falls in the lowest TEST_SHARE. Clip art is split by name
  (its pieces are composed into scenes, not shown whole).
"""
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402

import paths  # noqa: E402

T = 30.
TEST_SHARE = .1


def look(f):
    """A 48x27 grey thumbnail at the network's shape (as evaluate2._look reads a picture)."""
    im = cv2.imdecode(np.fromfile(str(f), np.uint8), cv2.IMREAD_REDUCED_COLOR_4)
    if im is None:
        return None
    im = cv2.resize(im, (960, 544), interpolation=cv2.INTER_AREA)
    return cv2.resize(im.mean(2).astype(np.float32), (48, 27), interpolation=cv2.INTER_AREA)


def looks(files):
    out, kept = [], []
    for f in files:
        x = look(f)
        if x is not None:
            out.append(x)
            kept.append(f)
    return kept, (np.stack(out) if out else np.zeros((0, 27, 48), np.float32))


def nearest(a, b, chunk=32):
    """For each thumbnail of a, the least max-difference to any of b."""
    best = np.full(len(a), np.inf, np.float32)
    for i in range(0, len(a), chunk):
        best[i:i + chunk] = np.abs(a[i:i + chunk, None] - b[None]).max((2, 3)).min(1)
    return best


def groups(th):
    """Union of thumbnails closer than T: a group id per thumbnail."""
    n = len(th)
    parent = list(range(n))

    def root(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    for i in range(0, n, 16):
        d = np.abs(th[i:i + 16, None] - th[None]).max((2, 3))
        for a, b in zip(*np.nonzero(d < T)):
            ra, rb = root(i + int(a)), root(int(b))
            if ra != rb:
                parent[ra] = rb
    return [root(i) for i in range(n)]


def side(name):
    h = int(hashlib.sha1(name.lower().encode('utf-8')).hexdigest()[:8], 16) / 0xFFFFFFFF
    return 'test' if h < TEST_SHARE else 'train'


def main():
    test_files = []
    for m in sys.argv[1:]:
        groups_ = json.loads(Path(m).read_text(encoding='utf-8'))
        test_files += [f for v in groups_.values() for f in v]
    _, test_th = looks(sorted(set(test_files)))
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
    for k, files in pools.items():
        kept, th = looks(files)
        near = nearest(th, test_th) if len(test_th) else np.full(len(kept), np.inf)
        drop = near < T
        out['dropped'] += [f for f, d in zip(kept, drop) if d]
        kept, th = [f for f, d in zip(kept, drop) if not d], th[~drop]
        g = groups(th)
        first = {}
        for f, r in zip(kept, g):
            first.setdefault(r, f)
        for s in ('train', 'test'):
            out[s][k] = [f for f, r in zip(kept, g) if side(Path(first[r]).name) == s]
        print(f'{k}: {len(files)} files, {int(drop.sum())} near test pictures dropped, {len(set(g))} groups, '
              f'train {len(out["train"][k])}, test {len(out["test"][k])}', flush=True)
    for s in ('train', 'test'):
        out[s]['clips'] = [f for f in clips if side(Path(f).name) == s]
    print(f'clips: train {len(out["train"]["clips"])}, test {len(out["test"]["clips"])}')
    (paths.pools() / 'pools_split.json').write_text(json.dumps(out, indent=1), encoding='utf-8')


if __name__ == '__main__':
    main()
