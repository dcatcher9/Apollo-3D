"""Train the redesign's model (model2.Net) on a picture bank (bank.py), with the losses of REDESIGN.md section 5.

  train2.py <out dir> --bank <bank dir> [--steps 500] [--batch 24] [--seed 27] [--data-seed SEED] [--lr 1.5e-3]
            [--blr 3e-4] [--workers 8] [--blob-weight .04]
            [--real <real bank>] [--real-n 3] [--real-seed 27]
            [--resume <out dir>/ckpt-<step>.pt | --warm-start <weights.pt>]

--seed sets the first weights; --data-seed (default --seed) the bank's seed: a run reads items 0, 1, 2, ... of
<bank>/s<data-seed> in order, from the start again when the bank is used up (audit 2 D7: a 2000-step run reads a
12,000-item bank four times), so an arm and its control of one seed read the same pictures. A batch holds pictures
of one shape (the manifest's 'shapes', elements.SHAPES): the items of each shape wait in a line of their own,
and whichever line fills first is the next batch (batches()).
The learning rate warms up over WARM steps (the same for every run
length, so a short screen is the long run's prefix), stays, and from DECAY_FROM of the steps falls along a half
cosine to a twentieth (round c21, Gemini's seventh answer: the rounds before held it to the last fifth, and
4,000 steps moved lone marks and small text no further than 2,000).
Every CHECKPOINT steps it writes <out>/ckpt-<step>.pt (model, optimizer, schedule; --resume
goes on from one into its own folder); at the end <out>/net.pt (kind 'net', read by evaluate2.py) and log.json (each
line the terms' mean over the steps since the line before). It
stops with an error when the steps between two logged ones run slower than SLOW seconds a picture.

Losses (each a mean over the batch, weighted 1; the two blob terms by --blob-weight):
  lo, hi    the coarse maps against the least and the greatest native opacity of each network pixel (bank's lo,
            hi), on asked pixels (not ignored); as train.py, doubt in a stroke's middle and edge weighed up
  native    the native pass (lo + (hi - lo) * s) at the bank's points against the native opacity, binary
            cross-entropy with the points' weights, ignored points left out
  element   per 'yes' element, its points with any opacity in a network pixel whose stroke target is at the cut
            (element recall counts those pixels, and evaluate2 protects one when the area mean of its native
            opacity reaches the cut), each pushed MARGIN logits above its share of the cut: its target opacity
            times CUT over its network pixel's target (final audit 12-05: a fixed level, the cut plus MARGIN, left a
            1 px stroke of a 4K picture, a quarter of its network pixel, at a mean of .08); if every point of a
            network pixel reaches its share, the pixel's mean reaches the cut. An element's mean, weighed min(1, its
            stroke pixels at the network's size / A_MIN) so a speck does not count as much as a title, and from
            A_LARGE pixels by the root of its size over it, at most A_TOP; a mark that stands alone (the bank's
            lone map) LONE_UP times that; the mean over the batch's elements
  margin    background more than 1 px (2 or more) from any ink (a stroke target over 5 of 255, or ignored), at
            the network's size, asked: the larger of the lo and hi logits held under the cut by MARGIN. The native
            pass gives a pixel at most that bound of its neighbouring map cells: model.bounds_and_features takes
            hi = max(hi, lo), and nothing keeps lo under hi (12-05: held on hi alone, every false blob came from
            lo above it, ~.54 against hi ~.013). A native pixel reads cells up to 1 px from the network pixel whose
            window holds it, so holding the cells from 2 px bounds every native pixel of the background evaluate2
            counts (more than 2 px from ink; audit 6) in a picture of 544 rows or more (smaller ones read cells
            up to 2 px away: 6 of the full tier's 1154 text-free pictures). Half of the term is the mean over
            that background, half the mean over its part within RING pixels of an element, each pixel weighed as
            the heaviest element in reach: a large glyph's counters and rim, a few thousandths of the background,
            answer the weight that pushes the glyph up
  blob      the pixels of that background whose bound is over the cut, counted in blob-sized windows (count_blob):
            the score counts pixels over the cut, so does this
  cells     in a unit or not, per cell (255 ignored), a unit's cells weighed 1 + 4
  wordless  the cell holds no letters, or it lies in a unit with letters: 'yes' in a unit without letters (a logo
            or an icon alone, the bank's wordless map) and on every asked cell outside the units, 'no' in a unit
            with letters. In three parts weighed WORDLESS_PARTS: the batch's mean over the wordless units' cells,
            its mean over the lettered units' cells, and the cells outside the units and more than 2 cells from any
            (the fringe of a unit with letters answered 'wordless' beside cells answering 'letters': 41% of this
            part's weight lay there, Gemini's seventh answer, measured), each weighed by the cells plane's
            probability that it is in a unit, plus WORDLESS_FLOOR
  lines     the second output against the bank's deco map, the lines, frames and decorations beside text
            (lines_loss), ignore on deco_ignore (letters, marks, faint parts), weighed LINES_WEIGHT
Probabilities are squeezed into [EPS, 1 - EPS] by an affine map before a logarithm, not clamped, so a confidently
wrong point keeps its gradient (audit F4: a clamp gave it none).
"""
import argparse
import json
import math
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch.nn import functional as F  # noqa: E402

