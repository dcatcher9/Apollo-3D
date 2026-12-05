"""The redesign's evaluation harness (REDESIGN.md section 6), quick tier: the numbers are the losses' targets,
counted per element, per unit and per picture at the host's cut, after the host's grouping rule.

  pack <out> [free|synth]
                   freezes the tier (or one part) into memory-mapped arrays at the network's size (960x544):
                   free.*   the text-free pictures (a manifest of groups, minus the re-check's exclusions and
                            repeats: a picture whose _look() is within REPEAT of an earlier one's counts once;
                            each repeat left out is written to free_repeats.json)
                   synth.*  SYNTH_N synthetic test pictures (synth2.Pictures2, seed SYNTH_SEED) and their labels
  score <tier> <checkpoint> <out.json>
                   runs the checkpoint on the GPU over the packed tier and writes one JSON. The checkpoint
                   'oracle' scores the labels themselves, a check of the harness (all found, no false blobs).

Metrics (cut CUT/255 on the stroke opacity):
  blob share       per text-free group: the share of pictures with a false blob (8-connected protected pixels) of
                   BLOB or more pixels at the network's size (500 at 1080p). The synthetic pictures' false blobs
                   count the pixels that are no stroke and at least 2 px from any ink, ignored ink included.
  element recall   the share of 'yes' elements with at least 90% of their stroke pixels (target >= CUT) protected
  unit recall      the share of units found as exactly one predicted component: one component holds at least 90%
                   of the unit's ink cells (the cells holding its strokes; owner 12-04: not its box) and no ink
                   cells of another drawing's unit (beyond a SLACK share of them); units of its own drawing in the
                   component are a harmless merge and the unit is found all the same (owner 12-04)
  merge, split     the share of units whose component holds another unit's ink cells / whose ink cells lie over two
                   or more components (each with at least a SLACK share of them)
  merge harmful,   the merges split by drawing (owner 12-04): harmful when the component holds a unit of another
  harmless         drawing (its text can stand at another depth, and the host gives a unit one plane), harmless when
                   all the units it holds are of one drawing (a menu's rows, a table's columns)
  ignore share     ignored text pixels over the text pixels (target or ignored text): the limit's measure
                   (REDESIGN.md sections 4 and 9; flagged past IGNORE_LIMIT); the ignored icons' and plates' pixels
                   are reported apart, each over itself and the text
A model without unit outputs (today's lu27) is scored on strokes alone; with them, a protected pixel counts only
when its cell, or one of its 3x3 neighbour cells, is in a predicted unit (section 8).

The text-free manifest (TEXT_MASK_EVAL_FREE, a JSON {group: [files]}) and the exclusions of the re-check
(TEXT_MASK_EVAL_EXCLUDE, a JSON [files], optional) are outside the repository, and so is the packed tier (the
pack and score commands' argument).
"""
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
# pack_free: a picture repeats an earlier one when no pixel of their 48x27 thumbnails differs by REPEAT grey levels or
# more (a re-encode stays under 10; a moved object or one more stroke, even on a blank page, goes over 30)
REPEAT = 12.
# Test groups also reported together, for groups too small to decide on alone (audit 2 D5).
COMBINED = {'live films all': ('live films', 'live films 2')}
# The ignore limit (owner 12-03): ignored text pixels at most this share of the text pixels asked or ignored.
IGNORE_LIMIT = 6.


def _picture(path):
    """(the network's picture of a file, its squeeze: (GH / H) / (GW / W) of the file's size, as the host's)."""
    im = cv2.imdecode(np.fromfile(str(path), np.uint8), cv2.IMREAD_COLOR)
    if im is None:
        raise SystemExit(f'cannot read {path}')
    H, W = im.shape[:2]
    return E.net_picture(im[..., ::-1]), (GH / H) / (GW / W)


def _look(pic):
    """A 48x27 thumbnail (area mean, grey levels) to compare pictures by."""
    return cv2.resize(pic.mean(2).astype(np.float32), (48, 27), interpolation=cv2.INTER_AREA)


def _memmap(path, dtype, shape):
    return np.lib.format.open_memmap(str(path), mode='w+', dtype=dtype, shape=shape)


