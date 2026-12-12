"""Score a checkpoint beside released H52 with the Codex study's own labels and counts.

Usage: evaluate.py <checkpoint.pt> <out-dir> [--mode area|bilinear] [--save]
Groups: dev = rows of sources that were never used for fitting; diag = the 52 diagnostic captions;
fit = rows the model was trained on (shown only as a check).
"""
import argparse
import json
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import paths  # noqa: E402

LAB = paths.study()
sys.path.insert(1, str(LAB))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402
from scipy.ndimage import binary_closing, binary_fill_holes  # noqa: E402

from model import Mask  # noqa: E402
from scoring_nets import scoring_state  # noqa: E402

FIT = set(json.loads((LAB / 'stroke_field_protocol.json').read_text())['fit'])
DEV = ['bitmap-real', 'edge-registered', 'material-player', 'union-zh-player', 'film-ink-heldout', 'film-zh-heldout', 'film-broadcast-heldout', 'layout-heldout']
DIAG = ['stroke-field-heldout', 'stroke-jp-heldout', 'stroke-embedded-heldout']
METRICS = ['visible', 'solid', 'strict', 'far', 'closed3']


def intervals(a):
    clear = a < 8
    ev = np.diff(np.pad(clear.astype('i1'), ((0, 0), (1, 1))), axis=1)
    yy, left = np.where(ev == 1)
    _, right = np.where(ev == -1)
    w = a.shape[1]
    ok = (left > 0) & (right < w) & (right - left <= 24)
    yy, left, right = yy[ok], left[ok], right[ok]
    ok = (np.maximum(a[yy, left - 1], a[yy, (left - 2).clip(0, w - 1)]) >= 38) & (np.maximum(a[yy, right], a[yy, (right + 1).clip(0, w - 1)]) >= 38)
    yy, left, right = yy[ok], left[ok], right[ok]
    return yy * w + left, yy * w + right