import bank as BK  # noqa: E402
import paths  # noqa: E402
from elements import CUT, GH, GRAPHIC, GW, SHAPES  # noqa: E402
from model2 import Net  # noqa: E402
from model import cap_gpu  # noqa: E402

MARGIN = 1.       # logits beyond the cut
# The element hinge's largest target logit (audit 12-05): a point of full opacity in a network pixel at the cut
# must reach share 1, and logit(1) + MARGIN lies past any prediction (logit of 1 - EPS is 9.2), so it would push
# the logits without end; at .999 the pixel's mean still rounds to the cut.
TARGET_MAX = math.log(.999 / .001)
A_MIN = 64        # the element loss's size floor, network pixels
A_LARGE, A_TOP = 512, 2.  # from A_LARGE pixels an element weighs sqrt(size / A_LARGE), at most A_TOP
# Round c18 (A_TOP 4, no ring): text 48 px high or more found whole on 66% of the elements for 47%, and the false
# blobs within 8 px of text doubled (58 to 113): the output filled the glyphs' counters and spilled over their
# edges, as the weight paid for covering a large glyph and the background beside it was a few thousandths of the
# margin term's mean (Gemini's sixth answer). So the cap is 2 and the margin term has a part for that background.
RING = 12         # network pixels around an element's stroke: the counters and rim of a glyph 48 to 100 px high
# The blob terms (Gemini's second and third reviews of 12-07). The score counts every pixel over the cut alike, so
# the term counts them: a pixel is "over" by a sigmoid COUNT_EDGE logits wide centred on the cut, less COUNT_FLOOR
# and never under 0 (.47 at the cut, .93 half a logit over it, exactly 0 from .74 logits under it). The first form
# was centred under the cut with no floor: a clean ground at a third of the cut still summed to 89 "pixels" in a
# window of 41x41, over the margin, so the term pushed the whole picture down and the text found fell from 96.6%
# to 88.1% (weight .05, 1,000 steps), and at the first step every pixel counted .57. The counts are summed over
# squares of COUNT_SQUARES network pixels (a curve, a grid or hatching fills one), the mean of each picture's
# COUNT_TOP fullest held under COUNT_MARGIN pixels (the score's blob is 125), and over COUNT_TURNS bands of
# COUNT_BAND pixels turned evenly, held under BAND_MARGIN; each by a softplus COUNT_SCALE pixels wide, the larger of
# the two taken. The bands are narrow and long (Gemini's fourth review: a band 7 wide held a whole 49-pixel disc,
# so its margin of 36 overrode the squares' 60 on compact pieces, and a straight 40-pixel line already cost .76).
# Measured on drawn shapes at any angle and place (200 each): a straight 1-pixel line of 125 puts 59 to 105 in the
# fullest bands, one of 40 at most 41, a disc of 95 pixels 55, one of 49 pixels 36. BAND_STRIDE must not pass the
# band's width: at 10 with a band 4 wide, a tenth of the 125-pixel lines put under 51 in any band (one 21). The
# weight rises from 0 over the first BLOB_RAMP steps. BLOB_WEIGHT is Gemini's start, not measured.
COUNT_EDGE, COUNT_FLOOR, COUNT_TOP, COUNT_MARGIN, COUNT_SCALE = .25, .05, 4, 60., 15.
COUNT_SQUARES = (15, 27, 41)
COUNT_BAND, COUNT_TURNS, BAND_STRIDE, BAND_MARGIN = (5, 105), 24, 5, 55.
BLOB_WEIGHT, BLOB_RAMP = .04, 250
LINES_WEIGHT = .4   # the lines term in the total: at 1 it sent 4 to 8 times the text's ground terms into the trunk
# Round c18 took one mean over every asked cell, a wordless unit's cell weighed 7 and a lettered unit's 5: lettered
# cells are 16 to 1 in the units, so 12 to 1 after the weights, and the units' cells were a fiftieth of the mean;
# the wordless units' cells called wordless fell from 79% to 53-58% (Gemini's sixth answer).
# The floor: a picture has some 30,000 cells outside its units, so at .02 they would outweigh 50 tempted cells 12
# to 1 (Gemini's figure); at .002 the two are about even.
WORDLESS_PARTS, WORDLESS_FLOOR = (.35, .45, .20), .002  # wordless units, lettered units, outside the units
LONE_UP = 1.5     # a lone mark's weight in the element term: a fifth of them were not found at all (c20)
DECAY_FROM = .5   # the share of the steps after which the learning rate falls
WARM = 25         # warm-up steps, the same for every run length
CHECKPOINT = 500  # steps between checkpoints
EPS = 1e-4        # probabilities kept this far from 0 and 1 before a logarithm (squeeze_p)
# SLOW: seconds per picture over any 50 logged steps past which a run stops (owner 12-04). A normal run takes
# .016-.019 (batch 24 at .38-.45 s a step), one beside a program holding 2 GB .022; p1-audit5's control, slowed by the
# desktop's GPU programs, took .4. TEXT_MASK_SLOW overrides it, 0 turns it off.
SLOW = .1
KEYS = ('stroke', 'ignore', 'element', 'lo', 'hi', 'in_unit', 'wordless', 'lone', 'deco', 'deco_ignore',
        'deco_piece', 'gy', 'gx', 'colour', 'alpha', 'ignored', 'point_element', 'weight')


