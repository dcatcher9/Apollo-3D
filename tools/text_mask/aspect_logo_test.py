"""Corner logos in pictures of other aspect ratios: does the mask still keep them out of the text
mask when it reads a narrower picture's taller band, stretched to its 6:1 input?
Usage: aspect_logo_test.py <checkpoint> [more checkpoints] [--sheet sheet.jpg]
(needs TEXT_MASK_STUDY and TEXT_MASK_WORK)

The network learned logos as marks near a corner of the band it reads and keeps them out of the
text mask. For each picture the generator of the training (synth.logo) puts a logo near a corner
of the band the host reads (aspect_test.py), or the same kind of mark away from the corners (a
graphic of the scene). Reported: the share of a logo's pixels in the logo mask and in the text
mask, and of a scene mark's pixels in the text mask and in the logo mask.
"""
import argparse
import json
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402

import paths  # noqa: E402
import synth  # noqa: E402
from model import Mask  # noqa: E402

CUT = 38
N = 120
PICTURES = [('16:9', 1920, 1080), ('4:3', 1440, 1080), ('1:1', 1080, 1080), ('9:16', 1080, 1920)]

dev = torch.device('cuda')
plates = sorted((paths.work() / 'plates').glob('*.jpg'))
gone = set(json.loads(paths.PLATES_WITH_TEXT.read_text())['drop']) if paths.PLATES_WITH_TEXT.exists() else set()
plates = [p for p in plates if p.name not in gone]


def rows(W, H):
    return min(H, max(math.ceil(W / 6), math.ceil(8 * H / 27)))


def picture(rng, W, H):
    im = cv2.cvtColor(cv2.imread(str(plates[int(rng.integers(len(plates)))])), cv2.COLOR_BGR2RGB)
    fh, fw = im.shape[:2]
    cw, ch = (int(round(fh * W / H)), fh) if fw * H > fh * W else (fw, int(round(fw * H / W)))
    x0, y0 = int(rng.integers(0, fw - cw + 1)), int(rng.integers(0, fh - ch + 1))
    crop = im[y0:y0 + ch, x0:x0 + cw]
    return cv2.resize(crop, (W, H), interpolation=cv2.INTER_AREA if cw > W else cv2.INTER_CUBIC).astype(np.float32)


@torch.no_grad()
def run(checkpoint, shown):
    model = Mask().to(dev).eval()
    model.load_state_dict(torch.load(checkpoint, map_location=dev, weights_only=True)['model'])
    print(f'# {checkpoint}')
    print('picture | corner logos: pixels in the logo mask / in the text mask, whole in the logo mask | scene marks: pixels in the text mask / in the logo mask')
    for name, W, H in PICTURES:
        h = rows(W, H)
        s = dict(hit=0, leak=0, tot=0, whole=0, n=0, s_text=0, s_logo=0, s_tot=0)
        for i in range(N):
            for place in ('corner', 'scene'):
                rng = np.random.default_rng([9393, W, H, i, place == 'corner'])
                band = picture(rng, W, H)[H - h:].copy()
                before = band.copy()
                if place == 'corner':
                    alpha, shape = np.zeros((h, W), np.float32), np.zeros((h, W), np.float32)
                    synth.logo(rng, W, h, band, alpha, shape)
                    ink = synth.visible(shape, band, before, max(1, round(W / 960))) >= .5
                else:
                    synth.logo(rng, W, h, band, None)
                    ink = np.abs(band - before).max(2) > 8
                if ink.sum() < 50:
                    continue
                rgb = np.clip(band, 0, 255).astype(np.uint8)
                t = torch.from_numpy(np.ascontiguousarray(rgb)).to(dev)
                text, mark = model.predict(t)[0] >= CUT, model.predict(t, logo=True)[0] >= CUT
                if place == 'corner':
                    got = int((mark & ink).sum())
                    s['hit'] += got
                    s['leak'] += int((text & ink).sum())
                    s['tot'] += int(ink.sum())
                    s['whole'] += got >= .9 * ink.sum()
                    s['n'] += 1
                    if shown is not None and len(shown) < 12 and i % 15 == 0:
                        ys, xs = np.where(ink)
                        y0, y1, x0, x1 = max(0, ys.min() - 20), min(h, ys.max() + 21), max(0, xs.min() - 30), min(W, xs.max() + 31)
                        o = (rgb[y0:y1, x0:x1] * .4).astype('u1')
                        o[mark[y0:y1, x0:x1]] = (60, 220, 60)
                        o[text[y0:y1, x0:x1]] = (255, 60, 60)
                        pair = np.concatenate([rgb[y0:y1, x0:x1], o], 1)
                        sc = 110 / pair.shape[0]
                        shown.append(np.asarray(Image.fromarray(pair).resize((max(1, int(pair.shape[1] * sc)), 110))))
                else:
                    s['s_text'] += int((text & ink).sum())
                    s['s_logo'] += int((mark & ink).sum())
                    s['s_tot'] += int(ink.sum())
        print(f"{name:5s} | {100 * s['hit'] / max(1, s['tot']):5.1f}% / {100 * s['leak'] / max(1, s['tot']):5.1f}%, "
              f"{s['whole']} of {s['n']} | {100 * s['s_text'] / max(1, s['s_tot']):5.1f}% / {100 * s['s_logo'] / max(1, s['s_tot']):5.1f}%")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('checkpoints', nargs='+', type=Path)
    ap.add_argument('--sheet', type=Path)
    args = ap.parse_args()
    for checkpoint in args.checkpoints:
        shown = [] if args.sheet and checkpoint == args.checkpoints[-1] else None
        run(checkpoint, shown)
        if shown:
            width = max(p.shape[1] for p in shown)
            padded = [np.pad(p, ((0, 4), (0, width - p.shape[1]), (0, 0))) for p in shown]
            Image.fromarray(np.concatenate(padded, 0)).save(args.sheet, quality=88)


main()
