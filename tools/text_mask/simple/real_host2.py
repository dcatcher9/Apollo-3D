"""Gemini's eighth answer, checked: real frames and text-free pictures after the host's corner rule on the wordless
plane (score5.py's), and portrait frames fed upright (960 high, 544 wide) instead of squeezed.
real_host.py <name>=<net.pt> ..."""
import json
import os
import sys
from pathlib import Path

import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
import evaluate2 as V  # noqa: E402
import model2  # noqa: E402

REAL = (paths.p1() / 'real_tier')
FREE = (paths.p1() / 'eval2_tier')
BESIDE = 6
CELL = V.E.CELL
GH, GW, CH, CW = V.GH, V.GW, V.CH, V.CW
__import__("model").cap_gpu()
dev = torch.device('cuda')
nets = {a.split('=')[0]: model2.load(torch.load(a.split('=')[1], map_location=dev, weights_only=True), dev)
        for a in sys.argv[1:]}
files = json.loads((REAL / 'real.json').read_text(encoding='utf-8'))
src = [f.replace('\\', '/').split('/')[0] for f in files]
lab = np.load(os.environ.get('REAL_LAB') or REAL / 'real_lab.npy', mmap_mode='r')
boxes = np.load(REAL / 'real_boxes.npy', mmap_mode='r')
frows = json.loads((FREE / 'free.json').read_text(encoding='utf-8'))


def run(m, nat, level):
    """(protected after grouping, protected after the host rule), both at the network's size."""
    hh, ww = nat.shape[:2]
    if True:  # the picture goes in at the network shape nearest its own (elements.net_size)
        op, cells = m.predict_native(torch.from_numpy(nat).to(dev), skip=V.SKIP)
        ch, cw = cells.shape
        comp = V.components(cells)
        w = m.last_wordless >= .5
        grp = V.grouped(op > 0, comp)[0]
        drop = V.host_drop(comp, w, nat)[0]
        host = V.grouped(op > 0, np.where(drop[comp], 0, comp))[0]
    return V._to_net(grp, op, level), V._to_net(host, op, level)


def real_row(prot, i):
    lb = np.asarray(lab[i])
    a, b, lines = V.real_counts(prot, lb, np.asarray(boxes[i]))
    neg = np.repeat(np.repeat(lb == 0, CELL, 0), CELL, 1)
    out = prot & neg
    sz = V.blobs(out)
    return dict(pos=a, hit=b, lines=lines, neg=int(neg.sum()), out=int(out.sum()), big=int(sz.max()) if len(sz) else 0)


def line(name, got):
    pos, hit = sum(p['pos'] for p in got), sum(p['hit'] for p in got)
    ln = [x for p in got for x in p['lines']]
    return (f'  {name[:30]:30s} frames {len(got):3d} cells {100 * hit / max(1, pos):5.1f}% lines hit '
            f'{100 * np.mean([x >= .8 for x in ln]):5.1f}% part {100 * np.mean([(x >= .2) & (x < .8) for x in ln]):4.1f}% '  # noqa: E501
            f'missed {100 * np.mean([x < .2 for x in ln]):4.1f}% outside '
            f'{1000 * sum(p["out"] for p in got) / max(1, sum(p["neg"] for p in got)):5.2f} blob frames '
            f'{100 * np.mean([p["big"] >= V.BLOB for p in got]):5.1f}%')


for name, m in nets.items():
    rows = {k: [] for k in ('grouped', 'host')}
    tall = []
    for i in range(len(files)):
        nat = V._native(REAL, 'real', i)
        g, h = run(m, nat, True)
        rows['grouped'].append(real_row(g, i))
        rows['host'].append(real_row(h, i))
        if nat.shape[0] > nat.shape[1]:
            tall.append(rows['host'][-1])
    print(f'== {name}: real frames')
    for k, got in rows.items():
        print(line(k + ' all', got))
    for s in sorted(set(src)):
        print(line('host ' + s, [p for p, q in zip(rows['host'], src) if q == s]))
    print(line('host portrait frames', tall))
    fr = {k: [] for k in ('grouped', 'host')}
    for j in range(len(frows)):
        g, h = run(m, V._native(FREE, 'free', j), False)
        for k, p in (('grouped', g), ('host', h)):
            sz = V.blobs(p)
            fr[k].append((int(p.sum()), int(sz.max()) if len(sz) else 0, p.size))
    print(f'== {name}: text-free pictures (false per mille / blob pictures), grouped -> host')
    for grp in ['all'] + sorted({r['group'] for r in frows}):
        sel = [j for j, r in enumerate(frows) if grp in ('all', r['group'])]
        t = []
        for k in ('grouped', 'host'):
            got = [fr[k][j] for j in sel]
            t.append(f'{1000 * sum(f[0] for f in got) / sum(f[2] for f in got):5.2f} / '
                     f'{100 * np.mean([f[1] >= V.BLOB for f in got]):5.1f}%')
        print(f'  {grp[:20]:20s} {len(sel):4d}  {t[0]}  ->  {t[1]}')
