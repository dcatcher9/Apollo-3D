"""The label rules of the redesign (REDESIGN.md sections 4 and 9), one function each, for synthetic and real
pictures alike. The geometry (measure, split, units) works on any grid: synth2 runs it on the picture at its true
shape (audit 3 D0: the network's 960x544 squeezes a picture of another shape more one way than the other), and the
size and contrast of the label table are read at the network's picture (model.GW x model.GH, 960x544); a cell is
4x4 of it (the 136x240 grid). A picture of another shape is read at the one of SHAPES nearest its own (net_size;
owner 12-08: fed squeezed 3.5 times, a 9:16 video's subtitles were lost, so nothing is squeezed much): every
function here takes the network's size from the shape of what it is given.

An element is one piece of text as it was drawn or boxed: its alpha in the network's picture, and, where the
drawer knows it, its line direction. From it:
  measure()    the line direction (degrees, 0 = level, 90 = a vertical column) and the glyph height h: the median
               height of its lines, each line a run of rows (across the direction) holding ink
  contrast()   the 90th percentile over its footprint of the largest channel difference to the picture without it
  verdict()    its row of the label table: 'yes', 'ignore' or 'no'
  units()      the units: elements whose ink is bridged by the geometric rule (gaps up to ALONG * h along a line,
               ACROSS * h between lines that overlap) are one unit; each unit's area is its bridged ink, inside its
               oriented box
  cell_targets()  per cell: in a unit (1), not (0) or ignored (255); and for each of the 4 forward neighbours
               (right, down, down-right, down-left) the link: same unit (1), not (0), ignored (255)
"""
import math

import cv2
import numpy as np
import torch
from torch.nn import functional as F

GW, GH = 960, 544
CELL = 4
CW, CH = GW // CELL, GH // CELL


# The network's pictures, rows x columns: 9:16, 3:4, 1:1, 4:3, 16:9, 21:9 and 32:9. Each is a multiple of 32 a
# side and has at most GH * GW pixels (evaluate2 keeps any of them in the level picture's array; the same memory).
SHAPES = ((GW, GH), (832, 608), (704, 704), (608, 832), (GH, GW), (448, 1088), (384, 1344))


def net_size(h, w):
    """(rows, columns) of the network's picture of an h x w picture, of its true-shape grid, or of the network's
    picture itself: the one of SHAPES whose width to height is nearest (as a ratio) the picture's own."""
    r = math.log(w / h)
    return min(SHAPES, key=lambda s: abs(math.log(s[1] / s[0]) - r))


# Start values (REDESIGN.md section 4): the size and contrast lines are set in P1 by size_line.py on the first
# seed pair that meets its targets; the unit gaps were signed off with the unit sheet (P0).
YES_H, NO_H = 8., 4.          # glyph height in network pixels: yes from YES_H, ignore from NO_H, no below
# Owner 12-08 (round c24), on sheets at native size: a 20 px line reads clearly from 60 levels, not at 40, which
# this measure reads as 45 and 30. 18 and 6 before: the nets were never told not to read a faint thing.
YES_C, NO_C = 35., 18.        # contrast in levels: yes from YES_C, ignore from NO_C, no below
# The unit rule's gaps, in glyph heights (elements and units alike, audit 3 D1): along a line up to ALONG, between
# lines up to ACROSS; lines farther apart than APART are separate units, and between ACROSS and APART the links
# between them are 'ignore' (ordinary leading is 0.3-0.7 h, so a single cut split evenly spaced rows by chance).
ALONG, ACROSS, APART = 1.8, .4, .9
CUT = 38                      # the host's cut on the stroke map, of 255 (evaluate2, train2, bank)
GRAPHIC = 128                 # the graphics output's 'yes': a network pixel at least this much, of 255, covered by
#                               a drawn graphic (synth2's deco_net, train2's lines term)
INK = .25                     # an element's ink: alpha at least this (a 1-pixel stroke of a 1920 picture is .5)
CHUNK = 32                    # measure(): the stretch along a line its height is read in, network pixels
# The 4 forward neighbours whose links a cell carries (with the cells before it, all 8).
LINKS = ((0, 1), (1, 0), (1, 1), (1, -1))