class Bank(torch.utils.data.Dataset):
    """Items start, start + 1, ... start + n - 1 of a bank seed's folder, read modulo its size (in order, so the
    pictures of a step are the same for every arm)."""

    def __init__(self, bank, seed, n, start=0, keys=KEYS):
        self.dir, self.n, self.start, self.keys = Path(bank) / f's{seed}', n, start, keys
        self.manifest = BK.read_manifest(self.dir)
        self.shapes = BK.manifest_shapes(self.manifest, self.dir, allow_legacy=True)
        self.size = self.manifest['n']
        if not (self.dir / f'{self.size - 1:06d}.npz').exists():
            raise SystemExit(f'{self.dir}: the manifest says {self.size} items, item {self.size - 1} is missing')
        last = self.dir / f'{self.size - 1:06d}.npz'
        try:
            with last.open('rb') as stream, np.load(stream) as archive:
                missing = sorted(set(keys) - set(archive.files))
        except Exception as exc:
            raise OSError(f'{last}: unreadable bank archive ({exc})') from exc
        if missing:  # a bank of labels before these (audit 12-07: a KeyError in a loader's worker said nothing)
            raise SystemExit(f'{last}: missing labels {missing}; render the bank again with this code')

    def __len__(self):
        return self.n

    def __getitem__(self, k):
        k = (self.start + k) % self.size
        path = self.dir / f'{k:06d}.png'
        image = cv2.imread(str(path), cv2.IMREAD_COLOR)
        if image is None:
            raise OSError(f'Missing or unreadable bank image: {path}')
        if self.shapes is not None and image.shape[:2] != SHAPES[self.shapes[k]]:
            raise OSError(f'{path}: image shape {image.shape[:2]} disagrees with manifest')
        labels = path.with_suffix('.npz')
        try:
            with labels.open('rb') as stream, np.load(stream) as z:
                fields = []
                for key in self.keys:
                    data = z[key]
                    if key in BK.PIXEL_LABELS and data.shape != image.shape[:2]:
                        raise ValueError(f'{key} shape {data.shape} disagrees with image {image.shape[:2]}')
                    fields.append(torch.from_numpy(data.astype(np.float32) if key == 'weight' else data))
        except Exception as exc:
            raise OSError(f'{labels}: invalid bank labels ({exc})') from exc
        return (torch.from_numpy(image[..., ::-1].copy()), *fields)


REAL_GAIN, REAL_OFFSET = .12, 12.  # a real frame's reading: its levels times 1 +- .12, plus or minus 12


RUN = 24  # batches


