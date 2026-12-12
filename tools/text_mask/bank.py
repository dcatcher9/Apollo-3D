"""The pre-rendered picture bank (REDESIGN.md section 7): synth2's pictures rendered once, so training reads them
instead of drawing them, takes larger batches and keeps the pairing (an arm and its control read the same pictures).

  bank.py verify <bank dir>/s<S>
                   audits the synthetic seed folder without changing it or reading the original assets
  bank.py render <bank dir> --seed S --n N [--workers 20]
                   renders synth2.Pictures2(seed S) items 0..N-1 into <bank dir>/s<S>/ (picture k is item k, so a
                   bank is fixed by its seed alone and can be grown: items already there are kept)

<bank dir>/s<S>/manifest.json records what rendered it (audit 2 E2): n, the seed, the split ('train'), the hash of
the code (paths.code_hash of bank.py), the TEXT_MASK_* variables and fingerprints of the sources they name. Items are
added to a folder only by the same code and sources; train2.py reads n from it and records it with the run.

Per item, two files named by its index:
  <k>.png    the picture at the network's size (area mean, as the host): 960x544, or the one of elements.SHAPES
             nearest its shape (the manifest's 'shapes' gives each item's, and train2 batches them apart)
  <k>.npz    its labels at the network's size (stroke, ignore, element, icon; deco, deco_ignore and deco_piece,
             the lines output's; wordless, the units without letters; lone, the ink of the marks that stand alone;
             lo and hi, the least and the
             greatest native opacity over each network pixel, the targets of Net's lo and hi; in_unit at
             the cell grid) and POINTS native pixels for the native head (Net.points): their place on the network's
             grid (gy, gx), their colour and their neighbours' at model.radii of the native width (17x3), the stroke
             opacity there, whether the labels ignore it, its element (0 for none) and a weight. They are drawn by
             train.py's rule (near edges, in text's area, in gaps, closed counters, stroke cores, anywhere) on the
             native labels, ELEMENT_SHARE of them spread evenly over the elements (section 5: the per-element stroke
             loss reads them).
"""
import argparse
import hashlib
import json
import os
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch.nn import functional as F  # noqa: E402

import elements as E  # noqa: E402
import paths  # noqa: E402
from elements import CUT  # noqa: E402
from model import radii  # noqa: E402

POINTS = 8192
ELEMENT_SHARE = .2
SPLIT = 'train'
_DS = {}


def _fingerprint(path):
    """A hash of a file's contents, or of a folder's file names and sizes and the contents of its text files (.json,
    .jsonl, .txt: lists and metadata whose edits keep their size)."""
    h = hashlib.sha256()
    if path.is_file():
        h.update(path.read_bytes())
    else:
        for f in sorted(path.rglob('*')):
            if f.is_file():
                h.update(f'{f.relative_to(path).as_posix()} {f.stat().st_size}'.encode())
                if f.suffix in ('.json', '.jsonl', '.txt'):
                    h.update(f.read_bytes())
    return h.hexdigest()[:16]


def setup(split=SPLIT, entry='bank.py'):
    """What renders a bank (or, with entry 'evaluate2.py' and split 'test', the synthetic test): the split, the hash of
    the code entry runs, the TEXT_MASK_* variables and the sources' fingerprints."""
    env = {k: v for k, v in sorted(os.environ.items()) if k.startswith('TEXT_MASK_')}
    sources = {'pools_split.json': paths.pools() / 'pools_split.json',
               'plate_drop': paths.outside('TEXT_MASK_PLATE_DROP', 'the screen of the background pictures'),
               'overlay_bank': paths.outside('TEXT_MASK_OVERLAY_BANK', "overlay_bank.py's bank") / split,
               'logo_bank': paths.outside('TEXT_MASK_LOGO_BANK', "logo_bank.py's bank") / split,
               'fonts': paths.fonts()}  # synth.py draws with them (default C:/Windows/Fonts)
    if split == 'train' and env.get('TEXT_MASK_HARD_GROUNDS'):
        hard = Path(env['TEXT_MASK_HARD_GROUNDS'])
        if not hard.is_file():
            raise SystemExit(f'Hard-ground list is missing: {hard}')
        sources['hard_grounds'] = hard
    return dict(split=split, code=paths.code_hash(entry), env=env,
                sources={k: _fingerprint(v) for k, v in sources.items()})


