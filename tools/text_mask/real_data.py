"""Labelled real frames for the region (round "real", owner 12-02: "用真实的").

The frames and labels come from real_frames.py, prelabel.py, a labeller and apply_labels.py, in <frames>/_prelabel.
<frames>/_prelabel/split.json {"test": [source, ...]} holds whole sources out of training (a show is on one side).
Each frame is kept as its band (the whole frame area-resized to GH x GW, as to_band does) with its label map at the
region's grid (0 negative, 1 row, 2 column, 3 corner logo, 255 ignored; apply_labels.py), a weight per positive
cell and its overlay boxes (the units: the positive and logo boxes, at most UNIT_LIMIT). The band and maps are
cached in <frames>/_prelabel/cache-<GH>x<GW>.pt, by the boxes and the map's and frame's file states; a frame's
older entries go when it is cached again.

Weights: each row/column box's positive cells weigh min(5, max(.1, REF / cells)) (a two-character card weighs as much
as a line of REF cells, a full page of a screen recording much less); the loss scales them to a mean of 1.
A decoration box ("deco": true, apply_labels.py) is part of its text: no unit of its own (its cells outside the
text's unit are not asked about by the unit head), and its cells weigh as a normal line's (1), not as a box's own.
"""
import json
from pathlib import Path

import numpy as np
import torch
from PIL import Image

from model import GH, GW, to_band

REF = 200.
UNIT_LIMIT = 32  # 17 at most so far; the loss leaves the unit head alone on a box past it


def split(frames):
    p = Path(frames) / '_prelabel' / 'split.json'
    return set(json.loads(p.read_text(encoding='utf-8'))['test']) if p.exists() else set()


def _boxes_and_weight(lab, boxes):
    gh, gw = lab.shape
    w = np.zeros((gh, gw), np.float32)
    units = np.full((UNIT_LIMIT, 4), -1., np.float32)
    k = 0
    for b in boxes:
        if b['kind'] == 'ignore':
            continue
        x0, y0, x1, y1 = (v / 100 for v in b['box'])
        x0, x1, y0, y1 = min(x0, x1), max(x0, x1), min(y0, y1), max(y0, y1)
        c0, c1 = int(np.floor(x0 * gw)), int(np.ceil(x1 * gw))
        r0, r1 = int(np.floor(y0 * gh)), int(np.ceil(y1 * gh))
        sub = lab[max(r0, 0):r1, max(c0, 0):c1]
        pos = (sub == 1) | (sub == 2)
        if pos.any():
            ws = w[max(r0, 0):r1, max(c0, 0):c1]
            ws[pos] = np.maximum(ws[pos], 1. if b.get('deco') else min(5., max(.1, REF / pos.sum())))
        if k < UNIT_LIMIT and not b.get('deco'):
            units[k] = (x0, y0, x1, y1)
            k += 1
    return w, units


def load(frames, part, dev):
    """part: 'train' or 'test'. Returns dict(band uint8 N x 3 x GH x GW, lab uint8 N x gh x gw, w float16 N x gh x gw,
    units float32 N x UNIT_LIMIT x 4, files)."""
    frames = Path(frames)
    root = frames / '_prelabel'
    cache_p = root / f'cache-{GH}x{GW}.pt'
    cache = torch.load(cache_p, weights_only=False) if cache_p.exists() else {}
    held = split(frames)
    out = dict(band=[], lab=[], w=[], units=[], files=[])
    changed, seen = False, {}
    for lf in sorted((root / 'labels').glob('*.json')):
        if (lf.stem in held) != (part == 'test'):
            continue
        labels = json.loads(lf.read_text(encoding='utf-8'))
        for stem, boxes in sorted(labels.items()):
            rel = f'{lf.stem}/{stem}'
            mp = root / 'maps' / f'{rel}.png'
            if not mp.exists():
                continue
            # the map also follows the ink map and apply_labels' mechanics, the band the frame: their files' states
            st = [(p.stat().st_mtime_ns, p.stat().st_size) for p in (mp, frames / f'{rel}.png')]
            key = (rel, json.dumps(boxes, sort_keys=True), json.dumps(st))
            if key not in cache:
                rgb = torch.from_numpy(np.asarray(Image.open(frames / f'{rel}.png').convert('RGB')).copy()).to(dev)
                band = to_band((rgb.float() / 255)[None], 'area', (GH, GW))[0]
                lab = np.asarray(Image.open(mp))
                w, units = _boxes_and_weight(lab, boxes)
                cache[key] = dict(band=(band * 255).round().clamp(0, 255).to(torch.uint8).cpu(),
                                  lab=torch.from_numpy(lab.copy()), w=torch.from_numpy(w).half(),
                                  units=torch.from_numpy(units))
                changed = True
            seen[rel] = key
            c = cache[key]
            for k in ('band', 'lab', 'w', 'units'):
                out[k].append(c[k])
            out['files'].append(rel)
    if changed:
        cache = {k: v for k, v in cache.items() if seen.get(k[0], k) == k}  # a frame's stale entries
        torch.save(cache, cache_p)
    for k in ('band', 'lab', 'w', 'units'):
        out[k] = torch.stack(out[k]) if out[k] else None
    return out
