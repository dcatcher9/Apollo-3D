"""The background pools of the balanced training set (MASK_QUOTA) and their held-out test groups, split by
source (owner, 1 December 2026: every test group has a training counterpart, never the same pictures).

  3d     Blender films' text-free frames ($TEXT_MASK_BLENDER/hard); Sintel and Spring held out (their titles
         are the real-title check)
  2d     anime backgrounds (eye-checked clean, and scene-text-only), Steamboat, drawn plates (Morevna,
         animated shorts; $TEXT_MASK_WORK/plates-drawn); Pepper&Carrot left out (its episode 3 is a test
         film); 15% of anime-bg held out, and its held-out scene-text pictures are a group of their own
  flat   QuickDraw plates (the clip-art explainer scenes are drawn in the sampler)
  dense  PD12M pictures h4 marked and the eye check found clean or scene-text-only; 25% of each style held out

The PD12M check files have one jsonl line per picture of the pd12m mining run, {"n": 3, "kind": "clean" |
"scene" | "overlay" | "both" | "unclear"}. Writes <out>/pools.json (training; MASK_QUOTA), <out>/pools_clean.json (the same
without the pictures that hold scene text; read by the all-text trial, since removed) and <out>/test_groups.json (held-out groups;
test_fp_sets.py with FP_NEW=1).
Usage: python -I build_pools.py <out-dir> <pd12m check.jsonl>...
"""
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import paths  # noqa: E402
from film_cuts import is_test_plate  # noqa: E402
from review_files import save_json  # noqa: E402
from mining import classifications, read_index  # noqa: E402

if len(sys.argv) < 3:
    raise SystemExit(__doc__)
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
rnd = random.Random(11)


def split(files, share):
    files = sorted(files)
    rnd.shuffle(files)
    k = int(round(len(files) * share))
    return sorted(files[k:]), sorted(files[:k])


hard = sorted((paths.blender() / 'hard').glob('*.jpg'))
test_3d = [f for f in hard if f.name.startswith(('sintelmovie4kw', 'springblendero'))]
held = set(test_3d)
train_3d = [f for f in hard if f not in held]

mined, sorted_text = paths.mined(), paths.sorted_text()
anime = sorted((mined / 'animebg').glob('*.jpg')) + sorted((sorted_text / 'animebg/train').glob('*.jpg'))
train_anime, test_anime = split(anime, .15)
drawn = sorted((paths.work() / 'plates-drawn').glob('*.jpg'))
train_2d = train_anime + sorted((mined / 'steamboat').glob('*.jpg')) + sorted((sorted_text / 'steamboat/train').glob('*.jpg')) + \
    [f for f in drawn if not f.name.startswith('qd') and not is_test_plate(f.name)]
flat = [f for f in drawn if f.name.startswith('qd')]

pd = read_index(paths.mine() / 'pd12m')
reviews = classifications(sys.argv[2:], len(pd), {'clean', 'scene', 'overlay', 'both', 'unclear'})
# The miner writes paths relative to images. Normalize Windows separators once, then
# look up each image directly instead of scanning the whole review for each one.
kinds = {pd[n]['picture'].replace('\\', '/'): row['kind'] for n, row in reviews.items()}
# The pictures that hold scene text (sorted by eye): left out of pools_clean.json, for the all-text trial, under which
# their unlabelled level text would teach that such text is not protected.
scene_only = set(sorted_text.rglob('*.jpg'))
img = paths.pd12m() / 'images'
train_dense, test_dense = [], []
for style in sorted(p.name for p in img.iterdir() if p.is_dir()):
    files = sorted((img / style).glob('*.jpg'))
    keep = []
    for f in files:
        kind = kinds.get(f'{style}/{f.name}')
        if kind in ('clean', 'scene'):
            keep.append(f)
            if kind == 'scene':
                scene_only.add(f)
        # A picture h4 left alone was never looked at by eye: it may hold overlay text h4 missed, so it is
        # not used (a missed signature would teach the model not to protect it).
    a, b = split(keep, .25)
    train_dense += a
    test_dense += b

# An old exported file can otherwise put a held-out picture into the training pool.
for source in ('animebg', 'steamboat'):
    seen = set()
    folders = [mined / source] + [sorted_text / source / g for g in ('train', 'test-scene', 'test-overlay')]
    for folder in folders:
        for f in folder.glob('*.jpg'):
            if f.name in seen:
                raise ValueError(f'{source}: picture {f.name} appears in multiple export groups')
            seen.add(f.name)

pools = {'3d': train_3d, '2d': train_2d, 'flat': flat, 'dense': train_dense}
tests = {'3d-heldout': test_3d, '2d-heldout': test_anime, 'dense-heldout': test_dense,
         '2d-scene': sorted((sorted_text / 'animebg/test-scene').glob('*.jpg'))}
clean = {k: [f for f in v if f not in scene_only] for k, v in pools.items()}
for filename, data in [('pools.json', pools), ('pools_clean.json', clean), ('test_groups.json', tests)]:
    save_json(out / filename, data, default=str, indent=0)
for k, v in pools.items():
    print('train', k, len(v), 'clean', sum(f not in scene_only for f in v))
for k, v in tests.items():
    print('test ', k, len(v))