def area_mean(x, w=None, h=None):
    """x (HxW or HxWxC) reduced to w x h (the network's size for x's shape, net_size) as the host's band is
    (host_sbs_text_mask_preprocess_cs.hlsl CellMean):
    output pixel i is the plain mean of the input pixels from floor(i * W / w) up to ceil((i + 1) * W / w), and the
    same in height, which is torch's adaptive average pool. cv2's INTER_AREA weights pixels by their fractional
    cover instead, which differs by 8+ grey levels on 4-9% of a 1080p or 720p picture (audit 2 T3). Float32 out."""
    x = torch.from_numpy(np.ascontiguousarray(x, np.float32))
    if w is None:
        h, w = net_size(*x.shape[:2])
    if x.shape[:2] == (h, w):
        return x.numpy().copy()
    if x.ndim == 2:
        return F.adaptive_avg_pool2d(x[None, None], (h, w))[0, 0].numpy()
    return F.adaptive_avg_pool2d(x.permute(2, 0, 1)[None], (h, w))[0].permute(1, 2, 0).contiguous().numpy()


def _windows(n, m):
    """area_mean's input windows of m outputs over n inputs: starts and ends."""
    i = np.arange(m)
    return i * n // m, ((i + 1) * n + m - 1) // m


def area_mean_inside(crop, y, x, H, W, w=None, h=None):
    """area_mean of an H x W picture at the output cells whose windows lie inside crop, the picture's part from row y
    and column x: (rows, columns, values), slices of the output and its values there (float32; equal to area_mean's
    to float rounding). A part costs its own pixels, not the picture's."""
    ch, cw = crop.shape[:2]
    if w is None:
        h, w = net_size(H, W)
    y0, y1 = _windows(H, h)
    x0, x1 = _windows(W, w)
    rows = np.flatnonzero((y0 >= y) & (y1 <= y + ch))
    cols = np.flatnonzero((x0 >= x) & (x1 <= x + cw))
    if not len(rows) or not len(cols):
        return slice(0, 0), slice(0, 0), np.zeros((0, 0) + crop.shape[2:], np.float32)
    c = np.zeros((ch + 1, cw + 1) + crop.shape[2:])
    c[1:, 1:] = np.cumsum(np.cumsum(crop, 0, dtype=np.float64), 1)
    a, b = y0[rows] - y, y1[rows] - y
    p, q = x0[cols] - x, x1[cols] - x
    tot = c[b][:, q] - c[a][:, q] - c[b][:, p] + c[a][:, p]
    n = (b - a)[:, None] * (q - p)[None]
    vals = tot / (n[..., None] if tot.ndim == 3 else n)
    return slice(rows[0], rows[-1] + 1), slice(cols[0], cols[-1] + 1), vals.astype(np.float32)


def to_net(x):
    """A picture-sized map (HxW or HxWx3, float) at the network's size, reduced as the host's band is."""
    return area_mean(x)


def net_picture(rgb):
    """A picture (HxWx3 uint8) at the network's size as the host feeds it, rounded to uint8."""
    return np.clip(np.rint(area_mean(rgb)), 0, 255).astype(np.uint8)


def _runs(on):
    runs, n = [], 0
    for v in list(on) + [False]:
        if v:
            n += 1
        elif n:
            runs.append(n)
            n = 0
    return runs


def _wrap(a):
    return a - 180 if a > 90 else a + 180 if a <= -90 else a


def _axis(ink):
    """The main axis of the ink, in degrees in (-90, 90]; 0 (level) when the ink is not clearly longer one way
    (a single glyph)."""
    ys, xs = np.nonzero(ink)
    if len(ys) < 6:
        return 0.
    pts = np.stack([xs, ys], 1).astype(np.float64)
    pts -= pts.mean(0)
    w, v = np.linalg.eigh(pts.T @ pts)
    if w[1] < 4 * max(w[0], 1e-9):  # under 2:1 in spread
        return 0.
    dx, dy = v[:, 1]
    return _wrap(math.degrees(math.atan2(dy, dx)))


