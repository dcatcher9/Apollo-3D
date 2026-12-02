"""How much of a line of text is protected as it is turned from level to steep?

Usage: tilt_test.py [--shape=4:3|1:1|9:16] <checkpoint.pt> [more checkpoints]
The same caption-like lines (light fill, dark outline, 1920-wide band) are drawn at each angle
over caption-free frames; the share of their ink at or above the cutoff of 38 is printed.
With --shape the band is that of a narrower picture as the host reads it (its bottom 8/27, which the
network reads stretched to 6:1), and the angles are those of the lines in the picture.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

from model import Mask  # noqa: E402
from synth import EN_FONTS, JA_FONTS, ZH_FONTS, Bands, font, phrase  # noqa: E402

ANGLES = [0, 2, 4, 6, 8, 12, 20, 35, 50]
N = 36
SHAPES = {'16:9': (1920, 320), '4:3': (1440, 320), '1:1': (1080, 320), '9:16': (1080, 569),
          # Whole pictures, for a model that reads the whole picture (MASK_GH=544).
          'whole-16:9': (1920, 1080), 'whole-9:16': (1080, 1920)}
shape = next((a.split('=', 1)[1] for a in sys.argv[1:] if a.startswith('--shape=')), '16:9')
checkpoints = [a for a in sys.argv[1:] if not a.startswith('--')]
W, H = SHAPES[shape]
ds = Bands(1, seed=777)
dev = torch.device('cuda')


def item(i, angle):
    rng = np.random.default_rng([4242, i])
    plate = ds.plate(rng, W, H)
    lang = ['zh', 'en', 'ja'][i % 3]
    rows = max(-(-W // 6), -(-8 * H // 27)) if shape.startswith('whole') else H  # letters as big as in the host's band
    size = int(rows * rng.uniform(.11, .19))
    fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}[lang])), size)
    s = phrase(rng, lang)[:14 if W >= 1920 else 9]
    ow = max(1, int(size * rng.uniform(.04, .09)))
    box = fnt.getbbox(s, stroke_width=ow)
    tw, th = box[2] - box[0] + 8, box[3] - box[1] + 8
    fill, both = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
    ImageDraw.Draw(fill).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255)
    ImageDraw.Draw(both).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255, stroke_width=ow, stroke_fill=255)
    sign = 1 if i % 2 else -1
    fill = np.asarray(fill.rotate(sign * angle, expand=True, resample=Image.Resampling.BICUBIC), np.float32) / 255
    both = np.asarray(both.rotate(sign * angle, expand=True, resample=Image.Resampling.BICUBIC), np.float32) / 255
    th, tw = both.shape
    if tw >= W or th >= H:
        return None
    x, y = (W - tw) // 2 + int(rng.integers(-60, 61)), int((H - th) * rng.uniform(.4, 1.))
    ss = np.s_[y:y + th, x:x + tw]
    plate[ss] = plate[ss] * (1 - both[..., None]) + both[..., None] * rng.integers(0, 30, 3)
    plate[ss] = plate[ss] * (1 - fill[..., None]) + fill[..., None] * rng.integers(225, 256, 3)
    alpha = np.zeros((H, W), np.float32)
    alpha[ss] = both
    return np.clip(plate, 0, 255).astype(np.uint8), alpha


cases = {a: [c for c in (item(i, a) for i in range(N)) if c is not None] for a in ANGLES}
print(f'{shape} picture, angle in the picture')
print('angle        ' + ''.join(f'{a:>7d}' for a in ANGLES))
for c in checkpoints:
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(c, map_location=dev, weights_only=True)['model'])
    row = []
    for a in ANGLES:
        hit = tot = 0
        for rgb, alpha in cases[a]:
            z = m.predict(torch.from_numpy(rgb).to(dev))[0]
            ink = alpha >= .5
            hit += int((z[ink] >= 38).sum())
            tot += int(ink.sum())
        row.append(100 * hit / max(1, tot))
    print(f'{Path(c).parent.name:12s} ' + ''.join(f'{v:6.1f}%' for v in row))
