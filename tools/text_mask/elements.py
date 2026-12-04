"""The label rules of the redesign (REDESIGN.md sections 4 and 9), one function each, for synthetic and real
pictures alike. Everything is measured in the network's picture (model.GW x model.GH, 960x544); a cell is 4x4 of
it (the 136x240 grid).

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

GW, GH = 960, 544
CELL = 4
CW, CH = GW // CELL, GH // CELL
# Start values (REDESIGN.md section 4): the size and contrast lines are set in P1 by size_line.py on the first
# seed pair that meets its targets; the unit gaps were signed off with the unit sheet (P0).
YES_H, NO_H = 8., 4.          # glyph height in network pixels: yes from YES_H, ignore from NO_H, no below
YES_C, NO_C = 18., 6.         # contrast in levels: yes from YES_C, ignore from NO_C, no below
ALONG, ACROSS = 1.8, .5       # the unit rule's gaps, in glyph heights
INK = .25                     # an element's ink: alpha at least this (a 1-pixel stroke of a 1920 picture is .5)
CHUNK = 32                    # measure(): the stretch along a line its height is read in, network pixels
# The 4 forward neighbours whose links a cell carries (with the cells before it, all 8).
LINKS = ((0, 1), (1, 0), (1, 1), (1, -1))


def to_net(x, interpolation=cv2.INTER_AREA):
    """A picture-sized map (HxW or HxWx3, float) at the network's size, area-scaled as the host's band is."""
    return cv2.resize(np.ascontiguousarray(x, np.float32), (GW, GH), interpolation=interpolation)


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
    within 10 of `near`, the direction of the drawing a piece of it is from (a lone glyph's own rows say little).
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
        tries = np.arange(-10, 11, 2.) + float(near)
    best = max(tries, key=sharp)
    best = max(np.arange(-2, 2.01, .5) + best, key=sharp)
    return _wrap(float(best))


def measure(alpha, direction=None, near=None):
    """(direction in degrees, glyph height in network pixels) of an element's alpha at the network's size, or None
    when it has no ink. direction: the drawer's own line direction, else the ink's (_direction(), searched near
    `near`, the direction of the drawing the element is from). The glyph height is the median line height over
    short stretches (CHUNK pixels) along the direction: in each, the runs of rows across the direction holding ink
    in it or the stretch on either side (gaps of one row closed). A gap between lines is empty all along the line,
    while a glyph's inner gaps (the stroke bands of a large CJK glyph) are crossed by its other strokes or its
    neighbours within the three stretches. The stretches are short, so a direction a few degrees off or a line
    bent by perspective does not smear lines into each other."""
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
    on = own.copy()
    on[1:] |= own[:-1]
    on[:-1] |= own[1:]
    on[:, 1:-1] |= on[:, :-2] & on[:, 2:]  # close one-row gaps
    runs = [r for c in on for r in _runs(c) if r >= 2]
    if not runs:
        return None
    return float(direction), float(np.median(runs))


def split(alpha):
    """One drawing's (or one box's) ink at the network's size, split into its elements, about one line each: its
    connected pieces (glyphs, parts of glyphs, or words of touching glyphs) joined when a piece reaches another
    within ALONG times its size along the drawing's line direction (a letter-spaced title stays one line, so a lone
    glyph is never measured on its own) or 0.6 times across it (a glyph's parts and accents, not the next line). A
    piece's size is the larger of its own height and the drawing's typical piece height (the pixel-weighted
    median), so the dots and accents of small text join their letters. Returns a list of alpha maps, one per
    element (alpha kept where the element's ink is)."""
    ink = (alpha >= INK).astype(np.uint8)
    n, comp, stats, _ = cv2.connectedComponentsWithStats(ink, connectivity=8)
    if n <= 1:
        return []
    sizes = np.minimum(stats[1:, 3], 3 * stats[1:, 2]).astype(np.float64)  # a thin bar's at most 3x its width
    order = np.argsort(sizes)
    cum = np.cumsum(stats[1:, 4][order])
    typical = float(sizes[order][np.searchsorted(cum, cum[-1] / 2)])
    direction = _direction(ink)
    kernels = {}
    grown = np.zeros_like(ink)
    for i in range(1, n):
        x, y, w, h = stats[i, :4]
        s = int(math.ceil(max(1., min(h, 3 * w), typical)))
        if s not in kernels:
            kernels[s] = _kernel(direction, ALONG * s + 1, .6 * s + 1)
        k = kernels[s]
        r = k.shape[0] // 2
        piece = (comp[y:y + h, x:x + w] == i).astype(np.uint8)
        y0, x0 = max(0, y - r), max(0, x - r)
        y1, x1 = min(GH, y + h + r), min(GW, x + w + r)
        sub = np.zeros((y1 - y0, x1 - x0), np.uint8)
        sub[y - y0:y - y0 + h, x - x0:x - x0 + w] = piece
        grown[y0:y1, x0:x1] |= cv2.dilate(sub, k)
    m, groups = cv2.connectedComponents(grown, connectivity=8)
    soft = (alpha > 0) & (groups > 0)
    return [np.where(soft & (groups == g), alpha, 0).astype(np.float32) for g in range(1, m)
            if ((groups == g) & (ink > 0)).any()]


def contrast(alpha, with_el, without_el):
    """Levels: the 90th percentile over the element's footprint (alpha >= INK) of the largest channel difference
    between the picture with the element and without it, all at the network's size."""
    foot = alpha >= INK
    if not foot.any():
        return 0.
    return float(np.percentile(np.abs(with_el - without_el).max(2)[foot], 90))


def verdict(h, c, kind='text', drawing_h=None):
    """The label table: 'yes', 'ignore' or 'no'. kind: 'text' (glyphs, wordmarks, a mark or separator next to text,
    which the drawer joins to its text's element), 'icon' (a letterless mark alone: ignore), 'long_line' (a line far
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


def units(elements):
    """elements: [(alpha at the network's size, direction, h)] of the 'yes' elements. Returns (unit id per element,
    an int32 map of the units' areas at the network's size, 0 = none, units numbered from 1)."""
    grown = np.zeros((GH, GW), np.uint8)
    inks = []
    for alpha, direction, h in elements:
        ink = (alpha >= INK).astype(np.uint8)
        inks.append(ink > 0)
        k = _kernel(direction, ALONG * h + 1, ACROSS * h + 1)
        grown |= cv2.dilate(ink, k)
    n, comp = cv2.connectedComponents(grown, connectivity=8)
    ids = []
    for ink in inks:
        c = np.bincount(comp[ink], minlength=n)
        c[0] = 0
        ids.append(int(c.argmax()) if c.sum() else 0)
    # Every bridged piece holding ink is a unit, also one an element only partly falls in (an element is about a
    # line; its parts can lie apart): its area is the piece inside the oriented box of its ink, in the direction of
    # the element with the most ink in it.
    area = np.zeros((GH, GW), np.int32)
    all_ink = np.any(inks, 0) if inks else np.zeros((GH, GW), bool)
    found = sorted(set(np.unique(comp[all_ink]).tolist()) - {0})
    for u in found:
        here = (comp == u) & all_ink
        direction = max(zip(elements, inks), key=lambda m: (m[1] & here).sum())[0][1]
        inside = (comp == u) & _oriented_box(here, direction)
        area[inside & (area == 0)] = u
    remap = {u: i + 1 for i, u in enumerate(found)}
    out = np.zeros_like(area)
    for u, k in remap.items():
        out[area == u] = k
    return [remap.get(i, 0) for i in ids], out


def cell_targets(area, ignore=None):
    """area: the units' map at the network's size (units(); 0 = none); ignore: a bool map of pixels the labels do
    not ask about. Returns (in_unit uint8 CHxCW, links uint8 4xCHxCW) with 255 = ignored. A cell is in a unit when
    any of its pixels is; a cell touched by two units takes the one with more of its pixels, and its links are
    ignored."""
    cells = area.reshape(CH, CELL, CW, CELL).transpose(0, 2, 1, 3).reshape(CH, CW, CELL * CELL)
    unit = np.zeros((CH, CW), np.int32)
    torn = np.zeros((CH, CW), bool)
    any_unit = cells.max(2) > 0
    for y, x in zip(*np.nonzero(any_unit)):
        v = cells[y, x]
        c = np.bincount(v[v > 0])
        unit[y, x] = int(c.argmax())
        torn[y, x] = (c > 0).sum() > 1
    in_unit = any_unit.astype(np.uint8)
    if ignore is not None:
        ig = ignore.reshape(CH, CELL, CW, CELL).any((1, 3)) & ~any_unit
        in_unit[ig] = 255
    links = np.full((4, CH, CW), 255, np.uint8)
    for k, (dy, dx) in enumerate(LINKS):
        a = unit
        b = np.zeros_like(unit)
        ys, xs = slice(0, CH - dy), slice(max(0, -dx), CW - max(0, dx))
        yb, xb = slice(dy, CH), slice(max(0, dx), CW - max(0, -dx) if dx < 0 else CW)
        b[ys, xs] = unit[yb, xb]
        ok = np.zeros_like(torn)
        ok[ys, xs] = True
        tb = np.zeros_like(torn)
        tb[ys, xs] = torn[yb, xb]
        asked = ok & ((a > 0) | (b > 0)) & ~torn & ~tb
        links[k][asked] = (a[asked] == b[asked]).astype(np.uint8)
    return in_unit, links