def _direction(ink, near=None):
    """The line direction of the ink: the angle whose rows across it are sharpest (the largest sum of squared row
    counts: lines fall into few rows), within 30 degrees of the ink's main axis or 10 of level or vertical, or
    within 16 of `near`, the direction of the drawing a piece of it is from (a lone glyph's own rows say little).
    The main axis alone is skewed by lines of unequal length, turned by a lone narrow glyph, and diagonal for two
    columns side by side."""
    ys, xs = np.nonzero(ink)
    if len(ys) < 6:
        return 0. if near is None else float(near)
    x = xs.astype(np.float64)
    y = ys.astype(np.float64)

    def sharp(a):
        t = math.radians(a)
        v = np.floor(-x * math.sin(t) + y * math.cos(t))
        c = np.bincount((v - v.min()).astype(np.int64))
        return float((c.astype(np.float64) ** 2).sum())

    if near is None:
        tries = np.concatenate([np.arange(-30, 31, 2.) + _axis(ink), np.arange(-10, 11, 2.), np.arange(80, 101, 2.)])
    else:
        tries = np.arange(-16, 17, 2.) + float(near)
    best = max(tries, key=sharp)
    best = max(np.arange(-2, 2.01, .5) + best, key=sharp)
    return _wrap(float(best))


def measure(alpha, direction=None, near=None):
    """(direction in degrees, glyph height in network pixels) of an element's alpha at the network's size, or None
    when it has no ink. direction: the drawer's own line direction, else the ink's (_direction(), searched near
    `near`, the direction of the drawing the element is from). The glyph height is the median line height over
    short stretches (CHUNK pixels) along the direction: in each, the runs of rows across the direction holding ink
    in it or the stretch on either side (gaps of one row closed); a stretch of stroke-only glyphs (二) reads with the
    stretches within about 1.5 glyphs. A gap between lines is empty all along the line, while a glyph's inner gaps
    (the stroke bands of a large CJK glyph) are crossed by its other strokes or its neighbours' within that reach.
    The stretches are short, so a direction a few degrees off or a line bent by perspective does not smear lines
    into each other."""
    ink = alpha >= INK
    if ink.sum() < 3:
        return None
    if direction is None:
        direction = _direction(ink, near)
    t = math.radians(direction)
    ys, xs = np.nonzero(ink)
    across = -xs * math.sin(t) + ys * math.cos(t)
    along = xs * math.cos(t) + ys * math.sin(t)
    a0 = int(math.floor(across.min()))
    rows = int(math.ceil(across.max())) - a0 + 1
    chunk = np.floor((along - along.min()) / CHUNK).astype(int)
    hist = np.zeros((chunk.max() + 1, rows + 2), np.int32)
    np.add.at(hist, (chunk, np.floor(across).astype(int) - a0 + 1), 1)
    own = hist > 0

    def reach(k):
        on = own.copy()
        for d in range(1, k + 1):
            on[d:] |= own[:-d]
            on[:-d] |= own[d:]
        on[:, 1:-1] |= on[:, :-2] & on[:, 2:]  # close one-row gaps
        return on
    on = reach(1)
    # A stretch whose runs are all under half the pieces' size (_piece_size()) holds glyphs of horizontal strokes
    # alone (二, 三, spaced wide): its rows are read with the stretches within about 1.5 glyphs, whose strokes cross
    # its inner gaps (audit 12-04: '二十' read 5 px of 43). Other stretches keep one on either side, so staggered or
    # bent lines of one element are not merged.
    size = _piece_size(ink, ys, xs, across)
    k = int(math.ceil(1.5 * size / CHUNK))
    if k > 1:
        wide = None
        for c in range(len(on)):
            if max(_runs(on[c]), default=0) < .5 * size:
                wide = reach(k) if wide is None else wide
                on[c] = wide[c]
    runs = [r for c in on for r in _runs(c) if r >= 2]
    if not runs:
        return None
    # the stroke bands a glyph's inner gaps left apart are not lines when the element has lines of its pieces' size
    lines = [r for r in runs if r >= .5 * size]
    return float(direction), float(np.median(lines or runs))


