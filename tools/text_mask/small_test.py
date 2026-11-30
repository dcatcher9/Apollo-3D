"""Small captions: how much of their ink is protected, by letter height?  Usage: small_test.py <checkpoint.pt> [out.jpg]

Level captions of fixed letter heights (fill with outline, and plain fill) over caption-free frames
the training never used as such: 1920-wide and 3840-wide bands, short and long lines, Chinese,
English, Japanese.  Each is masked with the band at 960x160, and again with the band at 1920x320
(a trial of the larger input; the model was not trained at that size)."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

from model import Mask  # noqa: E402
from synth import EN_FONTS, JA_FONTS, ZH_FONTS, Bands, font, phrase  # noqa: E402

SIZES = {1920: [14, 18, 24, 32, 48], 3840: [24, 32, 40, 56, 96]}
N = 12
ds = Bands(1, seed=555)
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(sys.argv[1], map_location=dev, weights_only=True)['model'])


def item(W, size, i, long_line, outlined):
    rng = np.random.default_rng([6161, W, size, i, long_line, outlined])
    H = -(-W // 6)
    plate = ds.plate(rng, W, H)
    lang = ['zh', 'en', 'ja'][i % 3]
    fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}[lang])), size)
    s = ''
    while len(s) < (18 if long_line else 5) * (2 if lang == 'en' else 1):
        s += phrase(rng, lang) + (' ' if lang == 'en' else '')
    s = s[:(22 if long_line else 6) * (2 if lang == 'en' else 1)].strip()
    ow = max(1, round(size * .07)) if outlined else 0
    box = fnt.getbbox(s, stroke_width=ow)
    tw, th = box[2] - box[0] + 8, box[3] - box[1] + 8
    if tw >= W - 8:
        return None
    fill, both = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
    ImageDraw.Draw(fill).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255)
    ImageDraw.Draw(both).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255, stroke_width=ow, stroke_fill=255)
    fill, both = np.asarray(fill, np.float32) / 255, np.asarray(both, np.float32) / 255
    x, y = (W - tw) // 2 + int(rng.integers(-40, 41)), int((H - th) * rng.uniform(.55, .95))
    ss = np.s_[y:y + th, x:x + tw]
    before = plate[ss].copy()
    if outlined:
        plate[ss] = plate[ss] * (1 - both[..., None]) + both[..., None] * rng.integers(0, 25, 3)
    plate[ss] = plate[ss] * (1 - fill[..., None]) + fill[..., None] * rng.integers(230, 256, 3)
    seen = np.abs(plate[ss] - before).max(2) > 24  # ink that shows against this background
    alpha = np.zeros((H, W), bool)
    alpha[ss] = (both >= .5) & seen
    near = np.zeros((H, W), bool)
    near[max(0, y - size // 2):y + th + size // 2, max(0, x - size):x + tw + size] = True
    clear = near.copy()
    clear[ss] &= both < .02
    return np.clip(plate, 0, 255).astype(np.uint8), alpha, clear


print('letter height (px) at band width | style | ink protected with the band at 960x160 / at 1920x320 | clear pixels around the line protected (per 1000)')
shown = []
for W, sizes in SIZES.items():
    for size in sizes:
        for outlined in (True, False):
            hit = [0, 0]
            fp = [0, 0]
            tot = clr = n = 0
            for long_line in (False, True):
                for i in range(N):
                    c = item(W, size, i, long_line, outlined)
                    if c is None:
                        continue
                    rgb, ink, clear = c
                    t = torch.from_numpy(rgb).to(dev)
                    for k, scale in enumerate((1, 2)):
                        z = m.predict(t, scale=scale)[0] >= 38
                        hit[k] += int((z & ink).sum())
                        fp[k] += int((z & clear).sum())
                        if k == 0 and i == 1 and long_line and outlined and len(shown) < 10:
                            ys, xs = np.where(ink)
                            y0, y1, x0, x1 = max(0, ys.min() - 8), ys.max() + 9, max(0, xs.min() - 12), min(W, xs.max() + 13)
                            pair = np.concatenate([rgb[y0:y1, x0:x1], np.repeat((z[y0:y1, x0:x1] * 255).astype('u1')[..., None], 3, 2)], 0)
                            shown.append(np.asarray(Image.fromarray(pair).resize((1200, max(8, int(pair.shape[0] * 1200 / pair.shape[1]))))))
                    tot, clr, n = tot + int(ink.sum()), clr + int(clear.sum()), n + 1
            print(f"{size:3d} px at {W} | {'outlined' if outlined else 'plain   '} | {100 * hit[0] / tot:5.1f}% / {100 * hit[1] / tot:5.1f}% | {1000 * fp[0] / clr:5.1f} / {1000 * fp[1] / clr:5.1f}   ({n} lines)")
if len(sys.argv) > 2 and shown:
    Image.fromarray(np.concatenate(shown, 0)).save(sys.argv[2], quality=88)
