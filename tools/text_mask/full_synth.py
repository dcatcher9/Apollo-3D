"""Whole pictures for the one-pass trial (MASK_GH=544): the network reads the whole picture, scaled
to 960 wide as the band was, instead of the band at its bottom.

item(i) -> (rgb uint8 HxWx3, alpha uint8 HxW, kind, tilt uint8 HxW, logo uint8 HxW), as synth.Bands.
The picture is a whole background frame cut to the picture's shape. On it, anywhere:
  - captions as the band generator draws them, in a strip as tall as the host's band would be, most
    often near the bottom of a 16:9 picture and anywhere from 30% of the height down in a narrower
    one (where a portrait video's captions stand);
  - titles: the same in a taller strip, so with larger letters, anywhere;
  - level text of the screen and tilted text (MASK_TILT=both), and graphics of the scene;
  - corner logos in the picture's own corners (MASK_LOGO), whose word is text ink and whose whole
    mark is the logo mask;
  - real captions of the study's fitting rows, on their whole frame.
A share MASK_ASPECT of the batches are pictures narrower or wider than 16:9. MASK_DRAWN and
MASK_DRAWN_ROLE work as in synth.Bands. With MASK_TILT_INPUT=1 tilted text is drawn by the angle
the network sees after the picture is stretched to 960xGH.
"""
import json
import math
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
from PIL import Image, ImageDraw, ImageFont  # noqa: E402

import synth  # noqa: E402
from model import AXES, GH, GW  # noqa: E402
from synth import EN_FONTS, JA_FONTS, ZH_FONTS, Bands, as_hdr_desktop, caption, colours, distract, font, logo, phrase, visible  # noqa: E402

_K = [1.0]  # the stretch of the current picture on its way to the network: (GH / H) / (GW / W)


def _picture_angle(ang, W, H):
    """A tilt meant as the network sees it, for the whole picture (see synth.picture_angle)."""
    if os.environ.get('MASK_TILT_INPUT') != '1' or abs(_K[0] - 1) < 1e-3:
        return ang
    r = math.radians(ang)
    return math.degrees(math.atan2(math.sin(r), math.cos(r) / _K[0]))


synth.picture_angle = _picture_angle


def vertical_text(rng, W, H, plate, alpha, vert):
    """One to four columns of upright characters drawn on the screen, as titles and names are: text to
    protect, standing in a column (MASK_AXES)."""
    lang = 'zh' if rng.random() < .7 else 'ja'
    size = max(12, int(H * rng.uniform(.025, .09)))
    fnt = font(str(rng.choice(ZH_FONTS if lang == 'zh' else JA_FONTS)), size)
    x = rng.uniform(.03, .3) * W if rng.random() < .4 else rng.uniform(.7, .95) * W if rng.random() < .5 else rng.uniform(.03, .95) * W
    y = rng.uniform(.03, .6) * H
    fc, oc = colours(rng)
    ow = 0 if rng.random() < .4 else max(1, int(size * rng.uniform(.03, .08)))
    way = 1 if rng.random() < .5 else -1  # the columns follow each other one way, never onto each other
    for k in range(int(rng.choice([1, 1, 2, 2, 3, 4]))):
        chars = phrase(rng, lang).replace(' ', '')[:int(rng.integers(2, 13))]
        txt = '\n'.join(chars)
        box = ImageDraw.Draw(Image.new('L', (8, 8))).multiline_textbbox((0, 0), txt, font=fnt, stroke_width=ow, spacing=int(size * .1))
        tw, th = int(box[2] - box[0]) + 8, int(box[3] - box[1]) + 8
        fill_t, both_t = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
        ImageDraw.Draw(fill_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, spacing=int(size * .1), align='center')
        ImageDraw.Draw(both_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, spacing=int(size * .1), align='center',
                                              stroke_width=ow, stroke_fill=255)
        f, b = np.asarray(fill_t, np.float32) / 255, np.asarray(both_t, np.float32) / 255
        if k and (x < 0 or x + tw > W):  # a further column that would run off the picture
            break
        x0, y0 = int(np.clip(x, 0, max(0, W - tw))), int(np.clip(y + rng.uniform(-.1, .3) * th, 0, max(0, H - th)))
        x1, y1 = min(W, x0 + tw), min(H, y0 + th)
        f, b = f[:y1 - y0, :x1 - x0], b[:y1 - y0, :x1 - x0]
        plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - b[..., None]) + b[..., None] * oc
        plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - f[..., None]) + f[..., None] * fc
        alpha[y0:y1, x0:x1] = np.maximum(alpha[y0:y1, x0:x1], b)
        vert[y0:y1, x0:x1] = np.maximum(vert[y0:y1, x0:x1], b)
        x = x0 + (tw + size * rng.uniform(.3, 1.2)) * way


