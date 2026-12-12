"""The two outputs of the clean design on fresh synthetic test pictures, scored as evaluate2 scores a net (the
network's picture as the host feeds it, the text output raw and after the host's grouping, a blob = a false piece of
evaluate2.BLOB network pixels or more): N pictures of live, 2d, flat and dense, N/2 of 3d, each domain's pictures
drawn with every picture shape (Pictures2(1, ...)).
  text           letters, inline icons and lone marks, as the labels have them: false ('no' pixels more than 2 px
                 from any ink that are protected, per mille), blob pictures, found
  mix            the domains' figures weighed by the bank's shares (synth2.DOMAIN_SLOTS)
  letters alone  the same with the lone marks left out (their ink and 4 px around 'ignore'), to compare with nets
                 of before the marks joined; lone marks: their own found share
  host rule      a unit the sixth unit plane calls wordless (half its cells) is dropped unless nine tenths of its
                 cells lie in the corners (model2.corner_zone) of the picture inside the black bars found on the
                 picture (host_active), or it lies within BESIDE cells of a unit with letters (Gemini's third
                 review: an icon over a name in the middle of the picture); by domain and for the mix too: historical diagnostic only
  wordless       the plane on the found units' cells: lone marks' cells called wordless, letters' cells called so
  lines          the second output against deco_net: found, false, blob pictures; and what the host keeps when it
                 drops every piece of line that comes nowhere within NEAR network pixels of a unit it kept (whole
                 pieces: a divider runs far past the text it belongs to)
  host mask      what the host protects: the text answer or the line answer (simple.Simple.shown_native; Codex's
                 review of 12-11): false where both outputs say 'no', letters, lone marks and lines found
  sign           the first two nets, picture by picture: on how many each has fewer false text pixels (letters
                 alone, after grouping), and the two-sided sign test's p
Usage: score5.py <N> <name=checkpoint> ..."""
import math
import os
import sys
from pathlib import Path

import cv2
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import elements as E  # noqa: E402
import evaluate2 as V  # noqa: E402
import model2  # noqa: E402
import synth2  # noqa: E402
from model import cap_gpu  # noqa: E402

# Append --host-only to skip the historical text-only forward pass.
HOST_ONLY = '--host-only' in sys.argv[2:]
N = int(sys.argv[1])
if N < 2:
    raise SystemExit('N must be at least 2 to include the 3D domain')
dev = torch.device('cuda')
cap_gpu()
nets = {}
for a in sys.argv[2:]:
    if a == "--host-only":
        continue
    name, ck = a.split('=', 1)
    nets[name] = model2.load(torch.load(ck, map_location=dev, weights_only=True), dev)
