"""The live test of 2 December 2026: frames the owner dumped from a live Host 3D stream (a short drama in a
browser), with a box around every overlay that must be protected and boxes the score ignores. A box's glyph
pixels are its brighter Otsu class. For a checkpoint:
  per overlay   the share of its glyph pixels protected, and its glyphs (8-connected, 30 px or more) that are
                torn (10% to 90% protected) or missed (under 10%)
  per frame     protected pixels outside every overlay box (grown by 6 px) and ignore box, from the text
                and from the corner logo branch: what the scene would get at the text plane; and the
                protected pixels in each 'scene' box (a star, a flag's characters)
The frames stay outside the repository ($TEXT_MASK_LIVE_TEST: <name>.png and boxes.json).

  prepare: python -I live_test.py --prepare <out-dir> <dump dir>...   (the dumps' text_band.rgba16f as PNG;
           LIVE_FIRST=n numbers them from live<n>, to add frames to a prepared set)
  score:   (the model's switches) python -I live_test.py <checkpoint> [out.json]
"""
import json
import os
import sys
from pathlib import Path

sys.stdout.reconfigure(encoding='utf-8')
sys.path.insert(0, str(Path(__file__).parent))
import numpy as np  # noqa: E402
from PIL import Image  # noqa: E402

# Boxes in the band's pixels (1538x860), half open: (x0, y0, x1, y1).
LAYOUT_A = {'阿': (200, 60, 305, 155), '狸': (200, 175, 310, 310), 'divider': (304, 60, 319, 480),
            'column 狐妖练气九层': (319, 98, 396, 495), 'notice 剧情演绎仅供娱乐': (1325, 8, 1512, 44),
            'logo': (1378, 655, 1480, 755)}
# 'scene': named boxes of things that must NOT be protected; their protected pixels are reported, and counted in
# the frame's false protection. See-through watermarks are text the model is free to protect or leave (owner 12-02,
# after the real-frame round): their boxes lead the ignore lists of live0, live1, live3 and live5. The boxes follow
# apply_labels.py's three-label rule: player buttons are negative (not text); the corner notice is protected where
# it can be read (live2, live3) and ignored where it can barely be seen on the bright sky (live4, live5).
BOXES = {
    'live0': dict(protect=dict(LAYOUT_A, subtitle=(560, 775, 990, 852)),
                  ignore=[(270, 85, 520, 200), (0, 852, 1538, 860)]),
    'live1': dict(protect=dict(LAYOUT_A, subtitle=(600, 775, 945, 852)),
                  ignore=[(270, 85, 520, 200), (0, 852, 1538, 860)]),
    'live2': dict(protect={'subtitle': (300, 775, 1215, 852), 'notice 剧情演绎仅供娱乐': (1325, 8, 1512, 44),
                           'logo': (1378, 655, 1480, 755)},
                  scene={'star dot': (150, 65, 190, 105), 'flag 屠 by the logo': (1290, 660, 1378, 760)},
                  ignore=[(0, 852, 1538, 860)]),
    'live3': dict(protect={'三': (555, 355, 702, 502), '日后': (705, 355, 992, 502),
                           'notice 剧情演绎仅供娱乐': (1325, 8, 1512, 44), 'logo': (1378, 655, 1480, 755)},
                  ignore=[(190, 660, 470, 790), (0, 852, 1538, 860)]),
    # The second live test (12-02 13:15-13:17, model lu27): a vertical brush title on a bright picture, a subtitle
    # over near rock, and a thin title line with full-width brackets in a game-style frame.
    'live4': dict(protect={'狐': (160, 50, 270, 150), '族': (150, 155, 270, 260), '领地': (285, 330, 375, 465),
                           'divider 狐族领地': (266, 150, 282, 462), 'subtitle': (455, 780, 1085, 852),
                           'logo': (1378, 655, 1480, 755)},
                  ignore=[(1325, 0, 1538, 44), (0, 852, 1538, 860)]),
    'live5': dict(protect={'subtitle': (455, 780, 1085, 852), 'logo': (1378, 655, 1480, 755)},
                  ignore=[(60, 150, 320, 270), (1325, 0, 1538, 44), (0, 852, 1538, 860)]),
    'live6': dict(protect={'title 剑骨头(白(可成长)': (420, 575, 1140, 695), 'subtitle': (375, 718, 1165, 775),
                           '第1章': (1368, 786, 1482, 828), 'logo': (1385, 672, 1480, 748),
                           'channel 修仙摆烂王 bilibili': (1205, 25, 1505, 85)},
                  ignore=[(0, 0, 1538, 25), (0, 0, 80, 860), (1480, 0, 1538, 860), (0, 828, 1538, 860)]),
}


def otsu(v):
    h, e = np.histogram(v, 64, (0, 1))
    c = (e[:-1] + e[1:]) / 2
    best, t = -1, .5
    for k in range(1, 64):
        w0, w1 = h[:k].sum(), h[k:].sum()
        if w0 == 0 or w1 == 0:
            continue
        m0, m1 = (h[:k] * c[:k]).sum() / w0, (h[k:] * c[k:]).sum() / w1
        s = w0 * w1 * (m0 - m1) ** 2
        if s > best:
            best, t = s, e[k]
    return t


# Grey glyphs on a picture brighter and more coloured than they are (live4's brush title): all their clearly
# neutral pixels, as the Otsu split of the neutral pixels cuts these glyphs into their edges and their middles.
GREY_ON_BRIGHT = {'狐', '族', '领地', 'divider 狐族领地'}


