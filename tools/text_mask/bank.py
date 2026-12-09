"""The pre-rendered picture bank (REDESIGN.md section 7): synth2's pictures rendered once, so training reads them
instead of drawing them, takes larger batches and keeps the pairing (an arm and its control read the same pictures).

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
             greatest native opacity over each network pixel, the targets of Net's lo and hi; in_unit and links at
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


def render(job):
    out, seed, k = job
    if (out / f'{k:06d}.npz').exists():
        return 0
    ds = _DS.get(seed)
    if ds is None:
        torch.set_num_threads(1)  # one thread per worker: the workers are the parallelism
        cv2.setNumThreads(1)
        import synth2
        ds = _DS[seed] = synth2.Pictures2(1, seed=seed, split=SPLIT)
    it = ds[k]
    net = E.net_picture(it['rgb'])
    cv2.imwrite(str(out / f'{k:06d}.png'), net[..., ::-1], [cv2.IMWRITE_PNG_COMPRESSION, 3])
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
                        lo=lo, hi=hi, in_unit=it['in_unit'], links=it['links'],
                        squeeze=np.float32(it['squeeze']), **pts)
    tmp.replace(out / f'{k:06d}.npz')  # an interrupted item is rendered again
    return 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('cmd', choices=('render',))
    ap.add_argument('bank', type=Path)
    ap.add_argument('--seed', type=int, required=True)
    ap.add_argument('--n', type=int, required=True)
    ap.add_argument('--workers', type=int, default=20)  # 24 cores: memory bandwidth, not cores, limits more
    a = ap.parse_args()
    out = a.bank / f's{a.seed}'
    want = setup()
    if (out / 'manifest.json').exists():
        old = read_manifest(out)
        diff = [k for k in ('split', 'code', 'sources') if old.get(k) != want[k]]  # env: the record's
        if diff:
            raise SystemExit(f'{out} was rendered with other {", ".join(diff)}: render into a new folder')
    elif out.exists() and any(out.glob('*.npz')):
        raise SystemExit(f'{out} holds items but no manifest.json (older code): render into a new folder')
    out.mkdir(parents=True, exist_ok=True)

    import synth2
    sizes = synth2.Pictures2(1, seed=a.seed, split=SPLIT)

    def record(n):  # n: the items 0..n-1 there (an interrupted render keeps its manifest, so it can go on)
        while (out / f'{n:06d}.npz').exists():
            n += 1
        shapes = [E.SHAPES.index(E.net_size(*sizes.size(k)[::-1])) for k in range(n)]  # batched apart
        (out / 'manifest.json').write_text(json.dumps(dict(want, n=n, seed=a.seed, shapes=shapes), indent=1),
                                           encoding='utf-8')
        return n
    record(0)
    t0, done = time.time(), 0
    with ProcessPoolExecutor(a.workers) as ex:
        for i, d in enumerate(ex.map(render, [(out, a.seed, k) for k in range(a.n)], chunksize=8)):
            done += d
            if (i + 1) % 500 == 0:
                print(f'{i + 1}/{a.n} ({done} new) {time.time() - t0:.0f} s', flush=True)
    n = record(0)
    print(f'bank s{a.seed}: {n} items, {done} rendered in {time.time() - t0:.0f} s')


if __name__ == '__main__':
    main()
