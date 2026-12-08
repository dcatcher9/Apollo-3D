"""Train the redesign's model (model2.Net) on a picture bank (bank.py), with the losses of REDESIGN.md section 5.

  train2.py <out dir> --bank <bank dir> [--steps 500] [--batch 24] [--seed 27] [--data-seed SEED] [--lr 1.5e-3]
            [--blr 1.2e-4] [--skip full|none] [--workers 8] [--blob-weight 1] [--logo]
            [--graphic graphic|graphic-shared|graphic-half|graphic-two|graphic-deco] [--real <real bank>] [--real-n 4] [--real-seed 27]
            [--resume <out dir>/ckpt-<step>.pt]

--seed sets the first weights; --data-seed (default --seed) the bank's seed: a run reads items 0, 1, 2, ... of
<bank>/s<data-seed> in order, from the start again when the bank is used up (audit 2 D7: a 2000-step run reads a
12,000-item bank four times), so an arm and its control of one seed read the same pictures. The learning rate warms
up over WARM steps (the same for every run length, so a short screen is the long run's prefix), stays, and decays
over the last fifth. Every CHECKPOINT steps it writes <out>/ckpt-<step>.pt (model, optimizer, schedule; --resume
goes on from one into its own folder); at the end <out>/net.pt (kind 'net', read by evaluate2.py) and log.json (each
line the terms' mean over the steps since the line before). It
stops with an error when the steps between two logged ones run slower than SLOW seconds a picture.

Losses (each a mean over the batch, weighted 1; blob by --blob-weight, owner 12-05: blob was ~1% of the total):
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
            stroke pixels at the network's size / A_MIN) so a speck does not count as much as a title; the mean
            over the batch's elements
  margin    background more than 1 px (2 or more) from any ink (a stroke target over 5 of 255, or ignored), at
            the network's size, asked: the larger of the lo and hi logits held under the cut by MARGIN. The native
            pass gives a pixel at most that bound of its neighbouring map cells: model.bounds_and_features takes
            hi = max(hi, lo), and nothing keeps lo under hi (12-05: held on hi alone, every false blob came from
            lo above it, ~.54 against hi ~.013). A native pixel reads cells up to 1 px from the network pixel whose
            window holds it, so holding the cells from 2 px bounds every native pixel of the background evaluate2
            counts (more than 2 px from ink; audit 6) in a picture of 544 rows or more (smaller ones read cells
            up to 2 px away: 6 of the full tier's 1154 text-free pictures)
  blob      that bound's opacity on that background averaged over blob-sized windows (blob_windows: a square and
            BANDS thin bands), a soft maximum (TAU), -log(1 - it)
  cells     in a unit or not, per cell (255 ignored), a unit's cells weighed 1 + 4
  links     same unit or not, per asked pair of neighbouring cells; a link between two cells of different units
            weighed LINK_APART, as one wrong link merges them
  logo      with --logo (an arm, owner 12-05): the logo plane against the bank's letterless icons (its 'icon' map: the
            ignored pixels of marks no text claimed), cross-entropy, asked in the picture's corners only
            (model2.corner_zone: the host reads it there), not on ink (a stroke target over 5 of 255) or on other
            ignored pixels. Balanced per picture (the first trial averaged over all pixels, of which an icon's are
            1 in 3,700: 'no' everywhere scored .004 and it found 22% of the icons): the mean over the icons' pixels
            (pictures with one) plus, for the background, half the mean over all of it and half the mean over its
            LOGO_HARD hardest pixels, so a small false patch is not averaged away. The stroke and unit terms are
            unchanged
  graphic   with --graphic (owner 12-06, 12-07): the graphics plane against the bank's graphic map (graphic_loss),
            asked everywhere but on graphic_ignore; 'graphic-shared' lets its gradient into the features the text
            outputs share (the design since 12-07), 'graphic' keeps it out; 'graphic-two' trains two planes at
            half size with no edge-distance input, against the bank's deco and mark maps (lines, frames and
            decorations; every mark's ink wherever it stands), the corner zone left to the host;
            'graphic-deco' (owner 12-07 late: logos are not cared about) trains the decorations' plane alone,
            a mark's ink 'ignore' (deco_only)
The stroke output's fine blocks read the edge-distance input (model2.Net(edge=True), 12-07) unless --no-text-edge
(Gemini's review 12-07: letters should be found alike anywhere in the picture; the graphics head keeps its
own edge-distance input either way). A checkpoint resumes only with the same setting.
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
from elements import LINKS  # noqa: E402
from elements import CUT, GRAPHIC  # noqa: E402
from model2 import SKIPS, Net, corner_zone  # noqa: E402
from model import cap_gpu  # noqa: E402

MARGIN = 1.       # logits beyond the cut
# The element hinge's largest target logit (audit 12-05): a point of full opacity in a network pixel at the cut
# must reach share 1, and logit(1) + MARGIN lies past any prediction (logit of 1 - EPS is 9.2), so it would push
# the logits without end; at .999 the pixel's mean still rounds to the cut.
TARGET_MAX = math.log(.999 / .001)
A_MIN = 64        # the element loss's size floor, network pixels
WINDOW = 11       # 121 pixels: evaluate2's blob (125) fills one window
# The blob windows (audit F3, 12-05): the WINDOW square and BANDS bands, each a 3 x REACH rectangle turned to one of
# BANDS directions 7.5 degrees apart (121-143 pixels), so a thin false line of a blob's size fills one as a compact
# blob fills the square (in the square alone a 2 px line filled 18%; in a band a 1 px line fills about a third).
# Four bands (level, upright, both diagonals) left a 1 px line at 15-40 degrees under the cut, .09 at worst (final
# audit 12-05); with 24 the worst 1 px line of 125 pixels at any angle and phase fills .19 (test_bank). The square
# is centred every 4 pixels, the bands every 2, so every row, column and diagonal of lines is in a band (audit 6:
# at 4, a line on every fourth row was in none); zero padding puts the last row and column in windows too (F6).
REACH = 41
BANDS = 24
# TAU: the soft maximum's temperature over the windows' mean opacity. It counts a window from about
# TAU * ln(windows) = .075, so a window at the cut (.15) is fully counted (audit 2 D8; .02 began at .21).
TAU = .005
LINK_APART = 4.   # weight of a link between two cells of different units
WARM = 25         # warm-up steps, the same for every run length
CHECKPOINT = 500  # steps between checkpoints
EPS = 1e-4        # probabilities kept this far from 0 and 1 before a logarithm (squeeze_p)
# SLOW: seconds per picture over any 50 logged steps past which a run stops (owner 12-04). A normal run takes
# .016-.019 (batch 24 at .38-.45 s a step), one beside a program holding 2 GB .022; p1-audit5's control, slowed by the
# desktop's GPU programs, took .4. TEXT_MASK_SLOW overrides it, 0 turns it off.
SLOW = .1
KEYS = ('stroke', 'ignore', 'element', 'lo', 'hi', 'in_unit', 'links', 'gy', 'gx', 'colour', 'alpha', 'ignored',
        'point_element', 'weight', 'squeeze')


class Bank(torch.utils.data.Dataset):
    """Items start, start + 1, ... start + n - 1 of a bank seed's folder, read modulo its size (in order, so the
    pictures of a step are the same for every arm)."""

    def __init__(self, bank, seed, n, start=0, keys=KEYS):
        self.dir, self.n, self.start, self.keys = Path(bank) / f's{seed}', n, start, keys
        self.manifest = BK.read_manifest(self.dir)
        self.size = self.manifest['n']
        if not (self.dir / f'{self.size - 1:06d}.npz').exists():
            raise SystemExit(f'{self.dir}: the manifest says {self.size} items, item {self.size - 1} is missing')

    def __len__(self):
        return self.n

    def __getitem__(self, k):
        k = (self.start + k) % self.size
        rgb = cv2.imread(str(self.dir / f'{k:06d}.png'), cv2.IMREAD_COLOR)[..., ::-1].copy()
        z = np.load(self.dir / f'{k:06d}.npz')
        return (torch.from_numpy(rgb),) + tuple(torch.from_numpy(z[key].astype(np.float32) if key == 'weight'
                                                                 else z[key]) for key in self.keys)


class Mixed(torch.utils.data.Dataset):
    """A bank's batches with the last n pictures of each taken from a bank of labelled real frames (real_bank's
    items, the same keys): the real frames in an order drawn once from seed, read in turn and again from the start.
    The other pictures of a batch are the bank's own, so a run with real frames and one without share them."""

    def __init__(self, bank, real, batch, n, seed):
        self.bank, self.real, self.batch, self.n = bank, real, batch, n
        self.order = np.random.default_rng([seed, 55]).permutation(real.size)

    def __len__(self):
        return len(self.bank)

    def __getitem__(self, k):
        at = self.bank.start + k
        j = at % self.batch - (self.batch - self.n)
        if j < 0:
            return self.bank[k]
        return self.real[int(self.order[(at // self.batch * self.n + j) % self.real.size])]


def blob_windows(device):
    """The square and the BANDS bands as a (1 + BANDS)x1xREACHxREACH convolution, each normalised to a mean over its
    pixels. Band k runs at k * 180 / BANDS degrees: the pixels whose centre lies within 1.5 of its axis across it and
    REACH / 2 along it."""
    r = REACH // 2
    i, j = torch.meshgrid(torch.arange(REACH).double() - r, torch.arange(REACH).double() - r, indexing='ij')
    shapes = [(abs(i) <= WINDOW // 2) & (abs(j) <= WINDOW // 2)]
    for k in range(BANDS):
        t = math.pi * k / BANDS
        across, along = i * math.cos(t) - j * math.sin(t), i * math.sin(t) + j * math.cos(t)
        shapes.append((abs(across) <= 1.5) & (abs(along) <= REACH / 2))
    k = torch.stack([s.float() / s.sum() for s in shapes])[:, None]
    return k.to(device)


def window_means(q):
    """q (Bx1xGHxGW) averaged over every blob window: the square every 4 pixels, the bands every 2 (Bx windows)."""
    k = blob_windows(q.device).to(q.dtype)
    return torch.cat((F.conv2d(q, k[:1], stride=4, padding=REACH // 2).flatten(1),
                      F.conv2d(q, k[1:], stride=2, padding=REACH // 2).flatten(1)), 1)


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


def blob_term(smax):
    """-log(1 - smax) of the windows' soft maximum (in [0, 1]), squeezed first."""
    return -torch.log1p(-squeeze_p(smax))


def _neighbour(a, dy, dx):
    """a (B x CH x CW) at each cell's neighbour (y + dy, x + dx); False past the edge."""
    out = torch.zeros_like(a)
    W = a.shape[2]
    out[:, :a.shape[1] - dy, max(0, -dx):W - max(0, dx)] = a[:, dy:, max(0, dx):W + min(0, dx)]
    return out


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


LOGO_HARD = .005  # the share of a picture's asked background that is its hardest pixels


def logo_loss(logo, b):
    """The logo plane's term (see logo above). logo: BxGHxGW logits; b holds stroke, ignore and icon."""
    zone = torch.from_numpy(corner_zone(*logo.shape[1:])).to(logo.device)
    t = b['icon'] > 0
    asked = zone & (b['stroke'] <= 5) & ((b['ignore'] == 0) | t)
    x = F.binary_cross_entropy_with_logits(logo, t.float(), reduction='none')
    pos, neg = (asked & t).float(), (asked & ~t).float()
    n = neg.sum((1, 2))
    k = max(1, int(LOGO_HARD * float(n.max())))
    hard = (x * neg).flatten(1).topk(k, 1).values.sum(1) / torch.clamp(n * LOGO_HARD, min=1).clamp(max=k)
    back = (.5 * (x * neg).sum((1, 2)) / n.clamp(min=1) + .5 * hard).mean()
    has = pos.sum((1, 2)) > 0
    if not has.any():
        return back
    return back + ((x * pos).sum((1, 2)) / pos.sum((1, 2)).clamp(min=1))[has].mean()


def graphic_loss(plane, b, name='graphic'):
    """The graphics plane's term (--graphic): cross-entropy against the bank's graphic map ('yes' from
    elements.GRAPHIC), 'ignore' on graphic_ignore; name: the map's key ('graphic-two' has two planes, against
    'deco' and 'mark'). Three parts (review 12-07):
      the ground   per picture, half the mean over its 'no' pixels and half the mean over the hardest LOGO_HARD of
                   those 2 px or more from any graphic or 'ignore' pixel (as the stroke terms' margin: the ring a
                   found graphic adds around itself is not counted as false, and it filled the hardest share)
      blobs        the stroke output's blob term on the plane, over the same far pixels: a large false piece is not
                   averaged away
      the graphics per connected 'yes' piece its mean, weighed min(1, its pixels / A_MIN), the mean over the
                   batch's pieces (as the element term: per picture, a logo of 1,500 pixels counted 37 times a
                   40-pixel line beside it)"""
    g, gi = b[name], b[name + '_ignore']
    t = g >= GRAPHIC
    asked = gi == 0
    x = F.binary_cross_entropy_with_logits(plane, t.float(), reduction='none')
    pos, neg = (asked & t).float(), (asked & ~t).float()
    n = neg.sum((1, 2))
    near = F.max_pool2d(((g > 0) | (gi > 0)).float()[:, None], 3, 1, 1)[:, 0] > 0
    far = neg * (~near).float()
    # each picture's own hardest share: the 'no' pixels run from none (a real frame, all 'ignore') to all
    ki = (far.sum((1, 2)) * LOGO_HARD).ceil().clamp(min=1)
    k = int(ki.max())
    top = (x * far).flatten(1).topk(k, 1).values
    hard = (top * (torch.arange(k, device=top.device)[None] < ki[:, None])).sum(1) / ki
    back = (.5 * (x * neg).sum((1, 2)) / n.clamp(min=1) + .5 * hard).mean()
    win = window_means((torch.sigmoid(plane) * far)[:, None])
    back = back + blob_term(TAU * (torch.logsumexp(win / TAU, 1) - math.log(win.shape[1]))).mean()
    if not pos.any():
        return back
    lab = np.stack([cv2.connectedComponents(p, connectivity=8)[1] for p in pos.cpu().numpy().astype(np.uint8)])
    lab = torch.from_numpy(lab).to(plane.device).long()
    pieces = int(lab.max()) + 1
    base = pieces * torch.arange(len(lab), device=plane.device)
    key = (lab + base[:, None, None]).flatten()
    sums = torch.zeros(len(lab) * pieces, device=plane.device).scatter_add_(0, key, (x * pos).flatten())
    cnt = torch.zeros(len(lab) * pieces, device=plane.device).scatter_add_(0, key, pos.flatten())
    real = cnt > 0
    real[base] = False  # label 0: no piece
    return back + ((sums[real] / cnt[real]) * (cnt[real] / A_MIN).clamp(max=1.)).mean()


def graphic_keys(kind):
    """The bank maps a --graphic kind trains on."""
    if kind in ('graphic-two', 'graphic-deco'):
        return 'deco', 'deco_ignore', 'mark', 'mark_ignore'
    return ('graphic', 'graphic_ignore') if kind else ()


def deco_only(b):
    """The decorations' labels with every mark left out of the question ('graphic-deco', owner 12-07 late: logos
    are not cared about): 'ignore' wherever the marks' map holds a mark's ink or its 'ignore', beside the
    decorations' own 'ignore'. A decoration's 'yes' stays."""
    marks = (b['mark'] > 0) | (b['mark_ignore'] > 0)
    return dict(deco=b['deco'], deco_ignore=((b['deco_ignore'] > 0) | (marks & (b['deco'] < GRAPHIC))).to(torch.uint8))


MARGIN_HARD, CELLS_HARD = .002, .01  # --hard: the hardest share of a picture's far pixels, of its 'no' cells


def hardest(x, mask, share):
    """Per picture, the mean of x over the hardest share of its mask's pixels (at least one; 0 for an empty mask).
    x, mask: Bx... (x at least 0)."""
    x, mask = x.flatten(1), mask.flatten(1).float()
    ki = (mask.sum(1) * share).ceil().clamp(min=1)
    k = int(ki.max())
    top = (x * mask).topk(k, 1).values
    return (top * (torch.arange(k, device=x.device)[None] < ki[:, None])).sum(1) / ki


# --count-blob (second review 12-07). The blob term above reads a window's mean opacity: a thin false stroke at
# twice the cut fills a fifth of its best window and costs .14 (363 pixels, measured), a solid block the same size
# little more, while the score counts every pixel over the cut alike. This one counts them: a pixel is "over" by
# a sigmoid COUNT_SOFT logits wide centred that far under the cut (.73 at the cut, .002 at 2.5 under), the counts
# are summed over squares of COUNT_WINDOWS network pixels (a curve, a grid or hatching fills a square where it
# misses every straight band), and the mean of each picture's COUNT_TOP fullest squares is held under
# COUNT_MARGIN pixels (the score's blob is 125) by a softplus COUNT_SCALE pixels wide.
COUNT_SOFT, COUNT_WINDOWS, COUNT_TOP, COUNT_MARGIN, COUNT_SCALE, COUNT_WEIGHT = .35, (15, 27, 41), 4, 60., 15., .25


def count_blob(bound, far, cut, weight=COUNT_WEIGHT):
    """bound: Bx1xGHxGW logits (the most the native pass can give), far: the asked pixels 2 px or more from ink
    (float), cut: the host's cut as a logit."""
    over = torch.sigmoid((bound - (cut - COUNT_SOFT)) / COUNT_SOFT) * far
    full = [(F.avg_pool2d(over, k, max(1, k // 3), k // 2) * (k * k)).flatten(1).topk(COUNT_TOP, 1).values.mean(1)
            for k in COUNT_WINDOWS]
    return weight * F.softplus((torch.stack(full).amax(0) - COUNT_MARGIN) / COUNT_SCALE).mean()


def losses(m, maps, unit, b, hard=False, count=0.):
    """b: dict of the batch's tensors on the device (KEYS). Returns a dict of scalar losses."""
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
    ew = (size[real] / A_MIN).clamp(max=1.)
    out['element'] = ((sums[real] / cnt[real]) * ew).mean() if real.any() else maps.sum() * 0

    ink = ((b['stroke'] > 5) | (b['ignore'] > 0)).float()[:, None]
    far = (asked[:, None] & ~(F.max_pool2d(ink, 3, 1, 1) > 0)).float()  # 2 px or more from ink (the margin above)
    bound = torch.maximum(lo_l, hi_l)[:, None]  # what the native pass can give at most (see the margin above)
    under = F.softplus(bound - (cut - MARGIN)) * far
    out['margin'] = (under.sum((1, 2, 3)) / far.sum((1, 2, 3)).clamp(min=1)).mean()
    if hard:
        # A 40-pixel false stroke of line art is .008% of a picture's far pixels: its mean is next to nothing once
        # the rest is clean (Gemini's review 12-07). Half the mean of the hardest MARGIN_HARD is added.
        out['margin'] = out['margin'] + .5 * hardest(under, far, MARGIN_HARD).mean()
    q = torch.sigmoid(bound) * far
    win = window_means(q)
    smax = TAU * (torch.logsumexp(win / TAU, 1) - math.log(win.shape[1]))
    out['blob'] = blob_term(smax).mean()  # smax lies in [0, 1]: no clamp (F4)
    if count:
        out['blob'] = count_blob(bound, far, cut, count)

    cells, cells_t = unit[:, 0], b['in_unit']
    c_ok = (cells_t != 255).float()
    c_t = (cells_t == 1).float()
    cx = F.binary_cross_entropy_with_logits(cells, c_t, reduction='none')
    out['cells'] = mean_over(cx * (1 + 4 * c_t), c_ok)
    if hard:  # the cells weigh 'yes' 5 to 1 and had no term for a few confident false cells
        out['cells'] = out['cells'] + .5 * hardest(cx, c_ok * (1 - c_t), CELLS_HARD).mean()
    links, links_t = unit[:, 1:], b['links']
    l_ok = (links_t != 255).float()
    l_t = (links_t == 1).float()
    inu = cells_t == 1
    apart = torch.stack([(links_t[:, j] == 0) & inu & _neighbour(inu, dy, dx) for j, (dy, dx) in enumerate(LINKS)], 1)
    lw = l_ok * (1 + (LINK_APART - 1) * apart.float())
    out['links'] = ((F.binary_cross_entropy_with_logits(links, l_t, reduction='none') * lw).sum((1, 2, 3))
                    / l_ok.sum((1, 2, 3)).clamp(min=1)).mean()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out', type=Path)
    ap.add_argument('--bank', type=Path, required=True)
    ap.add_argument('--steps', type=int, default=500)
    ap.add_argument('--batch', type=int, default=24)
    ap.add_argument('--workers', type=int, default=8)
    ap.add_argument('--seed', type=int, default=27)
    ap.add_argument('--data-seed', type=int, default=None, help="the bank's seed (default: --seed)")
    ap.add_argument('--lr', type=float, default=1.5e-3)
    ap.add_argument('--blr', type=float, default=1.2e-4, help="the backbone's rate (REDESIGN section 3)")
    ap.add_argument('--skip', default='full', choices=SKIPS)
    ap.add_argument('--blob-weight', type=float, default=1., help="the blob loss's weight in the total")
    ap.add_argument('--logo', action='store_true', help='train the logo plane (model2.Net(logo=True))')
    ap.add_argument('--graphic', default='', choices=('', 'graphic', 'graphic-shared', 'graphic-half', 'graphic-two', 'graphic-deco'),
                    help="train the graphics plane: on features detached from the text outputs, or shared with them")
    ap.add_argument('--count-blob', action='store_true',
                    help="the stroke output's blob term counts the pixels over the cut in squares (count_blob)")
    ap.add_argument('--count-weight', type=float, default=COUNT_WEIGHT, help="--count-blob's weight")
    ap.add_argument('--hard', action='store_true',
                    help="add the hardest-share terms to the stroke margin and the unit cells")
    ap.add_argument('--no-text-edge', action='store_true',
                    help="keep the edge-distance input out of the stroke output's fine blocks")
    ap.add_argument('--real', type=Path, default=None, help="a bank of labelled real frames (real_bank's)")
    ap.add_argument('--real-n', type=int, default=4, help='with --real: pictures of each batch taken from it')
    ap.add_argument('--real-seed', type=int, default=27, help="the real bank's seed folder")
    ap.add_argument('--resume', type=Path, default=None, help='a checkpoint of this run (ckpt-<step>.pt) to go on from')
    a = ap.parse_args()
    if a.out.exists() and not a.resume:
        raise SystemExit(f'{a.out} exists, not reusing it')
    data_seed = a.seed if a.data_seed is None else a.data_seed
    torch.manual_seed(a.seed)
    a.no_text_edge |= a.graphic in ('graphic-two', 'graphic-deco')  # no edge-distance input anywhere
    dev = torch.device('cuda')
    cap_gpu()
    m = Net(skip=a.skip, logo=a.graphic or a.logo, edge=not a.no_text_edge).to(dev).to(memory_format=torch.channels_last)
    keys = KEYS + (('icon',) if a.logo else ()) + graphic_keys(a.graphic)
    rest = [p for n, p in m.named_parameters() if not n.startswith('backbone.')]
    opt = torch.optim.AdamW([dict(params=rest, lr=a.lr), dict(params=list(m.backbone.parameters()), lr=a.blr)],
                            weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda s: min(1., (s + 1) / WARM) * (
        1. if s < .8 * a.steps else max(.05, (a.steps - s) / (.2 * a.steps))))
    first, log = 0, []
    if a.resume:
        ck = torch.load(a.resume, map_location=dev, weights_only=False)
        if bool(ck.get('args', {}).get('edge')) == a.no_text_edge:
            raise SystemExit(f'{a.resume} has the edge input {"on" if a.no_text_edge else "off"}: the other --no-text-edge setting')
        m.load_state_dict(ck['model'])
        opt.load_state_dict(ck['opt'])
        sched.load_state_dict(ck['sched'])
        first, log = ck['step'], ck['log']
        torch.set_rng_state(ck['rng'].cpu())  # loaded onto the GPU with the rest
    pictures = Bank(a.bank, data_seed, (a.steps - first) * a.batch, start=first * a.batch, keys=keys)
    real = None
    if a.real:
        real = Bank(a.real, a.real_seed, 0, keys=keys)
        print(f'{real.dir}: {real.size} real frames, {a.real_n} of each batch', flush=True)
    a.out.mkdir(parents=True, exist_ok=bool(a.resume))
    print(f'{pictures.dir}: {pictures.size} items, {a.steps * a.batch / pictures.size:.2f} passes', flush=True)
    more = dict(persistent_workers=True, prefetch_factor=4) if a.workers > 0 else {}
    source = Mixed(pictures, real, a.batch, a.real_n, a.seed) if real else pictures
    data = torch.utils.data.DataLoader(source, batch_size=a.batch, num_workers=a.workers, pin_memory=True, **more)
    t0 = time.time()
    slow = float(os.environ.get('TEXT_MASK_SLOW', SLOW))
    mark = None  # (step, time) of the last logged step, the start of the pace's window
    acc, seen = {}, 0  # the loss terms summed since the last log line
    args = vars(a) | dict(edge=not a.no_text_edge, out=str(a.out), bank=str(a.bank), resume=str(a.resume) if a.resume else None,
                          real=str(a.real) if a.real else None,
                          bank_manifest=pictures.manifest)
    for step, batch in enumerate(data, first):
        rgb = batch[0].to(dev, non_blocking=True)
        b = {k: v.to(dev, non_blocking=True) for k, v in zip(keys, batch[1:])}
        x = (rgb.permute(0, 3, 1, 2).float() / 255).contiguous(memory_format=torch.channels_last)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            maps, unit, logo = m(x, b['squeeze'], with_logo=True)
        parts = losses(m, maps.float(), unit.float(), b, a.hard, a.count_weight if a.count_blob else 0.)
        if a.graphic == 'graphic-deco':
            parts['deco'] = graphic_loss(logo.float(), deco_only(b), 'deco')
        elif a.graphic == 'graphic-two':
            # half each: together they weigh what the one graphics term of the other kinds does (second review
            # 12-07: at 1 each the shared features took twice the graphics gradient of the arm they are compared to)
            parts['deco'] = .5 * graphic_loss(logo[:, 0].float(), b, 'deco')
            parts['mark'] = .5 * graphic_loss(logo[:, 1].float(), b, 'mark')
        elif a.graphic:
            parts['graphic'] = graphic_loss(logo.float(), b)
        elif a.logo:
            parts['logo'] = logo_loss(logo.float(), b)
        loss = sum(parts.values()) + (a.blob_weight - 1) * parts['blob']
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
            log.append(dict(step=step, s=round(time.time() - t0, 1), **terms))
            print(log[-1], flush=True)
            now = time.time()  # the loss read above waited for the GPU
            if mark and slow and (now - mark[1]) / ((step - mark[0]) * a.batch) > slow:
                raise SystemExit(f'too slow: {(now - mark[1]) / (step - mark[0]):.2f} s a step over steps {mark[0]}-'
                                 f'{step} (limit {slow * a.batch:.2f}); close the desktop\'s GPU programs (Wallpaper '
                                 f'Engine first) and run again')
            mark = step, now
        if (step + 1) % CHECKPOINT == 0 and step + 1 < a.steps:
            torch.save(dict(kind='net', model=m.state_dict(), opt=opt.state_dict(), sched=sched.state_dict(),
                            step=step + 1, log=log, rng=torch.get_rng_state(), args=args),
                       a.out / f'ckpt-{step + 1}.pt')
    torch.save(dict(kind='net', model=m.state_dict(), args=args), a.out / 'net.pt')
    (a.out / 'log.json').write_text(json.dumps(log), encoding='utf-8')
    print(f'done {a.steps} steps in {time.time() - t0:.0f} s, peak {torch.cuda.max_memory_allocated() / 2**30:.1f} GiB')


if __name__ == '__main__':
    main()