def _piece_size(ink, ys, xs, across):
    """The ink's connected pieces' size across the line: the 90th percentile of their extents, by pixels (a glyph of
    separate strokes counts by its strokes, so a line of them reads small here and in measure())."""
    _, lab = cv2.connectedComponents(ink.astype(np.uint8), connectivity=8)
    ids = lab[ys, xs]
    lo = np.full(ids.max() + 1, np.inf)
    hi = np.full(ids.max() + 1, -np.inf)
    np.minimum.at(lo, ids, across)
    np.maximum.at(hi, ids, across)
    ext = (hi - lo + 1)[ids]
    return float(np.percentile(ext, 90))


def split(alpha, direction=None, along=ALONG):
    """One drawing's (or one box's) ink at the network's size, split into its elements, about one line each: its
    connected pieces (glyphs, parts of glyphs, or words of touching glyphs) joined when a piece reaches another
    within ALONG times its size along the drawing's line direction (a letter-spaced title stays one line, so a lone
    glyph is never measured on its own) or ACROSS times across it (a glyph's parts and accents, not the next line). A
    piece's size is the larger of its own extent across the line direction (at most 3 times its extent along it: a
    thin bar) and the drawing's typical piece size (the pixel-weighted median), so the dots and accents of small text
    join their letters; read across the line, not by the screen box, so a tilted word or a column of touching glyphs
    is not read tall and joined to the next line (audit 4 F6). along: the gap along the line, in sizes (ACROSS for
    marks: each icon of a row of icons is its own element, audit 4 D6). Returns a list of alpha maps, one per
    element (alpha kept where the element's ink is)."""
    ink = (alpha >= INK).astype(np.uint8)
    n, comp, stats, _ = cv2.connectedComponentsWithStats(ink, connectivity=8)
    if n <= 1:
        return []
    direction = _direction(ink) if direction is None else direction
    t = math.radians(direction)
    ys, xs = np.nonzero(ink)
    ids = comp[ys, xs]
    ext = []
    for v in (-xs * math.sin(t) + ys * math.cos(t), xs * math.cos(t) + ys * math.sin(t)):  # across, along
        lo, hi = np.full(n, np.inf), np.full(n, -np.inf)
        np.minimum.at(lo, ids, v)
        np.maximum.at(hi, ids, v)
        ext.append(hi[1:] - lo[1:] + 1)
    sizes = np.minimum(ext[0], 3 * ext[1])  # a thin bar's at most 3x its length
    order = np.argsort(sizes)
    cum = np.cumsum(stats[1:, 4][order])
    typical = float(sizes[order][np.searchsorted(cum, cum[-1] / 2)])
    gh, gw = ink.shape
    kernels = {}
    grown = np.zeros_like(ink)
    for i in range(1, n):
        x, y, w, h = stats[i, :4]
        s = int(math.ceil(max(1., sizes[i - 1], typical)))
        if s not in kernels:
            kernels[s] = _kernel(direction, along * s + 1, ACROSS * s + 1)
        k = kernels[s]
        r = k.shape[0] // 2
        piece = (comp[y:y + h, x:x + w] == i).astype(np.uint8)
        y0, x0 = max(0, y - r), max(0, x - r)
        y1, x1 = min(gh, y + h + r), min(gw, x + w + r)
        sub = np.zeros((y1 - y0, x1 - x0), np.uint8)
        sub[y - y0:y - y0 + h, x - x0:x - x0 + w] = piece
        grown[y0:y1, x0:x1] |= cv2.dilate(sub, k)
    m, groups = cv2.connectedComponents(grown, connectivity=8)
    soft = (alpha > 0) & (groups > 0)
    return [np.where(soft & (groups == g), alpha, 0).astype(np.float32) for g in range(1, m)
            if ((groups == g) & (ink > 0)).any()]


