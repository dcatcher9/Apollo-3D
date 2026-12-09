"""The redesign's evaluation harness (REDESIGN.md section 6), quick tier: the numbers are the losses' targets,
counted per element, per unit and per picture at the host's cut, after the host's grouping rule.

  pack <out> [free|synth|sep|low|real]
                   freezes the tier (or one part) into memory-mapped arrays at the network's size (960x544), and
                   each picture at its own size (free_native/, synth_native/, sep_native/: the native pass runs there):
                   free.*   the text-free pictures (a manifest of groups, minus the re-check's exclusions and
                            repeats: a picture whose _look() is within REPEAT of an earlier one's counts once;
                            each repeat left out is written to free_repeats.json)
                   synth.*  SYNTH_N synthetic test pictures (synth2.Pictures2, seed SYNTH_SEED) and their labels
                   sep.*    SEP_N separator test pictures (synth2.Pictures2 with separators, seed SEP_SEED): drawn
                            columns with lines between them, or level text with rules, dividers, underlines or bars
                   low.*    LOW_N pictures of one plain line of low contrast each (P2, owner 12-05), seed LOW_SEED
                   real.*   the held-out labelled real frames (TEXT_MASK_REAL_FRAMES, real_data's 'test' side); left
                            out with a note when the variable is not set
  score <tier> <checkpoint> <out.json>
                   runs the checkpoint on the GPU over the packed tier and writes one JSON. The checkpoint
                   'oracle' scores the labels themselves, a check of the harness (all found, no false blobs).
                   Beside <out.json> it writes <out>.detail.json: the same counts per picture, element and line, so
                   two checkpoints can be compared on the same pictures (exp.py's paired counts).

Metrics (cut CUT/255 on the stroke opacity). Protection is found as the host finds it (audit F1, 12-05): the native
pass at the picture's own size, then the grouping there (unit_lookup, MAX_UNITS); a pixel at the network's size is
protected by the labels' own rule (owner 12-05): the area mean over its window of the native opacity, where the
pixel takes a unit, at or above the cut; the labels are the area mean of the native opacity, so a perfect model scores
100% also on soft edges (cutting the native pixels first lost 2-3% of them, audit 6), up to the host's rounding of
each native pixel to 8 bits before the mean (the labels round after it): about 0.1% of the label pixels of blurred
shapes (final audit 12-05). The metrics count those pixels:
  blob share       per text-free group: the share of pictures with a false blob (8-connected protected pixels) of
                   BLOB or more pixels at the network's size (500 at 1080p). The synthetic pictures' false blobs
                   count the pixels that are no stroke and more than 2 px (3 or more) from any ink: a stroke target
                   over 5 of 255 or ignored (audit F5; train2's margin and blob terms use the same pixels).
  separators found the share of separator lines with at least ELEMENT_COVER of their pixels protected, on the
                   separator pictures. Since 12-06 a line is "not text" (graphics), so LOWER is better: it counts
                   the lines the network still protects. A line's pixels are those where the line alone reaches the
                   cut at the network's size, a line each 8-connected group of them; the lines' and the glyphs'
                   pixel recall are shown beside it (a tier packed without the part reports none)
  element recall   the share of 'yes' elements with at least 90% of their stroke pixels (target >= CUT and in the
                   element) protected; target pixels in no element (3.9%: blur fringes, faint ink) are 'ignore' (F9)
  element coverage the mean over those elements of their protected share (shown, never decides; owner 12-05): an
                   element counts in recall at 90% only, so a few elements near the line decide it (one element of
                   ~450 is 0.22 points), and the coverage shows how near they are
  unit recall      the share of units found as exactly one predicted component: one component holds at least 90%
                   of the unit's ink cells (the cells holding its strokes; owner 12-04: not its box) and no ink
                   cells of another drawing's unit (beyond a SLACK share of them); units of its own drawing in the
                   component are a harmless merge and the unit is found all the same (owner 12-04)
  merge, split     the share of units whose component holds another unit's ink cells / whose ink cells lie over two
                   or more components (each with at least a SLACK share of them)
  merge harmful,   the merges split by drawing (owner 12-04): harmful when the component holds a unit of another
  harmless         drawing (its text can stand at another depth, and the host gives a unit one plane), harmless when
                   all the units it holds are of one drawing (a menu's rows, a table's columns)
  recall by bin    element recall by the element's contrast (C_BINS, levels) and by its glyph height (H_BINS,
                   network pixels), each with its count (P2, owner 12-05: the recall over all elements hid that plain
                   text of contrast 18-36 was found under half the time; the synthetic test holds mostly clear text)
  low found        the share of the low-contrast lines (contrast YES_C or more) with at least ELEMENT_COVER of their
                   pixels protected, and the same by contrast (LOW_BINS)
  real cells       on the held-out real frames: the share of the overlay cells (the labelled rows and columns of
                   real_data, the region's 136x240 grid) holding a protected pixel, and the labelled lines hit (80% of
                   their cells) and missed (under 20%). Overlay text is 'yes' under the old labels and the new ones;
                   false protection is not counted there until the frames are relabelled (scene text)
  units a picture  the predicted units per picture, mean and most, per part (the host's plane table holds MAX_UNITS)
  ignore share     ignored text pixels over the text pixels (target or ignored text): the limit's measure
                   (REDESIGN.md sections 4 and 9; flagged past IGNORE_LIMIT); the ignored icons' pixels are reported
                   apart, over themselves and the text (no plate is ignored since 12-06)
A model without unit outputs (today's lu27) is scored on strokes alone; with them, a protected pixel counts only
when its cell, or one of its 3x3 neighbour cells, is in a predicted unit (section 8).

The text-free manifest (TEXT_MASK_EVAL_FREE, a JSON {group: [files]}) and the exclusions of the re-check
(TEXT_MASK_EVAL_EXCLUDE, a JSON [files], optional) are outside the repository, and so is the packed tier (the
pack and score commands' argument).
"""
import hashlib
import json
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402

import elements as E  # noqa: E402
import paths  # noqa: E402