def frame(p, row):
    k, t, fd = row['key'], row['time'], p / row['film']
    im = np.asarray(Image.open(fd / f'caption-{t}.png').convert('RGB'))[-320:]
    f = fd / f'glyph-alpha-{t}.png'
    if not f.exists():
        f = fd / f'authored-alpha-{t}.png'
    a = np.asarray(Image.open(f))[-320:]
    fg = a >= 38
    strict = (a < 8) & (binary_fill_holes(fg) | binary_closing(fg, np.ones((1, 43))))
    with np.load(p / 'labels' / (k + '.npz')) as gl, np.load(p / 'visible' / (k + '.npz')) as vis:
        masks = dict(visible=vis['visible'], solid=vis['solid'], far=gl['clear'], strict=strict)
    l, r = intervals(a)
    keep = r - l <= 3
    clean = fd / f'clean-{t}.png'
    return k, im, a, masks, np.c_[l[keep], r[keep]], np.fromfile(p / 'release' / (k + '.u8'), 'u1').reshape(a.shape), clean


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('ckpt', type=Path)
    ap.add_argument('out', type=Path)
    ap.add_argument('--mode', default='area')
    ap.add_argument('--save', action='store_true')
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    dev = torch.device('cuda')
    model = Mask().to(dev).eval()
    model.load_state_dict(scoring_state(args.ckpt)['model'])

    def predict(im):
        return model.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev), args.mode)

    # The model reads the study's frames whole; its mask's bottom rows are scored as the band's (the labels
    # cover only those rows). The third value is the whole mask.
    def predict_band(path, rows=320):
        image = np.asarray(Image.open(path).convert('RGB'))
        mine, share = predict(image)
        return mine[-rows:], share, mine

    H = defaultdict(lambda: np.zeros(256, 'i8'))
    blank = defaultdict(int)
    ran = []
    for ds in DEV + DIAG:
        p = LAB / ds
        cleanrel = LAB / ds.replace('-heldout', '-clean') / 'release'
        for row in json.loads((p / 'alignment.json').read_text(encoding='utf8')):
            k, im, a, M, gaps, h52, clean = frame(p, row)
            mine, share, _ = predict_band(p / row['film'] / f"caption-{row['time']}.png")
            ran.append(share)
            if args.save:
                (args.out / ds).mkdir(exist_ok=True)
                mine.tofile(args.out / ds / (k + '.u8'))
            group = 'diag' if ds in DIAG else 'fit' if row['source'] in FIT else 'dev'
            for name, z in (('H52', h52), ('new', mine)):
                m = {key: np.bincount(z[mask], minlength=256) for key, mask in M.items()}
                mins = np.minimum.reduceat(np.r_[z.ravel(), np.uint8(255)], gaps.ravel())[::2] if len(gaps) else np.array([], 'u1')
                m['closed3'] = np.bincount(mins, minlength=256)
                for g in (group, group + '/' + row['source']):
                    for met, hh in m.items():
                        H[g, name, met] += hh
            if clean.exists() and group != 'fit':
                c, _, c_all = predict_band(clean)
                blank[group, 'new'] += int((c >= 38).sum())
                # Everything the host would protect on the text-free frame, not only the band's rows.
                blank[group, 'new whole picture'] += int((c_all >= 38).sum())
                blank[group, 'frames'] += 1
                if (cleanrel / (k + '.u8')).exists() and cleanrel.parent != p:
                    blank[group, 'H52'] += int((np.fromfile(cleanrel / (k + '.u8'), 'u1') >= 38).sum())
                    blank[group, 'H52 frames'] += 1
                    blank[group, 'new on those'] += int((c >= 38).sum())
    result = {}
    for g in sorted({g for g, _, _ in H}):
        q = {}
        for name in ('H52', 'new'):
            q[name] = {m: int(H[g, name, m][38:].sum()) for m in METRICS}
            q[name]['visible_total'] = int(H[g, name, 'visible'].sum())
            q[name]['solid_total'] = int(H[g, name, 'solid'].sum())
            q[name]['solid_full'] = int(H[g, name, 'solid'][200:].sum())  # solid visible ink given nearly full opacity
            neg, budget = H[g, name, 'strict'], int(H[g, 'H52', 'strict'][38:].sum())
            cut = next((i for i in range(1, 257) if neg[i:].sum() <= budget), 256)
            frac = float(np.clip((budget - neg[cut:].sum()) / max(1, neg[cut - 1]), 0, 1))
            q[name]['matched_visible'] = float(H[g, name, 'visible'][cut:].sum() + frac * H[g, name, 'visible'][cut - 1])
            q[name]['matched_cut'] = cut
            q[name]['at_cut'] = {m: int(H[g, name, m][min(cut, 255):].sum()) for m in METRICS}
        result[g] = q
    live = {}
    # Sixty frames of six moving shots with the same caption held: how often a true ink pixel changes its decision.
    spec = json.loads(paths.sequence().read_bytes())
    roles = np.load(spec['per_frame_layer_arrays']['path'], mmap_mode='r', allow_pickle=False)
    state, seq = None, defaultdict(int)
    for row, layer in zip(spec['frames'], roles):
        image = np.asarray(Image.open(row['frame']['path']).convert('RGB'))
        h = min(len(image), (image.shape[1] + 5) // 6)
        pred = predict(image)[0][-h:]
        truth = layer[:2, -h:].sum(0, dtype='u2').clip(0, 255)
        seq['tp'] += int(((pred >= 38) & (truth >= 38)).sum())
        seq['fp'] += int(((pred >= 38) & (truth < 38)).sum())
        seq['fn'] += int(((pred < 38) & (truth >= 38)).sum())
        cue = (row['block'], row['cue_id'])
        if state is not None and cue[1] is not None and cue == state[0]:
            stable = (truth >= 38) & (state[1] >= 38)
            seq['stable'] += int(stable.sum())
            seq['flips'] += int((stable & ((pred >= 38) != (state[2] >= 38))).sum())
        state = cue, truth, pred
    live['sequence'] = dict(seq, flip_percent=100 * seq['flips'] / max(1, seq['stable']), f1=200 * seq['tp'] / max(1, 2 * seq['tp'] + seq['fp'] + seq['fn']))
    live['sweep'] = {g: {c: dict(visible=round(100 * float(H[g, 'new', 'visible'][c:].sum()) / max(1, int(H[g, 'new', 'visible'].sum())), 2), strict=int(H[g, 'new', 'strict'][c:].sum()), closed3=int(H[g, 'new', 'closed3'][c:].sum())) for c in (38, 30, 24, 20, 16, 12)} for g in ('dev', 'diag')}
    out = dict(checkpoint=str(args.ckpt), mode=args.mode, head_share_mean=float(np.mean(ran)), panels=result, blank={f'{a}|{b}': v for (a, b), v in blank.items()}, live=live)
    (args.out / 'result.json').write_text(json.dumps(out, indent=1))
    print(f"{'group':26s} {'model':4s} {'visible@38':>18s} {'matched':>9s} {'strict':>7s} {'closed3':>7s} {'far':>7s}")
    for g, q in result.items():
        if '/' in g and not g.startswith('diag'):
            continue
        for name in ('H52', 'new'):
            v = q[name]
            print(f"{g:26s} {name:4s} {v['visible']:8d} {100 * v['visible'] / max(1, v['visible_total']):6.2f}% {100 * v['matched_visible'] / max(1, v['visible_total']):8.2f}% {v['strict']:7d} {v['closed3']:7d} {v['far']:7d}")
    for g in ('dev', 'diag'):
        v = result[g]['new']
        print(f"{g:26s} new at cutoff {v['matched_cut']}: " + ' '.join(f"{m} {n}" for m, n in v['at_cut'].items()))
    for g in ('dev', 'diag'):
        print(g, 'solid ink: share at 38 or more / at 200 or more:', ' | '.join(f"{n} {100 * result[g][n]['solid'] / max(1, result[g][n]['solid_total']):.2f}% / {100 * result[g][n]['solid_full'] / max(1, result[g][n]['solid_total']):.2f}%" for n in ('H52', 'new')))
    print('blank frames', dict(out['blank']))
    print('marked sites on 36 real captures (protected at 38): label sites H52 new')
    for k, v in live.get('marks', {}).items():
        print(f"  {k:22s} {v['sites']:5d} {v['H52']:5d} {v['new']:5d}")
    print('floor texture frames (pixels at 38):', [(s['w'], 'H52', s['H52'], 'new', s['new']) for s in live.get('floor', [])])
    for g in ('dev', 'diag'):
        print(g, 'by cutoff:', ' | '.join(f"{c}: {v['visible']}% gaps {v['strict']} closed {v['closed3']}" for c, v in live['sweep'][g].items()))
    print('live', json.dumps({k: v for k, v in live.items() if k not in ('marks', 'sweep', 'floor')}))
    print('moving 60-frame sequence: F1 %.2f%%, flips on stable ink %.2f%%' % (live['sequence']['f1'], live['sequence']['flip_percent']))
    print('head ran on %.2f%% of pixels (mean)' % (100 * out['head_share_mean']))


if __name__ == '__main__':
    main()
