"""The label gate: invariants of synth2's labels, checked over N training items before any bank is rendered (owner
12-04, after audit 4: "why every time I audit, there is always issue found?" - each finding an audit made by eye
becomes a check that runs every time). Exit 0 when every invariant holds, 1 when one breaks (the items named).

Invariants (the audit that found each):
  pieces     every unit's cells are one 8-connected piece, so the host's links can form it (audit 4 F1)
  oracle     the labels' own cells and links, grouped as the host groups, find every unit: no merge, no split
  outside    no stroke the host keeps (stroke_net >= CUT) lies outside every unit's area (audit 3 S7, audit 4 F7)
  ignored    no stroke ink at the network's size is ignored (audit 4 F3)
  table      no 'yes' text under the size or contrast line
  drawings   no unit holds text of two drawings (the keep-away), and each unit's recorded drawing (unit_drawing,
             evaluate2.py's harmful merges) is the one its text is drawn in
  direction  an element of a drawing with a drawer's direction has that direction (audit 4 F4)
  spans      no element's strokes lie in two units (audit 4 F6)
  edge       no 'yes' text of a piece the picture's edge cut, and no text ignored as one in an item without a piece:
             pieces recounted here from each line's glyph shares (synth2.EDGE_GLYPHS, GLYPH_SHOWN; owner 12-04),
             not read from the drawer's flag (audit 5 F4: that check could not fail)
Reported, not gated: unclaimed ignore within 1.5 h of protected strokes (ignore verdicts by the rules leave some).

    python label_gate.py [--n 600] [--seed 27] [--workers 12] [--out gate.json]
"""
import argparse
import json
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))  # the workers import elements, synth2 (also under python -I)

GATED = ('pieces', 'oracle', 'outside', 'ignored', 'table', 'drawings', 'direction', 'spans', 'edge')


def _recount(shares):
    """Whether a drawing is a piece, counted from its lines' glyph shares apart from synth2.is_piece: a line the
    edge cut (a glyph with ink outside the picture) with fewer than EDGE_GLYPHS glyphs GLYPH_SHOWN inside."""
    import synth2
    for line in shares:
        cut = any(v < 1. for v in line)
        whole = len([v for v in line if v >= synth2.GLYPH_SHOWN])
        if cut and whole < synth2.EDGE_GLYPHS:
            return True
    return False