def glyphs(rgb, box, outlined=False, grey=False):
    """The box's glyph pixels: the brighter Otsu class among its near-neutral pixels (every overlay of these
    frames is white, grey or a grey watermark; the bright scene behind them is coloured). Outlined (the
    subtitles): only within 5 px of their dark outline, so a white dress behind a line is not taken for it.
    Grey: the box's clearly neutral pixels (GREY_ON_BRIGHT)."""
    from scipy.ndimage import binary_dilation as grow
    x0, y0, x1, y1 = box
    c = rgb[y0:y1, x0:x1].astype(np.float32) / 255
    if grey:
        return ((c.max(2) - c.min(2)) < .08) & (c.max(2) > .6)
    lum, neutral = c.max(2), (c.max(2) - c.min(2)) < .16
    g = neutral & (lum > otsu(lum[neutral].ravel() if neutral.any() else lum.ravel()))
    return g & grow(lum < .2, iterations=5) if outlined else g


if len(sys.argv) > 2 and sys.argv[1] == '--prepare':
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    for k, d in enumerate(sys.argv[3:], int(os.environ.get('LIVE_FIRST', '0'))):  # LIVE_FIRST: the first frame's number
        man = json.loads((Path(d) / 'dump_manifest.json').read_text())
        rows = man['subtitle_conditioning']['mask_rows']['count']
        raw = np.fromfile(Path(d) / 'text_band.rgba16f', '<f2')
        band = raw.reshape(rows, raw.size // 4 // rows, 4)[..., :3].astype('f4')
        Image.fromarray((np.clip(band, 0, 1) * 255 + .5).astype('u1')).save(out / f'live{k}.png')
    (out / 'boxes.json').write_text(json.dumps(BOXES, ensure_ascii=False, indent=1), encoding='utf-8')
    print('prepared', len(sys.argv) - 3, 'frames in', out)
    sys.exit(0)

import torch  # noqa: E402
from scipy.ndimage import binary_dilation, label  # noqa: E402

from model import Mask  # noqa: E402

if len(sys.argv) not in (2, 3):
    raise SystemExit(__doc__)
root = Path(os.environ['TEXT_MASK_LIVE_TEST'])
boxes = json.loads((root / 'boxes.json').read_text(encoding='utf-8'))
dev = torch.device('cuda' if torch.cuda.device_count() > 0 else 'cpu')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(sys.argv[1], map_location=dev, weights_only=True)['model'])
res = dict(checkpoint=sys.argv[1], frames={})
tot = dict(glyph_px=0, protected_px=0, glyphs=0, torn=0, missed=0, fp_text=0, fp_logo=0)
for name, spec in boxes.items():
    rgb = np.asarray(Image.open(root / f'{name}.png').convert('RGB'))
    t = torch.from_numpy(rgb.copy()).to(dev)
    with torch.no_grad():
        text_a = m.predict(t, logo='text')[0]
        logo_a = m.predict(t, logo='corners')[0]
    text, logo = text_a >= 38, logo_a >= 38
    prot = text | logo
    H, W = prot.shape
    inside = np.zeros((H, W), bool)
    fr = dict(overlays={})
    for oname, box in spec['protect'].items():
        x0, y0, x1, y1 = box
        g = glyphs(rgb, box, outlined=oname == 'subtitle', grey=oname in GREY_ON_BRIGHT)
        p = prot[y0:y1, x0:x1]
        lab, n = label(g, np.ones((3, 3)))
        torn = missed = count = 0
        for i in range(1, n + 1):
            c = lab == i
            if c.sum() < 30:
                continue
            count += 1
            share = float(p[c].mean())
            torn += .1 <= share <= .9
            missed += share < .1
        fr['overlays'][oname] = dict(glyph_px=int(g.sum()), protected=round(100 * float(p[g].mean()), 1) if g.any() else None,
                                     glyphs=count, torn=int(torn), missed=int(missed))
        for k, v in (('glyph_px', int(g.sum())), ('protected_px', int(p[g].sum())), ('glyphs', count), ('torn', int(torn)), ('missed', int(missed))):
            tot[k] += v
        inside[y0:y1, x0:x1] = True
    inside = binary_dilation(inside, iterations=6)
    for x0, y0, x1, y1 in spec['ignore']:
        inside[y0:y1, x0:x1] = True
    fr['fp_text'], fr['fp_logo'] = int((text & ~inside).sum()), int((logo & ~text & ~inside).sum())
    # a scene box's protected pixels that lie in no overlay box (the faint watermark crosses the column)
    keep = ~np.any([np.pad(np.ones((y1 - y0, x1 - x0), bool), ((y0, H - y1), (x0, W - x1)))
                    for x0, y0, x1, y1 in spec['protect'].values()], 0)
    fr['scene'] = {s: int((prot & keep)[y0:y1, x0:x1].sum()) for s, (x0, y0, x1, y1) in spec.get('scene', {}).items()}
    tot['fp_text'] += fr['fp_text']
    tot['fp_logo'] += fr['fp_logo']
    res['frames'][name] = fr
    print(f'{name}: false protection text {fr["fp_text"]} px, corner logo {fr["fp_logo"]} px; not to protect '
          + ', '.join(f'{s} {v} px' for s, v in fr['scene'].items()))
    for oname, o in fr['overlays'].items():
        print(f'   {oname:24s} {o["protected"]}% of {o["glyph_px"]} px; glyphs {o["glyphs"]}, torn {o["torn"]}, missed {o["missed"]}')
tot['protected_percent'] = round(100 * tot['protected_px'] / max(1, tot['glyph_px']), 1)
res['total'] = tot
print('total', json.dumps(tot))
if len(sys.argv) == 3:
    Path(sys.argv[2]).write_text(json.dumps(res, ensure_ascii=False, indent=1), encoding='utf-8')
