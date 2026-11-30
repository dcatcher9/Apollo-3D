"""HDR and compressed pictures: do the counts hold?  Usage: robust_test.py <checkpoint.pt>

The 52 diagnostic captions are changed before the model sees them, their labels kept:
- as the host shows an HDR desktop to the model: SDR content scaled by the desktop's SDR white
  (1.0 = 80 nits), compressed by luminance / (1 + luminance) and encoded as sRGB
  (include/depth_color.hlsl, DepthHdrScRgbToSrgb);
- JPEG at low quality; and a picture made at half size and enlarged."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import paths  # noqa: E402

LAB = paths.study()

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402
from scipy.ndimage import binary_closing, binary_fill_holes  # noqa: E402

from evaluate import intervals  # noqa: E402
from model import Mask  # noqa: E402

dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(sys.argv[1], map_location=dev, weights_only=True)['model'])


def hdr(white):
    def f(im):
        c = im.astype(np.float32) / 255
        lin = np.where(c <= .04045, c / 12.92, ((c + .055) / 1.055) ** 2.4) * white
        lum = (lin * np.array([.2126, .7152, .0722], np.float32)).sum(2, keepdims=True)
        lin = lin / (1 + lum)
        lin = lin / np.maximum(lin.max(2, keepdims=True), 1.)
        out = np.where(lin <= .0031308, lin * 12.92, 1.055 * np.clip(lin, 0, 1) ** (1 / 2.4) - .055)
        return np.rint(np.clip(out, 0, 1) * 255).astype(np.uint8)
    return f


def jpeg(q):
    def f(im):
        ok, buf = cv2.imencode('.jpg', im[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, q])
        return np.ascontiguousarray(cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1])
    return f


def half(im):
    h, w = im.shape[:2]
    return cv2.resize(cv2.resize(im, (w // 2, h // 2), interpolation=cv2.INTER_AREA), (w, h), interpolation=cv2.INTER_CUBIC)


VARIANTS = [('as it is', lambda im: im), ('HDR, SDR white 80 nits', hdr(1.)), ('HDR, SDR white 200 nits', hdr(2.5)), ('HDR, SDR white 300 nits', hdr(3.75)), ('HDR, SDR white 480 nits', hdr(6.)),
            ('JPEG quality 40', jpeg(40)), ('JPEG quality 20', jpeg(20)), ('JPEG quality 10', jpeg(10)), ('half size, enlarged', half), ('half size, enlarged, JPEG 30', lambda im: jpeg(30)(half(im)))]
rows = []
for ds in ('stroke-field-heldout', 'stroke-jp-heldout', 'stroke-embedded-heldout'):
    p = LAB / ds
    for row in json.loads((p / 'alignment.json').read_text(encoding='utf8')):
        k, t, fd = row['key'], row['time'], p / row['film']
        im = np.asarray(Image.open(fd / f'caption-{t}.png').convert('RGB'))[-320:]
        f = fd / f'glyph-alpha-{t}.png'
        a = np.asarray(Image.open(f if f.exists() else fd / f'authored-alpha-{t}.png'))[-320:]
        fg = a >= 38
        strict = (a < 8) & (binary_fill_holes(fg) | binary_closing(fg, np.ones((1, 43))))
        vis = np.load(p / 'visible' / (k + '.npz'))
        l, r = intervals(a)
        keep = r - l <= 3
        clean = np.asarray(Image.open(fd / f'clean-{t}.png').convert('RGB'))[-320:]
        rows.append((im, vis['visible'], vis['solid'], strict, np.c_[l[keep], r[keep]], clean))
print(f"{'what the model sees':32s} {'visible':>8s} {'solid 200+':>10s} {'gap px':>8s} {'closed':>7s} {'on frames without caption':>26s}")
for name, f in VARIANTS:
    v = vt = s2 = st = gaps = closed = blank = 0
    for im, vis, solid, strict, gp, clean in rows:
        z = m.predict(torch.from_numpy(np.ascontiguousarray(f(im))).to(dev))[0]
        v, vt = v + int((z[vis] >= 38).sum()), vt + int(vis.sum())
        s2, st = s2 + int((z[solid] >= 200).sum()), st + int(solid.sum())
        gaps += int((z[strict] >= 38).sum())
        if len(gp):
            closed += int((np.minimum.reduceat(np.r_[z.ravel(), np.uint8(255)], gp.ravel())[::2] >= 38).sum())
        blank += int((m.predict(torch.from_numpy(np.ascontiguousarray(f(clean))).to(dev))[0] >= 38).sum())
    print(f'{name:32s} {100 * v / vt:7.2f}% {100 * s2 / st:9.2f}% {gaps:8d} {closed:7d} {blank:26d}')
