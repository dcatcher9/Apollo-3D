"""Captions in pictures of other aspect ratios: how much ink does the mask protect with the band
as the host reads it?  Usage: aspect_test.py <checkpoint> [more checkpoints] [--sheet preview.jpg]
(needs TEXT_MASK_STUDY and TEXT_MASK_WORK, see README.md)

The host reads the bottom rows of a picture: as many as one sixth of its width, and at least 8/27
of its height, the share of a 16:9 picture (`host` below). A picture 16:9 or wider keeps the rows
its width gives; a narrower one's taller band is resized to the network's 960x160 unevenly, more
in height than in width. `width` is the rule before: one sixth of the width only, which leaves a
narrower picture's captions above the band.

Captions: level lines of zh / en / ja over full frames the training never used as captions,
letter heights a share of the picture height, the line's centre between 75% and 93% of the
height. Blank: the same frames without a caption, to count what the mask marks where there is no
text.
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
from PIL import Image, ImageDraw  # noqa: E402

import paths  # noqa: E402
from model import Mask  # noqa: E402
from synth import EN_FONTS, JA_FONTS, ZH_FONTS, font, phrase  # noqa: E402

CUT = 38
PICTURES = [  # name, width, height
    ('21:9', 2560, 1080),
    ('16:9', 1920, 1080),
    ('4:3', 1440, 1080),
    ('1:1', 1080, 1080),
    ('9:16', 1080, 1920),
    ('16:9 small', 854, 480),
]
SHARES = [.022, .030, .045]  # letter height as a share of the picture height
N = 12
BLANK = 24
WAYS = ('width', 'host')

dev = torch.device('cuda')
plates = sorted((paths.work() / 'plates').glob('*.jpg'))
gone = set(json.loads(paths.PLATES_WITH_TEXT.read_text())['drop']) if paths.PLATES_WITH_TEXT.exists() else set()
plates = [p for p in plates if p.name not in gone]


def picture(rng, W, H):
    im = cv2.cvtColor(cv2.imread(str(plates[int(rng.integers(len(plates)))])), cv2.COLOR_BGR2RGB)
    fh, fw = im.shape[:2]
    # The largest crop of the frame with the picture's aspect, somewhere along the long side.
    if fw * H > fh * W:
        cw, ch = int(round(fh * W / H)), fh
    else:
        cw, ch = fw, int(round(fw * H / W))
    x0, y0 = int(rng.integers(0, fw - cw + 1)), int(rng.integers(0, fh - ch + 1))
    crop = im[y0:y0 + ch, x0:x0 + cw]
    out = cv2.resize(crop, (W, H), interpolation=cv2.INTER_AREA if cw > W else cv2.INTER_CUBIC)
    return out.astype(np.float32)


def caption(W, H, share, i, outlined):
    rng = np.random.default_rng([7171, W, H, int(share * 1000), i, outlined])
    pic = picture(rng, W, H)
    size = max(8, round(share * H))
    lang = ['zh', 'en', 'ja'][i % 3]
    fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}[lang])), size)
    s = ''
    while len(s) < 40:
        s += phrase(rng, lang) + (' ' if lang == 'en' else '')
    s = s[:(22 if i % 2 else 10) * (2 if lang == 'en' else 1)].strip()
    ow = max(1, round(size * .07)) if outlined else 0
    while True:
        box = fnt.getbbox(s, stroke_width=ow)
        if box[2] - box[0] + 8 <= .88 * W or len(s) <= 3:
            break
        s = s[:-1].rstrip()
    tw, th = box[2] - box[0] + 8, box[3] - box[1] + 8
    fill, both = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
    ImageDraw.Draw(fill).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255)
    ImageDraw.Draw(both).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255, stroke_width=ow, stroke_fill=255)
    fill, both = np.asarray(fill, np.float32) / 255, np.asarray(both, np.float32) / 255
    cy = H * rng.uniform(.75, .93)
    x = (W - tw) // 2 + int(rng.integers(-W // 40, W // 40 + 1))
    y = int(min(H - th, max(0, cy - th / 2)))
    x = int(min(W - tw, max(0, x)))
    ss = np.s_[y:y + th, x:x + tw]
    before = pic[ss].copy()
    if outlined:
        pic[ss] = pic[ss] * (1 - both[..., None]) + both[..., None] * rng.integers(0, 25, 3)
    pic[ss] = pic[ss] * (1 - fill[..., None]) + fill[..., None] * rng.integers(230, 256, 3)
    seen = np.abs(pic[ss] - before).max(2) > 24
    ink = np.zeros((H, W), bool)
    ink[ss] = (both >= .5) & seen
    near = np.zeros((H, W), bool)
    near[max(0, y - size // 2):y + th + size // 2, max(0, x - size):x + tw + size] = True
    clear = near.copy()
    clear[ss] &= both < .02
    return np.clip(pic, 0, 255).astype(np.uint8), ink, clear


def rows(W, H, way):
    if way == 'width':
        return min(H, math.ceil(W / 6))
    return min(H, max(math.ceil(W / 6), math.ceil(8 * H / 27)))


def mask(model, pic, way):
    """The whole picture's protection (H x W bool) with the band cut one way."""
    H, W, _ = pic.shape
    h = rows(W, H, way)
    out = np.zeros((H, W), bool)
    band = torch.from_numpy(np.ascontiguousarray(pic[H - h:])).to(dev)
    out[H - h:] = model.predict(band)[0] >= CUT
    return out