def pack(out, parts=('free', 'synth')):
    out.mkdir(parents=True, exist_ok=True)
    if 'free' in parts:
        pack_free(out)
    if 'synth' in parts:
        pack_synth(out)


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
            look = _look(_picture(f)[0])
            if looks:
                d = np.abs(np.stack(looks) - look).max((1, 2))
                k = int(d.argmin())
                if d[k] < REPEAT:
                    repeats.append(dict(group=g, file=f, same_as=rows[k][1], levels=round(float(d[k]), 2)))
                    continue
            rows.append((g, f))
            looks.append(look)
    rgb = _memmap(out / 'free_rgb.npy', np.uint8, (len(rows), GH, GW, 3))
    squeeze = np.ones(len(rows), np.float32)
    for k, (_, f) in enumerate(rows):  # second pass: write them
        rgb[k], squeeze[k] = _picture(f)
    rgb.flush()
    np.save(out / 'free_squeeze.npy', squeeze)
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
    import bank
    import synth2
    (out / 'manifest_synth.json').unlink(missing_ok=True)  # written last: an interrupted pack has none
    ds = synth2.Pictures2(1, seed=SYNTH_SEED, split='test')
    setup = bank.setup('test', 'evaluate2.py')
    n = SYNTH_N
    arrays = dict(rgb=(np.uint8, (n, GH, GW, 3)), stroke=(np.uint8, (n, GH, GW)), ignore=(np.uint8, (n, GH, GW)),
                  element=(np.int16, (n, GH, GW)), icon=(np.uint8, (n, GH, GW)), plate=(np.uint8, (n, GH, GW)),
                  area=(np.int16, (n, GH, GW)), area_join=(np.int16, (n, GH, GW)), squeeze=(np.float32, (n,)),
                  in_unit=(np.uint8, (n, CH, CW)), links=(np.uint8, (n, 4, CH, CW)))
    mm = {k: _memmap(out / f'synth_{k}.npy', d, s) for k, (d, s) in arrays.items()}
    meta = []
    t0 = time.time()
    for i in range(n):
        it = ds[i]
        mm['rgb'][i] = E.net_picture(it['rgb'])
        mm['stroke'][i] = it['stroke_net']
        mm['ignore'][i] = it['ignore_net']
        mm['element'][i] = it['element_net']
        mm['icon'][i] = it['icon_net']
        mm['plate'][i] = it['plate_net']
        mm['area'][i] = it['area']
        mm['area_join'][i] = it['area_join']
        mm['squeeze'][i] = it['squeeze']
        mm['in_unit'][i] = it['in_unit']
        mm['links'][i] = it['links']
        meta.append(dict(kind=it['kind'], size=list(it['rgb'].shape[:2]), stats=it['stats'],
                         unit_drawing=it['unit_drawing']))
    for m in mm.values():
        m.flush()
    (out / 'synth.json').write_text(json.dumps(dict(seed=SYNTH_SEED, pictures=meta)), encoding='utf-8')
    (out / 'manifest_synth.json').write_text(json.dumps(dict(  # what packed it (audit 2 E2); exp.py's tier key reads it
        setup, seed=SYNTH_SEED, n=SYNTH_N), indent=1), encoding='utf-8')
    print(f'synth: {n} pictures in {time.time() - t0:.0f} s')


# ---------------------------------------------------------------------------------------------------------------
# Models: predict(rgb uint8 Bx544x960x3 tensor on the GPU, part, start, squeeze: the B pictures' squeeze) ->
# dict(stroke=uint8 BxGHxGW numpy,
# cells=float BxCHxCW or None, links=float Bx4xCHxCW or None); part ('free' or 'synth') and start (the batch's
# first picture) only for the oracle.

