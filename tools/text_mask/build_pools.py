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
"scene" | "overlay" | "unclear"}. Writes <out>/pools.json (training; MASK_QUOTA), <out>/pools_clean.json (the same
without the pictures that hold scene text; read by the all-text trial, since removed) and <out>/test_groups.json (held-out groups;
test_fp_sets.py with FP_NEW=1).
Usage: python -I build_pools.py <out-dir> <pd12m check.jsonl>...
"""
import json
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import paths  # noqa: E402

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
train_3d = [f for f in hard if f not in test_3d]

mined, sorted_text = paths.mined(), paths.sorted_text()
anime = sorted((mined / 'animebg').glob('*.jpg')) + sorted((sorted_text / 'animebg/train').glob('*.jpg'))
train_anime, test_anime = split(anime, .15)
drawn = sorted((paths.work() / 'plates-drawn').glob('*.jpg'))
train_2d = train_anime + sorted((mined / 'steamboat').glob('*.jpg')) + sorted((sorted_text / 'steamboat/train').glob('*.jpg')) + \
    [f for f in drawn if not f.name.startswith('qd') and 'pc6' not in f.name]
flat = [f for f in drawn if f.name.startswith('qd')]

pd = json.loads((paths.mine() / 'pd12m/pictures.json').read_text(encoding='utf8'))
pics = {p['n']: p['picture'] for p in pd}
kinds = {}
for c in sys.argv[2:]:
    for line in Path(c).read_text(encoding='utf8').splitlines():
        if line.strip():
            r = json.loads(line)
            kinds[int(r['n'])] = r['kind']
marked = set(pics.values())  # the pictures h4 marked (checked); the rest were left alone by h4
# The pictures that hold scene text (sorted by eye): left out of pools_clean.json, for the all-text trial, under which
# their unlabelled level text would teach that such text is not protected.
scene_only = set(sorted_text.rglob('*.jpg'))
img = paths.pd12m() / 'images'
train_dense, test_dense = [], []
for style in sorted(p.name for p in img.iterdir() if p.is_dir()):
    files = sorted((img / style).glob('*.jpg'))
    keep = []
    for f in files:
        rel = f'{style}\\{f.name}'
        relp = f'{style}/{f.name}'
        if rel in marked or relp in marked:
            n = next(k for k, v in pics.items() if v in (rel, relp))
            if kinds.get(n) in ('clean', 'scene'):
                keep.append(f)
                if kinds.get(n) == 'scene':
                    scene_only.add(f)
        # A picture h4 left alone was never looked at by eye: it may hold overlay text h4 missed, so it is
        # not used (a missed signature would teach the model not to protect it).
    a, b = split(keep, .25)
    train_dense += a
    test_dense += b

pools = {'3d': train_3d, '2d': train_2d, 'flat': flat, 'dense': train_dense}
tests = {'3d-heldout': test_3d, '2d-heldout': test_anime, 'dense-heldout': test_dense,
         '2d-scene': sorted((sorted_text / 'animebg/test-scene').glob('*.jpg'))}
(out / 'pools.json').write_text(json.dumps({k: [str(f) for f in v] for k, v in pools.items()}, indent=0))
clean = {k: [str(f) for f in v if f not in scene_only] for k, v in pools.items()}
(out / 'pools_clean.json').write_text(json.dumps(clean, indent=0))
(out / 'test_groups.json').write_text(json.dumps({k: [str(f) for f in v] for k, v in tests.items()}, indent=0))
for k, v in pools.items():
    print('train', k, len(v), 'clean', sum(f not in scene_only for f in v))
for k, v in tests.items():
    print('test ', k, len(v))