GW, GH, CW, CH = E.GW, E.GH, E.CW, E.CH
CUT = E.CUT
BLOB = 125            # pixels at the network's size: 500 at 1080p
ELEMENT_COVER = .9    # an element is found when this share of its stroke pixels is protected
SLACK = .1            # a component's share of a unit's cells below this is a fragment, not a split or merge
SYNTH_N, SYNTH_SEED = 300, 900001
# The separator pictures (owner 12-05: lines between columns were found 68-74%, beside columns found 96%; the synthetic
# test held about five pictures with separators, too few to see it): every one drawn with separators.
SEP_N, SEP_SEED = 200, 900002
# The low-contrast pictures (P2, owner 12-05): one plain line each, 10-24 network pixels high, its colour the mean of
# what lies under it moved by LOW_DELTA levels; size_line found such text 32-45% at a measured contrast of 18-36.
LOW_N, LOW_SEED, LOW_DELTA = 240, 900003, (12., 48.)
LOW_BINS = ((18, 24), (24, 36), (36, 60), (60, 256))
C_BINS = ((18, 36), (36, 60), (60, 256))   # element recall by contrast, levels
H_BINS = ((8, 12), (12, 20), (20, 1000))   # and by glyph height, network pixels
# pack_free: a picture repeats an earlier one when no pixel of their 48x27 thumbnails differs by REPEAT grey levels or
# more (a re-encode stays under 10; a moved object or one more stroke, even on a blank page, goes over 30)
REPEAT = 12.
# Test groups also reported together, for groups too small to decide on alone (audit 2 D5).
COMBINED = {'live films all': ('live films', 'live films 2')}
# The ignore limit (owner 12-03): ignored text pixels at most this share of the text pixels asked or ignored.
IGNORE_LIMIT = 6.
# The host's plane table: a unit numbered past it (in raster order of its first cell) protects nothing (section 8).
MAX_UNITS = 64
# The native pass runs its head only where a pixel's upper bound reaches SKIP; exact: a skipped pixel's opacity is
# under half a level, so it rounds to 0 as the head's would (the labels' rule averages every level, owner 12-05).
SKIP = .5 / 255


def _read(path):
    """A picture file at its own size, RGB uint8."""
    im = cv2.imdecode(np.fromfile(str(path), np.uint8), cv2.IMREAD_COLOR)
    if im is None:
        raise SystemExit(f'cannot read {path}')
    return np.ascontiguousarray(im[..., ::-1])


def _picture(path, im=None):
    """(the network's picture of a file as the tier stores it, _fold; its squeeze: (GH / H) / (GW / W) of the file's
    size and its network size, as the host's; that network size, rows and columns)."""
    im = _read(path) if im is None else im
    H, W = im.shape[:2]
    gh, gw = E.net_size(H, W)
    return _fold(E.net_picture(im), 'rgb'), (gh / H) / (gw / W), (gh, gw)


def _fold(x, key):
    """A map of a picture of any network shape (elements.SHAPES) as the tier's arrays hold it: its values row
    after row in the level picture's array (no shape has more pixels or cells), zeros after them. key: the map's
    name ('links' is 4 x rows x columns, every other rows x columns first)."""
    x = np.asarray(x)
    if x.ndim < 2:
        return x
    lead = 1 if key == 'links' else 0
    head, (r, c), tail = x.shape[:lead], x.shape[lead:lead + 2], x.shape[lead + 2:]
    full = (CH, CW) if r * c <= CH * CW else (GH, GW)  # a map of cells or of pixels
    if (r, c) == full:
        return x
    out = np.zeros(head + (full[0] * full[1],) + tail, x.dtype)
    out[(slice(None),) * lead + (slice(0, r * c),)] = x.reshape(head + (r * c,) + tail)
    return out.reshape(head + full + tail)