def load(checkpoint, tier):
    import torch
    if str(checkpoint) == 'oracle':  # the labels themselves: checks the harness (100% found, no blobs)
        S = {k: np.load(tier / f'synth_{k}.npy', mmap_mode='r') for k in ('stroke', 'in_unit', 'links')}

        def oracle(rgb, part, start, squeeze):
            n = len(rgb)
            if part == 'free':
                z = np.zeros((n, GH, GW), np.uint8)
                return dict(stroke=z, cells=np.ones((n, CH, CW), np.float32), links=np.zeros((n, 4, CH, CW)))
            s = slice(start, start + n)
            return dict(stroke=np.asarray(S['stroke'][s]), cells=(np.asarray(S['in_unit'][s]) == 1).astype(np.float32),
                        links=(np.asarray(S['links'][s]) == 1).astype(np.float32))
        return oracle
    dev = torch.device('cuda')
    from model import cap_gpu
    cap_gpu()
    state = torch.load(checkpoint, map_location=dev, weights_only=True)
    kind = state.get('kind', 'mask')
    if kind == 'mask':  # today's whole-picture model (lu27 and its rounds): strokes only
        from model import Mask
        m = Mask().to(dev).eval()
        m.load_state_dict(state['model'])

        def predict(rgb, part, start, squeeze):
            return dict(stroke=np.stack([m.predict(rgb[b])[0] for b in range(len(rgb))]), cells=None, links=None)
        return predict
    if kind == 'probe':  # backbone_check.py's stroke head on the backbone: strokes only
        import backbone_check
        m = backbone_check.load(state, dev)

        def probe(rgb, part, start, squeeze):
            return dict(stroke=m.predict(rgb), cells=None, links=None)
        return probe
    if kind == 'net':  # the redesign's model (model2.Net, train2.py): strokes by the native pass at the network's
        import model2  # size, and the cells and links the host groups by
        m = model2.load(state, dev)

        def net(rgb, part, start, squeeze):
            # one picture at a time: the head runs per pixel
            out = [m.predict(rgb[b:b + 1], squeeze[b:b + 1]) for b in range(len(rgb))]
            return dict(stroke=np.concatenate([o[0] for o in out]), cells=np.concatenate([o[1] for o in out]),
                        links=np.concatenate([o[2] for o in out]))
        return net
    raise SystemExit(f'{checkpoint}: unknown model kind {kind}')


# ---------------------------------------------------------------------------------------------------------------
# Metrics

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
    lab = lab.reshape(CH, CW) + 1
    return np.where(on, lab, 0)


def pixel_units(comp):
    """A pixel's unit at the network's size: its cell's, else the first of its 3x3 neighbour cells' in one."""
    best = comp.copy()
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            sh = np.zeros_like(comp)
            sh[max(0, dy):CH + min(0, dy), max(0, dx):CW + min(0, dx)] = \
                comp[max(0, -dy):CH - max(0, dy), max(0, -dx):CW - max(0, dx)]
            best = np.where(best == 0, sh, best)
    return np.repeat(np.repeat(best, E.CELL, 0), E.CELL, 1)


def _cell_units(area):
    """Each cell's unit (the most frequent nonzero unit of its pixels, 0 for none)."""
    cells = area.reshape(CH, E.CELL, CW, E.CELL).transpose(0, 2, 1, 3).reshape(CH, CW, -1)
    tu = np.zeros((CH, CW), np.int32)
    for y, x in zip(*np.nonzero(cells.max(2) > 0)):
        v = cells[y, x]
        tu[y, x] = np.bincount(v[v > 0]).argmax()
    return tu


