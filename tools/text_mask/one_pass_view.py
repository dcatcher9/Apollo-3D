"""What a whole-picture model (MASK_GH=544) protects in whole pictures: Dump 3D packages (their
analysed region of source.png) or picture files.

Green: the protection at the cutoff of 38. With MASK_AXES (the candidate) it is the whole protection,
with MASK_LOGO_SEP the corners' logo mask included; without, blue is the logo mask where the text mask
is not, and both are protected (owner, 30 November 2026). Printed per picture: text, logo and their
union in pixels.

Usage: (the model's switches) python -I one_pass_view.py <out-dir> <checkpoint.pt> <dump-dir|picture> [...]
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) < 4:
    raise SystemExit(__doc__)

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw, ImageFont  # noqa: E402

from model import AXES, GH, Mask  # noqa: E402

assert GH != 160, 'set MASK_GH=544'
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
dev = torch.device('cuda')
m = Mask().to(dev).eval()
m.load_state_dict(torch.load(sys.argv[2], map_location=dev, weights_only=True)['model'])
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 28)


def picture(p):
    p = Path(p)
    if p.is_dir():
        meta = dict(ln.split('=', 1) for ln in (p / 'meta.txt').read_text().splitlines() if '=' in ln)
        box = [int(meta[f'depth_input_{k}']) for k in ('left', 'top', 'right', 'bottom')]
        return np.asarray(Image.open(p / 'source.png').convert('RGB').crop(box)), p.name[-2:]
    return np.asarray(Image.open(p).convert('RGB')), p.stem


for arg in sys.argv[3:]:
    im, label = picture(arg)
    with torch.no_grad():
        t = torch.from_numpy(np.ascontiguousarray(im)).to(dev)
        text = m.predict(t)[0] >= 38
        # With MASK_AXES the text mask is the whole protection (logos included).
        logo = np.zeros_like(text) if AXES else m.predict(t, logo=True)[0] >= 38
    show = im.copy()
    show[text] = (show[text] * .3 + np.array([40, 235, 40]) * .7).astype(np.uint8)
    only = logo & ~text
    show[only] = (show[only] * .3 + np.array([60, 120, 255]) * .7).astype(np.uint8)
    h, w = im.shape[:2]
    s = 1100 / max(w, h)
    a = Image.fromarray(im).resize((int(w * s), int(h * s)))
    b = Image.fromarray(show).resize((int(w * s), int(h * s)))
    canvas = Image.new('RGB', (a.width * 2 + 20, a.height + 46), (20, 20, 20))
    canvas.paste(a, (0, 46))
    canvas.paste(b, (a.width + 20, 46))
    ImageDraw.Draw(canvas).text((8, 6), f'{label} {w}x{h}: text {int(text.sum())} px, logo {int(logo.sum())} px, protected {int((text | logo).sum())} px',
                                font=font, fill=(240, 240, 240))
    canvas.save(out / f'{label}.jpg', quality=88)
    print(label, w, h, 'text', int(text.sum()), 'logo', int(logo.sum()), 'union', int((text | logo).sum()))