# Hardly seen (owner 12-08: only text a person reads clearly is 'yes', the rest 'ignore'; lines and decorations
# alike): under 15% of the element's pixels move the picture by FAINT_C levels, though its strongest tenth
# passes YES_C (letters drawn as a thin rim alone, a see-through title most of which lies on its own colour).
# Not its median: white letters in a black outline read on a white ground by the outline alone, and the
# outline is part of the element (owner 12-08).
# Not by the ground's busyness: pale text on a busy pattern reads well at its own resolution (the scoring pictures
# dense_0081, 2d_0018), and a rule on the ground's spread took readable text with it (p2/m/faint_sheet.py).
FAINT_C = 25.  # (not raised with YES_C in round c24: white letters in a thin dark outline on a bright ground
#                 show by the outline alone, 12-18% of their pixels)


def faint(change):
    """Hardly seen: change, the levels each of the element's pixels moved the picture by."""
    return float(np.percentile(change, 85)) < FAINT_C


def contrast(alpha, with_el, without_el):
    """Levels: the 90th percentile over the element's footprint (alpha >= INK) of the largest channel difference
    between the picture with the element and without it, on one grid; ink under INK uses its strongest half.
    A faint element (FAINT_C above) that would pass YES_C is given the middle of the 'ignore' band."""
    foot = alpha >= INK
    if not foot.any():  # faint or thin ink: its own strongest half
        foot = (alpha > 0) & (alpha >= .5 * alpha.max())
    if not foot.any():
        return 0.
    change = np.abs(with_el - without_el).max(2)[foot]
    c = float(np.percentile(change, 90))
    return (YES_C + NO_C) / 2 if c >= YES_C and faint(change) else c


def ring_contrast(alpha, picture, r=4):
    """Levels, as real frames are measured (REDESIGN section 4; owner 12-04, audit 4 D7): the 90th percentile over
    the element's footprint (alpha >= INK, else its strongest half) of the largest channel difference to the median
    colour of a ring r pixels wide around it (one pixel off its edge), all on one grid. For what covers its own
    background: text on a plate of its own drawing, a mark."""
    foot = alpha >= INK
    if not foot.any():
        foot = (alpha > 0) & (alpha >= .5 * alpha.max())
    if not foot.any():
        return 0.
    f8 = foot.astype(np.uint8)
    outer = cv2.dilate(f8, np.ones((2 * r + 3, 2 * r + 3), np.uint8)) > 0
    ring = outer & ~(cv2.dilate(f8, np.ones((3, 3), np.uint8)) > 0)
    if not ring.any():
        return 0.
    bg = np.median(picture[ring], 0)
    change = np.abs(picture[foot] - bg).max(1)
    c = float(np.percentile(change, 90))
    return (YES_C + NO_C) / 2 if c >= YES_C and faint(change) else c  # hardly seen: 'ignore', as contrast() has it


def verdict(h, c, kind='text', drawing_h=None):
    """The label table: 'yes', 'ignore' or 'no'. kind: 'text' (glyphs, wordmarks, a mark or separator next to text,
    which the drawer joins to its text's element), 'icon' (a letterless mark by the old rule: ignore; synth2 sizes a lone mark itself), 'long_line' (a line far
    past its text: ignore as a whole). drawing_h: the glyph height of the whole drawing or box the element is from
    (measure() over all of it); a short word's own height is its x-height, so text is 'no' for size only when its
    drawing's lines are under NO_H too, else 'ignore': one block of small text never mixes the two."""
    if kind in ('icon', 'long_line'):
        return 'ignore'
    if c < NO_C or h < NO_H and (drawing_h is None or drawing_h < NO_H):
        return 'no'
    if h < YES_H or c < YES_C:
        return 'ignore'
    return 'yes'