def batches(shapes, size, batch, steps, real=None, n=0, seed=0, least=30):
    """The items of each of `steps` batches (lists of `batch` indices into the stream 0, 1, 2, ..., read modulo
    the bank's size): the stream in order, each item waiting in the line of its shape (shapes[k modulo size]); a
    line that reaches `batch` is the next batch.
    real: the shapes of a bank of labelled real frames. The last n items of a batch whose shape some of them have
    are then real frames of that shape, written -(r + 1 + use * len(real)) for frame r read for the use-th time
    again (Mixed): each shape's frames in an order drawn once from seed, read in turn and again from the start. The
    other items are the bank's own, so a run with real frames and one without share them. A shape with fewer than
    `least` real frames gets none: its few frames would be read hundreds of times.
    The batches are then put by shape within each RUN of them in a row (round s2: the card's kept blocks fit one
    shape, and a change of shape every step left them in pieces; not longer runs, which the optimiser's running
    means would follow)."""
    if batch <= 0 or steps < 0 or (real is not None and not 0 <= n <= batch) or size <= 0 or len(shapes) != size:
        raise ValueError('Invalid batch, step count, bank size or real-image count')
    lines, out, k, turn = {}, [], 0, {}
    rng = np.random.default_rng([seed, 55])
    for s in sorted(set(real or ())):
        ids = [r for r, x in enumerate(real) if x == s]
        if len(ids) >= max(least, n):  # final audit 12-08: 2 frames of a shape were each read 650 times
            turn[s] = [rng.permutation(ids), 0]
    while len(out) < -(-steps // RUN) * RUN:
        s = shapes[k % size]
        q = lines.setdefault(s, [])
        q.append(k)
        if len(q) == batch:
            if s in turn:
                order, at = turn[s]
                q[batch - n:] = [-(int(order[(at + j) % len(order)]) + 1 + (at + j) // len(order) * len(real))
                                 for j in range(n)]
                turn[s][1] = at + n
            out.append((s, list(q)))
            q.clear()
        k += 1
    return [q for i in range(0, len(out), RUN) for _, q in sorted(out[i:i + RUN], key=lambda x: x[0])][:steps]


class Mixed(torch.utils.data.Dataset):
    """A bank and a bank of labelled real frames (real_bank's items, the same keys) read by batches()' items:
    k >= 0 is the bank's item k, -(r + 1 + use * frames) the real frame r read once more. A real frame is read
    some twenty times in a round, and the frames of one video share their room and their clothes: each reading
    has its own gain and offset (REAL_GAIN, REAL_OFFSET; drawn from the frame and the count, so a run begun again
    reads the same), the picture's and its native points' colours alike, so that no label moves."""

    def __init__(self, bank, real):
        self.bank, self.real = bank, real

    def __len__(self):
        return len(self.bank)

    def __getitem__(self, k):
        if k >= 0:
            return self.bank[k]
        use, r = divmod(-k - 1, self.real.size)
        item = list(self.real[r])
        rng = np.random.default_rng([91, r, use])
        gain, offset = 1 + REAL_GAIN * rng.uniform(-1, 1), REAL_OFFSET * rng.uniform(-1, 1)
        indices = [0]
        if 'colour' in self.real.keys:
            indices.append(1 + self.real.keys.index('colour'))
        for at in indices:
            item[at] = (item[at].float() * gain + offset).round().clamp(0, 255).byte()
        return tuple(item)


def mixed_source(pictures, real):
    """What the loader reads: the bank, or the bank with the real frames batches() names by negative items. The
    test is 'is not None': a Bank of n = 0, as the real one is opened, has length 0 and is falsy (round c22 began
    twice reading drawn pictures for the real items)."""
    return pictures if real is None else Mixed(pictures, real)


def squeeze_p(p):
    """p moved into [EPS, 1 - EPS] by an affine map: unlike a clamp, it keeps the gradient at 0 and 1 (audit F4)."""
    return p * (1 - 2 * EPS) + EPS


def logit(p):
    p = squeeze_p(p)
    return torch.log(p) - torch.log1p(-p)


def bce(p, t):
    """Binary cross-entropy of probabilities p against targets t, p squeezed first (no reduction)."""
    return F.binary_cross_entropy(squeeze_p(p), t, reduction='none')


def element_target(share, rim=None):
    """The logit an element point's prediction must pass: its share's plus MARGIN, at most TARGET_MAX. rim: the
    points of a stroke's soft edge (opacity under half), which take half the margin (Gemini's review 12-07: pushed
    a whole MARGIN above its share, a rim point of opacity .15 went to about .33 and the output came out 2 to 3
    native pixels fatter than the ink, the ring the 12-07 measurements found around every stroke)."""
    margin = MARGIN if rim is None else torch.where(rim, .5 * MARGIN, MARGIN)
    return (logit(share) + margin).clamp(max=TARGET_MAX)


def element_points(b):
    """The element term's points and the opacity each must pass (see element above): on, the points with any
    opacity, not ignored, of an element, whose network pixel (the one whose area window holds the point's centre)
    has a stroke target at the cut; share, the point's target opacity times CUT over that pixel's target. Exact
    when the picture is a whole multiple of the network's size and every opaque point of the pixel takes an
    element; otherwise a point near a window's edge also counts in its neighbour's window, and the final blur's
    fringe (opacity, but no element: the elements are cut before the blur) adds to the pixel's target without a
    point of its own, which MARGIN covers. BxN each."""
    _, GH, GW = b['stroke'].shape
    cell = b['gy'].round().clamp(0, GH - 1).long() * GW + b['gx'].round().clamp(0, GW - 1).long()
    net = b['stroke'].flatten(1).gather(1, cell)  # the network pixel's stroke target: the area mean, rounded
    on = (net >= CUT) & (b['alpha'] > 0) & ~b['ignored'] & (b['point_element'] > 0)
    return on, b['alpha'].float() / net.float().clamp(min=CUT) * (CUT / 255)


LINES_HARD = .005  # the share of a picture's far ground that is its hardest pixels


def hardest(x, mask, share):
    """Per picture, the mean of x over the hardest share of its mask's pixels (at least one; 0 for an empty mask).
    x, mask: Bx... (x at least 0)."""
    x, mask = x.flatten(1), mask.flatten(1).float()
    ki = (mask.sum(1) * share).ceil().clamp(min=1)
    k = int(ki.max())
    top = (x * mask).topk(k, 1).values
    return (top * (torch.arange(k, device=x.device)[None] < ki[:, None])).sum(1) / ki


_BANDS = {}


def bands(device):
    """The turned bands as convolution kernels, COUNT_TURNS x 1 x n x n: 1 within half the band's width of the line
    through the centre at each angle and half its length along it. Built once for each device."""
    key = (str(device), COUNT_BAND, COUNT_TURNS)
    if key not in _BANDS:
        _BANDS[key] = _bands().to(device)
    return _BANDS[key]


def _bands():
    wide, long = COUNT_BAND
    r = long // 2
    y, x = torch.meshgrid(torch.arange(-r, r + 1.), torch.arange(-r, r + 1.), indexing='ij')
    out = []
    for i in range(COUNT_TURNS):
        t = math.pi * i / COUNT_TURNS
        along, across = x * math.cos(t) + y * math.sin(t), -x * math.sin(t) + y * math.cos(t)
        out.append(((across.abs() <= wide / 2) & (along.abs() <= long / 2)).float())
    return torch.stack(out)[:, None]


def count_blob(bound, far, cut):
    """bound: Bx1xGHxGW logits, far: the asked pixels far from any 'yes' or 'ignore' (float), cut: the cut as a
    logit. The blob term above per picture (B), unweighted."""
    over = (torch.sigmoid((bound - cut) / COUNT_EDGE) - COUNT_FLOOR).clamp(min=0.) / (1 - COUNT_FLOOR) * far

    def top(x):
        return x.flatten(1).topk(COUNT_TOP, 1).values.mean(1)
    square = torch.stack([top(F.avg_pool2d(over, k, max(1, k // 3), k // 2) * (k * k)) for k in COUNT_SQUARES]).amax(0)
    band = top(F.conv2d(over, bands(over.device), stride=BAND_STRIDE, padding=COUNT_BAND[1] // 2))
    empty = math.log1p(math.exp(-min(COUNT_MARGIN, BAND_MARGIN) / COUNT_SCALE))  # an empty plane costs 0
    return F.softplus(torch.maximum(square - COUNT_MARGIN, band - BAND_MARGIN) / COUNT_SCALE) - empty


def lines_loss(plane, b, blob_weight=BLOB_WEIGHT):
    """The second output's term. plane: BxGHxGW logits; b holds deco ('yes' from elements.GRAPHIC), deco_ignore and
    deco_piece (each 'yes' piece's number, bank.py). Three parts (review 12-07):
      the ground   per picture, half the mean over its 'no' pixels and half the mean over the hardest LINES_HARD of
                   those 3 px or more from any line or 'ignore' pixel (the ring a found line adds around itself
                   is not counted as false, and it filled the hardest share; 3 and not 2: the plane is made at
                   half size, and enlarged a line still carries a quarter of its level 2 px away, Gemini's third
                   review); the mean over the pictures that ask anything (a real frame asks nothing here)
      blobs        count_blob on the plane over the same far pixels, at the plane's cut (even odds)
      the lines    per 'yes' piece its mean, weighed min(1, its pixels / A_MIN), the mean over the batch's pieces
                   (as the element term: per picture, a frame of 1,500 pixels counted 37 times a 40-pixel line)"""
    g, gi = b['deco'], b['deco_ignore']
    t = g >= GRAPHIC
    asked = gi == 0
    x = F.binary_cross_entropy_with_logits(plane, t.float(), reduction='none')
    pos, neg = (asked & t).float(), (asked & ~t).float()
    near = F.max_pool2d(((g > 0) | (gi > 0)).float()[:, None], 5, 1, 2)[:, 0] > 0
    far = neg * (~near).float()
    has = neg.sum((1, 2)) > 0
    if not has.any():
        return plane.sum() * 0.
    back = .5 * (x * neg).sum((1, 2)) / neg.sum((1, 2)).clamp(min=1) + .5 * hardest(x, far, LINES_HARD)
    # (without the blob count the plane's false pixels and blob pictures doubled: trial s1, 9 December 2026)
    back = (back + blob_weight * count_blob(plane[:, None], far[:, None], 0.))[has].mean()
    if not pos.any():
        return back
    lab = b['deco_piece'].long() * pos.long()
    pieces = int(lab.max()) + 1
    base = pieces * torch.arange(len(lab), device=plane.device)
    key = (lab + base[:, None, None]).flatten()
    sums = torch.zeros(len(lab) * pieces, device=plane.device).scatter_add_(0, key, (x * pos).flatten())
    cnt = torch.zeros(len(lab) * pieces, device=plane.device).scatter_add_(0, key, pos.flatten())
    real = cnt > 0
    real[base] = False  # label 0: no piece
    return back + ((sums[real] / cnt[real]) * (cnt[real] / A_MIN).clamp(max=1.)).mean()


def losses(m, maps, unit, lines, b, blob_weight=BLOB_WEIGHT):
    """maps, unit, lines: the model's outputs (float); b: dict of the batch's tensors on the device (KEYS). Returns a
    dict of scalar losses, the blob terms already weighted."""
    lo_l, hi_l = maps[:, 0], maps[:, 1]
    asked = b['ignore'] == 0
    lo_t, hi_t = b['lo'].float() / 255, b['hi'].float() / 255
    cut = math.log(CUT / (255 - CUT))
    out = {}

    def mean_over(x, m_):
        return ((x * m_).sum((1, 2)) / m_.sum((1, 2)).clamp(min=1)).mean()
    w_lo = 1 + 2 * (lo_t < .1).float() + 2 * (lo_t > .9).float()
    out['lo'] = mean_over(F.binary_cross_entropy_with_logits(lo_l, lo_t, reduction='none') * w_lo, asked.float())
    w_hi = 1 + 2 * (hi_t > .5).float()
    out['hi'] = mean_over(F.binary_cross_entropy_with_logits(hi_l, hi_t, reduction='none') * w_hi, asked.float())

    lo, hi, s = m.bank_points(maps, b['gy'], b['gx'], b['colour'])
    pred = lo + (hi - lo) * torch.sigmoid(s)
    a = b['alpha'].float() / 255
    keep = (~b['ignored']).float()
    w = b['weight'] * keep
    out['native'] = (w * bce(pred, a)).sum() / w.sum()

    B = maps.shape[0]
    on, share = element_points(b)
    hinge = F.softplus(element_target(share, b['alpha'] < 128) - logit(pred)) * on
    k = int(max(int(b['point_element'].max()), int(b['element'].max()))) + 1
    base = k * torch.arange(B, device=maps.device)[:, None]
    key = ((b['point_element'].long() + base) * on).flatten()
    sums = torch.zeros(B * k, device=maps.device).scatter_add_(0, key, hinge.flatten())
    cnt = torch.zeros(B * k, device=maps.device).scatter_add_(0, key, on.flatten().float())
    tgt = b['stroke'] >= CUT
    ekey = ((b['element'].long() + base[:, :, None]) * tgt).flatten()
    size = torch.zeros(B * k, device=maps.device).scatter_add_(0, ekey, tgt.flatten().float())
    real = cnt > 0
    real[base[:, 0]] = False  # id 0: no element
    # an element under A_MIN pixels weighs by its size; one over A_LARGE weighs by the root of its size over it,
    # at most A_TOP (Gemini's fifth answer: a title of 15,000 pixels weighed as a word of 64, and half the text 48
    # pixels high or more was not found whole on the first baseline, a third of all text pixels)
    ew_all = (size / A_MIN).clamp(max=1.) * (size / A_LARGE).clamp(min=1., max=A_TOP ** 2).sqrt()
    alone = torch.zeros(B * k, device=maps.device).scatter_add_(0, ekey, (tgt & (b['lone'] > 0)).flatten().float())
    ew_all = ew_all * torch.where(alone > .5 * size.clamp(min=1), LONE_UP, 1.)
    ew = ew_all[real]
    out['element'] = ((sums[real] / cnt[real]) * ew).mean() if real.any() else maps.sum() * 0

    ink = ((b['stroke'] > 5) | (b['ignore'] > 0)).float()[:, None]
    far = (asked[:, None] & ~(F.max_pool2d(ink, 3, 1, 1) > 0)).float()  # 2 px or more from ink (the margin above)
    bound = torch.maximum(lo_l, hi_l)[:, None]  # what the native pass can give at most (see the margin above)
    under = F.softplus(bound - (cut - MARGIN)) * far
    ew_all[base[:, 0]] = 0.  # id 0: no element
    ew_map = (ew_all[(b['element'].long() + base[:, :, None]).flatten()].reshape(tgt.shape) * tgt)[:, None]
    ew_near = F.max_pool2d(ew_map, 2 * RING + 1, 1, RING)
    ring = far * (ew_near > 0).float()
    wide = (under.sum((1, 2, 3)) / far.sum((1, 2, 3)).clamp(min=1)).mean()
    by = ring.sum((1, 2, 3))
    close = ((under * ew_near * ring).sum((1, 2, 3)) / by.clamp(min=1))[by > 0]
    out['margin'] = .5 * wide + .5 * (close.mean() if len(close) else maps.sum() * 0.)
    out['blob'] = blob_weight * count_blob(bound, far, cut).mean()

    cells, cells_t = unit[:, 0], b['in_unit']
    c_ok = (cells_t != 255).float()
    c_t = (cells_t == 1).float()
    cx = F.binary_cross_entropy_with_logits(cells, c_t, reduction='none')
    out['cells'] = mean_over(cx * (1 + 4 * c_t), c_ok)
    # The wordless plane is asked on every asked cell: a cell outside the units holds no letters either. Asked in
    # the units alone (the first baseline), nothing told it that a drawing of the scene has no letters: of the
    # units' cells 25 hold letters to one that does not, so on a false unit it said "letters" and the host's
    # corner rule let the unit pass (the rule removed 1.3 points of the pictures with a blob; Gemini's fifth
    # answer). A logo without letters and a drawing of the scene are the same answer here. Over the batch, in
    # three parts (at the constants): the wordless units' cells, the lettered units' cells, and the cells outside
    # the units, most where the cells plane is tempted to see a unit.
    lone_t, let_t, off = b['wordless'] == 1, b['wordless'] == 0, cells_t == 0
    wx = F.binary_cross_entropy_with_logits(unit[:, 1], (lone_t | (off & ~let_t)).float(), reduction='none')
    near_unit = F.max_pool2d((cells_t != 0).float()[:, None], 5, 1, 2)[:, 0] > 0
    w_off = (off & ~near_unit & ~lone_t & ~let_t).float() * (WORDLESS_FLOOR + torch.sigmoid(cells.detach()))
    out['wordless'] = unit.sum() * 0.
    for share, part in zip(WORDLESS_PARTS, (lone_t, let_t)):
        if part.any():
            out['wordless'] = out['wordless'] + share * wx[part].mean()
    if w_off.sum() > 0:
        out['wordless'] = out['wordless'] + WORDLESS_PARTS[2] * (wx * w_off).sum() / w_off.sum()
    out['lines'] = LINES_WEIGHT * lines_loss(lines, b, blob_weight)
    return out


def save_checkpoint(value, path):
    temporary = path.with_suffix(path.suffix + '.tmp')
    torch.save(value, temporary)
    temporary.replace(path)


def validate_step(first, steps):
    if type(first) is not int or not 0 <= first < steps:
        raise SystemExit('Checkpoint step is outside the requested training run')


def validate_resume(previous, current, first):
    validate_step(first, current['steps'])
    fields = ('steps', 'batch', 'seed', 'data_seed', 'real_n', 'real_seed', 'bank_manifest',
              'real_manifest', 'lr', 'blr', 'blob_weight', 'training_keys', 'schedule', 'training_code')
    changed = [key for key in fields if key not in previous or previous[key] != current.get(key)]
    if changed:
        raise SystemExit('Cannot resume with different or unrecorded training inputs: ' + ', '.join(changed)
                         + '. Use --warm-start with a new output folder for a new experiment.')


def main(keys=KEYS, *, model_factory=Net, loss_fn=losses, trainer='train2.py'):
    ap = argparse.ArgumentParser()
    ap.add_argument('out', type=Path)
    ap.add_argument('--bank', type=Path, required=True)
    ap.add_argument('--steps', type=int, default=2000)  # a comparison's least (REDESIGN section 6)
    ap.add_argument('--batch', type=int, default=24)
    ap.add_argument('--workers', type=int, default=8)
    ap.add_argument('--seed', type=int, default=27)
    ap.add_argument('--data-seed', type=int, default=None, help="the bank's seed (default: --seed)")
    ap.add_argument('--lr', type=float, default=1.5e-3)
    ap.add_argument('--blr', type=float, default=3e-4, help="the backbone's rate (1.2e-4 before round c21)")
    ap.add_argument('--blob-weight', type=float, default=BLOB_WEIGHT, help="the two blob terms' weight")
    ap.add_argument('--real', type=Path, default=None, help="a bank of labelled real frames (real_bank's)")
    ap.add_argument('--real-n', type=int, default=3, help='with --real: pictures of each batch taken from it')
    ap.add_argument('--real-seed', type=int, default=27, help="the real bank's seed folder")
    start = ap.add_mutually_exclusive_group()
    start.add_argument('--resume', type=Path, help='continue the identical run from ckpt-<step>.pt')
    start.add_argument('--warm-start', type=Path, help='initialize only the weights for a new run')
    ap.add_argument('--other-code', action='store_true', help='train on a bank that other code rendered')
    ap.add_argument('--plain-grounds', action='store_true', help='train on a bank rendered without hard grounds')
    a = ap.parse_args()
    if a.batch < 1 or a.steps < 1 or (a.real and not 0 <= a.real_n <= a.batch):
        ap.error('Require positive --batch and --steps and 0 <= --real-n <= --batch with --real')
    if a.workers < 0:
        ap.error('--workers must be nonnegative')
    if a.out.exists() and a.resume and a.resume.resolve().parent != a.out.resolve():
        raise SystemExit(f'{a.out}: cannot resume a different run into an existing directory')
    if a.out.exists() and not a.resume:
        raise SystemExit(f'{a.out} exists, not reusing it')
    data_seed = a.seed if a.data_seed is None else a.data_seed
    torch.manual_seed(a.seed)
    dev = torch.device('cuda')
    cap_gpu()
    m = model_factory().to(dev).to(memory_format=torch.channels_last)
    if a.warm_start:
        weights = torch.load(a.warm_start, map_location='cpu', weights_only=True)
        m.load_state_dict(weights['model'])
        del weights
    rest = [p for n, p in m.named_parameters() if not n.startswith('backbone.')]
    opt = torch.optim.AdamW([dict(params=rest, lr=a.lr), dict(params=list(m.backbone.parameters()), lr=a.blr)],
                            weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda s: min(1., (s + 1) / WARM) * (
        1. if s < DECAY_FROM * a.steps else
        .05 + .475 * (1 + math.cos(math.pi * (s - DECAY_FROM * a.steps) / ((1 - DECAY_FROM) * a.steps)))))
    first, log, elapsed = 0, [], 0.
    acc, seen = {}, 0
    if a.resume:
        # Stage on the CPU. Loading directly onto CUDA duplicates the model and optimizer
        # there before their state is restored, and moves CPU generator state to the GPU.
        ck = torch.load(a.resume, map_location='cpu', weights_only=True)
        required = {'model', 'args', 'step', 'log', 'opt', 'sched', 'rng', 'cuda_rng', 'acc', 'seen', 'elapsed'}
        if not isinstance(ck, dict) or not required <= ck.keys():
            raise SystemExit('Resume needs a complete training checkpoint. Use --warm-start to load weights only.')
        first = ck['step']
        validate_step(first, a.steps)
    pictures = Bank(a.bank, data_seed, (a.steps - first) * a.batch, start=first * a.batch, keys=keys)
    # The bank is of this code and of the hard grounds, or the run says it is not (round c22 was rendered without
    # the hard grounds and nobody saw it; a bank of other labels trains without a word).
    code = paths.code_hash('bank.py')
    if pictures.manifest.get('code') != code and not a.other_code:
        raise SystemExit(f"{pictures.dir}: rendered by other code ({pictures.manifest.get('code')}, now {code}); "
                         'render it again, or pass --other-code')
    if not (pictures.manifest.get('env') or {}).get('TEXT_MASK_HARD_GROUNDS') and not a.plain_grounds:
        raise SystemExit(f'{pictures.dir}: rendered without TEXT_MASK_HARD_GROUNDS; render it again, or pass '
                         '--plain-grounds')
    # a bank from before round c21 names no shapes: every picture 544 rows by 960
    shapes = pictures.shapes or [SHAPES.index((GH, GW))] * pictures.size
    mixed = len(set(shapes)) > 1 or bool(a.real)
    real = real_shapes = None
    if a.real:
        real = Bank(a.real, a.real_seed, 0, keys=keys)
        real_shapes = real.shapes
        if real_shapes is None:
            raise SystemExit('--real: the real bank names no shape for each frame; build it again')
        available = set(shapes)
        both = sum(s in available for s in real_shapes)
        print(f'{real.dir}: {real.size} real frames ({both} of a shape the bank has), {a.real_n} of each batch '
              'of their shapes', flush=True)
    args = vars(a) | dict(out=str(a.out), bank=str(a.bank), resume=str(a.resume) if a.resume else None,
                          real=str(a.real) if a.real else None, training_keys=tuple(keys),
                          training_code=paths.code_hash('train2.py', trainer, nested=False),
                          warm_start=str(a.warm_start) if a.warm_start else None,
                          schedule=dict(warmup=WARM, decay_from=DECAY_FROM, floor=.05, shape_run=RUN),
                          bank_manifest=pictures.manifest, real_manifest=real.manifest if real is not None else None)
    if a.resume:
        validate_resume(ck['args'], args, first)
        m.load_state_dict(ck['model'])
        opt.load_state_dict(ck['opt'])
        sched.load_state_dict(ck['sched'])
        torch.set_rng_state(ck['rng'])
        torch.cuda.set_rng_state(ck['cuda_rng'])
        log, seen, elapsed = ck['log'], ck['seen'], ck['elapsed']
        acc = {k: v.to(dev) for k, v in ck['acc'].items()}
        args['warm_start'] = ck['args'].get('warm_start')
        del ck
    a.out.mkdir(parents=True, exist_ok=bool(a.resume))
    print(f'{pictures.dir}: {pictures.size} items, {a.steps * a.batch / pictures.size:.2f} passes', flush=True)
    more = dict(persistent_workers=True, prefetch_factor=4) if a.workers > 0 else {}
    more['generator'] = torch.Generator().manual_seed(data_seed)
    source = mixed_source(pictures, real)
    if mixed:  # batches of one shape, from the stream's start (so a resumed run reads what the whole one would)
        pictures.start = 0
        data = torch.utils.data.DataLoader(source, batch_sampler=batches(shapes, pictures.size, a.batch, a.steps,
                                                                         real_shapes, a.real_n, a.seed)[first:],
                                           num_workers=a.workers, pin_memory=True, **more)
    else:
        data = torch.utils.data.DataLoader(source, batch_size=a.batch, num_workers=a.workers, pin_memory=True,
                                           **more)
    t0 = time.monotonic() - elapsed
    slow = float(os.environ.get('TEXT_MASK_SLOW', SLOW))
    mark = None  # (step, time) of the last logged step, the start of the pace's window
    # Batches of seven shapes leave the card's kept blocks in pieces that fit no other shape, so they are let go
    # when the shape changes (the last step's tensors first: they pin their blocks); batches() keeps a shape for
    # several steps.
    shape = rgb = b = x = maps = unit = lines = parts = loss = None
    for step, batch in enumerate(data, first):
        if batch[0].shape != shape:
            shape = batch[0].shape
            rgb = b = x = maps = unit = lines = parts = loss = None
            torch.cuda.empty_cache()
        rgb = batch[0].to(dev, non_blocking=True)
        b = {k: v.to(dev, non_blocking=True) for k, v in zip(keys, batch[1:])}
        x = (rgb.permute(0, 3, 1, 2).float() / 255).contiguous(memory_format=torch.channels_last)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            maps, unit, lines = m(x, with_lines=True)
        parts = loss_fn(m, maps.float(), unit.float(), lines.float(), b, a.blob_weight * min(1., step / BLOB_RAMP))
        loss = sum(parts.values())
        opt.zero_grad(set_to_none=True)
        loss.backward()
        opt.step()
        sched.step()
        for k, v in parts.items():  # summed on the GPU: no wait (owner 12-05: one batch a log line was noise)
            acc[k] = acc.get(k, 0.) + v.detach()
        seen += 1
        if step % 50 == 0 or step == a.steps - 1:
            terms = {k: round(float(v) / seen, 4) for k, v in acc.items()}  # the mean since the last log line
            acc, seen = {}, 0
            log.append(dict(step=step, s=round(time.monotonic() - t0, 1), **terms))
            print(log[-1], flush=True)
            now = time.monotonic()  # the loss read above waited for the GPU
            if mark and slow and (now - mark[1]) / ((step - mark[0]) * a.batch) > slow:
                raise SystemExit(f'too slow: {(now - mark[1]) / (step - mark[0]):.2f} s a step over steps {mark[0]}-'
                                 f'{step} (limit {slow * a.batch:.2f}); close the desktop\'s GPU programs (Wallpaper '
                                 f'Engine first) and run again')
            mark = step, now
        if (step + 1) % CHECKPOINT == 0 and step + 1 < a.steps:
            save_checkpoint(dict(kind='net', model=m.state_dict(), opt=opt.state_dict(), sched=sched.state_dict(),
                                 step=step + 1, log=log, rng=torch.get_rng_state(), cuda_rng=torch.cuda.get_rng_state(),
                                 acc=acc, seen=seen, elapsed=time.monotonic() - t0, args=args),
                            a.out / f'ckpt-{step + 1}.pt')
    save_checkpoint(dict(kind='net', model=m.state_dict(), args=args), a.out / 'net.pt')
    (a.out / 'log.json').write_text(json.dumps(log), encoding='utf-8')
    print(f'done {a.steps} steps in {time.monotonic() - t0:.0f} s, peak {torch.cuda.max_memory_allocated() / 2**30:.1f} '
          'GiB')


if __name__ == '__main__':
    main()