FONTS = {'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}


def _lines(rng, lang, most=14):
    lines = [phrase(rng, lang)[:int(rng.integers(2, most))].strip() or 'OPEN' for _ in range(int(rng.choice([1, 1, 1, 2, 3])))]
    txt = '\n'.join(lines)
    return txt.upper() if lang == 'en' and rng.random() < .5 else txt


def scene_text(rng, W, H, plate, alpha, scene):
    """Text that belongs to the scene (owner 1 December 2026): letters on a surface of the
    picture (a sign, a label, a page, or the surface itself) seen in perspective, lit, blurred and grainy
    with it and sometimes partly hidden; a third of them face the camera level. Ink that is not
    protected: added to alpha and to scene (the part of the ink that is not protected)."""
    for _ in range(int(rng.integers(1, 3))):
        lang = str(rng.choice(['zh', 'en', 'en', 'ja']))
        size = max(10, int(H * rng.uniform(.025, .12)))
        fnt = font(str(rng.choice(FONTS[lang])), size)
        txt = _lines(rng, lang)
        if lang != 'en' and rng.random() < .35:  # a vertical sign or plaque (owner 1 December 2026: horizontal and vertical)
            txt = '\n'.join(phrase(rng, lang).replace(' ', '')[:int(rng.integers(2, 9))] or '店')
        gap = int(size * .15)
        box = ImageDraw.Draw(Image.new('L', (8, 8))).multiline_textbbox((0, 0), txt, font=fnt, spacing=gap)
        pad = int(size * rng.uniform(.3, 1.))
        tw, th = int(box[2] - box[0]) + 2 * pad, int(box[3] - box[1]) + 2 * pad
        if tw >= W * .9 or th >= H * .9:
            continue
        tile = Image.new('L', (tw, th), 0)
        align = str(rng.choice(['left', 'center']))
        ImageDraw.Draw(tile).multiline_text((pad - box[0], pad - box[1]), txt, font=fnt, fill=255, spacing=gap, align=align)
        ink = np.asarray(tile, np.float32) / 255
        # The plane turned in depth: one side of it nearer (taller), the top or bottom nearer (wider), turned in the picture.
        level = rng.random() < .35
        yaw = rng.uniform(-.06, .06) if level else rng.uniform(-.45, .45)
        pitch = rng.uniform(-.04, .04) if level else rng.uniform(-.35, .35)
        roll = rng.uniform(-1.5, 1.5) if level else (rng.uniform(-4, 4) if rng.random() < .3 else rng.uniform(-35, 35))
        src = np.float32([[0, 0], [tw, 0], [tw, th], [0, th]])
        pts = src - np.float32([tw / 2, th / 2])
        pts[:, 1] *= np.where(pts[:, 0] > 0, 1 + yaw, 1 - yaw)
        pts[:, 0] *= np.where(pts[:, 1] > 0, 1 + pitch, 1 - pitch) * math.sqrt(1 - min(.8, abs(yaw)))
        r = math.radians(roll)
        pts = pts @ np.float32([[math.cos(r), -math.sin(r)], [math.sin(r), math.cos(r)]])
        pts -= pts.min(0)
        ow, oh = int(math.ceil(pts[:, 0].max())) + 2, int(math.ceil(pts[:, 1].max())) + 2
        if ow >= W or oh >= H:
            continue
        M = cv2.getPerspectiveTransform(src, pts.astype(np.float32))
        wi = cv2.warpPerspective(ink, M, (ow, oh), flags=cv2.INTER_LINEAR)
        x0, y0 = int(rng.integers(0, W - ow + 1)), int(rng.integers(0, H - oh + 1))
        region = plate[y0:y0 + oh, x0:x0 + ow]
        ambient = region.reshape(-1, 3).mean(0)
        # Colours of the surface and the letters, pulled toward the light around them.
        lit = np.clip(ambient / max(1., ambient.mean()), .5, 1.5)
        # A level word facing the camera with no surface behind it looks like an overlay title: it always
        # stands on a board (12-01: such words, not protected, were what the titles' misses looked like).
        board = level or rng.random() < .6
        bc = ambient * (1 - (t := rng.uniform(.3, .85))) + rng.integers(0, 256, 3) * t
        dark = (bc.mean() if board else ambient.mean()) > 128
        tc = rng.integers(0, 70, 3) if dark else rng.integers(185, 256, 3)
        if rng.random() < .35:
            tc = rng.integers(0, 256, 3)
        tc = tc.astype(np.float32) * (.75 + .25 * lit)
        bc = bc.astype(np.float32) * (.8 + .2 * lit)
        # Light across the plane: a gradient over the warped tile.
        gx, gy = np.meshgrid(np.linspace(-1, 1, ow, dtype=np.float32), np.linspace(-1, 1, oh, dtype=np.float32))
        light = np.clip(rng.uniform(.75, 1.05) + rng.uniform(-.25, .25) * gx + rng.uniform(-.25, .25) * gy, .45, 1.3)[..., None]
        op = rng.uniform(.8, 1.) if rng.random() < .7 else rng.uniform(.5, .8)  # worn paint
        wi = wi * op
        if board:
            wb = cv2.warpPerspective(np.ones((th, tw), np.float32), M, (ow, oh), flags=cv2.INTER_LINEAR)
            la = np.maximum(wb, wi)
            col = (wb[..., None] * bc * (1 - wi[..., None]) + wi[..., None] * tc) / np.maximum(la[..., None], 1e-3)
        else:
            la, col = wi, np.broadcast_to(tc, (oh, ow, 3)).astype(np.float32)
        col = col * light
        if rng.random() < .3:  # something in front: a pole, a branch, a hand
            hid = np.zeros((oh, ow), np.float32)
            if rng.random() < .5:
                c0 = int(rng.uniform(.1, .8) * ow)
                hid[:, c0:c0 + max(2, int(ow * rng.uniform(.05, .3)))] = 1
            else:
                cv2.circle(hid, (int(rng.uniform(0, ow)), int(rng.uniform(0, oh))), int(min(ow, oh) * rng.uniform(.2, .6)), 1., -1)
            la, wi = la * (1 - hid), wi * (1 - hid)
        sigma = float(rng.uniform(.4, 2.2))  # out of focus with its depth
        pre = cv2.GaussianBlur(col * la[..., None], (0, 0), sigma)
        la, wi = cv2.GaussianBlur(la, (0, 0), sigma), cv2.GaussianBlur(wi, (0, 0), sigma)
        out = region * (1 - la[..., None]) + pre
        noise = np.empty(out.shape, np.float32)
        cv2.setRNGSeed(int(rng.integers(1 << 30)))
        cv2.randn(noise, 0, float(rng.uniform(1.5, 6.)))
        plate[y0:y0 + oh, x0:x0 + ow] = out + noise * la[..., None]
        s = np.s_[y0:y0 + oh, x0:x0 + ow]
        alpha[s], scene[s] = alpha[s] * (1 - la), scene[s] * (1 - la)  # ink this surface hides is gone
        alpha[s] = np.maximum(alpha[s], wi)
        scene[s] = np.maximum(scene[s], wi)


def overlay_title(rng, W, H, plate, alpha, scene):
    """A title laid over the picture in a decorative dress: large letters, sometimes
    spaced out, with a gradient fill, an outline and an extruded or dropped shadow, solid or faint,
    level or turned up to 25 degrees in the picture plane. Protected at any angle, the dress included."""
    lang = str(rng.choice(['zh', 'en', 'en', 'ja']))
    size = max(14, int(H * rng.uniform(.05, .2)))
    fnt = font(str(rng.choice(FONTS[lang])), size)
    s = phrase(rng, lang)[:int(rng.integers(2, 14))].strip() or 'TITLE'
    if lang == 'en' and rng.random() < .6:
        s = s.upper()
    track = size * rng.uniform(.1, .7) if rng.random() < .35 else 0.
    ow = 0 if rng.random() < .35 else max(1, int(size * rng.uniform(.03, .09)))
    ext = int(rng.integers(2, 10)) if rng.random() < .4 else 0
    step = (float(rng.choice([-1, 1])) * max(1., size * .012), max(1., size * .012))
    margin = ow + 4 + int(ext * max(abs(step[0]), step[1])) + 2
    vertical = lang != 'en' and rng.random() < .35  # a vertical title of upright characters (owner: horizontal and vertical)
    if vertical:
        s = s.replace(' ', '') or '題'
    widths = [fnt.getlength(c) for c in s]
    asc = fnt.getbbox('Hg国')
    ch = int(asc[3] - min(0, asc[1]))
    if vertical:
        tw = int(max(widths)) + 2 * margin
        th = int(len(s) * ch + track * (len(s) - 1)) + 2 * margin
        if tw >= W * .6 or th >= H * .95:
            return
    else:
        tw = int(sum(widths) + track * (len(s) - 1)) + 2 * margin
        th = ch + 2 * margin
        if tw >= W * .95 or th >= H * .6:
            return
    fill_t, both_t = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
    df, db = ImageDraw.Draw(fill_t), ImageDraw.Draw(both_t)
    x = y = margin
    for c, w_ in zip(s, widths):
        at = (margin + (max(widths) - w_) / 2, y) if vertical else (x, margin)
        df.text(at, c, font=fnt, fill=255)
        db.text(at, c, font=fnt, fill=255, stroke_width=ow, stroke_fill=255)
        x += w_ + track
        y += ch + track
    f, b = np.asarray(fill_t, np.float32) / 255, np.asarray(both_t, np.float32) / 255
    e = np.zeros_like(b)
    for k in range(1, ext + 1):  # the extruded depth (or, with ext small, a dropped shadow)
        e = np.maximum(e, np.roll(np.roll(b, int(round(step[1] * k)), 0), int(round(step[0] * k)), 1))
    e = np.maximum(e - b, 0)
    turn = min(25., float(os.environ.get('MASK_OVERLAY_MAX', '90')))  # within the overlay limit (MASK_OVERLAY_MAX)
    ang = 0. if rng.random() < .5 else float(rng.uniform(-turn, turn))
    if ang:
        M = cv2.getRotationMatrix2D((tw / 2, th / 2), ang, 1.)
        cos, sin = abs(M[0, 0]), abs(M[0, 1])
        nw, nh = int(th * sin + tw * cos) + 2, int(th * cos + tw * sin) + 2
        M[0, 2] += nw / 2 - tw / 2
        M[1, 2] += nh / 2 - th / 2
        f, b, e = (cv2.warpAffine(z, M, (nw, nh), flags=cv2.INTER_LINEAR) for z in (f, b, e))
    oh, ow_ = b.shape
    if ow_ >= W or oh >= H:
        return
    x0, y0 = int(rng.integers(0, W - ow_ + 1)), int(rng.integers(0, H - oh + 1))
    s_ = np.s_[y0:y0 + oh, x0:x0 + ow_]
    fc, oc = colours(rng)
    fc2 = np.clip(np.asarray(fc, np.float32) * rng.uniform(.5, 1.3) + rng.uniform(-60, 60, 3), 0, 255)
    g = np.linspace(0, 1, oh, dtype=np.float32)[:, None, None]
    fill_col = np.asarray(fc, np.float32) * (1 - g) + fc2 * g if rng.random() < .5 else np.asarray(fc, np.float32)
    ec = np.asarray(oc, np.float32) * rng.uniform(.2, .6)
    op = 1. if rng.random() < .6 else rng.uniform(.4, .85)  # a faint title over the picture
    r = plate[s_]
    r = r * (1 - op * e[..., None]) + op * e[..., None] * ec
    r = r * (1 - op * b[..., None]) + op * b[..., None] * np.asarray(oc, np.float32)
    r = r * (1 - op * f[..., None]) + op * f[..., None] * fill_col
    plate[s_] = r
    cover = op * np.maximum(b, e)  # what the title hides is gone, the scene's ink included
    alpha[s_] = np.maximum(alpha[s_] * (1 - cover), np.maximum(b, e))
    scene[s_] = scene[s_] * (1 - np.maximum(b, e))


def stacks(rng, W, H, plate):
    """Graphics of the scene that stand in a column or a row as characters do, but are not text: the
    same symbol or shape repeated, as coins in a pile, windows of a tower, beads, rungs, icons in a
    menu. Not ink (MASK_AXES negatives for the column and row parts)."""
    for _ in range(int(rng.integers(1, 4))):
        size = max(10, int(H * rng.uniform(.02, .09)))
        n = int(rng.integers(3, 10))
        v = rng.random()
        vertical = v < .65  # a column, else a row
        u = rng.random()
        tile = Image.new('L', (size + 8, size + 8), 0)
        d = ImageDraw.Draw(tile)
        if u < .45:  # an icon of a symbol font
            k = int(rng.integers(len(synth.ICON_FONTS)))
            name, enc, _ = synth.ICON_FONTS[k]
            f = ImageFont.truetype(str(synth.FONTS / name), size, encoding=enc) if enc else ImageFont.truetype(str(synth.FONTS / name), size)
            d.text((4, 4), chr(int(rng.choice(synth.icon_glyphs(k)))), font=f, fill=255)
        else:  # a plain shape: a disc, a ring, a box, a flat ellipse
            lw = max(1, int(size * rng.uniform(.06, .2)))
            box = (4, 4 + int(size * rng.uniform(0, .35)), 4 + size, 4 + size - int(size * rng.uniform(0, .35)))
            shape = rng.integers(4)
            if shape == 0:
                d.ellipse(box, fill=255)
            elif shape == 1:
                d.ellipse(box, outline=255, width=lw)
            elif shape == 2:
                d.rounded_rectangle(box, radius=int(size * rng.uniform(0, .3)), outline=255, width=lw)
            else:
                d.rectangle(box, fill=255)
        t = np.asarray(tile, np.float32) / 255
        th, tw = t.shape
        step = int((th if vertical else tw) * rng.uniform(.75, 1.4))
        x, y = int(rng.uniform(0, max(1, W - tw))), int(rng.uniform(0, max(1, H - th)))
        col = (rng.integers(0, 60, 3) if rng.random() < .5 else rng.integers(0, 256, 3)).astype(np.float32)
        j = size * .05
        at = [(x + rng.normal(0, j), y + k * step) if vertical else (x + k * step, y + rng.normal(0, j))
              for k in range(n)]
        for xf, yf in at:
            x0, y0 = int(xf), int(yf)
            if x0 < 0 or y0 < 0 or x0 + tw > W or y0 + th > H:
                break
            plate[y0:y0 + th, x0:x0 + tw] = plate[y0:y0 + th, x0:x0 + tw] * (1 - t[..., None]) + t[..., None] * col


_CLIPS = {}


def _drawing(rng, f, size, style=None):
    """One eye-checked line drawing, cropped and scaled so that its longer side is about size pixels, in
    a style: its own colours, outline line art (its edges in a dark pen, as explainer videos draw), a dark
    silhouette or lines of one colour; sometimes turned or mirrored. (rgb float32, alpha), or None."""
    if f not in _CLIPS:
        if len(_CLIPS) > 400:
            _CLIPS.clear()
        _CLIPS[f] = np.asarray(Image.open(f).convert('RGBA'), np.float32)
    c = _CLIPS[f]
    rgb, a = c[..., :3], c[..., 3] / 255
    if a.max() < .5 or a.min() > .5:  # no transparency: the drawing's light paper is its background
        a = np.clip((235 - rgb.mean(2)) / 60, 0, 1)
    ys, xs = np.nonzero(a > .05)
    if len(ys) < 20:
        return None
    rgb, a = rgb[ys.min():ys.max() + 1, xs.min():xs.max() + 1], a[ys.min():ys.max() + 1, xs.min():xs.max() + 1]
    h0, w0 = a.shape
    s = size / max(h0, w0 * .6)
    tw, th = max(4, int(w0 * s)), max(4, int(h0 * s))
    rgb = cv2.resize(rgb, (tw, th), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_CUBIC)
    a = np.clip(cv2.resize(a, (tw, th), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_CUBIC), 0, 1)
    v = rng.random() if style is None else style
    if v < .35:  # outline line art
        g = np.clip(rgb.mean(2) * a + 255 * (1 - a), 0, 255).astype(np.uint8)
        e = cv2.Canny(g, 40, 120) | cv2.Canny(np.uint8(a * 255), 60, 180)
        k = max(1, int(round(max(tw, th) * rng.uniform(.004, .012))))
        a = cv2.dilate(e, np.ones((k, k), np.uint8)).astype(np.float32) / 255
        rgb = np.zeros_like(rgb) + rng.integers(0, 60, 3)
    elif v < .5:  # a dark silhouette
        rgb = np.zeros_like(rgb) + rng.integers(0, 60, 3)
    elif v < .6:  # lines of one colour
        rgb = np.zeros_like(rgb) + rng.integers(0, 256, 3)
    if rng.random() < .3:
        M = cv2.getRotationMatrix2D((tw / 2, th / 2), float(rng.uniform(-25, 25)), 1.)
        rgb, a = cv2.warpAffine(rgb, M, (tw, th)), cv2.warpAffine(a, M, (tw, th))
    if rng.random() < .5:
        rgb, a = rgb[:, ::-1], a[:, ::-1]
    return rgb, a


def _paste(plate, rgb, a, x0, y0):
    """Lays a drawing on the plate with its top-left at (x0, y0), cut by the plate's edges."""
    H, W = plate.shape[:2]
    th, tw = a.shape
    xa, ya, xb, yb = max(0, x0), max(0, y0), min(W, x0 + tw), min(H, y0 + th)
    if xb <= xa or yb <= ya:
        return
    sa, sr = a[ya - y0:yb - y0, xa - x0:xb - x0, None], rgb[ya - y0:yb - y0, xa - x0:xb - x0]
    plate[ya:yb, xa:xb] = plate[ya:yb, xa:xb] * (1 - sa) + sa * sr


def _subset(files, *words):
    return [f for f in files if any(w in str(f).replace('\\', '/') for w in words)] or files


def vegetation(rng, W, H, plate, files):
    """A band of plants as dense as a flower bed, a hedge or a reef: thirty to ninety plant drawings
    of one or a few kinds along a ground line, overlapping, of mixed sizes, in one style. Not text."""
    kinds = [_subset(files, '/plants/')[int(rng.integers(len(_subset(files, '/plants/'))))] for _ in range(int(rng.integers(1, 4)))]
    style = float(rng.random())
    ground = rng.uniform(.35, 1.) * H
    x0, x1 = sorted(rng.uniform(0, W, 2))
    x0, x1 = (0, W) if x1 - x0 < W * .5 else (x0, x1)
    size = H * rng.uniform(.07, .22)
    for _ in range(int(rng.integers(30, 91))):
        d = _drawing(rng, kinds[int(rng.integers(len(kinds)))], size * rng.uniform(.6, 1.4), style)
        if d is None:
            continue
        rgb, a = d
        th, tw = a.shape
        _paste(plate, rgb, a, int(rng.uniform(x0, x1) - tw / 2), int(ground - th + rng.normal(0, size * .25)))


def coral(rng, W, H, plate):
    """Branching growth, as coral, bare shrubs, twigs or seaweed are drawn: 25 to 80 stems along a
    ground line, each forking three to five times, in one or two colours. Not text."""
    ground = rng.uniform(.4, 1.) * H
    x0, x1 = sorted(rng.uniform(0, W, 2))
    x0, x1 = (0, W) if x1 - x0 < W * .5 else (x0, x1)
    size = H * rng.uniform(.08, .25)
    cols = [rng.integers(0, 256, 3).astype(np.float32) for _ in range(2)]
    width = max(1, int(round(H * rng.uniform(.003, .012))))
    m = np.zeros((H, W), np.float32)
    colour = np.zeros((H, W, 3), np.float32)

    def grow(x, y, ang, length, depth, col):
        if depth == 0 or length < 2:
            return
        x2, y2 = x + length * math.sin(ang), y - length * math.cos(ang)
        w = max(1, int(round(width * (depth / 4 + .5))))
        cv2.line(m, (int(x), int(y)), (int(x2), int(y2)), 1., w, cv2.LINE_AA)
        cv2.line(colour, (int(x), int(y)), (int(x2), int(y2)), tuple(float(v) for v in col), w, cv2.LINE_AA)
        for _ in range(int(rng.integers(2, 4))):
            grow(x2, y2, ang + rng.uniform(-.7, .7), length * rng.uniform(.55, .8), depth - 1, col)
    for _ in range(int(rng.integers(25, 81))):
        grow(rng.uniform(x0, x1), ground + rng.normal(0, size * .1), rng.uniform(-.4, .4), size * rng.uniform(.3, .6),
             int(rng.integers(3, 6)), cols[int(rng.integers(2))])
    a = np.clip(m, 0, 1)[..., None]
    plate[:] = plate * (1 - a) + a * colour / np.maximum(m[..., None], 1e-3)


def crowd(rng, W, H, plate, files):
    """Many copies of one drawing of a person, a chair or a thing, round an ellipse (people at a table,
    chairs in a ring) or heaped in a cluster, the farther ones smaller and drawn first. Not text."""
    pool = _subset(files, '/people/', '/buildings/furniture', '/recreation/', '/food/')
    f = pool[int(rng.integers(len(pool)))]
    style = float(rng.random())
    cx, cy = rng.uniform(.2, .8) * W, rng.uniform(.3, .8) * H
    rx, ry = W * rng.uniform(.08, .3), H * rng.uniform(.04, .15)
    n = int(rng.integers(8, 25))
    size = H * rng.uniform(.06, .16)
    ring = rng.random() < .6
    spots = []
    for k in range(n):
        if ring:
            t = 2 * math.pi * k / n + rng.normal(0, .08)
            x, y = cx + rx * math.cos(t), cy + ry * math.sin(t)
        else:
            x, y = cx + rng.normal(0, rx * .6), cy + rng.normal(0, ry * .6)
        spots.append((y, x))
    for y, x in sorted(spots):  # back (small, higher) first
        depth = .7 + .6 * (y - (cy - ry)) / max(1., 2 * ry)
        d = _drawing(rng, f, size * depth, style)
        if d is None:
            continue
        rgb, a = d
        th, tw = a.shape
        _paste(plate, rgb, a, int(x - tw / 2), int(y - th))


def skyline(rng, W, H, plate):
    """A city's skyline as explainer videos draw it: eight to thirty blocks of mixed width and height
    side by side on a ground line, outlined or filled, with grids of windows. Not text."""
    ground = int(rng.uniform(.4, .95) * H)
    x = rng.uniform(0, W * .5)
    end = x + W * rng.uniform(.3, .9)
    line = rng.integers(0, 60, 3).astype(np.float32)
    fill = rng.random() < .5
    lw = max(1, int(round(H * rng.uniform(.002, .006))))
    img = plate.astype(np.float32)
    while x < min(end, W):
        bw = W * rng.uniform(.02, .07)
        bh = H * rng.uniform(.1, .5)
        x0, y0, x1 = int(x), int(ground - bh), int(x + bw)
        if fill:
            cv2.rectangle(img, (x0, y0), (x1, ground), tuple(float(v) for v in rng.integers(0, 256, 3)), -1)
        cv2.rectangle(img, (x0, y0), (x1, ground), tuple(float(v) for v in line), lw)
        wx, wy = max(3, int(bw / rng.integers(3, 6))), max(4, int(bh / rng.integers(6, 16)))
        for yy in range(y0 + wy // 2, ground - wy, wy):
            for xx in range(x0 + wx // 3, x1 - wx // 2, wx):
                if rng.random() < .85:
                    cv2.rectangle(img, (xx, yy), (xx + max(1, wx // 2), yy + max(1, wy // 2)), tuple(float(v) for v in line), -1 if rng.random() < .5 else max(1, lw // 2))
        x += bw * rng.uniform(.9, 1.3)
    plate[:] = img


def dense_scene(rng, W, H, plate, files):
    """MASK_QUOTA's dense domain (owner 1 December 2026): one or two of the dense picture kinds the model took
    for text (plants in a bed, branching coral, a crowd or ring of copies, a skyline). Not text."""
    for _ in range(int(rng.integers(1, 3))):
        k = rng.random()
        if k < .3:
            vegetation(rng, W, H, plate, files)
        elif k < .55:
            coral(rng, W, H, plate)
        elif k < .8:
            crowd(rng, W, H, plate, files)
        else:
            skyline(rng, W, H, plate)


def clipart_scene(rng, W, H, files, under=None):
    """MASK_CLIPART_DIR (owner 1 December 2026): a picture in the manner of an explainer video, three to
    ten line drawings (the eye-checked Openclipart drawings, text-free) on white, paper, a flat colour, a
    gradient or a video frame (under), each scaled, sometimes turned, in its own colours, as outline line
    art, a silhouette or lines of one colour. No text: the strokes are picture (a drawn background)."""
    u = rng.random()
    if under is not None and u < .2:
        plate = under.copy()
    elif u < .55:
        plate = np.full((H, W, 3), rng.uniform(232, 255), np.float32) + rng.uniform(-6, 6, 3)
    elif u < .8:
        plate = np.full((H, W, 3), 1., np.float32) * rng.integers(0, 256, 3)
    else:
        g = np.linspace(0, 1, H, dtype=np.float32)[:, None, None]
        plate = (1 - g) * rng.integers(0, 256, 3) + g * rng.integers(0, 256, 3) + np.zeros((H, W, 3), np.float32)
    for _ in range(int(rng.integers(3, 11))):
        d = _drawing(rng, files[int(rng.integers(len(files)))], H * rng.uniform(.08, .45))
        if d is None:
            continue
        rgb, a = d
        th, tw = a.shape
        if tw >= W or th >= H:
            continue
        _paste(plate, rgb, a, int(rng.integers(0, W - tw + 1)), int(rng.integers(0, H - th + 1)))
    return plate


def blobs(rng, W, H, plate):
    """MASK_BLOBS=1: soft compact shapes of the scene in the picture's corners, as clouds, bushes, puffs of
    smoke or patches of grass are, where a logo sits but which are not one. Not ink (negatives for the
    logo network)."""
    for _ in range(int(rng.integers(1, 4))):
        cx = rng.uniform(0, .28) * W if rng.random() < .5 else rng.uniform(.72, 1.) * W
        cy = rng.uniform(0, .28) * H if rng.random() < .5 else rng.uniform(.72, 1.) * H
        size = H * rng.uniform(.04, .16)
        m = Image.new('L', (W, H), 0)
        d = ImageDraw.Draw(m)
        for _ in range(int(rng.integers(3, 9))):  # a lumpy outline: overlapping ellipses
            ex, ey = cx + rng.normal(0, size * .6), cy + rng.normal(0, size * .3)
            rx, ry = size * rng.uniform(.3, .8), size * rng.uniform(.2, .55)
            d.ellipse((ex - rx, ey - ry, ex + rx, ey + ry), fill=255)
        a = cv2.GaussianBlur(np.asarray(m, np.float32) / 255, (0, 0), float(rng.uniform(.5, 4.)))[..., None]
        y0, x0 = int(np.clip(cy, 0, H - 1)), int(np.clip(cx, 0, W - 1))
        base = plate[y0, x0]
        col = np.clip(base + rng.uniform(-90, 90, 3) if rng.random() < .6 else rng.uniform(0, 255, 3), 0, 255).astype(np.float32)
        plate[:] = plate * (1 - a * rng.uniform(.5, 1.)) + a * rng.uniform(.5, 1.) * col


BLOBS = os.environ.get('MASK_BLOBS') == '1'
SCENE_WORD = os.environ.get('MASK_SCENE_WORD') == '1'

# MASK_QUOTA=<pools.json> (owner 1 December 2026: a balanced training set, so that a test group's kind of
# picture is never left to chance): fixed shares instead of independent dice. Every 10 batches have the
# same shapes, every 20 pictures the same background domains and the same text recipes, each in its own
# shuffled order. pools.json lists the background files of the 3d, 2d, flat and dense domains (split by
# source from the test set); the live domain is the film plates and the real captions' clean frames.
QUOTA = os.environ.get('MASK_QUOTA')
REAL_TITLES = os.environ.get('MASK_REAL_TITLES')
SHAPE_SLOTS = ['wide'] * 6 + ['portrait'] * 2 + ['other'] * 2  # 60% 16:9, 20% portrait video, 20% others
PORTRAIT = [(1080, 1920), (1080, 1920), (1080, 1350)]  # 9:16 shorts, 4:5
OTHER = [(1440, 1080), (1080, 1080), (1620, 1080), (2560, 1080), (1920, 1200), (3440, 1440), (3840, 1080)]
DOMAIN_SLOTS = ['live'] * 5 + ['3d'] * 3 + ['2d'] * 4 + ['flat'] * 3 + ['dense'] * 2 + ['realsub'] * 3
RECIPE_SLOTS = ['none'] * 4 + ['subtitle'] * 7 + ['title'] * 3 + ['logo'] * 4 + ['vertical'] * 2


def _slot(slots, seed, idx, salt):
    """The slot of item idx: blocks of len(slots) items, each block a shuffle of all the slots."""
    k, j = divmod(idx, len(slots))
    return slots[int(np.random.default_rng([seed, k, salt]).permutation(len(slots))[j])]


class Pictures(Bands):
    WIDTHS = [1280, 1920, 1920, 2560]
    # Narrower and wider pictures: 9:16 and 4:5 portrait video, square, 4:3, 3:2, 21:9.
    SHAPES = [(1080, 1920), (1080, 1920), (1080, 1350), (1080, 1080), (1440, 1080), (1620, 1080), (2560, 1080)]
    # MASK_SHAPES2=1 (a trial) adds 4K 16:9, 16:10 desktops, 21:9 1440p and 32:9.
    SHAPES2 = os.environ.get('MASK_SHAPES2') == '1'
    if SHAPES2:
        WIDTHS = WIDTHS + [3840]  # larger pictures (5120x1440, 3840x2400) ran the data workers out of memory
        SHAPES = SHAPES + [(1920, 1200), (2560, 1600), (3440, 1440), (3840, 1080)]

    def size(self, i):
        r = np.random.default_rng([self.seed, i // self.batch, 7])
        if QUOTA:
            shape = _slot(SHAPE_SLOTS, self.seed, i // self.batch, 50)
            if shape != 'wide':
                pool = PORTRAIT if shape == 'portrait' else OTHER
                return pool[int(r.integers(len(pool)))]
            W = self.WIDTHS[r.integers(len(self.WIDTHS))]
            return W, int(round(W * 9 / 16))
        W = self.WIDTHS[r.integers(len(self.WIDTHS))]
        if r.random() < float(os.environ.get('MASK_ASPECT', '0')):
            return self.SHAPES[r.integers(len(self.SHAPES))]
        return W, int(round(W * 9 / 16))

    @staticmethod
    def band_rows(W, H):
        return min(H, max(int(math.ceil(W / 6)), int(math.ceil(8 * H / 27))))

    def picture(self, rng, W, H):
        """A whole background frame cut to the picture's shape; (float32 HxWx3, whether drawn)."""
        drawn = float(os.environ.get('MASK_DRAWN', '0'))
        if self.hard and rng.random() < float(os.environ.get('MASK_HARD', '.1')):
            is_drawn, path = True, self.hard[int(rng.integers(len(self.hard)))]
        else:
            is_drawn = drawn > 0 and rng.random() < drawn
            if is_drawn:
                path = self.drawn[int(rng.integers(len(self.drawn)))]
            elif rng.random() < .25:
                path = self.real[int(rng.integers(len(self.real)))][1]
            else:
                path = self.plates[int(rng.integers(len(self.plates)))]
        return self._crop(rng, W, H, path), is_drawn

    def _crop(self, rng, W, H, path):
        """The largest window of the picture's shape somewhere in the frame at path, flipped, its contrast
        changed and a 16:9 picture letterboxed or pillarboxed now and then."""
        im = cv2.cvtColor(cv2.imread(str(path)), cv2.COLOR_BGR2RGB)
        fh, fw = im.shape[:2]
        # The largest window of the picture's shape, somewhere in the frame.
        if fw * H > fh * W:
            cw, ch = int(fh * W / H), fh
        else:
            cw, ch = fw, int(fw * H / W)
        cw, ch = max(16, int(cw * rng.uniform(.8, 1.))), max(16, int(ch * rng.uniform(.8, 1.)))
        ch = min(fh, int(round(cw * H / W)))
        cw = min(fw, cw)
        x0, y0 = int(rng.integers(0, fw - cw + 1)), int(rng.integers(0, fh - ch + 1))
        crop = im[y0:y0 + ch, x0:x0 + cw]
        if rng.random() < .5:
            crop = crop[:, ::-1]
        out = cv2.resize(crop, (W, H), interpolation=cv2.INTER_AREA if cw > W else cv2.INTER_CUBIC).astype(np.float32)
        if rng.random() < .3:
            out = np.clip((out - 127) * rng.uniform(.6, 1.35) + 127 + rng.uniform(-35, 35), 0, 255)
        u = rng.random()
        if W * 9 >= H * 16 and u < .15:  # a wider film letterboxed: black bars above and below
            b = int(H * rng.uniform(.06, .15))
            out[:b], out[H - b:] = rng.uniform(0, 6), rng.uniform(0, 6)
        elif W * 9 >= H * 16 and u < .22:  # a narrower picture pillarboxed: black bars at the sides
            b = int(W * rng.uniform(.08, .2))
            out[:, :b], out[:, W - b:] = rng.uniform(0, 6), rng.uniform(0, 6)
        return out

    def real_whole(self, rng, W, H):
        """A real caption on its whole frame, cut to the picture's shape around the caption."""
        cap, clean, af = self.real[int(rng.integers(len(self.real)))]
        caption_im = cv2.cvtColor(cv2.imread(str(cap)), cv2.COLOR_BGR2RGB)
        bg = cv2.cvtColor(cv2.imread(str(clean)), cv2.COLOR_BGR2RGB)
        full = np.asarray(Image.open(af)).astype(np.float32)
        fh, fw = caption_im.shape[:2]
        cw = min(fw, int(round(fh * W / H)))
        ch = min(fh, int(round(cw * H / W)))
        xs = np.flatnonzero(full.max(0) >= 5)
        if len(xs) and xs[-1] - xs[0] + 1 > cw:
            return None
        lo, hi = (max(0, xs[-1] - cw + 1), min(xs[0], fw - cw)) if len(xs) else (0, fw - cw)
        x0 = int(rng.integers(lo, hi + 1))
        cut = np.s_[fh - ch:, x0:x0 + cw]
        if rng.random() < .25:  # the same picture without its caption
            rgb, alpha = bg[cut], np.zeros((ch, cw), np.uint8)
        else:
            rgb = caption_im[cut]
            alpha = np.rint(visible(full[cut], rgb.astype(np.float32), bg[cut].astype(np.float32))).astype(np.uint8)
        if rng.random() < .5:
            rgb = np.clip(rgb.astype(np.float32) * rng.uniform(.8, 1.15) + rng.uniform(-12, 12), 0, 255).astype(np.uint8)
        inter = cv2.INTER_AREA if W < cw else cv2.INTER_CUBIC
        rgb, alpha = cv2.resize(np.ascontiguousarray(rgb), (W, H), interpolation=inter), cv2.resize(np.ascontiguousarray(alpha), (W, H), interpolation=inter)
        z = np.zeros((H, W), np.uint8)
        return (np.ascontiguousarray(rgb), np.ascontiguousarray(alpha), 0, z, z) + ((z,) if AXES else ())

    def __getitem__(self, i):
        return self._item_quota(i) if QUOTA else self._item(i)

    def _background(self, rng, W, H, domain):
        """MASK_QUOTA: a background of the domain; (float32 HxWx3, kind: 3 drawn or rendered, 1 filmed)."""
        if not hasattr(self, 'pools'):
            self.pools = {k: [Path(p) for p in v] for k, v in json.loads(Path(QUOTA).read_text(encoding='utf-8')).items()}
            d = Path(os.environ['MASK_CLIPART_DIR'])
            self.clips = [d / n for n in json.loads((d / 'keep.json').read_text(encoding='utf-8'))]  # paths relative to the folder

        def pick(files):
            return files[int(rng.integers(len(files)))]
        if domain == 'live':  # film and TV: the plates (the real captions' clean frames keep other screen text)
            return self._crop(rng, W, H, pick(self.plates)), 1
        if domain == 'flat':  # explainer scenes of line drawings, or drawn flat plates
            if rng.random() < .7:
                return clipart_scene(rng, W, H, self.clips), 3
            return self._crop(rng, W, H, pick(self.pools['flat'])), 3
        if domain == 'dense':  # real dense pictures, or dense drawings over a film plate
            if rng.random() < .6:
                return self._crop(rng, W, H, pick(self.pools['dense'])), 1
            out = self._crop(rng, W, H, pick(self.plates))
            dense_scene(rng, W, H, out, self.clips)
            return out, 1
        return self._crop(rng, W, H, pick(self.pools[domain])), 3  # 3d, 2d

    def _bank(self, kind):
        """MASK_OVERLAY_BANK (with MASK_QUOTA): the libass-rendered overlays of the kind (overlay_bank.py) and
        MASK_LOGO_BANK the brand marks (logo_bank.py), the training split; their file lists, loaded once."""
        if not hasattr(self, 'banks'):
            self.banks = {}
            ob, lb = os.environ.get('MASK_OVERLAY_BANK'), os.environ.get('MASK_LOGO_BANK')
            if ob:
                for k in ('sub', 'short', 'lower', 'title', 'vert', 'credit', 'opening', 'roll'):
                    self.banks[k] = sorted(f for f in (Path(ob) / k).glob('*.png') if not f.stem.endswith('_label'))
                meta = [json.loads(ln) for ln in (Path(ob) / 'meta.jsonl').read_text(encoding='utf-8').splitlines() if ln.strip()]
                self.bank_meta = {(m['kind'], m['n']): m for m in meta}
            if lb:
                self.banks['mark'] = sorted(Path(lb).glob('*.png'))
        return self.banks.get(kind) or []

    def _paste_bank(self, rng, kind, plate, alpha, W, H, extra=None):
        """One overlay of the bank kind onto the picture, where its kind stands on the canvas it was
        rendered for (scaled to the picture, the canvas's shape kept); its label into alpha (and extra)."""
        files = self._bank(kind)
        f = files[int(rng.integers(len(files)))]
        m = self.bank_meta[(kind, int(f.stem))]
        cw, ch = m['canvas']
        x0, y0, x1, y1 = m['box']
        look = np.asarray(Image.open(f), np.float32)
        lab = np.asarray(Image.open(f.with_name(f.stem + '_label.png')), np.float32) / 255
        s = min(W / cw, H / ch) * float(rng.uniform(.85, 1.15))
        nw, nh = max(2, int(round((x1 - x0) * s))), max(2, int(round((y1 - y0) * s)))
        if nw >= W or nh >= H:
            return
        look = cv2.resize(look, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        lab = cv2.resize(lab, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        # The overlay's place: its centre at the same share of the picture's width and height as on its canvas.
        cx, cy = (x0 + x1) / 2 / cw * W, (y0 + y1) / 2 / ch * H
        px = int(np.clip(cx - nw / 2 + rng.uniform(-.03, .03) * W, 0, W - nw))
        py = int(np.clip(cy - nh / 2, 0, H - nh))
        a = look[..., 3:] / 255
        sl = np.s_[py:py + nh, px:px + nw]
        plate[sl] = plate[sl] * (1 - a) + look[..., :3] * a
        alpha[sl] = np.maximum(alpha[sl], lab)
        if extra is not None:
            extra[sl] = np.maximum(extra[sl], lab)

    def _paste_mark(self, rng, plate, alpha, logo_alpha, W, H):
        """A brand mark near one of the picture's corners, in one colour (now and then half see-through),
        with a channel name beside it half the time: the mark is the logo mask, the name is text."""
        files = self._bank('mark')
        m = np.asarray(Image.open(files[int(rng.integers(len(files)))]), np.float32) / 255
        side = int(H * rng.uniform(.05, .12))
        k = side / max(m.shape)
        mw, mh = max(2, int(m.shape[1] * k)), max(2, int(m.shape[0] * k))
        m = cv2.resize(m, (mw, mh), interpolation=cv2.INTER_AREA)
        right, bottom = rng.random() < .6, rng.random() < .35
        px = int(W - mw - rng.uniform(.02, .06) * W) if right else int(rng.uniform(.02, .06) * W)
        py = int(H - mh - rng.uniform(.03, .08) * H) if bottom else int(rng.uniform(.03, .08) * H)
        colr = np.array([255, 255, 255], np.float32) if rng.random() < .6 else rng.uniform(0, 255, 3).astype(np.float32)
        op = 1. if rng.random() < .6 else float(rng.uniform(.4, .8))
        sl = np.s_[py:py + mh, px:px + mw]
        a = m[..., None] * op
        plate[sl] = plate[sl] * (1 - a) + colr * a
        logo_alpha[sl] = np.maximum(logo_alpha[sl], m)
        alpha[sl] = np.maximum(alpha[sl], m)
        if self._bank('credit') and rng.random() < .5:  # the channel's name beside the mark
            self._paste_bank(rng, 'credit', plate, alpha, W, H)

    def _real_title(self, rng, W, H):
        """MASK_REAL_TITLES=<dir> (12-01, the root-cause fix): a real title or credit frame of the training films
        (real_title_test2.py's layout: index.json, <kind>/<n>.png and <n>_label.png), cut to the picture's
        shape where at least half of its labelled text is kept; the label is the ink to protect. Kind 0 (a
        real frame, its letters not known), as the real captions."""
        if not hasattr(self, 'real_titles'):
            d = Path(REAL_TITLES)
            self.real_titles = [(d / r['kind'] / f"{r['n']:04d}.png", d / r['kind'] / f"{r['n']:04d}_label.png")
                                for r in json.loads((d / 'index.json').read_text())]
        f, lf = self.real_titles[int(rng.integers(len(self.real_titles)))]
        im = cv2.cvtColor(cv2.imread(str(f)), cv2.COLOR_BGR2RGB)
        lab = cv2.imread(str(lf), cv2.IMREAD_GRAYSCALE)
        fh, fw = im.shape[:2]
        cw, ch = (int(fh * W / H), fh) if fw * H > fh * W else (fw, int(fw * H / W))
        cw, ch = max(16, min(fw, cw)), max(16, min(fh, ch))
        total = max(1, int((lab > 127).sum()))
        for _ in range(8):
            x0, y0 = int(rng.integers(0, fw - cw + 1)), int(rng.integers(0, fh - ch + 1))
            if (lab[y0:y0 + ch, x0:x0 + cw] > 127).sum() >= total / 2:
                break
        else:
            return None
        rgb = cv2.resize(im[y0:y0 + ch, x0:x0 + cw], (W, H), interpolation=cv2.INTER_AREA if cw > W else cv2.INTER_CUBIC)
        a = cv2.resize(lab[y0:y0 + ch, x0:x0 + cw], (W, H), interpolation=cv2.INTER_AREA if cw > W else cv2.INTER_LINEAR)
        if rng.random() < .5:
            rgb, a = rgb[:, ::-1], a[:, ::-1]
        z = np.zeros((H, W), np.uint8)
        return (np.ascontiguousarray(rgb), np.ascontiguousarray(a), 0, z, z) + ((z,) if AXES else ())

    def _item_quota(self, i):
        """MASK_QUOTA: the item's background domain and text recipe by their fixed shares; the not-protected
        look-alikes (scene text, tilted text, piles, blobs, scene graphics) drawn by chance on every recipe."""
        rng = np.random.default_rng([self.seed, i])
        W, H = self.size(i)
        _K[0] = (GH / H) / (GW / W)
        domain = _slot(DOMAIN_SLOTS, self.seed, i, 51)
        recipe = _slot(RECIPE_SLOTS, self.seed, i, 52)
        if domain == 'realsub':
            share = float(os.environ.get('MASK_REAL_TITLE_SHARE', '.35'))  # of the real-caption domain
            real = self._real_title(rng, W, H) if REAL_TITLES and rng.random() < share else None
            if real is None:
                real = self.real_whole(rng, W, H)
            if real is not None:
                return real
            domain = 'live'
        plate, kind = self._background(rng, W, H, domain)
        alpha = np.zeros((H, W), np.float32)
        tilt_alpha = np.zeros((H, W), np.float32)
        logo_alpha = np.zeros((H, W), np.float32)
        vert = np.zeros((H, W), np.float32)
        rows = self.band_rows(W, H)
        wide = W * 9 >= H * 16

        def strip(height, y0):
            height = int(min(H, max(16, height)))
            y0 = int(np.clip(y0, 0, H - height))
            return np.s_[y0:y0 + height], height

        def lines(s, h, title=False):
            kept = plate[s].copy()
            a = caption(rng, W, h, plate[s])
            if a is not None and s.start > 0 and a[0].max() > .05:  # cut by the strip's top: not kept
                plate[s] = kept
                return
            if a is not None:
                alpha[s] = np.maximum(alpha[s], a)
        # Look-alikes that are part of the picture, before the copy that tells drawn ink from the picture.
        if AXES and rng.random() < .3:
            stacks(rng, W, H, plate)
        if rng.random() < .3:
            blobs(rng, W, H, plate)
        rng.random()  # the draw of a removed trial (repeated drawings), kept so that the pictures stay as trained
        before = plate.copy()
        if rng.random() < .14:  # graphics of the scene: their level words are text ink
            for _ in range(int(rng.integers(1, 3))):
                s, h = strip(rows, rng.uniform(0, H))
                a = np.ascontiguousarray(alpha[s])
                logo(rng, W, h, plate[s], None, word_alpha=a)
                alpha[s] = a
        if rng.random() < .35:  # text of the scene: ink, not protected
            scene_text(rng, W, H, plate, alpha, tilt_alpha)
        if rng.random() < .2:  # tilted text: not protected
            s, h = strip(rows, rng.uniform(0, H))
            a, t, v = (np.ascontiguousarray(x[s]) for x in (alpha, tilt_alpha, vert))
            distract(rng, W, h, plate[s], a, tilted=True, tilt_alpha=t, vert_alpha=v if AXES else None)
            alpha[s], tilt_alpha[s], vert[s] = a, t, v
        bank = bool(self._bank('sub'))
        # MASK_BANK_SUB: the share of the subtitle recipe the bank renders (12-01: at .7 the old captions' more
        # varied colours went missing, and grey serif credits with them).
        if recipe == 'subtitle' and bank and rng.random() < float(os.environ.get('MASK_BANK_SUB', '.7')):
            self._paste_bank(rng, 'short' if H > W else 'sub', plate, alpha, W, H)
        elif recipe == 'subtitle':
            for _ in range(int(rng.choice([1, 1, 2]))):
                if wide:
                    y0 = H - rows - rng.uniform(0, .06) * H if rng.random() < .85 else rng.uniform(0, .1) * H
                else:  # portrait and other shapes: from a third of the height down
                    y0 = rng.uniform(.3, 1.) * (H - rows)
                lines(*strip(rows, y0))
        elif recipe == 'title':
            u = rng.random()
            opening, roll = bool(self._bank('opening')), bool(self._bank('roll'))
            if bank and roll and u < .75:  # 12-01 (round cr): titles .25, credit rolls .2, film credits .15, lower thirds .15
                k = 'title' if u < .25 else 'roll' if u < .45 else 'opening' if u < .6 else 'lower'
                self._paste_bank(rng, k, plate, alpha, W, H)
            elif bank and u < .75:  # a rendered title, film credits (when rendered) or lower third
                k = 'title' if u < (.35 if opening else .5) else 'opening' if opening and u < .6 else 'lower'
                self._paste_bank(rng, k, plate, alpha, W, H)
            elif u < (.9 if roll else .875) or not bank and u < .5:
                lines(*strip(rows * rng.uniform(1., 2.2), rng.uniform(0, H)), title=True)
            else:
                overlay_title(rng, W, H, plate, alpha, tilt_alpha)
        elif recipe == 'logo' and self._bank('mark') and rng.random() < .6:
            self._paste_mark(rng, plate, alpha, logo_alpha, W, H)
        elif recipe == 'vertical' and bank and rng.random() < .6:
            self._paste_bank(rng, 'vert', plate, alpha, W, H, extra=vert)
        elif recipe == 'logo':
            for _ in range(1 if rng.random() < .8 else 2):
                s, h = strip(rows, 0 if rng.random() < .5 else H)
                a, la = np.ascontiguousarray(alpha[s]), np.ascontiguousarray(logo_alpha[s])
                logo(rng, W, h, plate[s], a, la)
                alpha[s], logo_alpha[s] = a, la
            if rng.random() < .4:  # a level notice or clock near the top corners
                s, h = strip(rows, 0)
                a = np.ascontiguousarray(alpha[s])
                distract(rng, W, h, plate[s], a, tilted=False)
                alpha[s] = a
        elif recipe == 'vertical':
            vertical_text(rng, W, H, plate, alpha, vert)
        return self._finish(rng, plate, before, alpha, tilt_alpha, logo_alpha, vert, kind, W, H)

    def _item(self, i):
        rng = np.random.default_rng([self.seed, i])
        W, H = self.size(i)
        _K[0] = (GH / H) / (GW / W)
        if rng.random() < self.real_share:
            real = self.real_whole(rng, W, H)
            if real is not None:
                return real
        plate, drawn = self.picture(rng, W, H)
        kind = 3 if drawn else 1
        any_angle = os.environ.get('MASK_TILT', 'neg') in ('pos', 'both')
        both = os.environ.get('MASK_TILT', 'neg') == 'both'
        alpha = np.zeros((H, W), np.float32)
        tilt_alpha = np.zeros((H, W), np.float32)
        logo_alpha = np.zeros((H, W), np.float32)
        vert = np.zeros((H, W), np.float32)
        rows = self.band_rows(W, H)
        wide = W * 9 >= H * 16

        def strip(height, y0):
            height = int(min(H, max(16, height)))
            y0 = int(np.clip(y0, 0, H - height))
            return np.s_[y0:y0 + height], height

        def scene_graphics():
            for _ in range(int(rng.integers(1, 4))):
                s, h = strip(rows, rng.uniform(0, H))
                if SCENE_WORD:  # MASK_SCENE_WORD=1 (a trial): their level words are text ink
                    a = np.ascontiguousarray(alpha[s])
                    logo(rng, W, h, plate[s], None, word_alpha=a)
                    alpha[s] = a
                else:
                    logo(rng, W, h, plate[s], None)
        scene = rng.random() < .14  # graphics of the scene, anywhere
        if scene and not SCENE_WORD:
            scene_graphics()
        if AXES and rng.random() < .3:  # piles and rows of the same shape: not text
            stacks(rng, W, H, plate)
        if BLOBS and rng.random() < .35:  # soft compact shapes in the corners: not logos
            blobs(rng, W, H, plate)
        before = plate.copy()
        if scene and SCENE_WORD:  # drawn after the copy, so that their words count as visible ink
            scene_graphics()
        n = int(rng.choice([0, 1, 1, 1, 1, 2, 2, 3]))
        for _ in range(n):
            if rng.random() < .7:  # a caption
                if wide:
                    y0 = H - rows - rng.uniform(0, .06) * H if rng.random() < .75 else rng.uniform(0, H - rows)
                else:
                    y0 = rng.uniform(.3, 1.) * (H - rows)
                s, h = strip(rows, y0)
            else:  # a title: larger letters, anywhere
                s, h = strip(rows * rng.uniform(1., 2.2), rng.uniform(0, H))
            kept = plate[s].copy()
            a = caption(rng, W, h, plate[s])
            if a is not None and s.start > 0 and a[0].max() > .05:
                # Cut by the strip's top: a band's edge, which a whole picture has not. Not kept.
                plate[s] = kept
                a = None
            if a is not None:
                alpha[s] = np.maximum(alpha[s], a)
        if rng.random() < (.36 if any_angle else .16):  # level text of the screen; text at any angle
            s, h = strip(rows, rng.uniform(0, H))
            a, t = np.ascontiguousarray(alpha[s]), np.ascontiguousarray(tilt_alpha[s])
            v = np.ascontiguousarray(vert[s])
            distract(rng, W, h, plate[s], a, tilted=None if any_angle else False, tilt_alpha=t, vert_alpha=v if AXES else None)
            alpha[s], tilt_alpha[s], vert[s] = a, t, v
        if AXES and rng.random() < .4:  # columns of upright characters: a title or a name
            vertical_text(rng, W, H, plate, alpha, vert)
        if AXES and rng.random() < .25:  # small level text near the top corners: a watermark, a notice
            s, h = strip(rows, 0)
            a = np.ascontiguousarray(alpha[s])
            distract(rng, W, h, plate[s], a, tilted=False)
            alpha[s] = a
        logos = float(os.environ.get('MASK_LOGO', '.2'))
        if rng.random() < logos:  # a logo near one of the picture's own corners
            for _ in range(1 if rng.random() < .8 else 2):
                s, h = strip(rows, 0 if rng.random() < .5 else H)
                a, la = np.ascontiguousarray(alpha[s]), np.ascontiguousarray(logo_alpha[s])
                logo(rng, W, h, plate[s], a, la if both else None)
                alpha[s], logo_alpha[s] = a, la
        return self._finish(rng, plate, before, alpha, tilt_alpha, logo_alpha, vert, kind, W, H)

    def _finish(self, rng, plate, before, alpha, tilt_alpha, logo_alpha, vert, kind, W, H):
        """The visible ink, blur, noise, JPEG and the item's parts."""
        logo_alpha = visible(logo_alpha, plate, before, max(1, round(W / 960)))
        alpha = visible(alpha, plate, before, max(1, round(W / 960)))
        tilt_alpha = np.minimum(tilt_alpha, alpha)
        vert = np.minimum(vert, alpha)
        if rng.random() < .3:
            sigma = float(rng.uniform(.3, .8))
            plate = cv2.GaussianBlur(plate, (0, 0), sigma)
            alpha, tilt_alpha, logo_alpha, vert = (cv2.GaussianBlur(x, (0, 0), sigma) for x in (alpha, tilt_alpha, logo_alpha, vert))
        if rng.random() < .3:
            noise = np.empty(plate.shape, np.float32)
            cv2.setRNGSeed(int(rng.integers(1 << 30)))
            cv2.randn(noise, 0, float(rng.uniform(.5, 3.)))
            plate = plate + noise
        rgb = np.clip(plate, 0, 255).astype(np.uint8)
        if os.environ.get('MASK_AUG', '1') == '1' and rng.random() < .12:
            rgb = as_hdr_desktop(rgb, float(rng.uniform(1., 6.)))
        if rng.random() < .45:
            ok, buf = cv2.imencode('.jpg', rgb[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(45, 96))])
            rgb = cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1]
        u8 = lambda x: np.rint(x * 255).astype(np.uint8)  # noqa: E731
        if AXES:  # all ink, kind, ink of no line, ink of a column, a logo's whole mark
            return (np.ascontiguousarray(rgb), u8(alpha), kind, u8(tilt_alpha), u8(vert), u8(logo_alpha))
        return (np.ascontiguousarray(rgb), u8(alpha), kind, u8(tilt_alpha), u8(logo_alpha))


if __name__ == '__main__':
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    ds = Pictures(1, seed=int(sys.argv[2]) if len(sys.argv) > 2 else 5)
    for i in range(int(sys.argv[3]) if len(sys.argv) > 3 else 16):
        item = ds[i * 3]
        rgb, a, kind, t, lg = item[:4] + item[-1:]
        if AXES:  # protected: ink of a line or a column, and a logo's whole mark
            a = np.maximum(np.maximum(a.astype(np.int16) - t, 0).astype(np.uint8), lg)
        show = rgb.copy()
        show[a >= 38] = (show[a >= 38] * .3 + np.array([40, 235, 40]) * .7).astype(np.uint8)
        show[(lg >= 38) & (a < 38)] = (show[(lg >= 38) & (a < 38)] * .3 + np.array([60, 120, 255]) * .7).astype(np.uint8)
        show[t >= 38] = (show[t >= 38] * .3 + np.array([255, 160, 40]) * .7).astype(np.uint8)
        side = np.concatenate([rgb, show], 1)
        scale = 1600 / side.shape[1]
        Image.fromarray(side).resize((1600, int(side.shape[0] * scale))).save(out / f'{i:02d}_{rgb.shape[1]}x{rgb.shape[0]}_k{kind}.jpg', quality=85)
