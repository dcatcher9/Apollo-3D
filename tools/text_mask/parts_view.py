"""What each part of the mask model says about a picture (owner, 1 December 2026: are the false positives
taken for overlay text?): the ink head (text ink at any angle), the region head (in a level line or a
vertical column: the overlay decision), their product (the text protection before the pixel head) and the
logo (ink in a logo area, corners only), for each checkpoint given, one row per picture.

Usage: (model env) python -I parts_view.py <out.jpg> <picture>[,<picture>...] <ckpt>...
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) < 4:
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
import torch  # noqa: E402
import torch.nn.functional as F  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

import model as M  # noqa: E402

out, pics, ckpts = sys.argv[1], sys.argv[2].split(','), sys.argv[3:]
dev = torch.device('cuda')
rows = []
for ck in ckpts:
    m = M.Mask().to(dev).eval()
    m.load_state_dict(torch.load(ck, map_location=dev, weights_only=True)['model'])
    for p in pics:
        im = np.asarray(Image.open(p).convert('RGB'))
        rgb = (torch.from_numpy(np.ascontiguousarray(im)).to(dev).float() / 255).permute(2, 0, 1)[None]
        with torch.no_grad():
            band = M.to_band(rgb.permute(0, 2, 3, 1), 'area', (M.GH, M.GW))
            raw, level, logo_raw, area = m.coarse.parts(band)
            ink = torch.sigmoid(raw[:, 1])[0]  # hi: the ink's upper bound
            reg = torch.sigmoid(F.interpolate(m.coarse.region(level), scale_factor=4., mode='bilinear', align_corners=False))[0, 0]
            lg = torch.sigmoid(F.interpolate(m.coarse.corners(area[:, :1]), scale_factor=4., mode='bilinear', align_corners=False))[0, 0]
        small = np.asarray(Image.fromarray(im).resize((M.GW, M.GH)))
        views = [small]
        for v in (ink, reg, ink * reg, lg):
            a = (v.clamp(0, 1).cpu().numpy() * 255).astype(np.uint8)
            views.append(np.repeat(a[..., None], 3, 2))
        t = Image.fromarray(np.concatenate(views, 1))
        t.thumbnail((1800, 220))
        c = Image.new('RGB', (1800, 236), (20, 20, 20))
        c.paste(t, (0, 16))
        ImageDraw.Draw(c).text((4, 2), f"{ck.split('claude-')[-1]}  {p.split('/')[-1]}   picture | ink | region (level line/column) | ink x region | logo area",
                               fill=(255, 255, 0))
        rows.append(np.asarray(c))
Image.fromarray(np.concatenate(rows, 0)).save(out, quality=85)