SLOTS = list(synth2.DOMAIN_SLOTS)
DOMS = ('live', '3d', '2d', 'flat', 'dense')
COUNT = {d: (N // 2 if d == '3d' else N) for d in DOMS}
synth2.BARE = 0.
CACHE = os.environ.get('SCORE6_PICTURES')  # a folder of score6_gen.py's pictures
NEAR = 48  # network pixels: two glyph heights of 24-pixel text
BESIDE = 6  # cells: a wordless unit this near a unit with letters is kept
KEYS = ('n', 'yes', 'no', 'hit', 'f', 'blob', 'hit_g', 'f_g', 'blob_g', 'l_yes', 'l_no', 'l_hit', 'l_f', 'l_blob',
        'm_yes', 'm_hit', 'h_hit', 'h_f', 'h_blob', 'h_mhit', 'w_mark', 'w_mark_n', 'w_text', 'w_text_n',
        'd_yes', 'd_no', 'd_hit', 'd_f', 'd_blob', 'n_hit', 'n_f', 'n_blob', 'bars_n', 'bars_ok', 'bars_false', 'u_hit', 'u_f', 'u_blob',  # noqa: E501
        'u_no', 'x_hit', 'x_mhit', 'x_dhit', 'x_f', 'x_blob')
res = {n: {d: dict.fromkeys(KEYS, 0) for d in DOMS} for n in nets}
per = {n: {d: [] for d in DOMS} for n in nets}  # each picture's false text pixels after grouping
shapes = set()
by = {n: {} for n in nets}  # the host rule's counts by the network's shape of the picture


def host_active(rgb):
    """(x0, y0, x1, y1) of the picture inside black bars, found on the picture as a host can. A row or column is dark
    when four fifths of its pixels are at most 16 in their brightest channel; the dark runs from the two edges, the
    shorter taken for both sides, from 3% up to 30% of the height or 40% of the width (p2/m/bars.py: 77 of 94 bars
    within 1.5% of the side, bars seen on 7 of 406 pictures without)."""
    v = rgb.max(2) <= 16
    out = []
    for axis, cap in ((0, .4), (1, .3)):  # columns, rows
        dark = v.mean(axis) >= .8
        n = 0 if dark.all() else min(int(np.argmin(dark)), int(np.argmin(dark[::-1])))
        out.append(n if .03 * len(dark) <= n <= cap * len(dark) else 0)
    x, y = out
    return x, y, rgb.shape[1] - x, rgb.shape[0] - y


def big(mask):
    b = V.blobs(mask)
    return bool(len(b) and b.max() >= V.BLOB)


def far(no, ink):
    return no & ~(cv2.dilate(ink.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0)


def plane(x):
    return (x.float().cpu().numpy() if torch.is_tensor(x) else np.asarray(x)) >= .5


def cells_of(x):
    return x.reshape(x.shape[0] // E.CELL, E.CELL, x.shape[1] // E.CELL, E.CELL).any((1, 3))


for di, dom in enumerate(DOMS):
    if not CACHE:
        synth2.DOMAIN_SLOTS = [dom]
        ds = synth2.Pictures2(1, seed=131 + di, split='test')
    for i in range(COUNT[dom]):
        if CACHE:  # drawn before by score6_gen.py, many processes
            with np.load(f'{CACHE}/{dom}_{i:04d}.npz') as z:
                it = {k: z[k] for k in z.files}
            active = tuple(int(v) for v in it.pop('active'))
        else:
            it = ds[i]
            assert ds.domain == dom
            active = tuple(ds.active)
        hh, ww = it['rgb'].shape[:2]
        shapes.add((hh, ww))
        bars = active != (0, 0, ww, hh)
        ty = it['stroke_net'] >= E.CUT
        tn = far((it['stroke_net'] <= 5) & (it['ignore_net'] == 0), (it['stroke_net'] > 5) | (it['ignore_net'] > 0))
        lone = it['lone_net'] > 0
        wide = cv2.dilate(lone.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0
        lty, ltn = ty & ~wide, tn & ~wide
        lone_cells, text_cells = cells_of(lone), cells_of(ty & ~lone)
        dy = it['deco_net'] >= synth2.GRAPHIC
        dig = (it['deco_net'] > 0) | (it['deco_ignore'] > 0)
        dn = far(~dig, dig)
        ax0, ay0, ax1, ay1 = host_active(it['rgb'])
        seen = np.array((ax0, ay0, ax1, ay1))
        gch, gcw = it['in_unit'].shape  # 240x136 for an upright picture
        cx0, cx1 = round(ax0 * gcw / ww), round(ax1 * gcw / ww)
        cy0, cy1 = round(ay0 * gch / hh), round(ay1 * gch / hh)
        zone = np.zeros((gch, gcw), bool)
        zone[cy0:cy1, cx0:cx1] = model2.corner_zone(cy1 - cy0, cx1 - cx0)
        rgb = torch.from_numpy(it['rgb'].copy()).to(dev)
        band = None if HOST_ONLY else torch.from_numpy(np.ascontiguousarray(E.net_picture(it['rgb']))).to(dev)
        for n, m in nets.items():
            q = res[n][dom]
            q['n'] += 1
            q['l_yes'] += int(lty.sum())
            q['m_yes'] += int((ty & lone).sum())
            q['d_yes'] += int(dy.sum())
            un = tn & dn
            q['u_no'] += int(un.sum())
            with torch.no_grad():
                sh = m.shown_native(rgb)
            hp = V._to_net(sh > 0, sh)
            q['x_hit'] += int((hp & lty).sum())
            q['x_mhit'] += int((hp & ty & lone).sum())
            q['x_dhit'] += int((hp & dy).sum())
            q['x_f'] += int((hp & un).sum())
            q['x_blob'] += big(hp & un)
            if HOST_ONLY:
                continue
            with torch.no_grad():
                op, cells = m.predict_native(rgb, band_u8=band, skip=V.SKIP)
            op = np.asarray(op)
            comp = V.components(cells)
            raw = V._to_net(np.ones(op.shape, bool), op)
            grp = V._to_net(V.grouped(op > 0, comp)[0], op)
            q['bars_n'] += int(bars)
            q['bars_ok'] += int(bars and np.abs(seen - np.array(active)).max() <= .015 * max(hh, ww))
            q['bars_false'] += int(not bars and tuple(int(v) for v in seen) != active)
            q['yes'] += int(ty.sum())
            q['no'] += int(tn.sum())
            for p, s in ((raw, ''), (grp, '_g')):
                q['hit' + s] += int((p & ty).sum())
                q['f' + s] += int((p & tn).sum())
                q['blob' + s] += big(p & tn)
            q['l_no'] += int(ltn.sum())
            q['l_hit'] += int((grp & lty).sum())
            q['l_f'] += int((grp & ltn).sum())
            q['l_blob'] += big(grp & ltn)
            q['m_hit'] += int((grp & ty & lone).sum())
            per[n][dom].append(int((grp & ltn).sum()))
            # the host's corner rule on the wordless plane
            w = plane(m.last_wordless)
            on = comp > 0
            q['w_mark'] += int((w & on & lone_cells & ~text_cells).sum())
            q['w_mark_n'] += int((on & lone_cells & ~text_cells).sum())
            q['w_text'] += int((w & on & text_cells & ~lone_cells).sum())
            q['w_text_n'] += int((on & text_cells & ~lone_cells).sum())
            drop = V.host_drop(comp, w, it['rgb'])[0]
            kept = np.where(drop[comp], 0, comp)
            host = V._to_net(V.grouped(op > 0, kept)[0], op)
            q['h_hit'] += int((host & lty).sum())
            q['h_f'] += int((host & tn).sum())
            q['h_blob'] += big(host & tn)
            s_ = by[n].setdefault('%dx%d' % host.shape[::-1], dict.fromkeys(('n', 'no', 'yes', 'hit', 'f', 'blob'), 0))
            for k_, v_ in (('n', 1), ('no', int(tn.sum())), ('yes', int(lty.sum())), ('hit', int((host & lty).sum())),
                           ('f', int((host & tn).sum())), ('blob', big(host & tn))):
                s_[k_] += v_
            q['h_mhit'] += int((host & ty & lone).sum())
            # the lines output, and the host's reading: a line belongs to a unit beside it
            g = plane(m.last_lines)
            q['d_no'] += int(dn.sum())
            q['d_hit'] += int((g & dy).sum())
            q['d_f'] += int((g & dn).sum())
            q['d_blob'] += big(g & dn)
            cells_on = cv2.resize((kept > 0).astype(np.uint8), ty.shape[::-1], interpolation=cv2.INTER_NEAREST)
            near = cv2.dilate(cells_on, np.ones((2 * NEAR + 1, 2 * NEAR + 1), np.uint8)) > 0
            gn, glab = cv2.connectedComponents(g.astype(np.uint8), connectivity=8)
            touch = np.bincount(glab[near], minlength=gn) > 0
            touch[0] = False
            gk = touch[glab]
            q['n_hit'] += int((gk & dy).sum())
            q['n_f'] += int((gk & dn).sum())
            q['n_blob'] += big(gk & dn)
            q['u_hit'] += int(((host | gk) & lty).sum())
            q['u_f'] += int(((host | gk) & un).sum())
            q['u_blob'] += big((host | gk) & un)


def print_host(n, t):
    print('  host mask (text or line), by domain: ' + ', '.join(
        f"{d} false {1000 * res[n][d]['x_f'] / max(1, res[n][d]['u_no']):.2f} blob "
        f"{100 * res[n][d]['x_blob'] / res[n][d]['n']:.1f}% letters {100 * res[n][d]['x_hit'] / max(1, res[n][d]['l_yes']):.1f}% "  # noqa: E501
        f"lone marks {100 * res[n][d]['x_mhit'] / max(1, res[n][d]['m_yes']):.1f}%" for d in DOMS))
    print(f"  host mask (text or line), all pictures: false {1000 * t['x_f'] / max(1, t['u_no']):.2f} per mille, blob "
          f"{100 * t['x_blob'] / t['n']:.1f}%, letters found {100 * t['x_hit'] / max(1, t['l_yes']):.1f}%, lone marks "
          f"found {100 * t['x_mhit'] / max(1, t['m_yes']):.1f}%, lines found {100 * t['x_dhit'] / max(1, t['d_yes']):.1f}%")  # noqa: E501


share = {d: SLOTS.count(d) / len(SLOTS) for d in DOMS}
print(f'{sum(COUNT.values())} pictures of {len(shapes)} shapes, blob = {V.BLOB} network pixels, no bare pictures')
for n in nets:
    print(n)
    if HOST_ONLY:
        print_host(n, {k: sum(res[n][d][k] for d in DOMS) for k in KEYS})
        continue
    mix = dict.fromkeys(('f', 'blob', 'hit', 'f_g', 'blob_g', 'hit_g', 'df', 'dblob', 'dhit', 'hf', 'hblob', 'hhit',
                         'hmark'), 0.)
    rows = []
    for d in DOMS:
        q = res[n][d]
        v = dict(f=1000 * q['f'] / max(1, q['no']), blob=100 * q['blob'] / q['n'], hit=100 * q['hit'] / max(1, q['yes']),  # noqa: E501
                 f_g=1000 * q['f_g'] / max(1, q['no']), blob_g=100 * q['blob_g'] / q['n'],
                 hit_g=100 * q['hit_g'] / max(1, q['yes']), df=1000 * q['d_f'] / max(1, q['d_no']),
                 dblob=100 * q['d_blob'] / q['n'], dhit=100 * q['d_hit'] / max(1, q['d_yes']),
                 hf=1000 * q['h_f'] / max(1, q['no']), hblob=100 * q['h_blob'] / q['n'],
                 hhit=100 * q['h_hit'] / max(1, q['l_yes']), hmark=100 * q['h_mhit'] / max(1, q['m_yes']))
        rows.append(f"  {d:6s} host rule: false {v['hf']:6.2f}  blob {v['hblob']:5.1f}%  letters found {v['hhit']:5.1f}%  "  # noqa: E501
                    f"lone marks found {v['hmark']:5.1f}%")
        for k in mix:
            mix[k] += share[d] * v[k]
        print(f"  {d:6s}{q['n']:4d}  text raw: false {v['f']:6.2f}  blob {v['blob']:5.1f}%  found {v['hit']:5.1f}%   "
              f"grouped: false {v['f_g']:6.2f}  blob {v['blob_g']:5.1f}%  found {v['hit_g']:5.1f}%   lines: false "
              f"{v['df']:6.3f}  blob {v['dblob']:5.1f}%  found {v['dhit']:5.1f}%")
    print(f"  mix         text raw: false {mix['f']:6.2f}  blob {mix['blob']:5.1f}%  found {mix['hit']:5.1f}%   "
          f"grouped: false {mix['f_g']:6.2f}  blob {mix['blob_g']:5.1f}%  found {mix['hit_g']:5.1f}%   lines: false "
          f"{mix['df']:6.3f}  blob {mix['dblob']:5.1f}%  found {mix['dhit']:5.1f}%")
    for row in rows:
        print(row)
    print(f"  mix    host rule: false {mix['hf']:6.2f}  blob {mix['hblob']:5.1f}%  letters found {mix['hhit']:5.1f}%  "
          f"lone marks found {mix['hmark']:5.1f}%")
    t = {k: sum(res[n][d][k] for d in DOMS) for k in KEYS}
    print('  letters alone, grouped, by domain: ' + ', '.join(
        f"{d} false {1000 * res[n][d]['l_f'] / max(1, res[n][d]['l_no']):.2f} blob "
        f"{100 * res[n][d]['l_blob'] / res[n][d]['n']:.1f}% found "
        f"{100 * res[n][d]['l_hit'] / max(1, res[n][d]['l_yes']):.1f}%" for d in DOMS))
    print(f"  letters alone, all pictures: false {1000 * t['l_f'] / max(1, t['l_no']):.2f} per mille, blob "
          f"{100 * t['l_blob'] / t['n']:.1f}%, found {100 * t['l_hit'] / max(1, t['l_yes']):.1f}%;  lone marks found "
          f"{100 * t['m_hit'] / max(1, t['m_yes']):.1f}% of {t['m_yes']}")
    print(f"  host rule: false {1000 * t['h_f'] / max(1, t['no']):.2f} per mille, blob {100 * t['h_blob'] / t['n']:.1f}%, "  # noqa: E501
          f"letters found {100 * t['h_hit'] / max(1, t['l_yes']):.1f}%, lone marks found "
          f"{100 * t['h_mhit'] / max(1, t['m_yes']):.1f}%;  without it: false {1000 * t['f_g'] / max(1, t['no']):.2f}, "
          f"blob {100 * t['blob_g'] / t['n']:.1f}%")
    print(f"  host rule with the lines beside a kept unit: false {1000 * t['u_f'] / max(1, t['u_no']):.2f} per mille, blob "  # noqa: E501
          f"{100 * t['u_blob'] / t['n']:.1f}%, letters found {100 * t['u_hit'] / max(1, t['l_yes']):.1f}%")
    print_host(n, t)
    for k_, s_ in sorted(by[n].items()):
        print(f"  host rule, {k_:9s} {s_['n']:4d} pictures: false {1000 * s_['f'] / max(1, s_['no']):.2f} per mille, blob "  # noqa: E501
              f"{100 * s_['blob'] / s_['n']:.1f}%, letters found {100 * s_['hit'] / max(1, s_['yes']):.1f}%")
    print(f"  wordless plane on the found units' cells: lone marks called wordless "
          f"{100 * t['w_mark'] / max(1, t['w_mark_n']):.1f}% of {t['w_mark_n']}, letters called wordless "
          f"{100 * t['w_text'] / max(1, t['w_text_n']):.1f}% of {t['w_text_n']}")
    print(f"  bars found on the picture {t['bars_ok']} of {t['bars_n']}, seen where there are none {t['bars_false']}")
    print(f"  lines, all pictures: found {100 * t['d_hit'] / max(1, t['d_yes']):.1f}% of {t['d_yes']}, false "
          f"{1000 * t['d_f'] / max(1, t['d_no']):.3f} per mille, blob {100 * t['d_blob'] / t['n']:.1f}%;  within {NEAR} px "  # noqa: E501
          f"of a found unit: found {100 * t['n_hit'] / max(1, t['d_yes']):.1f}%, false "
          f"{1000 * t['n_f'] / max(1, t['d_no']):.3f}, blob {100 * t['n_blob'] / t['n']:.1f}%")
names = list(nets)
if not HOST_ONLY and len(names) >= 2:
    a, b = names[:2]
    print(f'sign test, false text pixels after grouping (letters alone), {a} against {b}:')
    for d in DOMS:
        fa, fb = np.array(per[a][d]), np.array(per[b][d])
        less, more = int((fa < fb).sum()), int((fa > fb).sum())
        k, tot = min(less, more), less + more
        p = min(1., 2 * sum(math.comb(tot, j) for j in range(k + 1)) / 2 ** tot) if tot else 1.
        print(f'  {d:6s} {a} fewer on {less}, {b} fewer on {more}, the same on {len(fa) - tot}; p = {p:.3f}')