def _kernel(direction, along, across):
    """A filled rectangle `along` long and `across` wide, turned to the direction, as a dilation kernel."""
    t = math.radians(direction)
    half = max(along, across) / 2 + 2
    n = int(2 * math.ceil(half) + 1)
    yy, xx = np.mgrid[:n, :n] - n // 2
    u = xx * math.cos(t) + yy * math.sin(t)
    v = -xx * math.sin(t) + yy * math.cos(t)
    k = (np.abs(u) <= along / 2) & (np.abs(v) <= across / 2)
    k[n // 2, n // 2] = True
    return k.astype(np.uint8)


def _oriented_box(mask, direction):
    """The mask's box in its own direction, filled, as a mask."""
    ys, xs = np.nonzero(mask)
    t = math.radians(direction)
    u = xs * math.cos(t) + ys * math.sin(t)
    v = -xs * math.sin(t) + ys * math.cos(t)
    corners = [(a, b) for a in (u.min() - .5, u.max() + .5) for b in (v.min() - .5, v.max() + .5)]
    pts = np.array([(a * math.cos(t) - b * math.sin(t), a * math.sin(t) + b * math.cos(t))
                    for a, b in (corners[0], corners[1], corners[3], corners[2])])
    out = np.zeros(mask.shape, np.uint8)
    cv2.fillConvexPoly(out, np.round(pts * 16).astype(np.int32), 1, cv2.LINE_8, shift=4)
    return out > 0


def units(elements, groups=(), across=ACROSS, shape=None):
    """elements: [(alpha, direction, h)] of the 'yes' elements, all on one grid (the network's picture, or synth2's
    true-shape grid); groups: lists of element indices that are one unit whatever their gaps (a separator or a box
    joined to text unites the text it touches, REDESIGN section 4); across: the gap between lines that still joins
    them, in glyph heights (ACROSS; APART for the joined reading of the band between, audit 3 D1). Returns (unit id
    per element, an int32 map of the units' areas on that grid, 0 = none, units numbered from 1). A unit's area is
    its bridged piece inside the oriented box of its ink, the ink cut at the stroke cut (CUT): every stroke the
    host keeps lies in it (audit 3 S7); a unit a group joined also holds the hull between its pieces (audit 4 F1)."""
    shape = elements[0][0].shape if elements else shape or (GH, GW)  # shape: the grid when there are none
    grown = np.zeros(shape, np.uint8)
    inks, strokes = [], []
    for alpha, direction, h in elements:
        ink = (alpha >= INK).astype(np.uint8)
        inks.append(ink > 0)
        strokes.append(alpha >= CUT / 255)
        k = _kernel(direction, ALONG * h + 1, across * h + 1)
        grown |= cv2.dilate(ink, k)
    n, comp = cv2.connectedComponents(grown, connectivity=8)
    # the groups: every piece their elements' ink touches is one piece
    parent = list(range(n))

    def root(u):
        while parent[u] != u:
            parent[u] = parent[parent[u]]
            u = parent[u]
        return u
    for g in groups:
        touched = sorted({int(v) for i in g for v in np.unique(comp[inks[i]]) if v})
        for v in touched[1:]:
            parent[root(v)] = root(touched[0])
    roots = np.array([root(u) for u in range(n)], np.int32)
    joined = {int(r) for r in set(roots.tolist()) if (roots == r).sum() > 1}
    comp = roots[comp]
    ids = []
    for ink in inks:
        c = np.bincount(comp[ink], minlength=n)
        c[0] = 0
        ids.append(int(c.argmax()) if c.sum() else 0)
    own = {}  # each unit's elements' own strokes: faint ink past the dilation stays in its unit (audit 4 F7)
    for i, u in enumerate(ids):
        if u:
            mine = strokes[i] & ((comp == 0) | (comp == u))  # not into another unit's piece
            own[u] = own[u] | mine if u in own else mine
    # Every bridged piece holding ink is a unit, also one an element only partly falls in (an element is about a
    # line; its parts can lie apart): its area is the piece inside the oriented box of its ink, in the direction of
    # the element with the most ink in it.
    area = np.zeros(shape, np.int32)
    all_ink = np.any(strokes, 0) if strokes else np.zeros(shape, bool)
    found = sorted((set(np.unique(comp[all_ink]).tolist()) | set(own)) - {0})
    for u in found:
        here = (comp == u) & all_ink | own.get(u, False)
        direction = max(zip(elements, strokes), key=lambda m: (m[1] & here).sum())[0][1]
        inside = ((comp == u) | (comp == 0)) & _oriented_box(here, direction) | here
        if u in joined:  # pieces a group joined (columns and their separators): the hull between them, where no
            # other unit's piece lies, so its cells are one piece the host's links can join (audit 4 F1)
            hull = np.zeros(shape, np.uint8)
            cv2.fillConvexPoly(hull, cv2.convexHull(cv2.findNonZero(here.astype(np.uint8))), 1)
            inside |= (hull > 0) & ((comp == 0) | (comp == u))
        area[inside & (area == 0)] = u
    remap = {u: i + 1 for i, u in enumerate(found)}
    out = np.zeros_like(area)
    for u, k in remap.items():
        out[area == u] = k
    return [remap.get(i, 0) for i in ids], out


def area_to_net(area):
    """A units' area map on another grid (synth2's true-shape grid) at the network's size: each network pixel takes
    the unit covering most of its window, any cover counting (so no stroke of a unit falls outside its area)."""
    size = net_size(*area.shape)
    if area.shape == size:
        return area.astype(np.int32)
    n = int(area.max())
    out = np.zeros(size, np.int32)
    if not n:
        return out
    cover = np.stack([area_mean((area == u).astype(np.float32)) for u in range(1, n + 1)])
    best = cover.argmax(0) + 1
    out[cover.max(0) > 0] = best[cover.max(0) > 0]
    return out


def _cells(area):
    """Per cell of an area map at the network's size: its unit (the one with most of its pixels, 0 = none) and
    whether two units touch it (torn)."""
    CH, CW = area.shape[0] // CELL, area.shape[1] // CELL
    cells = area.reshape(CH, CELL, CW, CELL).transpose(0, 2, 1, 3).reshape(CH, CW, CELL * CELL)
    unit = np.zeros((CH, CW), np.int32)
    torn = np.zeros((CH, CW), bool)
    for y, x in zip(*np.nonzero(cells.max(2) > 0)):
        v = cells[y, x]
        c = np.bincount(v[v > 0])
        unit[y, x] = int(c.argmax())
        torn[y, x] = (c > 0).sum() > 1
    return unit, torn


def _shift(m, dy, dx):
    """m's value at each cell's neighbour (dy, dx) (zero past the grid), and where that neighbour exists."""
    out = np.zeros_like(m)
    ok = np.zeros(m.shape, bool)
    CH, CW = m.shape
    ys, xs = slice(0, CH - dy), slice(max(0, -dx), CW - max(0, dx))
    yb, xb = slice(dy, CH), slice(max(0, dx), CW - max(0, -dx) if dx < 0 else CW)
    out[ys, xs] = m[yb, xb]
    ok[ys, xs] = True
    return out, ok


def cell_targets(area, ignore=None, joined=None):
    """area: the units' map at the network's size (units() at ACROSS; 0 = none); ignore: a bool map of the 'ignore'
    pixels; joined: the same units read with lines up to APART apart joined (audit 3 D1), or None.
    Returns (in_unit uint8 CHxCW, links uint8 4xCHxCW) with 255 = ignored. A cell is in a unit when any of its
    pixels is; a cell touched by two units takes the one with more of its pixels, and its links are ignored. Not
    asked: a cell in a unit by one reading and not the other, a link the two readings answer differently, and a
    link to or from an ignored cell (audit 3 S6: a unit next to an ignored line or icon is not taught to stop)."""
    unit, torn = _cells(area)
    CH, CW = unit.shape
    in_unit = (unit > 0).astype(np.uint8)
    if ignore is not None:
        ig = ignore.reshape(CH, CELL, CW, CELL).any((1, 3)) & (unit == 0)
        in_unit[ig] = 255
    readings = [(unit, torn)]
    if joined is not None:
        ju, jt = _cells(joined)
        in_unit[(ju > 0) != (unit > 0)] = 255
        readings.append((ju, jt))
    off = in_unit == 255
    links = np.full((4, CH, CW), 255, np.uint8)
    for k, (dy, dx) in enumerate(LINKS):
        off_b, _ = _shift(off, dy, dx)
        answers = []
        asked = ~off & ~off_b
        for u, t in readings:
            b, ok = _shift(u, dy, dx)
            tb, _ = _shift(t, dy, dx)
            asked &= ok & ((u > 0) | (b > 0)) & ~t & ~tb
            answers.append(u == b)
        if len(answers) == 2:
            asked &= answers[0] == answers[1]
        links[k][asked] = answers[0][asked].astype(np.uint8)
    return in_unit, links