def unit_scores(true_area, comp, joined=None, ink=None, drawing=None):
    """(units, found, merged, split) of one picture: true_area the units at the network's size, comp the
    predicted components at the cells. joined: the same units with lines up to elements.APART apart joined
    (audit 3 D1): two units one there are not counted as merged (the labels do not ask). ink: the stroke target at
    the network's size (>= CUT); given, a unit is judged on the cells that hold its strokes, not its whole area:
    the unit only names the plane its strokes take, so the empty corners of its box ask nothing (owner 12-04: the
    predicted groups covered the glyphs and rounded off the box, 68% found by the box, 82% by the ink). drawing:
    each unit's drawing (synth2's unit_drawing); a merge is harmful when it holds a unit of another drawing, whose text
    can stand at another depth, and harmless within one drawing (owner 12-04). Without it every merge is harmful.
    A unit in a harmless merge is found: it takes its drawing's plane all the same (owner 12-04).
    Returns (units, found, merged, split, harmful)."""
    tu = _cell_units(true_area)
    tj = _cell_units(joined) if joined is not None else None
    if ink is not None:
        held = ink.reshape(CH, E.CELL, CW, E.CELL).any((1, 3))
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
    import torch
    predict = load(checkpoint, tier)
    t0 = time.time()
    res = dict(checkpoint=str(checkpoint), cut=CUT, blob=BLOB)

    def batches(rgb, part, squeeze, step=8):
        for s in range(0, len(rgb), step):
            yield s, predict(torch.from_numpy(np.ascontiguousarray(rgb[s:s + step])).cuda(), part, s,
                             np.asarray(squeeze[s:s + step]))

    # Text-free pictures: blob share per group.
    rows = json.loads((tier / 'free.json').read_text(encoding='utf-8'))
    rgb = np.load(tier / 'free_rgb.npy', mmap_mode='r')
    if not (tier / 'free_squeeze.npy').exists():
        raise SystemExit(f'{tier}: the text-free part has no squeeze (packed before 12-04): pack it again')
    big = np.zeros(len(rows), bool)
    for s, p in batches(rgb, 'free', np.load(tier / 'free_squeeze.npy')):
        for b in range(len(p['stroke'])):
            prot = p['stroke'][b] >= CUT
            if p['cells'] is not None:
                prot &= pixel_units(components(p['cells'][b], p['links'][b])) > 0
            sz = blobs(prot)
            big[s + b] = bool(len(sz) and sz.max() >= BLOB)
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
    S = {k: np.load(tier / f'synth_{k}.npy', mmap_mode='r') for k in need}
    meta = json.loads((tier / 'synth.json').read_text(encoding='utf-8'))['pictures']
    el_n = el_found = 0
    un = dict(units=0, found=0, merged=0, split=0, harmful=0)
    drawn = all('unit_drawing' in m for m in meta)  # tiers packed before 12-04 lack it
    syn_big = []
    ig_px = icon_px = plate_px = asked_px = 0
    for s, p in batches(S['rgb'], 'synth', S['squeeze']):
        for b in range(len(p['stroke'])):
            i = s + b
            prot = p['stroke'][b] >= CUT
            if p['cells'] is not None:
                comp = components(p['cells'][b], p['links'][b])
                prot &= pixel_units(comp) > 0
                got = unit_scores(np.asarray(S['area'][i]), comp, np.asarray(S['area_join'][i]),
                                  np.asarray(S['stroke'][i]) >= CUT, meta[i].get('unit_drawing'))
                for k, v in zip(('units', 'found', 'merged', 'split', 'harmful'), got):
                    un[k] += v
            target = np.asarray(S['stroke'][i]) >= CUT
            el = np.asarray(S['element'][i])
            ids = el[target]
            if len(ids):
                tot = np.bincount(ids, minlength=el.max() + 1)
                hit = np.bincount(ids[prot[target]], minlength=el.max() + 1)
                ok = tot[1:] > 0
                el_n += int(ok.sum())
                el_found += int((hit[1:][ok] >= ELEMENT_COVER * tot[1:][ok]).sum())
            ign = np.asarray(S['ignore'][i]) > 0
            ink = (np.asarray(S['stroke'][i]) > 5) | ign  # ignored ink is not background (as train2's margin)
            near = cv2.dilate(ink.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
            false = prot & ~near
            sz = blobs(false)
            syn_big.append(bool(len(sz) and sz.max() >= BLOB))
            icon = ign & (np.asarray(S['icon'][i]) > 0)
            plate = ign & ~icon & (np.asarray(S['plate'][i]) > 0)
            text_ig = ign & ~icon & ~plate
            ig_px += int(text_ig.sum())
            icon_px += int(icon.sum())
            plate_px += int(plate.sum())
            asked_px += int(text_ig.sum() + target.sum())
    res['element_recall'] = round(100 * el_found / max(1, el_n), 2)
    res['elements'] = el_n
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
    res['seconds'] = round(time.time() - t0, 1)
    Path(out_json).write_text(json.dumps(res, indent=1), encoding='utf-8')
    print(json.dumps(res, indent=1))


if __name__ == '__main__':
    if len(sys.argv) in (3, 4) and sys.argv[1] == 'pack':
        pack(Path(sys.argv[2]), sys.argv[3:] or ('free', 'synth'))
    elif len(sys.argv) == 5 and sys.argv[1] == 'score':
        score(Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]))
    else:
        raise SystemExit(__doc__)
