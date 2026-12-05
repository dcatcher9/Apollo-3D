"""P0 (REDESIGN.md section 4): down to what glyph height and contrast does a checkpoint find level text?
Usage: size_line.py <checkpoint.pt> <out.json>   (a train.py checkpoint, backbone_check.py's probe.pt, or
       train2.py's net.pt: its native pass at the picture's size, after the host's grouping by units)

Level lines of Chinese, English and Japanese over 16:9 film frames at 1920 and 3840 wide, protected with the
host's cutoff (38). Heights and contrast in network pixels and levels (the 960x544 picture); outlined and plain text
are reported apart:
  height    the line's ink height (its rows with ink >= .5) at full size, scaled to the network's 544 rows
  contrast  the 90th percentile over the line's footprint (its net alpha >= elements.INK) of the largest channel
            difference between the picture with the line and without it, both area-scaled to 960x544
Two sweeps:
  size      white text (with and without a dark outline) at network heights 3 to 16
  contrast  plain text 12 network pixels high, its colour the background's mean moved by 3 to 60 levels
Each line counts as found when at least 90% of its ink (alpha >= .5) is protected (element recall), and its ink's
protected share is kept too."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

from elements import INK, area_mean  # noqa: E402
from elements import CUT  # noqa: E402
from model import GH, GW, Mask  # noqa: E402
from synth import EN_FONTS, JA_FONTS, ZH_FONTS, Bands, font, phrase  # noqa: E402

HEIGHTS = [3, 4, 5, 6, 7, 8, 10, 12, 16]
DELTAS = [3, 6, 9, 12, 18, 24, 36, 60]
N = 8  # lines per language, style and size

ds = Bands(1, seed=556)
dev = torch.device('cuda')
ck = torch.load(sys.argv[1], map_location=dev, weights_only=True)
if ck.get('kind') == 'probe':  # backbone_check.py's stroke head on the backbone
    import backbone_check
    m = backbone_check.load(ck, dev)
elif ck.get('kind') == 'net':  # the redesign's model (train2.py)
    import model2
    m = model2.load(ck, dev)
else:
    m = Mask().to(dev).eval()
    m.load_state_dict(ck['model'])


def to_net(x, W, H):  # W, H: the picture's (kept for the call sites' clarity)
    if x.dtype == np.uint8:
        return np.clip(np.rint(area_mean(x)), 0, 255).astype(np.uint8)
    return area_mean(x).astype(x.dtype)


def text_tile(rng, lang, size, outline):
    fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}[lang])), size)
    s = ''
    while len(s) < 8 * (2 if lang == 'en' else 1):
        s += phrase(rng, lang) + (' ' if lang == 'en' else '')
    s = s[:12 * (2 if lang == 'en' else 1)].strip()
    ow = max(1, round(size * .07)) if outline else 0
    box = fnt.getbbox(s, stroke_width=ow)
    tw, th = box[2] - box[0] + 8, box[3] - box[1] + 8
    fill, both = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
    ImageDraw.Draw(fill).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255)
    ImageDraw.Draw(both).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255, stroke_width=ow, stroke_fill=255)
    return np.asarray(fill, np.float32) / 255, np.asarray(both, np.float32) / 255


def item(rng, W, H, lang, net_h, outline, delta):
    """One picture with one level line; (rgb, ink mask, measured height, measured contrast) or None."""
    plate = ds.plate(rng, W, H)
    k = W / GW
    size = max(4, int(round(net_h * k * 1.25)))  # font size; the ink height is measured, not assumed
    fill, both = text_tile(rng, lang, size, outline)
    th, tw = fill.shape
    if tw >= W - 16 or th >= H // 3:
        return None
    x, y = int(rng.integers(8, W - tw - 8)), int(H * rng.uniform(.15, .85))
    y = min(y, H - th - 8)
    ss = np.s_[y:y + th, x:x + tw]
    before = plate.copy()
    if delta is None:
        if outline:
            plate[ss] = plate[ss] * (1 - both[..., None]) + both[..., None] * rng.integers(0, 25, 3)
        plate[ss] = plate[ss] * (1 - fill[..., None]) + fill[..., None] * rng.integers(230, 256, 3)
        a = both
    else:
        mean = before[ss][both > .5].mean(0)
        sign = 1. if mean.mean() < 128 else -1.
        colr = np.clip(mean + sign * delta, 0, 255)
        plate[ss] = plate[ss] * (1 - fill[..., None]) + fill[..., None] * colr
        a = fill
    alpha = np.zeros((H, W), np.float32)
    alpha[ss] = a
    ink = alpha >= .5
    net_a = to_net(alpha, W, H)
    # the ink height at full size, scaled to the network's: area-scaling thins a thin stroke under .5 at 4K, and
    # such a line is kept and measured (the hardest case), its contrast read where any of its ink is (net alpha
    # >= elements.INK)
    rows = np.flatnonzero(alpha.max(1) >= .5)
    foot = net_a >= INK
    if not len(rows) or not foot.any():
        return None
    height = (rows[-1] - rows[0] + 1) * GH / H
    diff = np.abs(to_net(plate, W, H) - to_net(before, W, H)).max(2)
    contrast = float(np.percentile(diff[foot], 90))
    return np.clip(plate, 0, 255).astype(np.uint8), ink, height, contrast


def found(rgb, ink):
    x = torch.from_numpy(rgb).to(dev)
    if isinstance(m, Mask):
        z = m.predict(x)[0] >= CUT
    elif ck.get('kind') == 'net':  # a protected pixel in no unit is not protected (the host's grouping)
        from elements import net_picture
        from evaluate2 import SKIP, components, grouped
        band = torch.from_numpy(net_picture(rgb)).to(dev)  # the rounded picture the bank trains on (audit 6)
        a, cells, links = m.predict_native(x, band_u8=band, skip=SKIP)
        z = grouped(a >= CUT, components(cells, links))[0]
    else:  # the probe predicts at the network's size
        z = cv2.resize(m.predict(x[None])[0], (rgb.shape[1], rgb.shape[0]), interpolation=cv2.INTER_LINEAR) >= CUT
    share = float((z & ink).sum()) / max(1, int(ink.sum()))
    return share >= .9, share


out = {'size': [], 'contrast': []}
for W in (1920, 3840):
    H = W * 9 // 16
    for net_h in HEIGHTS:
        for outline in (True, False):
            for li, lang in enumerate(('zh', 'en', 'ja')):
                for i in range(N):
                    rng = np.random.default_rng([7171, W, net_h, outline, li, i])
                    c = item(rng, W, H, lang, net_h, outline, None)
                    if c is None:
                        continue
                    rgb, ink, height, contrast = c
                    ok, share = found(rgb, ink)
                    out['size'].append(dict(W=W, target=net_h, height=height, contrast=contrast, lang=lang,
                                            outline=outline, found=ok, share=share))
    for delta in DELTAS:
        for li, lang in enumerate(('zh', 'en', 'ja')):
            for i in range(N):
                rng = np.random.default_rng([7272, W, delta, li, i])
                c = item(rng, W, H, lang, 12, False, delta)
                if c is None:
                    continue
                rgb, ink, height, contrast = c
                ok, share = found(rgb, ink)
                out['contrast'].append(dict(W=W, delta=delta, height=height, contrast=contrast, lang=lang,
                                            found=ok, share=share))
Path(sys.argv[2]).write_text(json.dumps(out), encoding='utf-8')


def table(rows, key, bins):
    print(f'{key:>9} | lines | found (>=90% ink) | ink protected')
    for lo, hi in bins:
        r = [x for x in rows if lo <= x[key] < hi]
        if r:
            print(f'{lo:4.0f}-{hi:<4.0f} | {len(r):5d} | {100 * np.mean([x["found"] for x in r]):16.1f}% | '
                  f'{100 * np.mean([x["share"] for x in r]):12.1f}%')


for outline in (True, False):  # outlined and plain text apart: they behave differently at small sizes
    print(f"size sweep, {'outlined' if outline else 'plain'} text, by ink height (network px)")
    table([x for x in out['size'] if x['outline'] == outline], 'height',
          [(h, h + 1) for h in range(2, 12)] + [(12, 16), (16, 40)])
print('contrast sweep (12 px), by measured contrast (levels)')
table(out['contrast'], 'contrast',
      [(0, 4), (4, 6), (6, 9), (9, 12), (12, 15), (15, 18), (18, 24), (24, 36), (36, 60), (60, 256)])