def check(job):
    seed, ks = job
    import cv2

    import elements as E
    import evaluate2 as V
    import synth2
    ds = synth2.Pictures2(1, seed=seed, split='train')
    cap = {}
    finish, units = synth2.Pictures2._finish2, E.units

    def finish_spy(self, rng, plate, drawn, kind, W, H, *more):
        cap.update(drawn=drawn, W=W, H=H, units=[])
        return finish(self, rng, plate, drawn, kind, W, H, *more)

    def units_spy(parts, groups=(), across=E.ACROSS, **more):
        out = units(parts, groups, across, **more)
        cap['units'].append((parts, out[0]))
        return out
    synth2.Pictures2._finish2 = finish_spy
    E.units = units_spy
    rows = []
    for k in ks:
        it = ds[k]
        bad = {}
        area = it['area']
        cells, _ = E._cells(area)
        bad['pieces'] = sum(cv2.connectedComponents((cells == u).astype(np.uint8), connectivity=8)[0] - 1 > 1
                            for u in range(1, int(area.max()) + 1))
        comp = V.components((it['in_unit'] == 1).astype(np.float32), (it['links'] == 1).astype(np.float32))
        n, found, merged, split, _ = V.unit_scores(area, comp, it['area_join'], it['stroke_net'] >= E.CUT)
        bad['oracle'] = merged + split
        st = it['stroke_net'] >= E.CUT
        bad['outside'] = int((st & (area == 0)).sum())
        bad['ignored'] = int(((it['stroke_net'] > 5) & (it['ignore_net'] > 0)).sum())
        bad['table'] = sum(1 for s in it['stats'] if s[0] == 'yes' and s[4] in ('text', 'scene')
                           and (s[1] < E.YES_H - synth2.BLOCK or s[2] < E.YES_C))
        # drawings and directions: each 'yes' part's drawing by overlap with the drawings' maps on its grid
        parts, ids = cap['units'][0]
        Gw, Gh, _ = synth2._geo(cap['W'], cap['H'])
        maps = []
        for d in cap['drawn']:
            both = d['t']
            for x in (d['mk'], d['pl']):
                if x is not None:
                    both = np.maximum(both, x)
            maps.append(E.area_mean(both, Gw, Gh))
        owner = [int(np.argmax([float((m * (p >= E.INK)).sum()) for m in maps])) for p, _, _ in parts]
        by = {}
        for u, o in zip(ids, owner):
            by.setdefault(u, set()).add(o)
        bad['drawings'] = sum(1 for u, s in by.items() if u and (len(s) > 1 or it['unit_drawing'][u - 1] not in s))
        bad['drawings'] += sum(1 for u in np.unique(area) if u and it['unit_drawing'][u - 1] < 0)
        bad['direction'] = sum(1 for (p, a, h), o in zip(parts, owner) if cap['drawn'][o].get('direction') is not None
                               and abs(((a - cap['drawn'][o]['direction']) + 90) % 180 - 90) > .5)
        pieces = [_recount(d.get('shares') or []) for d in cap['drawn']]
        bad['edge'] = sum(1 for o in owner if pieces[o])
        bad['edge'] += int(not any(pieces) and any(s[6] == 'edge' for s in it['stats']))
        el = it['element_net']
        bad['spans'] = sum(1 for e in range(1, int(el.max()) + 1)
                           if len(set(np.unique(area[(el == e) & st]).tolist()) - {0}) > 1)
        ign = it['ignore_net'] > 0
        boxed = np.zeros_like(ign)
        hs = [s[1] for s in it['stats'] if s[0] == 'yes' and s[4] in ('text', 'scene')]  # not a logo's height
        for v, h, c, u, role, a, why, (x0, y0, x1, y1) in it['stats']:
            if v == 'ignore' or role == 'mark':  # a mark's deep fill is 'ignore' inside its own box
                boxed[y0:y1 + 1, x0:x1 + 1] = True
        tears = 0
        if hs and (ign & ~boxed).any():
            dist = cv2.distanceTransform((~st).astype(np.uint8), cv2.DIST_L2, 3)
            tears = int((ign & ~boxed & (dist <= 1.5 * max(hs))).sum())
        rows.append(dict(k=k, units=n, tears=tears, **{g: int(v) for g, v in bad.items()}))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--n', type=int, default=600)
    ap.add_argument('--seed', type=int, default=27)
    ap.add_argument('--workers', type=int, default=12)
    ap.add_argument('--out', default=None)
    a = ap.parse_args()
    jobs = [(a.seed, list(range(i, a.n, a.workers * 2))) for i in range(a.workers * 2)]
    rows = []
    with ProcessPoolExecutor(a.workers) as ex:
        for r in ex.map(check, jobs):
            rows += r
    rows.sort(key=lambda r: r['k'])
    ok = True
    print(f'label gate: {len(rows)} items, seed {a.seed}, {sum(r["units"] for r in rows)} units')
    for g in GATED:
        hit = [r['k'] for r in rows if r[g]]
        ok &= not hit
        print(f'  {g:9s} {"ok" if not hit else "FAIL"}  {sum(r[g] for r in rows)} in {len(hit)} items {hit[:12]}')
    t = [r for r in rows if r['tears']]
    print(f'  tears     (reported) {sum(r["tears"] for r in rows)} px in {len(t)} items')
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            json.dump(dict(ok=ok, n=len(rows), seed=a.seed, rows=rows), f)
    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
