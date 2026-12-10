"""The teacher's labels (owner 12-09: s2 as a teacher; label everything). s2, read without the corner rule, labels
every picture of mine_unused.json and, for their lines only, the 848 labelled real frames. Items in the real bank's
format (real_bank5.write), so train2 reads them with --real.

  text      'stroke' = the teacher's kept opacity at the network's grid (the scorers' rule): yes from the cut, no
            to 5, between them 'ignore' by the loss's own reading. Also 'ignore': a ring of RING pixels round a yes
            (the teacher's edge is not a label), and where the teacher's strokes passed the cut but took no unit
            (its two answers disagree).
  lines     yes where the teacher's lines plane is the largest of its three and reaches .5; 'ignore' from LOW to
            there and in the ring round a yes; no elsewhere.
  the rest  the native points and the wordless and lone labels are s2's own training's: empty here (all ignored).

teach_all.py <out>: <out>/s27/<k>.png, <k>.npz, index.json [[k, source, stem]], stats.json, manifest.json."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
import elements as E  # noqa: E402
import evaluate2 as V  # noqa: E402
import model2  # noqa: E402

RING, LOW, POINTS = 2, .15, 8192
M = paths.simple_work()
REAL = (paths.p1() / 'real_bank5_all/s27')
out = Path(sys.argv[1]) / 's27'
out.mkdir(parents=True)  # never over a bank: the mixes link to its files
dev = torch.device('cuda')
m = model2.load(torch.load(M / 's2s27/net.pt', map_location=dev, weights_only=True), dev)
K = np.ones((2 * RING + 1, 2 * RING + 1), np.uint8)
EMPTY = dict(gy=np.zeros(POINTS, np.float32), gx=np.zeros(POINTS, np.float32),
             colour=np.zeros((POINTS, 17, 3), np.uint8), alpha=np.zeros(POINTS, np.uint8),
             ignored=np.ones(POINTS, bool), point_element=np.zeros(POINTS, np.int16),
             weight=np.zeros(POINTS, np.float16))


def ring(yes):
    return (cv2.dilate(yes.astype(np.uint8), K) > 0) & ~yes


def teach(nat, net):
    """The teacher's labels of a picture (nat: its own size, net: the network's picture of it; RGB uint8)."""
    op, cells = m.predict_native(torch.from_numpy(nat).to(dev), band_u8=torch.from_numpy(net).to(dev))
    comp = V.components(cells)
    kept = V.grouped(op > 0, comp)[0]
    size = dict(zip('hw', net.shape[:2]))
    stroke = np.clip(np.rint(E.area_mean(np.where(kept, op, 0).astype(np.float32), **size)), 0, 255).astype(np.uint8)
    raw = np.rint(E.area_mean(op.astype(np.float32), **size))
    yes = stroke >= E.CUT
    lines = np.asarray(m.last_lines, np.float32)
    d_yes = (lines >= .5) & ~yes
    return dict(stroke=stroke, ignore=(ring(yes) | ((raw >= E.CUT) & ~yes)).astype(np.uint8),
                deco=(d_yes * 255).astype(np.uint8),
                deco_ignore=(ring(d_yes) | ((lines >= LOW) & ~d_yes)).astype(np.uint8),
                in_unit=(comp > 0).astype(np.uint8))


def save(k, net, lab, native):
    cv2.imwrite(str(out / f'{k:06d}.png'), net[..., ::-1], [cv2.IMWRITE_PNG_COMPRESSION, 3])
    yes = (lab['stroke'] >= E.CUT).astype(np.uint8)
    z = np.zeros_like(lab['stroke'])
    np.savez_compressed(
        out / f'{k:06d}.npz', stroke=lab['stroke'], ignore=lab['ignore'],
        element=cv2.connectedComponents(yes, connectivity=8)[1].astype(np.int16), icon=z, lo=lab['stroke'],
        hi=lab['stroke'], in_unit=lab['in_unit'], deco=lab['deco'], deco_ignore=lab['deco_ignore'],
        deco_piece=cv2.connectedComponents((lab['deco'] > 0).astype(np.uint8), connectivity=8)[1].astype(np.int16),
        wordless=np.where(lab['in_unit'] == 1, 0, 255).astype(np.uint8), lone=z,
        native=np.array(native, np.int16), **EMPTY)


index, shapes, stats = [], [], []
# the labelled real frames: their own text labels, the teacher's lines
real_index = json.loads((REAL / 'index.json').read_text(encoding='utf-8'))
frames = Path(json.loads((REAL / 'manifest.json').read_text(encoding='utf-8'))['real']['frames'])
real_shapes = json.loads((REAL / 'manifest.json').read_text(encoding='utf-8'))['shapes']
for k, source, stem in real_index:
    z = dict(np.load(REAL / f'{k:06d}.npz'))
    net = cv2.imread(str(REAL / f'{k:06d}.png'))[..., ::-1].copy()
    nat = cv2.imdecode(np.fromfile(str(frames / source / f'{stem}.png'), np.uint8), cv2.IMREAD_COLOR)[..., ::-1].copy()
    lab = teach(nat, net)
    t_yes = z['stroke'] >= E.CUT
    d_yes = (lab['deco'] > 0) & ~t_yes & (z['ignore'] == 0)   # a line only where the frame's own label says no text
    z['deco'] = (d_yes * 255).astype(np.uint8)
    z['deco_ignore'] = (lab['deco_ignore'].astype(bool) | ((lab['deco'] > 0) & ~d_yes)).astype(np.uint8)
    z['deco_piece'] = cv2.connectedComponents(d_yes.astype(np.uint8), connectivity=8)[1].astype(np.int16)
    cv2.imwrite(str(out / f'{len(index):06d}.png'), net[..., ::-1], [cv2.IMWRITE_PNG_COMPRESSION, 3])
    np.savez_compressed(out / f'{len(index):06d}.npz', **z)
    stats.append(dict(kind='real', text=int(t_yes.sum()), lines=int(d_yes.sum())))
    shapes.append(real_shapes[k])
    index.append([len(index), source, stem])
print('real frames', len(index), 'with a teacher line', sum(s['lines'] > 0 for s in stats), flush=True)
for r in json.load(open(M / 'mine_unused.json', encoding='utf-8')):
    f = Path(r['file'])
    im = cv2.imdecode(np.fromfile(str(f), np.uint8), cv2.IMREAD_COLOR)
    if im is None:
        continue
    s = 1080 / min(im.shape[:2])
    if s < 1:
        im = cv2.resize(im, (round(im.shape[1] * s), round(im.shape[0] * s)), interpolation=cv2.INTER_AREA)
    nat = im[..., ::-1].copy()
    net = E.net_picture(nat)
    lab = teach(nat, net)
    save(len(index), net, lab, nat.shape[:2])
    yes = lab['stroke'] >= E.CUT
    sz = V.blobs(yes)
    stats.append(dict(kind='anime' if 'anime-bg' in r['file'] else 'photo:' + f.parent.name, text=int(yes.sum()),
                      big=int(sz.max()) if len(sz) else 0, lines=int((lab['deco'] > 0).sum()),
                      ignore=int(lab['ignore'].sum()), simple=r['simple'][:2]))
    shapes.append(E.SHAPES.index(net.shape[:2]))
    index.append([len(index), 'teach/' + stats[-1]['kind'], f.name])
    if len(index) % 1000 == 0:
        print(len(index), flush=True)
        (out / 'index.json').write_text(json.dumps(index, ensure_ascii=False), encoding='utf-8')
        (out / 'stats.json').write_text(json.dumps(stats), encoding='utf-8')
(out / 'index.json').write_text(json.dumps(index, ensure_ascii=False), encoding='utf-8')
(out / 'stats.json').write_text(json.dumps(stats), encoding='utf-8')
man = json.loads((REAL / 'manifest.json').read_text(encoding='utf-8'))
man.update(n=len(index), shapes=shapes, teacher=dict(net=str(M / 's2s27/net.pt'), ring=RING, low=LOW,
                                                     note='text and lines of the items past the real frames, and '
                                                          'the real frames\' lines, are s2\'s answers'))
(out / 'manifest.json').write_text(json.dumps(man, indent=1), encoding='utf-8')
print('done', len(index))
