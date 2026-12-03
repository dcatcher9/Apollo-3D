"""Labelling pictures and ink maps for real-frame labelling (round "real", owner 12-02).

For each frame of real_frames.py's index:
- <frames>/_prelabel/<source>/<stem>.jpg: the frame 1600 wide under a light grid every 5% (numbers every 10% on
  the top and left edges). A labeller draws ROUGH boxes on it in percent; apply_labels.py snaps them to the ink.
- <frames>/_prelabel/ink/<source>/<stem>.png: the model's raw ink (hi >= --cut, every angle, every kind of text) at
  the region's grid (GW x GH / 4), 255 = ink. The ink finds nearly all text; which of it is overlay is the label's.
- <frames>/_prelabel/frames.json: {file: {w, h, gw, gh, region}}; region = the share of ink cells the checkpoint's
  region head already accepts (for later study, not shown to the labeller).
Boxes are not proposed: grouping by touching ink merged subtitles with shirt text and vertical titles with the
subtitle under them, and a merged box cannot be labelled.

Usage: python -I prelabel.py <frames dir> <checkpoint> [--cut .3]
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).parent))
import model as mm  # noqa: E402

WIDTH = 1600


def font(size):
    for name in ('arialbd.ttf', 'arial.ttf'):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default()


def ink_cells(m, rgb, cut, dev):
    t = torch.from_numpy(rgb.copy()).to(dev)
    with torch.no_grad():
        band = mm.to_band((t.float() / 255)[None], 'area', (mm.GH, mm.GW))
        raw, level, _, _ = m.coarse.parts(band)
        gh, gw = level.shape[-2:]
        ink = F.adaptive_max_pool2d(torch.sigmoid(raw[:, 1:2]), (gh, gw))[0, 0] >= cut
        r = m.coarse.region(level)
        if r.shape[-2:] != (gh, gw):
            r = F.interpolate(r, (gh, gw), mode='bilinear', align_corners=False)
        acc = float((r[0, 0] >= 0)[ink].float().mean()) if ink.any() else 0.
    return ink.cpu().numpy(), acc


def grid_picture(rgb, out):
    im = Image.fromarray(rgb)
    im = im.resize((WIDTH, round(im.height * WIDTH / im.width)), Image.LANCZOS).convert('RGBA')
    lay = Image.new('RGBA', im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(lay)
    f = font(13)
    for i in range(1, 20):
        x, y = im.width * i // 20, im.height * i // 20
        a = 110 if i % 2 == 0 else 55
        d.line((x, 0, x, im.height), fill=(255, 255, 255, a), width=1)
        d.line((0, y, im.width, y), fill=(255, 255, 255, a), width=1)
        if i % 2 == 0:
            d.text((x + 2, 1), f'{i * 5}', fill=(255, 255, 0, 255), font=f, stroke_width=2, stroke_fill=(0, 0, 0, 255))
            d.text((2, y + 1), f'{i * 5}', fill=(255, 255, 0, 255), font=f, stroke_width=2, stroke_fill=(0, 0, 0, 255))
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.alpha_composite(im, lay).convert('RGB').save(out, quality=88)


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument('frames', type=Path)
    ap.add_argument('checkpoint')
    ap.add_argument('--cut', type=float, default=.3)
    args = ap.parse_args()
    dev = torch.device('cuda')
    m = mm.Mask().to(dev).eval()
    m.load_state_dict(torch.load(args.checkpoint, map_location=dev, weights_only=True)['model'])
    index = json.loads((args.frames / 'index.json').read_text(encoding='utf-8'))
    root = args.frames / '_prelabel'
    out_path = root / 'frames.json'
    done = json.loads(out_path.read_text(encoding='utf-8')) if out_path.exists() else {}
    for e in index:
        if e['file'] in done:
            continue
        rgb = np.asarray(Image.open(args.frames / e['file']).convert('RGB'))
        ink, acc = ink_cells(m, rgb, args.cut, dev)
        p = root / 'ink' / e['file']
        p.parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray((ink * 255).astype(np.uint8)).save(p)
        grid_picture(rgb, root / Path(e['file']).with_suffix('.jpg'))
        done[e['file']] = dict(w=rgb.shape[1], h=rgb.shape[0], gw=ink.shape[1], gh=ink.shape[0], region=round(acc, 3))
    root.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(done, ensure_ascii=False, indent=1), encoding='utf-8')
    print(f'{len(done)} frames -> {root}')


if __name__ == '__main__':
    sys.exit(main())