def read_manifest(folder):
    """A bank seed folder's manifest.json; stops when there is none (rendered before manifests)."""
    f = Path(folder) / 'manifest.json'
    if not f.exists():
        raise SystemExit(f'{folder}: no manifest.json (rendered by older code, or not finished): render it again')
    return json.loads(f.read_text(encoding='utf-8'))


def _grow(a, ky, kx):
    return cv2.dilate(a, np.ones((2 * ky + 1, 2 * kx + 1), np.uint8))


def _shrink(a, ky, kx):
    return cv2.erode(a, np.ones((2 * ky + 1, 2 * kx + 1), np.uint8))


def sample(alpha, n, k, rng, element=None):
    """train.sample_points on one picture with OpenCV (the same rule, a CPU's speed): alpha HxW float32 0..1.
    With element (HxW ids, 0 for none), ELEMENT_SHARE of the draw is spread evenly over the elements' stroke pixels
    (alpha >= CUT). Returns ys, xs and the weights.
    The rule is a mixture: anywhere .22, near edges .28, in text's area .12, in gaps .16, closed counters .10, stroke
    cores .12, each uniform over its pixels (a part with no pixels is left out and the rest share its weight), and
    then, with elements, ELEMENT_SHARE spread over the elements. It is drawn as one: each part's count, then its
    pixels, as a full-picture probability map would draw it at a fraction of the cost."""
    H, W = alpha.shape
    grow, shrink = _grow(alpha, k, k), _shrink(alpha, k, k)
    near = (grow - shrink) > .05
    h8, w8 = H // 8, W // 8
    small = _grow(cv2.resize(grow[:h8 * 8, :w8 * 8], (w8, h8), interpolation=cv2.INTER_AREA), 4, 4) > .01
    area = small[np.minimum(np.arange(H) * h8 // H, h8 - 1)][:, np.minimum(np.arange(W) * w8 // W, w8 - 1)]
    clear = alpha < .03

    def closed(ky, kx):
        return (_shrink(_grow(alpha, ky, kx), ky, kx) > .5) & clear
    tiny = closed(2, 2)
    gap = closed(k, k) | closed(0, max(4, W // 90))
    core = shrink > .9
    parts = [(.22, None)] + [(w, np.flatnonzero(m)) for w, m in
                             ((.28, near), (.12, area), (.16, gap), (.10, tiny), (.12, core))]
    parts = [(w, ix) for w, ix in parts if ix is None or len(ix)]
    if element is not None:
        ink = np.flatnonzero((alpha >= CUT / 255) & (element > 0))
        if len(ink):
            ids = element.ravel()[ink]
            order = np.argsort(ids, kind='stable')
            groups = np.split(ink[order], np.flatnonzero(np.diff(ids[order])) + 1)
            total = sum(w for w, _ in parts)
            parts = [(w / total * (1 - ELEMENT_SHARE), ix) for w, ix in parts]
            parts += [(ELEMENT_SHARE / len(groups), g) for g in groups]
    w = np.array([w for w, _ in parts])
    counts = rng.multinomial(n, w / w.sum())
    idx = np.concatenate([rng.integers(H * W, size=c) if ix is None else ix[rng.integers(len(ix), size=c)]
                          for (_, ix), c in zip(parts, counts)])
    idx = idx[rng.permutation(n)]
    weight = 1 + 1.5 * gap.ravel()[idx] + 2. * tiny.ravel()[idx] + 2. * core.ravel()[idx]
    return idx // W, idx % W, weight


def native_points(rgb, stroke, ignore, element, n, seed):
    """n native pixels by train.py's sampling rule, with what the head reads there. rgb HxWx3 uint8, stroke HxW
    uint8, ignore HxW bool, element HxW ids."""
    H, W = stroke.shape
    GH, GW = E.net_size(H, W)
    ys, xs, weight = sample(stroke.astype(np.float32) / 255, n, radii(W)[-1], np.random.default_rng(seed), element)
    cols = [rgb[ys, xs]]
    for r in radii(W):
        for dy, dx in ((0, -r), (0, r), (-r, 0), (r, 0)):
            cols.append(rgb[np.clip(ys + dy, 0, H - 1), np.clip(xs + dx, 0, W - 1)])
    return dict(gy=((ys + .5) * (GH / H) - .5).astype(np.float32), gx=((xs + .5) * (GW / W) - .5).astype(np.float32),
                colour=np.stack(cols, 1), alpha=stroke[ys, xs], ignored=ignore[ys, xs], point_element=element[ys, xs],
                weight=weight.astype(np.float16), native=np.array([H, W], np.int16))


def deco_pieces(deco, ignore):
    """Each asked 'yes' piece of the lines' map its own number from 1 (int16 GHxGW, 0 elsewhere): train2's lines
    term takes a mean per piece, and finding the pieces each step made the GPU wait (Gemini's review 12-07)."""
    yes = ((deco >= E.GRAPHIC) & (ignore == 0)).astype(np.uint8)
    return cv2.connectedComponents(yes, connectivity=8)[1].astype(np.int16)


PIXEL_LABELS = ('stroke', 'ignore', 'element', 'icon', 'deco', 'deco_ignore', 'deco_piece', 'lone', 'lo', 'hi')


def validate_item(image, labels, expected=None):
    """Read both files, including every required ZIP member and its checksum."""
    rgb = cv2.imread(str(image), cv2.IMREAD_UNCHANGED) if image.is_file() else None
    if rgb is None or rgb.dtype != np.uint8 or rgb.ndim != 3 or rgb.shape[2] != 3:
        raise OSError(f'{image}: expected a readable 8-bit RGB image')
    shape = rgb.shape[:2]
    if expected is not None and shape != expected:
        raise OSError(f'{image}: expected {expected}, found {shape}')
    grid = tuple(d // E.CELL for d in shape)
    try:
        with labels.open('rb') as stream, np.load(stream, allow_pickle=False) as archive:
            def check(key, size):
                value = archive[key]
                if value.shape != size or value.dtype.kind not in 'biuf':
                    raise ValueError(f'{key}: expected numeric {size}, got {value.dtype} {value.shape}')
                if value.dtype.kind == 'f' and not np.isfinite(value).all():
                    raise ValueError(f'{key}: non-finite value')
                return value

            native = check('native', (2,))
            if min(native) <= 0 or E.net_size(*native) != shape:
                raise ValueError(f'native size {native} is inconsistent with image {shape}')
            for key in PIXEL_LABELS:
                check(key, shape)
            for key in ('in_unit', 'wordless'):
                check(key, grid)
            for key in ('gy', 'gx', 'alpha', 'ignored', 'point_element', 'weight'):
                check(key, (POINTS,))
            check('colour', (POINTS, 1 + 4 * len(radii(int(native[1]))), 3))
    except Exception as exc:
        raise OSError(f'{labels}: invalid bank labels ({exc})') from exc


def item_ready(out, k, expected=None):
    try:
        validate_item(out / f'{k:06d}.png', out / f'{k:06d}.npz', expected)
        return True
    except OSError as exc:
        if any((out / f'{k:06d}.{ext}').exists() for ext in ('png', 'npz')):
            print(f'Rendering item {k} again: {exc}', file=sys.stderr, flush=True)
        return False


def manifest_shapes(manifest, folder, *, allow_legacy=False):
    """Check shape metadata once before a sampler or worker uses it as an index."""
    if not isinstance(manifest, dict) or type(manifest.get('n')) is not int or manifest['n'] <= 0:
        raise ValueError(f'{folder}: no completed items in the manifest')
    if allow_legacy and 'shapes' not in manifest:
        return None
    shapes = manifest.get('shapes')
    if not isinstance(shapes, list) or len(shapes) != manifest['n']:
        raise ValueError(f'{folder}: manifest item and shape counts disagree')
    for k, index in enumerate(shapes):
        if type(index) is not int or not 0 <= index < len(E.SHAPES):
            raise ValueError(f'{folder}: invalid shape for item {k}')
    return shapes


def verify(folder):
    """Audit the synthetic seed folder without changing the manifest or loading source assets."""
    shapes = manifest_shapes(read_manifest(folder), folder)
    for k, index in enumerate(shapes):
        validate_item(folder / f'{k:06d}.png', folder / f'{k:06d}.npz', E.SHAPES[index])
    return len(shapes)


def render(job):
    out, seed, k = job[:3]
    expected = job[3] if len(job) == 4 else None
    if item_ready(out, k, expected):
        return 0
    # A label without its image cannot serve as the completion marker during repair.
    (out / f'{k:06d}.npz').unlink(missing_ok=True)
    ds = _DS.get(seed)
    if ds is None:
        torch.set_num_threads(1)  # one thread per worker: the workers are the parallelism
        cv2.setNumThreads(1)
        import synth2
        ds = _DS[seed] = synth2.Pictures2(1, seed=seed, split=SPLIT)
    it = ds[k]
    net = E.net_picture(it['rgb'])
    image = out / f'{k:06d}.tmp.png'
    if not cv2.imwrite(str(image), net[..., ::-1], [cv2.IMWRITE_PNG_COMPRESSION, 3]):
        raise OSError(f'Could not write {image}')
    pts = native_points(it['rgb'], it['stroke'], it['ignore'] > 0, it['element'], POINTS, seed * 1000003 + k)
    a = torch.from_numpy(it['stroke'])[None, None].float()
    size = E.net_size(*it['stroke'].shape)
    lo = (-F.adaptive_max_pool2d(-a, size))[0, 0].byte().numpy()
    hi = F.adaptive_max_pool2d(a, size)[0, 0].byte().numpy()
    tmp = out / f'{k:06d}.tmp.npz'
    np.savez_compressed(tmp, stroke=it['stroke_net'], ignore=it['ignore_net'], element=it['element_net'],
                        icon=it['icon_net'], deco=it['deco_net'], deco_ignore=it['deco_ignore'],
                        deco_piece=deco_pieces(it['deco_net'], it['deco_ignore']), wordless=it['wordless'],
                        lone=it['lone_net'],
                        lo=lo, hi=hi, in_unit=it['in_unit'], **pts)
    validate_item(image, tmp, expected)
    image.replace(out / f'{k:06d}.png')
    tmp.replace(out / f'{k:06d}.npz')  # an interrupted item is rendered again
    return 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('cmd', choices=('render', 'verify'))
    ap.add_argument('bank', type=Path)
    ap.add_argument('--seed', type=int)
    ap.add_argument('--n', type=int)
    ap.add_argument('--workers', type=int, default=20)  # 24 cores: memory bandwidth, not cores, limits more
    a = ap.parse_args()
    if a.cmd == 'verify':
        try:
            print(f'{a.bank}: verified {verify(a.bank)} items')
        except (OSError, KeyError, ValueError) as exc:
            raise SystemExit(str(exc)) from exc
        return
    if a.seed is None or a.n is None or a.n < 1:
        ap.error('render requires --seed and a positive --n')
    out = a.bank / f's{a.seed}'
    want = setup()
    old = {}
    if (out / 'manifest.json').exists():
        old = read_manifest(out)
        diff = [k for k in ('split', 'code', 'sources') if old.get(k) != want[k]]
        if old.get('seed') != a.seed:
            diff.append('seed')
        if bool((old.get('env') or {}).get('TEXT_MASK_HARD_GROUNDS')) != bool(want['env'].get('TEXT_MASK_HARD_GROUNDS')):
            diff.append('hard-ground selection')
        # Keep the environment of the original render on a no-op resume.
        want['env'] = old.get('env', {})
        if diff:
            raise SystemExit(f'{out} was rendered with other {", ".join(diff)}: render into a new folder')
    elif out.exists() and any(out.glob('*.npz')):
        raise SystemExit(f'{out} holds items but no manifest.json (older code): render into a new folder')
    out.mkdir(parents=True, exist_ok=True)

    import synth2
    sizes = synth2.Pictures2(1, seed=a.seed, split=SPLIT)

    # Verify the entire existing range, even when resuming with a smaller --n.
    # Publish only the contiguous prefix whose workers completed successfully.
    count = max(a.n, old.get('n', 0))
    shapes = [E.SHAPES.index(E.net_size(*sizes.size(k)[::-1])) for k in range(count)]

    def record(n):
        temp = out / 'manifest.tmp.json'
        temp.write_text(json.dumps(dict(want, n=n, seed=a.seed, shapes=shapes[:n]), indent=1),
                        encoding='utf-8')
        temp.replace(out / 'manifest.json')

    if not old:
        record(0)
    t0, done, n = time.time(), 0, 0
    jobs = ((out, a.seed, k, E.SHAPES[index]) for k, index in enumerate(shapes))
    with ProcessPoolExecutor(a.workers) as ex:
        for n, d in enumerate(ex.map(render, jobs, chunksize=8), start=1):
            done += d
            if n % 500 == 0:
                if n > old.get('n', 0):
                    record(n)
                print(f'{n}/{count} ({done} new) {time.time() - t0:.0f} s', flush=True)
    record(n)
    print(f'bank s{a.seed}: {n} items, {done} rendered in {time.time() - t0:.0f} s')


if __name__ == '__main__':
    main()
