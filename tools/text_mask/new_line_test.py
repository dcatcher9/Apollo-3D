"""The host's new-line test on real frame sequences (owner, 2 December 2026: was its threshold measured?). For each
frame of temporal_test.py's cached segments that protects anything, the plane's overlap with the previous frame as
its count pass takes it, both ways: the lower of the share of this frame's protected pixels within a pixel of one
the previous frame protected and the share of the previous frame's within a pixel of one this frame protects (the
matte at the cutoff, 38; the neighbour looked for inside the pixel's 16x16 tile). ONE_WAY=1: the first share
alone (the test before 2 December 2026). Frames are grouped:
  cue change   a caption frame where a cue starts (temporal_test.py's onsets), or the frame after (a start time
               can fall a frame before its drawing), the lower share of the two: the plane should jump
  appears      a cue start after a frame that protected nothing: the plane takes its goal as text appears
  same cue     a caption frame where no cue starts or ends within two frames: the plane should follow
  plain        a frame of a video with no added text (what is protected there is false protection)
Printed: the share's percentiles per group, and for each threshold the share of cue changes it misses (no jump)
and of same-cue and plain frames it makes jump.
Usage: python -I new_line_test.py <cache-dir> [segments.json]
"""
import json
import os
import sys
from pathlib import Path

import numpy as np

CUT = 38


_SAME_TILE = {}


def _same_tile(h, w, dy, dx):
    key = (h, w, dy, dx)
    if key not in _SAME_TILE:
        yy, xx = np.arange(h)[:, None], np.arange(w)[None, :]
        _SAME_TILE[key] = ((yy - dy) // 16 == yy // 16) & ((xx - dx) // 16 == xx // 16)
    return _SAME_TILE[key]


def near_in_tiles(prev):
    """Each pixel within a pixel of one in `prev`, the neighbour looked for inside its 16x16 tile."""
    h, w = prev.shape
    out = prev.copy()
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            if dx == dy == 0:
                continue
            shifted = np.zeros_like(prev)
            ys, yd = (slice(0, h - dy), slice(dy, h)) if dy >= 0 else (slice(-dy, h), slice(0, h + dy))
            xs, xd = (slice(0, w - dx), slice(dx, w)) if dx >= 0 else (slice(-dx, w), slice(0, w + dx))
            shifted[yd, xd] = prev[ys, xs]
            out |= shifted & _same_tile(h, w, dy, dx)  # a neighbour across a tile edge is not seen
    return out


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    groups = {'cue change': [], 'appears': [], 'same cue': [], 'plain': []}
    ends = {}
    if len(sys.argv) > 2:  # cue ends, so 'same cue' leaves out the frames around a cue that goes
        spec = json.loads(Path(sys.argv[2]).read_text(encoding='utf-8'))
        sys.path.insert(0, str(Path(__file__).parent))
        from temporal_test import FPS, SECONDS, srt_cues
        for k, seg in enumerate(spec['caption']):
            ends[k] = {int(np.ceil((b - seg['cue_start']) * FPS)) for a, b, _ in srt_cues(seg['srt'])
                       if 0 < b - seg['cue_start'] < SECONDS}
    for path in sorted(Path(sys.argv[1]).glob('*.npz')):
        d = np.load(path)
        z, ink, onsets = d['z'], d['ink'], set(d['onsets'].tolist())
        caption = ink.size > 0
        k = int(path.stem.split('-')[1])
        shares = [None]
        for t in range(1, len(z)):
            p, prev = z[t] >= CUT, z[t - 1] >= CUT
            if not (p.any() and prev.any()):
                shares.append(None)
                continue
            fwd = float((p & near_in_tiles(prev)).sum() / p.sum())
            back = float((prev & near_in_tiles(p)).sum() / prev.sum())
            shares.append(fwd if os.environ.get('ONE_WAY') == '1' else min(fwd, back))
        for t in range(1, len(z)):
            if not caption:
                if shares[t] is not None:
                    groups['plain'].append(shares[t])
            elif t in onsets:
                # the cue's own first frame or the next (a start time can fall a frame before its drawing);
                # none when the frame before had nothing protected: then the text appears, not a new line
                if shares[t] is None:
                    groups['appears'].append(0.)
                else:
                    groups['cue change'].append(min(x for x in shares[t:t + 2] if x is not None))
            elif shares[t] is not None and not any(abs(t - e) <= 2 or abs(t - o) <= 2
                                                   for e in ends.get(k, ()) for o in onsets):
                groups['same cue'].append(shares[t])
    for name, v in groups.items():
        v = np.array(v)
        if name == 'appears':
            print(f'appears     n={len(v):5d}  (nothing protected the frame before: text that appears, not a new line)')
            continue
        print(f'{name:11s} n={len(v):5d}  p1 {np.percentile(v, 1):.2f}  p5 {np.percentile(v, 5):.2f}  '
              f'p25 {np.percentile(v, 25):.2f}  median {np.median(v):.2f}  p75 {np.percentile(v, 75):.2f}  '
              f'p95 {np.percentile(v, 95):.2f}')
    print('threshold  cue changes missed  same-cue frames jumping  plain frames jumping')
    for th in (.3, .4, .5, .6, .7, .8, .9):
        cc, sc, pl = (np.array(groups[g]) for g in ('cue change', 'same cue', 'plain'))
        print(f'  {th:.1f}        {np.mean(cc >= th):6.1%}               {np.mean(sc < th):6.2%}               '
              f'{np.mean(pl < th):6.2%}')


if __name__ == '__main__':
    main()