@torch.no_grad()
def run(checkpoint, shown):
    model = Mask().to(dev).eval()
    model.load_state_dict(torch.load(checkpoint, map_location=dev, weights_only=True)['model'])
    print(f'# {checkpoint}')
    print('picture | letter px (share) | style | ink protected: width / host | clear pixels near the line protected per 1000: width / host')
    for name, W, H in PICTURES:
        for share in SHARES:
            for outlined in (True, False):
                hit, fp = dict.fromkeys(WAYS, 0), dict.fromkeys(WAYS, 0)
                tot = clr = 0
                for i in range(N):
                    pic, ink, clear = caption(W, H, share, i, outlined)
                    for way in WAYS:
                        z = mask(model, pic, way)
                        hit[way] += int((z & ink).sum())
                        fp[way] += int((z & clear).sum())
                        if shown is not None and way == 'host' and i == 1 and outlined and share == SHARES[1] and len(shown) < 8:
                            h = rows(W, H, way)
                            pair = np.concatenate([pic[H - h:], np.repeat((z[H - h:] * 255).astype('u1')[..., None], 3, 2)], 0)
                            shown.append(np.asarray(Image.fromarray(pair).resize((1200, max(8, int(pair.shape[0] * 1200 / pair.shape[1]))))))
                    tot, clr = tot + int(ink.sum()), clr + int(clear.sum())
                size = max(8, round(share * H))
                print(f"{name:10s} | {size:3d} px ({100 * share:.1f}%) | {'outlined' if outlined else 'plain   '} | "
                      + ' / '.join(f'{100 * hit[w] / tot:5.1f}%' for w in WAYS) + ' | '
                      + ' / '.join(f'{1000 * fp[w] / max(clr, 1):5.1f}' for w in WAYS))
    print('picture | blank frames: band pixels marked per 1000, width / host')
    for name, W, H in PICTURES:
        marked, area = dict.fromkeys(WAYS, 0), dict.fromkeys(WAYS, 0)
        for i in range(BLANK):
            pic = picture(np.random.default_rng([8282, W, H, i]), W, H).astype(np.uint8)
            for way in WAYS:
                h = rows(W, H, way)
                marked[way] += int(mask(model, pic, way)[H - h:].sum())
                area[way] += h * W
        print(f'{name:10s} | ' + ' / '.join(f'{1000 * marked[w] / area[w]:5.2f}' for w in WAYS))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('checkpoints', nargs='+', type=Path)
    ap.add_argument('--sheet', type=Path)
    args = ap.parse_args()
    for checkpoint in args.checkpoints:
        shown = [] if args.sheet and checkpoint == args.checkpoints[-1] else None
        run(checkpoint, shown)
        if shown:
            Image.fromarray(np.concatenate(shown, 0)).save(args.sheet, quality=88)


main()