def _unfold(x, key, shape):
    """_fold undone: the map of a picture whose network size is shape (rows, columns)."""
    if np.ndim(x) < 2:
        return x
    lead = 1 if key == 'links' else 0
    head, full, tail = x.shape[:lead], x.shape[lead:lead + 2], x.shape[lead + 2:]
    r, c = (shape[0] // E.CELL, shape[1] // E.CELL) if tuple(full) == (CH, CW) else (int(shape[0]), int(shape[1]))
    if (r, c) == tuple(full):
        return x
    flat = x.reshape(head + (full[0] * full[1],) + tail)
    return flat[(slice(None),) * lead + (slice(0, r * c),)].reshape(head + (r, c) + tail)


class _Maps:
    """A tier part's array read as the pictures are: each at its own network shape (_unfold)."""

    def __init__(self, tier, part, key, mmap=True):
        f = tier / f'{part}_shape.npy'  # a tier packed before round c21 has none: every picture 960x544, squeezed
        self.a = np.load(tier / f'{part}_{key}.npy', mmap_mode='r' if mmap else None)
        self.shape, self.key = np.load(f) if f.exists() else np.tile(np.int16([GH, GW]), (len(self.a), 1)), key

    def __len__(self):
        return len(self.a)

    def __getitem__(self, i):
        return _unfold(np.asarray(self.a[i]), self.key, self.shape[i])


def _native(tier, part, i):
    """The packed picture i of a tier part ('free', 'synth' or 'sep') at its own size (audit F1: scored as the host
    runs)."""
    f = tier / f'{part}_native' / f'{i:05d}.npy'
    if not f.exists():
        raise SystemExit(f'{tier}: no {part}_native pictures (packed before 12-05): pack it again')
    return np.load(f)


def _look(pic):
    """A 48x27 thumbnail (area mean, grey levels) to compare pictures by."""
    return cv2.resize(pic.mean(2).astype(np.float32), (48, 27), interpolation=cv2.INTER_AREA)


def _memmap(path, dtype, shape):
    return np.lib.format.open_memmap(str(path), mode='w+', dtype=dtype, shape=shape)


def pack(out, parts=('free', 'synth', 'sep', 'low', 'real')):
    out.mkdir(parents=True, exist_ok=True)
    if 'free' in parts:
        pack_free(out)
    if 'synth' in parts:
        pack_synth(out)
    if 'sep' in parts:
        pack_sep(out)
    if 'low' in parts:
        pack_low(out)
    if 'real' in parts:
        pack_real(out)


def pack_free(out):
    (out / 'manifest_free.json').unlink(missing_ok=True)  # written last: an interrupted pack has none
    groups = json.loads(paths.outside('TEXT_MASK_EVAL_FREE', 'the text-free manifest: {group: [files]}').read_text(
        encoding='utf-8'))
    ex = os.environ.get('TEXT_MASK_EVAL_EXCLUDE')
    gone = set(json.loads(Path(ex).read_text(encoding='utf-8'))) if ex else set()
    rows, looks, repeats = [], [], []
    for g, fs in groups.items():  # first pass: which pictures to keep (a repeat would count several times)
        for f in fs:
            if f in gone:
                continue
            pic, _, shape = _picture(f)
            look = _look(_unfold(pic, 'rgb', shape))
            if looks:
                d = np.abs(np.stack(looks) - look).max((1, 2))
                k = int(d.argmin())
                if d[k] < REPEAT:
                    repeats.append(dict(group=g, file=f, same_as=rows[k][1], levels=round(float(d[k]), 2)))
                    continue
            rows.append((g, f))
            looks.append(look)
    rgb = _memmap(out / 'free_rgb.npy', np.uint8, (len(rows), GH, GW, 3))
    squeeze, shape = np.ones(len(rows), np.float32), np.zeros((len(rows), 2), np.int16)
    nat = out / 'free_native'
    nat.mkdir(exist_ok=True)
    for k, (_, f) in enumerate(rows):  # second pass: write them, at the network's size and at their own
        im = _read(f)
        rgb[k], squeeze[k], shape[k] = _picture(f, im)
        np.save(nat / f'{k:05d}.npy', im)
    rgb.flush()
    np.save(out / 'free_squeeze.npy', squeeze)
    np.save(out / 'free_shape.npy', shape)
    (out / 'free_repeats.json').write_text(json.dumps(repeats, ensure_ascii=False, indent=1), encoding='utf-8')
    (out / 'free.json').write_text(json.dumps([dict(group=g, file=f) for g, f in rows], ensure_ascii=False),
                                   encoding='utf-8')
    import bank
    srcs = {k: os.environ.get(k) for k in ('TEXT_MASK_EVAL_FREE', 'TEXT_MASK_EVAL_EXCLUDE')}
    (out / 'manifest_free.json').write_text(json.dumps(dict(  # what packed it (audit 2 E2); exp.py's tier key reads it
        code=paths.code_hash('evaluate2.py'), sources={k: v and bank._fingerprint(Path(v)) for k, v in srcs.items()},
        env=srcs, pictures=len(rows)), indent=1), encoding='utf-8')
    print(f'free: {len(rows)} pictures, {len(gone)} excluded, {len(repeats)} repeats left out, groups',
          {g: sum(1 for r in rows if r[0] == g) for g in groups})


def pack_synth(out):
    _pack_drawn(out, 'synth', SYNTH_SEED, SYNTH_N, ('element', 'icon', 'plate', 'area', 'area_join'))


def pack_sep(out):
    _pack_drawn(out, 'sep', SEP_SEED, SEP_N, ('sep',), separators=True)


def pack_low(out):
    """The low-contrast part: LOW_N text-free backgrounds of the test side, one plain line on each. Per picture the
    line's stroke target and, in low.json, its measured contrast (elements.contrast at the network's size) and height
    (its ink rows, network pixels)."""
    import bank
    import synth
    import synth2
    (out / 'manifest_low.json').unlink(missing_ok=True)
    ds = synth2.Pictures2(1, seed=LOW_SEED, split='test')
    ds.text_free = True
    rgb = _memmap(out / 'low_rgb.npy', np.uint8, (LOW_N, GH, GW, 3))
    stroke = _memmap(out / 'low_stroke.npy', np.uint8, (LOW_N, GH, GW))
    nat = out / 'low_native'
    nat.mkdir(exist_ok=True)
    meta, i, k = [], 0, 0
    while i < LOW_N:
        rng = np.random.default_rng([LOW_SEED, k])
        k += 1
        W = int(rng.choice([1280, 1920, 1920, 3840]))
        H = W * 9 // 16
        synth.STRETCH[0] = 1.  # 16:9: no squeeze
        plate, _ = ds._background(rng, W, H, str(rng.choice(['live', 'live', '3d', '2d', 'flat', 'dense'])))
        plate = np.ascontiguousarray(plate, np.float32)
        before = plate.copy()
        size = max(8, int(round(rng.uniform(10, 24) * W / GW * 1.25)))
        alpha = synth2.low_line(rng, plate, str(rng.choice(['zh', 'en', 'ja'])), size, float(rng.uniform(*LOW_DELTA)))
        if alpha is None:
            continue
        net_a = E.area_mean(alpha)
        rows = np.flatnonzero(alpha.max(1) >= .5)
        target = np.clip(np.rint(net_a * 255), 0, 255).astype(np.uint8)
        if not len(rows) or not (target >= CUT).any():
            continue
        im = np.clip(plate, 0, 255).astype(np.uint8)
        c = E.contrast(net_a, E.area_mean(im), E.area_mean(np.clip(before, 0, 255).astype(np.uint8)))
        np.save(nat / f'{i:05d}.npy', im)
        rgb[i], stroke[i] = E.net_picture(im), target
        meta.append(dict(contrast=round(c, 1), height=round((rows[-1] - rows[0] + 1) * GH / H, 1), size=[H, W]))
        i += 1
    rgb.flush()
    stroke.flush()
    (out / 'low.json').write_text(json.dumps(dict(seed=LOW_SEED, pictures=meta)), encoding='utf-8')
    (out / 'manifest_low.json').write_text(json.dumps(dict(bank.setup('test', 'evaluate2.py'), seed=LOW_SEED,
                                                           n=LOW_N), indent=1), encoding='utf-8')
    spread = {f'{a}-{b}': sum(a <= m['contrast'] < b for m in meta) for a, b in ((0, 18),) + LOW_BINS}
    print(f'low: {LOW_N} pictures ({k} tried), contrast', spread)


def pack_real(out):
    """The real part: real_data's held-out frames (whole sources out of training), each at its own size, with its
    label map at the region's grid and its labelled lines' boxes."""
    (out / 'manifest_real.json').unlink(missing_ok=True)
    src = os.environ.get('TEXT_MASK_REAL_FRAMES')
    if not src:
        print('real: TEXT_MASK_REAL_FRAMES is not set, the part is left out')
        return
    import torch
    from PIL import Image

    import real_data
    from train import unit_masks
    d = real_data.load(src, 'test', torch.device('cpu'))
    n = len(d['files'])
    rgb = _memmap(out / 'real_rgb.npy', np.uint8, (n, GH, GW, 3))
    squeeze, shape = np.ones(n, np.float32), np.zeros((n, 2), np.int16)
    nat = out / 'real_native'
    nat.mkdir(exist_ok=True)
    for i, rel in enumerate(d['files']):
        im = np.asarray(Image.open(Path(src) / f'{rel}.png').convert('RGB'))
        np.save(nat / f'{i:05d}.npy', im)
        rgb[i], squeeze[i], shape[i] = _picture(None, im)
    rgb.flush()
    np.save(out / 'real_squeeze.npy', squeeze)
    np.save(out / 'real_shape.npy', shape)
    np.save(out / 'real_lab.npy', d['lab'].numpy())
    np.save(out / 'real_boxes.npy', unit_masks(d['units'], CH, CW)[0].numpy())
    (out / 'real.json').write_text(json.dumps(d['files'], ensure_ascii=False), encoding='utf-8')
    (out / 'manifest_real.json').write_text(json.dumps(dict(
        code=paths.code_hash('evaluate2.py'), frames=n, source=str(src),
        labels=hashlib.sha256(d['lab'].numpy().tobytes() + d['units'].numpy().tobytes()).hexdigest()[:16]), indent=1),
        encoding='utf-8')
    print(f'real: {n} frames, {int(((d["lab"] == 1) | (d["lab"] == 2)).sum())} overlay cells')


def _pack_drawn(out, part, seed, n, extra, separators=False):
    """n pictures of synth2.Pictures2 (test side, seed) as tier part part: the picture, the stroke and ignore
    targets, the squeeze and the unit targets, and the maps named in extra (each the item's <name>_net, or 'area' and
    'area_join')."""
    import bank
    import synth2
    (out / f'manifest_{part}.json').unlink(missing_ok=True)  # written last: an interrupted pack has none
    ds = synth2.Pictures2(1, seed=seed, split='test', separators=separators)
    setup = bank.setup('test', 'evaluate2.py')
    kinds = dict(rgb=(np.uint8, (n, GH, GW, 3)), stroke=(np.uint8, (n, GH, GW)), ignore=(np.uint8, (n, GH, GW)),
                 element=(np.int16, (n, GH, GW)), icon=(np.uint8, (n, GH, GW)), plate=(np.uint8, (n, GH, GW)),
                 sep=(np.uint8, (n, GH, GW)), area=(np.int16, (n, GH, GW)), area_join=(np.int16, (n, GH, GW)),
                 squeeze=(np.float32, (n,)), in_unit=(np.uint8, (n, CH, CW)), links=(np.uint8, (n, 4, CH, CW)))
    keys = ('rgb', 'stroke', 'ignore', 'squeeze', 'in_unit', 'links') + tuple(extra)
    mm = {k: _memmap(out / f'{part}_{k}.npy', *kinds[k]) for k in keys}
    meta, shape = [], np.zeros((n, 2), np.int16)
    t0 = time.time()
    nat = out / f'{part}_native'
    nat.mkdir(exist_ok=True)
    for i in range(n):
        it = ds[i]
        np.save(nat / f'{i:05d}.npy', np.ascontiguousarray(it['rgb'], np.uint8))
        shape[i] = E.net_size(*it['rgb'].shape[:2])
        for k in keys:  # the item's maps at the network's size are named <name>_net, but for these
            whole = k in ('squeeze', 'in_unit', 'links', 'area', 'area_join')
            mm[k][i] = _fold(E.net_picture(it['rgb']) if k == 'rgb' else it[k if whole else f'{k}_net'], k)
        meta.append(dict(kind=it['kind'], size=list(it['rgb'].shape[:2]), stats=it['stats'],
                         unit_drawing=it['unit_drawing']))
    for m in mm.values():
        m.flush()
    np.save(out / f'{part}_shape.npy', shape)
    (out / f'{part}.json').write_text(json.dumps(dict(seed=seed, pictures=meta)), encoding='utf-8')
    (out / f'manifest_{part}.json').write_text(json.dumps(dict(  # what packed it (audit 2 E2); exp.py's tier key
        setup, seed=seed, n=n), indent=1), encoding='utf-8')
    print(f'{part}: {n} pictures in {time.time() - t0:.0f} s')


# ---------------------------------------------------------------------------------------------------------------
# Models: load() gives protect(part, i, net_u8, squeeze) -> (protected: bool GHxGW, the picture's predicted units at
# the cells or None, pixels a unit past MAX_UNITS left unprotected). Models with a native pass run it on the packed
# picture at its own size, as the host does and as they were trained (audit F1, 12-05: run at 960x544 it saw blurred
# pixels and a one-sided map lookup); a network pixel then counts as protected by _to_net, the area mean of the
# grouped opacity at the cut, the same mean the labels at the network's size are made with (elements.area_mean).

def _to_net(kept, op, level=False):
    """The native opacity (HxW uint8) where the host keeps it (kept: HxW bool, the pixels that take a unit) to the
    network's grid by the labels' rule: its area mean at or above the cut (owner 12-05; audit 6: 'over half the
    window at the cut' found none of a perfect 1-px stroke at 1080p, a cut before the mean lost 2-3% of soft edges).
    level: to the level grid whatever the picture's shape (the real frames' labels are on it)."""
    size = dict(w=GW, h=GH) if level else {}
    return np.rint(E.area_mean(np.where(kept, op, 0).astype(np.float32), **size)) >= CUT


def load(checkpoint, tier):
    import torch
    if str(checkpoint) == 'oracle':  # the labels themselves: checks the harness (100% found, no blobs)
        S = {}

        def oracle(part, i, net_u8, squeeze):
            if part == 'free':
                gh, gw = net_u8.shape[:2]
                return np.zeros((gh, gw), bool), np.zeros((gh // E.CELL, gw // E.CELL), np.int32), 0
            if part == 'low':  # no unit labels: the line itself
                return np.asarray(np.load(tier / 'low_stroke.npy', mmap_mode='r')[i]) >= CUT, None, 0
            if part == 'real':  # every overlay cell
                lab = np.asarray(np.load(tier / 'real_lab.npy', mmap_mode='r')[i])
                return np.kron((lab == 1) | (lab == 2), np.ones((E.CELL, E.CELL), bool)), None, 0
            if part not in S:
                S[part] = {k: _Maps(tier, part, k) for k in ('stroke', 'in_unit', 'links')}
            P = S[part]
            comp = components((np.asarray(P['in_unit'][i]) == 1).astype(np.float32),
                              (np.asarray(P['links'][i]) == 1).astype(np.float32))
            prot, dropped = grouped(np.asarray(P['stroke'][i]) >= CUT, comp)
            return prot, comp, dropped
        return oracle
    dev = torch.device('cuda')
    from model import cap_gpu
    cap_gpu()
    state = torch.load(checkpoint, map_location=dev, weights_only=True)
    kind = state.get('kind', 'mask')
    if kind == 'mask':  # today's whole-picture model (lu27 and its rounds): strokes only, its own native pass
        # with its own skip (.1, as host_sbs_text_mask_cs.hlsl runs it): a skipped pixel's opacity, up to 25 of
        # 255, is 0 there too, so SKIP's exactness does not apply to it (final audit 12-05)
        from model import Mask
        m = Mask().to(dev).eval()
        m.load_state_dict(state['model'])

        def mask(part, i, net_u8, squeeze):
            op, _ = m.predict(torch.from_numpy(_native(tier, part, i)).to(dev))
            return _to_net(op > 0, op, level=part == 'real'), None, 0
        return mask
    if kind == 'probe':  # backbone_check.py's stroke head on the backbone (P0): strokes only, at the network's size
        import backbone_check
        m = backbone_check.load(state, dev)

        def probe(part, i, net_u8, squeeze):
            got = m.predict(torch.from_numpy(np.ascontiguousarray(net_u8))[None].to(dev))[0] >= CUT
            if part == 'real' and got.shape != (GH, GW):  # the real frames' labels are on the level grid
                got = E.area_mean(np.where(got, 255, 0).astype(np.float32), w=GW, h=GH) >= CUT
            return got, None, 0
        return probe
    if kind == 'net':  # the redesign's model (model2.Net, train2.py): the network on the packed network's picture
        import model2  # (as the bank feeds it), the native pass at the picture's own size, the host's grouping there
        m = model2.load(state, dev)

        def net(part, i, net_u8, squeeze):
            band = torch.from_numpy(np.ascontiguousarray(net_u8)).to(dev)
            op, cells, links = m.predict_native(torch.from_numpy(_native(tier, part, i)).to(dev), band_u8=band,
                                                skip=SKIP)
            comp = components(cells, links)
            kept = grouped(op > 0, comp)[0]
            return _to_net(kept, op, level=part == 'real'), comp, grouped(op >= CUT, comp)[1]
        return net
    raise SystemExit(f'{checkpoint}: unknown model kind {kind}')


# ---------------------------------------------------------------------------------------------------------------
# Metrics

def sep_counts(prot, stroke, sep):
    """One separator picture's counts (the separators' metric above): lines, lines found, line pixels and those
    protected, glyph pixels and those protected. prot: bool, stroke and sep: the uint8 targets, all at the network's
    size."""
    yes = stroke >= CUT
    line, glyph = sep >= CUT, yes & (sep == 0)
    nb, lab = cv2.connectedComponents(line.astype(np.uint8), connectivity=8)
    tot = np.bincount(lab[line], minlength=nb)[1:]
    hit = np.bincount(lab[line & prot], minlength=nb)[1:]
    return (nb - 1, int((hit >= ELEMENT_COVER * tot).sum()), int(line.sum()), int((line & prot).sum()),
            int(glyph.sum()), int((glyph & prot).sum()))


def binned(rows, bins):
    """{'lo-hi': [the share found in percent, the count]} of rows [(value, found)] per bin lo <= value < hi."""
    out = {}
    for lo, hi in bins:
        got = [f for v, f in rows if lo <= v < hi]
        out[f'{lo}-{hi}'] = [round(100 * sum(got) / len(got), 2) if got else None, len(got)]
    return out


def real_counts(prot, lab, boxes):
    """One real frame's counts: overlay cells, those holding a protected pixel, and per labelled line (boxes: Nx
    CHxCW bool) its share of overlay cells protected. prot: bool at the network's size; lab: the region's label map
    (1 and 2 overlay rows and columns)."""
    cells = prot.reshape(prot.shape[0] // E.CELL, E.CELL, prot.shape[1] // E.CELL, E.CELL).any((1, 3))
    pos = (lab == 1) | (lab == 2)
    lines = [float((b & pos & cells).sum()) / int((b & pos).sum()) for b in boxes if (b & pos).any()]
    return int(pos.sum()), int((pos & cells).sum()), lines


def blobs(protected):
    """Sizes of the 8-connected blobs of a bool map."""
    n, _, st, _ = cv2.connectedComponentsWithStats(protected.astype(np.uint8), connectivity=8)
    return st[1:, cv2.CC_STAT_AREA]


def components(cells, links):
    """The host's grouping: connected components of the cells in a unit (cells >= .5), joined by their links
    (>= .5) to the 4 forward neighbours. Returns an int32 CHxCW map, 0 = in no unit."""
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components
    on = cells >= .5
    if os.environ.get('TEXT_MASK_NO_LINKS') == '1':  # the simplification trial of 12-09: temporary
        links = np.ones_like(links)
    CH, CW = cells.shape  # the picture's own grid (elements.SHAPES)
    idx = np.arange(CH * CW).reshape(CH, CW)
    src, dst = [], []
    for k, (dy, dx) in enumerate(E.LINKS):
        a = np.zeros((CH, CW), bool)
        ys = slice(0, CH - dy)
        xs = slice(max(0, -dx), CW - max(0, dx))
        yb = slice(dy, CH)
        xb = slice(max(0, dx), CW + min(0, dx))
        a[ys, xs] = on[ys, xs] & on[yb, xb] & (links[k][ys, xs] >= .5)
        y, x = np.nonzero(a)
        src.append(idx[y, x])
        dst.append(idx[y + dy, x + dx])
    src, dst = np.concatenate(src), np.concatenate(dst)
    g = coo_matrix((np.ones(len(src)), (src, dst)), shape=(CH * CW, CH * CW))
    _, lab = connected_components(g, directed=False)
    lab = np.where(on, lab.reshape(CH, CW) + 1, 0)
    ids, first = np.unique(lab, return_index=True)  # numbered 1, 2, ... by their first cell in raster order, so
    keep = ids > 0                                    # MAX_UNITS counts units (grouped)
    new = np.zeros(int(lab.max()) + 1, np.int32)
    new[ids[keep][np.argsort(first[keep])]] = np.arange(1, int(keep.sum()) + 1)
    return new[lab]


def unit_lookup(comp, ys, xs, H, W):
    """The unit of pixels (ys, xs) of an HxW picture (section 8): that of the cell holding the pixel's centre, else
    that of the nearest of its 8 neighbouring cells in a unit, by the distance from the pixel's centre to the cell
    (audit F8: not the first in raster order); 0 for none."""
    CH, CW = comp.shape
    cy = np.minimum((2 * ys + 1) * CH // (2 * H), CH - 1)
    cx = np.minimum((2 * xs + 1) * CW // (2 * W), CW - 1)
    u = comp[cy, cx].copy()
    miss = np.flatnonzero(u == 0)
    if len(miss):
        ry = (ys[miss] + .5) * CH / H - cy[miss]
        rx = (xs[miss] + .5) * CW / W - cx[miss]
        best = np.full(len(miss), np.inf)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                if not (dy or dx):
                    continue
                ny, nx = cy[miss] + dy, cx[miss] + dx
                ok = (ny >= 0) & (ny < CH) & (nx >= 0) & (nx < CW)
                v = np.where(ok, comp[np.clip(ny, 0, CH - 1), np.clip(nx, 0, CW - 1)], 0)
                d = np.hypot(0 if dy == 0 else (ry if dy < 0 else 1 - ry), 0 if dx == 0 else (rx if dx < 0 else 1 - rx))
                take = (v > 0) & (d < best)
                u[miss[take]] = v[take]
                best[take] = d[take]
    return u


def grouped(prot, comp):
    """A protection map (HxW bool, any size) after the host's grouping: a protected pixel stays protected only when it
    takes a unit (unit_lookup) numbered at most MAX_UNITS (section 8: past the plane table it joins none). Returns
    (the map, the pixels left out by MAX_UNITS)."""
    H, W = prot.shape
    ys, xs = np.nonzero(prot)
    u = unit_lookup(comp, ys, xs, H, W)
    out = np.zeros_like(prot)
    keep = (u > 0) & (u <= MAX_UNITS)
    out[ys[keep], xs[keep]] = True
    return out, int((u > MAX_UNITS).sum())


def _cell_units(area):
    """Each cell's unit (the most frequent nonzero unit of its pixels, 0 for none)."""
    CH, CW = area.shape[0] // E.CELL, area.shape[1] // E.CELL
    cells = area.reshape(CH, E.CELL, CW, E.CELL).transpose(0, 2, 1, 3).reshape(CH, CW, -1)
    tu = np.zeros((CH, CW), np.int32)
    for y, x in zip(*np.nonzero(cells.max(2) > 0)):
        v = cells[y, x]
        tu[y, x] = np.bincount(v[v > 0]).argmax()
    return tu


def unit_scores(true_area, comp, joined=None, ink=None, drawing=None):
    """(units, found, merged, split) of one picture: true_area the units at the network's size, comp the
    predicted components at the cells. joined: the same units with lines up to elements.APART apart joined
    (audit 3 D1): two units one there are not counted as merged ('ignore' there). ink: the stroke target at
    the network's size (>= CUT); given, a unit is judged on the cells that hold its strokes, not its whole area:
    the unit only names the plane its strokes take, so the empty corners of its box are 'ignore' (owner 12-04: the
    predicted groups covered the glyphs and rounded off the box, 68% found by the box, 82% by the ink). drawing:
    each unit's drawing (synth2's unit_drawing); a merge is harmful when it holds a unit of another drawing, whose text
    can stand at another depth, and harmless within one drawing (owner 12-04). Without it every merge is harmful.
    A unit in a harmless merge is found: it takes its drawing's plane all the same (owner 12-04).
    Returns (units, found, merged, split, harmful)."""
    tu = _cell_units(true_area)
    tj = _cell_units(joined) if joined is not None else None
    if ink is not None:
        held = ink.reshape(tu.shape[0], E.CELL, tu.shape[1], E.CELL).any((1, 3))
        tu = np.where(held, tu, 0)
        tj = np.where(held, tj, 0) if tj is not None else None
    n = 0
    found = merged = split = harmful = 0
    for u in range(1, int(true_area.max()) + 1):
        mine = tu == u
        size = int(mine.sum())
        if not size:
            continue
        n += 1
        c = np.bincount(comp[mine], minlength=1)
        c[0] = 0
        parts = np.nonzero(c >= SLACK * size)[0]
        main = int(c.argmax()) if c.sum() else 0
        others = (comp == main) & (tu > 0) & (tu != u) if main else np.zeros_like(mine)
        other_units = [v for v in np.unique(tu[others]) if (tu[others] == v).sum() >= SLACK * (tu == v).sum()]
        if tj is not None:
            mine_j = set(np.unique(tj[mine]).tolist()) - {0}
            other_units = [v for v in other_units if not mine_j & (set(np.unique(tj[tu == v]).tolist()) - {0})]
        is_split = len(parts) >= 2
        is_merged = bool(other_units)
        split += is_split
        merged += is_merged
        is_harmful = is_merged and (drawing is None or any(drawing[v - 1] != drawing[u - 1] for v in other_units))
        harmful += is_harmful
        found += bool(main and c[main] >= .9 * size and not is_harmful and not is_split)
    return n, found, merged, split, harmful


def score(tier, checkpoint, out_json):
    protect = load(checkpoint, tier)
    t0 = time.time()
    res = dict(checkpoint=str(checkpoint), cut=CUT, blob=BLOB)
    # protected pixels a unit past MAX_UNITS left out (native pixels; the oracle's at the network's size), over every
    # part the tier holds (with the separator part since 12-05: not comparable with a tier packed without it)
    dropped = 0

    # Text-free pictures: blob share per group.
    rows = json.loads((tier / 'free.json').read_text(encoding='utf-8'))
    rgb = _Maps(tier, 'free', 'rgb')
    if not (tier / 'free_squeeze.npy').exists():
        raise SystemExit(f'{tier}: the text-free part has no squeeze (packed before 12-04): pack it again')
    largest = np.zeros(len(rows), np.int64)
    squeeze = np.load(tier / 'free_squeeze.npy')
    detail = {}
    units_n = {}  # part -> the predicted units of each picture

    def count_units(part, comp):
        if comp is not None:
            units_n.setdefault(part, []).append(int(comp.max()))
    for k in range(len(rows)):
        prot, comp, n = protect('free', k, rgb[k], squeeze[k])
        dropped += n
        count_units('free', comp)
        sz = blobs(prot)
        largest[k] = int(sz.max()) if len(sz) else 0
    big = largest >= BLOB
    detail['free'] = dict(group=[r['group'] for r in rows], largest=largest.tolist())
    groups = sorted({r['group'] for r in rows})
    res['blob_share'] = {g: round(100 * float(np.mean([big[k] for k, r in enumerate(rows) if r['group'] == g])), 2)
                         for g in groups}
    res['blob_share_all'] = round(100 * float(big.mean()), 2)
    for name, parts in COMBINED.items():  # small groups also reported together (audit 2 D5)
        if all(g in groups for g in parts):
            got = [big[k] for k, r in enumerate(rows) if r['group'] in parts]
            res['blob_share'][name] = round(100 * float(np.mean(got)), 2)
    res['free_pictures'] = {g: sum(1 for r in rows if r['group'] == g) for g in groups}
    for name, parts in COMBINED.items():
        if name in res['blob_share']:
            res['free_pictures'][name] = sum(res['free_pictures'][g] for g in parts)

    # Synthetic pictures: elements, units, false blobs, ignore.
    need = ('rgb', 'stroke', 'ignore', 'element', 'area', 'area_join', 'squeeze', 'icon', 'plate')
    if not all((tier / f'synth_{k}.npy').exists() for k in need):
        raise SystemExit(f'{tier}: the synthetic part lacks {need} (packed by older code): pack it again')
    S = {k: _Maps(tier, 'synth', k) for k in need}
    meta = json.loads((tier / 'synth.json').read_text(encoding='utf-8'))['pictures']
    el_n = el_found = 0
    el_cover = 0.
    un = dict(units=0, found=0, merged=0, split=0, harmful=0)
    drawn = all('unit_drawing' in m for m in meta)  # tiers packed before 12-04 lack it
    syn_big = []
    ig_px = icon_px = plate_px = asked_px = 0
    el_rows, unit_rows, syn_largest = [], [], []  # the detail: per element, per picture
    for i in range(len(meta)):  # one picture at a time: the native pass runs at the picture's own size
        prot, comp, n = protect('synth', i, S['rgb'][i], S['squeeze'][i])
        dropped += n
        count_units('synth', comp)
        if comp is not None:
            got = unit_scores(np.asarray(S['area'][i]), comp, np.asarray(S['area_join'][i]),
                              np.asarray(S['stroke'][i]) >= CUT, meta[i].get('unit_drawing'))
            for k, v in zip(('units', 'found', 'merged', 'split', 'harmful'), got):
                un[k] += v
            unit_rows.append(list(got))
        target = np.asarray(S['stroke'][i]) >= CUT
        el = np.asarray(S['element'][i])
        ids = el[target]
        if len(ids):
            tot = np.bincount(ids, minlength=el.max() + 1)
            hit = np.bincount(ids[prot[target]], minlength=el.max() + 1)
            ok = tot[1:] > 0
            el_n += int(ok.sum())
            el_found += int((hit[1:][ok] >= ELEMENT_COVER * tot[1:][ok]).sum())
            el_cover += float((hit[1:][ok] / tot[1:][ok]).sum())
            size = {}  # element id -> (height, contrast) of its text, from the stats
            for st in meta[i]['stats']:
                if st[0] == 'yes' and st[3] and st[4] in ('text', 'scene'):
                    size.setdefault(int(st[3]), (st[1], st[2]))
            for e in np.flatnonzero(ok) + 1:
                h, c = size.get(int(e), (None, None))
                el_rows.append([i, int(e), int(tot[e]), int(hit[e]), h, c])
        ign = np.asarray(S['ignore'][i]) > 0
        ink = (np.asarray(S['stroke'][i]) > 5) | ign  # ignored ink is not background (as train2's margin)
        near = cv2.dilate(ink.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
        false = prot & ~near
        sz = blobs(false)
        syn_big.append(bool(len(sz) and sz.max() >= BLOB))
        syn_largest.append(int(sz.max()) if len(sz) else 0)
        marks = np.asarray(S['icon'][i]) > 0  # letterless marks no text took (ignored, owner 12-06)
        icon = ign & marks
        plate = ign & ~icon & (np.asarray(S['plate'][i]) > 0)
        text_ig = ign & ~icon & ~plate
        ig_px += int(text_ig.sum())
        icon_px += int(icon.sum())
        plate_px += int(plate.sum())
        asked_px += int(text_ig.sum() + target.sum())
    res['element_recall'] = round(100 * el_found / max(1, el_n), 2)
    res['element_coverage'] = round(100 * el_cover / max(1, el_n), 2)
    res['elements'] = el_n
    was = [(r, r[3] >= ELEMENT_COVER * r[2]) for r in el_rows]
    res['element_recall_by_contrast'] = binned([(r[5], f) for r, f in was if r[5] is not None], C_BINS)
    res['element_recall_by_height'] = binned([(r[4], f) for r, f in was if r[4] is not None], H_BINS)
    detail['synth'] = dict(elements=el_rows, units=unit_rows, largest=syn_largest)
    res['synth_blob_share'] = round(100 * float(np.mean(syn_big)), 2)
    res['synth_pictures'] = len(syn_big)
    res['ignore_share'] = round(100 * ig_px / max(1, asked_px), 2)  # text only: the limit's measure
    res['ignore_over_limit'] = res['ignore_share'] > IGNORE_LIMIT  # flagged (REDESIGN section 4)
    if res['ignore_over_limit']:
        print(f"ignored text {res['ignore_share']}% of the text pixels: over the {IGNORE_LIMIT}% limit")
    res['ignore_icons_share'] = round(100 * icon_px / max(1, asked_px + icon_px), 2)
    res['ignore_plates_share'] = round(100 * plate_px / max(1, asked_px + plate_px), 2)
    res['ignore_elements'] = sum(1 for m in meta for st in m['stats'] if st[0] == 'ignore')
    if un['units']:
        res['unit_recall'] = round(100 * un['found'] / un['units'], 2)
        res['merge_rate'] = round(100 * un['merged'] / un['units'], 2)
        if drawn:
            res['merge_harmful_rate'] = round(100 * un['harmful'] / un['units'], 2)
            res['merge_harmless_rate'] = round(100 * (un['merged'] - un['harmful']) / un['units'], 2)
        res['split_rate'] = round(100 * un['split'] / un['units'], 2)
        res['units'] = un['units']

    # Separator pictures (owner 12-05): the lines' own pixels, and the glyphs' beside them.
    if (tier / 'manifest_sep.json').exists():
        P = {k: _Maps(tier, 'sep', k) for k in ('rgb', 'stroke', 'sep', 'squeeze')}
        lines = found = line_px = line_hit = glyph_px = glyph_hit = 0
        detail['sep'] = []
        for i in range(len(P['rgb'])):
            prot, comp, n = protect('sep', i, P['rgb'][i], P['squeeze'][i])
            dropped += n
            count_units('sep', comp)
            got = sep_counts(prot, np.asarray(P['stroke'][i]), np.asarray(P['sep'][i]))
            detail['sep'].append(list(got[:2]))
            lines, found, line_px, line_hit, glyph_px, glyph_hit = (
                a + b for a, b in zip((lines, found, line_px, line_hit, glyph_px, glyph_hit), got))
        res['sep_found'] = round(100 * found / max(1, lines), 2)
        res['sep_lines'] = lines
        res['sep_line_recall'] = round(100 * line_hit / max(1, line_px), 2)
        res['sep_glyph_recall'] = round(100 * glyph_hit / max(1, glyph_px), 2)

    # Low-contrast lines (P2, owner 12-05): found per line, by its measured contrast.
    if (tier / 'manifest_low.json').exists():
        L = {k: np.load(tier / f'low_{k}.npy', mmap_mode='r') for k in ('rgb', 'stroke')}
        lm = json.loads((tier / 'low.json').read_text(encoding='utf-8'))['pictures']
        low = []
        for i, m in enumerate(lm):
            prot, comp, n = protect('low', i, L['rgb'][i], (GH / m['size'][0]) / (GW / m['size'][1]))
            dropped += n
            count_units('low', comp)
            line = np.asarray(L['stroke'][i]) >= CUT
            low.append([m['contrast'], m['height'], round(float(prot[line].mean()), 4)])
        asked = [(c, s >= ELEMENT_COVER) for c, _, s in low if c >= E.YES_C]
        res['low_found'] = round(100 * sum(f for _, f in asked) / max(1, len(asked)), 2)
        res['low_lines'] = len(asked)
        res['low_by_contrast'] = binned(asked, LOW_BINS)
        detail['low'] = low

    # Held-out real frames (P2): the overlay cells and the labelled lines.
    if (tier / 'manifest_real.json').exists():
        R = dict(rgb=_Maps(tier, 'real', 'rgb'), squeeze=np.load(tier / 'real_squeeze.npy'),
                 lab=np.load(tier / 'real_lab.npy', mmap_mode='r'),
                 boxes=np.load(tier / 'real_boxes.npy', mmap_mode='r'))
        pos = hit = 0
        shares, detail['real'] = [], []
        for i in range(len(R['rgb'])):
            prot, comp, n = protect('real', i, R['rgb'][i], R['squeeze'][i])
            dropped += n
            count_units('real', comp)
            a, b, lines = real_counts(prot, np.asarray(R['lab'][i]), np.asarray(R['boxes'][i]))
            pos, hit = pos + a, hit + b
            shares += lines
            detail['real'].append([a, b, [round(s, 3) for s in lines]])
        res['real_cell_recall'] = round(100 * hit / max(1, pos), 2)
        res['real_lines'] = len(shares)
        res['real_line_hit'] = round(100 * sum(s >= .8 for s in shares) / max(1, len(shares)), 2)
        res['real_line_missed'] = round(100 * sum(s < .2 for s in shares) / max(1, len(shares)), 2)
    res['units_a_picture'] = {p: [round(float(np.mean(v)), 1), int(max(v))] for p, v in units_n.items()}
    res['unit_cap_pixels'] = dropped
    res['seconds'] = round(time.time() - t0, 1)
    Path(out_json).write_text(json.dumps(res, indent=1), encoding='utf-8')
    Path(out_json).with_suffix('.detail.json').write_text(json.dumps(detail), encoding='utf-8')
    print(json.dumps(res, indent=1))


if __name__ == '__main__':
    if len(sys.argv) in (3, 4) and sys.argv[1] == 'pack':
        pack(Path(sys.argv[2]), *([sys.argv[3:]] if sys.argv[3:] else []))  # pack()'s default: every part
    elif len(sys.argv) == 5 and sys.argv[1] == 'score':
        score(Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]))
    else:
        raise SystemExit(__doc__)
