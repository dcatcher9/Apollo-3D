"""Whole pictures for the text mask model: the network reads the whole picture, scaled to 960x544.

item(i) -> (rgb uint8 HxWx3, all ink uint8 HxW, kind, ink of no line (tilted, scene) uint8 HxW, ink of a column
uint8 HxW, the overlay units' boxes UNIT_LIMIT x 4, free ink uint8 HxW, a logo's whole mark uint8 HxW).
The balanced sampler (MASK_QUOTA=<pools.json>, required): the item's picture shape, background domain and text
recipe by fixed shares (_slot), the not-protected look-alikes drawn by chance on every recipe. Text: captions as
synth.caption draws them and the overlay bank's renders (subtitles, titles, credit rolls, film credits, lower
thirds, columns, character cards, scene-change captions, decorated columns), decorative titles, columns of upright
characters, corner logos and brand marks (whose word is text ink and whose whole mark is the logo mask), real
captions and real titles on their whole frame; scene text, tilted text and graphics of the scene. Tilted text is
drawn by the angle the network sees after the picture is stretched to 960x544 (synth.picture_angle).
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
from model import GH, GW  # noqa: E402
from synth import EN_FONTS, JA_FONTS, ZH_FONTS, Bands, caption, colours, distract, font, logo, phrase, visible  # noqa: E402
from synth import matched_spacing  # noqa: E402


def separator(fnt, sep):
    """The separator a column is drawn with: sep, or the middle dot '·' (in every Chinese and Japanese font) when
    the font lacks sep and would draw its missing-glyph box (audit 5 F1: '・' in six Chinese fonts, item 746)."""
    return '·' if sep and not synth.has_glyph(fnt, sep) else sep


def vertical_text(rng, W, H, plate, alpha, vert, columns=None, sep=None, spread=(.3, 1.2)):
    """One to four columns of upright characters drawn on the screen, as titles and names are: text to
    protect, standing in a column. columns: how many (else drawn); sep: a separator character set between each
    column's two or three pieces (张三·李四), else one phrase; spread: the gap between columns in glyph sizes.
    Returns each column's box (x0, y0, x1, y1) and the text's colour."""
    lang = 'zh' if rng.random() < .7 else 'ja'
    size = max(12, int(H * rng.uniform(.025, .09)))
    fnt = font(str(rng.choice(ZH_FONTS if lang == 'zh' else JA_FONTS)), size)
    sep = separator(fnt, sep)
    x = rng.uniform(.03, .3) * W if rng.random() < .4 else rng.uniform(.7, .95) * W if rng.random() < .5 else rng.uniform(.03, .95) * W
    y = rng.uniform(.03, .6) * H
    fc, oc = colours(rng)
    ow = 0 if rng.random() < .4 else max(1, int(size * rng.uniform(.03, .08)))
    way = 1 if rng.random() < .5 else -1  # the columns follow each other one way, never onto each other
    boxes = []
    for k in range(columns or int(rng.choice([1, 1, 2, 2, 3, 4]))):
        if sep:
            pieces = [phrase(rng, lang).replace(' ', '')[:int(rng.integers(2, 5))]
                      for _ in range(int(rng.integers(2, 4)))]
            chars = sep.join(p for p in pieces if p)
        else:
            chars = phrase(rng, lang).replace(' ', '')[:int(rng.integers(2, 13))]
        while True:  # a column fits the picture: characters are dropped from its end until it does
            txt = '\n'.join(chars)
            box = ImageDraw.Draw(Image.new('L', (8, 8))).multiline_textbbox((0, 0), txt, font=fnt, stroke_width=ow,
                                                                            spacing=int(size * .1))
            tw, th = int(box[2] - box[0]) + 8, int(box[3] - box[1]) + 8
            if th <= .95 * H or len(chars) <= 2:
                break
            chars = chars[:-1].rstrip(sep) if sep else chars[:-1]  # never ending in a separator
        fill_t, both_t = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
        ImageDraw.Draw(fill_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, align='center',
                                              spacing=matched_spacing(fnt, int(size * .1), 0, ow))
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
        boxes.append((x0, y0, x1, y1))
        x = x0 + (tw + size * rng.uniform(*spread)) * way
    return boxes, fc


FONTS = {'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}


def _lines(rng, lang, most=14):
    lines = [phrase(rng, lang)[:int(rng.integers(2, most))].strip() or 'OPEN' for _ in range(int(rng.choice([1, 1, 1, 2, 3])))]
    txt = '\n'.join(lines)
    return txt.upper() if lang == 'en' and rng.random() < .5 else txt


PERSPECTIVE = .15  # of the editor's signs that are not level, the share in perspective (the rest are turned flat)


def scene_text(rng, W, H, plate, alpha, scene, free, n=None, board_alpha=None, editor=False):
    """Text that belongs to the scene (owner 1 December 2026): letters on a surface of the
    picture (a sign, a label, a page, or the surface itself) seen in perspective, lit, blurred and grainy
    with it and sometimes partly hidden; a third of them face the camera level. The letters go into alpha; for the
    old maps they also go into scene, or into free for a level word with no board (synth2.py labels them as any
    drawn text, by size and contrast). n: how many (default 1 or 2).
    The label is the letters' shape, however worn their paint (audit G8). board_alpha, if given, takes the board's
    shape (synth2.py: a plate, not text). Returns the largest defocus drawn (Gaussian sigma, full-size pixels).
    editor (synth2.py, owner 12-06): the sign as a person editing a video adds one, with no light of the picture on
    it, no worn paint, nothing in front of it, no blur and no grain; a sign that is not level is turned flat in the
    picture (up to 30 degrees), and only PERSPECTIVE of those are in perspective; returns 0."""
    blur = 0.
    for _ in range(int(rng.integers(1, 3)) if n is None else n):
        lang = str(rng.choice(['zh', 'en', 'en', 'ja']))
        size = max(10, int(H * rng.uniform(.025, .12)))
        fnt = font(str(rng.choice(FONTS[lang])), size)
        txt = _lines(rng, lang)
        upright = lang != 'en' and rng.random() < .35
        if upright:  # a vertical sign or plaque (owner 1 December 2026: horizontal and vertical)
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
        # an editor's angled text is turned flat in the picture; perspective is what marks a real sign (owner 12-06:
        # of the real frames' tilted overlay titles none is in perspective), so few of the editor's signs have it
        flat = editor and not level and rng.random() >= PERSPECTIVE
        facing = level or flat
        yaw = rng.uniform(-.06, .06) if facing else rng.uniform(-.45, .45)
        pitch = rng.uniform(-.04, .04) if facing else rng.uniform(-.35, .35)
        if flat:  # no perspective at all
            yaw, pitch, roll = 0., 0., rng.uniform(-30, 30)
        else:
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
        lit = 1. if editor else np.clip(ambient / max(1., ambient.mean()), .5, 1.5)
        # A level word facing the camera with no surface behind it looks like an overlay title: it always
        # stands on a board (12-01: such words, not protected, were what the titles' misses looked like).
        board = rng.random() < BOARD if level else rng.random() < .6
        bc = ambient * (1 - (t := rng.uniform(.3, .85))) + (plain := rng.integers(0, 256, 3)) * t
        if editor:  # a colour an editor picks, not one pulled toward the picture's
            bc = plain.astype(np.float32)
        dark = (bc.mean() if board else ambient.mean()) > 128
        tc = rng.integers(0, 70, 3) if dark else rng.integers(185, 256, 3)
        if rng.random() < .35:
            tc = rng.integers(0, 256, 3)
        tc = tc.astype(np.float32) * (.75 + .25 * lit)
        bc = bc.astype(np.float32) * (.8 + .2 * lit)
        # Light across the plane: a gradient over the warped tile.
        gx, gy = np.meshgrid(np.linspace(-1, 1, ow, dtype=np.float32), np.linspace(-1, 1, oh, dtype=np.float32))
        light = np.clip(rng.uniform(.75, 1.05) + rng.uniform(-.25, .25) * gx + rng.uniform(-.25, .25) * gy, .45, 1.3)[..., None]
        op = rng.uniform(.8, 1.) if rng.random() < .7 else rng.uniform(.5, .8)  # worn paint: the look, not the label
        if editor:
            op, light = 1., 1.
        wo = wi * op
        wb = None
        if board:
            wb = cv2.warpPerspective(np.ones((th, tw), np.float32), M, (ow, oh), flags=cv2.INTER_LINEAR)
            la = np.maximum(wb, wo)
            col = (wb[..., None] * bc * (1 - wo[..., None]) + wo[..., None] * tc) / np.maximum(la[..., None], 1e-3)
        else:
            la, col = wo, np.broadcast_to(tc, (oh, ow, 3)).astype(np.float32)
        col = col * light
        if rng.random() < .3 and not editor:  # something in front: a pole, a branch, a hand
            hid = np.zeros((oh, ow), np.float32)
            if rng.random() < .5:
                c0 = int(rng.uniform(.1, .8) * ow)
                hid[:, c0:c0 + max(2, int(ow * rng.uniform(.05, .3)))] = 1
            else:
                cv2.circle(hid, (int(rng.uniform(0, ow)), int(rng.uniform(0, oh))), int(min(ow, oh) * rng.uniform(.2, .6)), 1., -1)
            la, wi = la * (1 - hid), wi * (1 - hid)
            wb = None if wb is None else wb * (1 - hid)
        # out of focus with its depth: lightly, or (audit 2 D1) on SCENE_BLUR of the signs by a share of the glyph
        # height up to .35, so the focus rule's three verdicts are all drawn (glyph height ~ .75 of the size)
        sigma = float(rng.uniform(0, .35) * .75 * size if rng.random() < SCENE_BLUR else rng.uniform(.4, 2.2))
        if editor:
            plate[y0:y0 + oh, x0:x0 + ow] = region * (1 - la[..., None]) + col * la[..., None]
        else:
            blur = max(blur, sigma)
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
        if level and not board:  # a level word with no surface looks laid on: free
            free[s] = np.maximum(free[s], wi)
        else:
            scene[s] = np.maximum(scene[s], wi)
        if board_alpha is not None and wb is not None:
            board_alpha[s] = board_alpha[s] * (1 - la)  # a board hides what was under it
            board_alpha[s] = np.maximum(board_alpha[s], wb if editor else cv2.GaussianBlur(wb, (0, 0), sigma))
    return blur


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
    ang = 0. if rng.random() < .5 else float(rng.uniform(-OVERLAY_MAX, OVERLAY_MAX))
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
    op = 1. if rng.random() < .6 else rng.uniform(FAINT_MIN, .85)  # a faint title over the picture (FAINT_MIN)
    r = plate[s_]
    r = r * (1 - op * e[..., None]) + op * e[..., None] * ec
    r = r * (1 - op * b[..., None]) + op * b[..., None] * np.asarray(oc, np.float32)
    r = r * (1 - op * f[..., None]) + op * f[..., None] * fill_col
    plate[s_] = r
    cover = op * np.maximum(b, e)  # what the title hides is gone, the scene's ink included
    alpha[s_] = np.maximum(alpha[s_] * (1 - cover), np.maximum(b, e))
    scene[s_] = scene[s_] * (1 - np.maximum(b, e))


def _luma(c):
    return c[..., 0] * .2126 + c[..., 1] * .7152 + c[..., 2] * .0722


def restyle_colour(rng, region):
    """RESTYLE: a neutral grey, or a colour within 25 of the region's mean brightness and far from its colour."""
    bg = region.reshape(-1, 3).mean(0)
    if rng.random() < .5:
        return np.full(3, rng.uniform(120, 230), np.float32)
    c = rng.uniform(0, 255, (96, 3)).astype(np.float32)
    dy = np.abs(_luma(c) - _luma(bg))
    far = np.linalg.norm(c - bg, axis=1)
    score = np.where(dy < 25, far, -dy)
    return c[int(np.argmax(score))]


def hud_frame(rng, W, H, plate):
    """HUD: a frame over the whole picture (corner brackets, broken edge lines, ticks, a glow). Not ink."""
    canvas = np.zeros((H, W), np.float32)
    m = int(min(W, H) * rng.uniform(.02, .08))
    lw = max(1, int(H * rng.uniform(.002, .006)))
    x0, y0, x1, y1 = m, m, W - 1 - m, H - 1 - m

    def seg(a, b):
        cv2.line(canvas, (int(a[0]), int(a[1])), (int(b[0]), int(b[1])), 1., lw, cv2.LINE_AA)
    for (ax, ay), (bx, by) in (((x0, y0), (x1, y0)), ((x1, y0), (x1, y1)), ((x1, y1), (x0, y1)), ((x0, y1), (x0, y0))):
        if rng.random() < .3:
            continue  # an edge left open
        if rng.random() < .5:
            seg((ax, ay), (bx, by))
        else:  # broken into dashes
            k = int(rng.integers(3, 12))
            for j in range(k):
                t0, t1 = j / k, j / k + rng.uniform(.3, .8) / k
                seg((ax + (bx - ax) * t0, ay + (by - ay) * t0), (ax + (bx - ax) * t1, ay + (by - ay) * t1))
    L = min(W, H) * rng.uniform(.05, .15)
    thick = lw * int(rng.integers(1, 4))
    for cx, cy, sx, sy in ((x0, y0, 1, 1), (x1, y0, -1, 1), (x1, y1, -1, -1), (x0, y1, 1, -1)):  # corner brackets
        if rng.random() < .85:
            d = m * rng.uniform(.2, .7)
            pts = np.int32([[cx + sx * (L + d), cy + sy * d], [cx + sx * (d + L * .2), cy + sy * d],
                            [cx + sx * d, cy + sy * (d + L * .2)], [cx + sx * d, cy + sy * (L + d)]])
            cv2.polylines(canvas, [pts], False, 1., thick, cv2.LINE_AA)
    for _ in range(int(rng.integers(0, 10))):  # ticks and short bars along the edges
        if rng.random() < .5:
            x = rng.uniform(x0, x1)
            y = y0 if rng.random() < .5 else y1
            seg((x, y), (x + rng.uniform(.02, .12) * W, y))
        else:
            y = rng.uniform(y0, y1)
            x = x0 if rng.random() < .5 else x1
            seg((x, y), (x, y + rng.uniform(.02, .12) * H))
    col = [np.float32([200, 235, 255]), np.float32([255, 255, 255]), np.float32([232, 190, 95]),
           rng.uniform(100, 255, 3).astype(np.float32)][int(rng.integers(4))]
    a = canvas * float(rng.uniform(.5, 1.))
    if rng.random() < .6:  # a glow
        a = np.maximum(a, cv2.GaussianBlur(canvas, (0, 0), lw * rng.uniform(2, 5)) * float(rng.uniform(.3, .7)))
    plate[:] = plate * (1 - a[..., None]) + col * a[..., None]


def stacks(rng, W, H, plate, alpha=None):
    """Graphics of the scene that stand in a column or a row as characters do, but are not text: the
    same symbol or shape repeated, as coins in a pile, windows of a tower, beads, rungs, icons in a
    menu. alpha, if given, takes their shapes (synth2.py labels them ignore and counts them with the icons, audit
    G5.2)."""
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
            if alpha is not None:
                alpha[y0:y0 + th, x0:x0 + tw] = np.maximum(alpha[y0:y0 + th, x0:x0 + tw], t)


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


def hatching(rng, W, H, plate):
    """Two to seven pen-drawn shapes (boxes, ellipses, slabs) outlined in a dark pen and shaded with close
    parallel strokes, sometimes cross-hatched, as explainer videos shade buildings, clothes and furniture. Not text."""
    pen = tuple(float(v) for v in rng.integers(0, 60, 3))
    lw = max(1, int(round(H * rng.uniform(.0015, .004))))
    img = plate.astype(np.float32)
    for _ in range(int(rng.integers(2, 8))):
        w, h = W * rng.uniform(.03, .2), H * rng.uniform(.05, .35)
        x0, y0 = rng.uniform(0, W - w), rng.uniform(0, H - h)
        m = np.zeros((H, W), np.uint8)
        if rng.random() < .6:
            cv2.rectangle(m, (int(x0), int(y0)), (int(x0 + w), int(y0 + h)), 255, -1)
        else:
            cv2.ellipse(m, (int(x0 + w / 2), int(y0 + h / 2)), (int(w / 2), int(h / 2)), float(rng.uniform(0, 180)),
                        0, 360, 255, -1)
        strokes = np.zeros((H, W), np.uint8)
        gap = max(2., H * rng.uniform(.004, .012))
        one = rng.random() < .6  # the draws in their old order
        a0 = rng.uniform(0, math.pi)
        for ang in ([a0] if one else [a0, a0 + rng.uniform(.6, 1.5)]):
            dx, dy = math.cos(ang), math.sin(ang)
            reach = int(math.hypot(w, h)) + 2
            cx, cy = x0 + w / 2, y0 + h / 2
            for t in np.arange(-reach / 2, reach / 2, gap):
                px, py = cx - dy * t, cy + dx * t
                cv2.line(strokes, (int(px - dx * reach), int(py - dy * reach)),
                         (int(px + dx * reach), int(py + dy * reach)), 255, lw, cv2.LINE_AA)
        a = (strokes.astype(np.float32) / 255 * (m > 0))
        edge = cv2.morphologyEx(m, cv2.MORPH_GRADIENT, np.ones((lw + 1, lw + 1), np.uint8)).astype(np.float32) / 255
        a = np.maximum(a, edge)[..., None]
        img = img * (1 - a) + np.array(pen, np.float32) * a
    plate[:] = img


def line_art_dense(rng, W, H, plate, files):
    """DENSE_LINES (12-02, after round ly): one dense pen drawing on a light plate (hatched shapes, a skyline's
    window grids, a ring or heap of small figures), the fine detail the model took for text in explainer videos."""
    k = rng.random()
    if k < .4:
        hatching(rng, W, H, plate)
    elif k < .7:
        skyline(rng, W, H, plate)
    else:
        crowd(rng, W, H, plate, files)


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
    """Soft compact shapes of the scene in the picture's corners, as clouds, bushes, puffs of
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
        sigma = float(rng.uniform(.5, 4.))
        # blurred and blended within the shape's box widened by the blur's reach (its kernel is 8 sigma + 1 wide, so
        # nothing reaches farther; at the picture's edges the crop's border is the picture's): the same picture
        # to the blur's float rounding (3e-5 levels)
        m = np.asarray(m)
        bx, by, bw, bh = cv2.boundingRect(m)
        k = int(math.ceil(4 * sigma)) + 2
        box = np.s_[max(0, by - k):min(H, by + bh + k), max(0, bx - k):min(W, bx + bw + k)]
        a = cv2.GaussianBlur(m[box].astype(np.float32) / 255, (0, 0), sigma)[..., None]
        y0, x0 = int(np.clip(cy, 0, H - 1)), int(np.clip(cx, 0, W - 1))
        base = plate[y0, x0]
        col = np.clip(base + rng.uniform(-90, 90, 3) if rng.random() < .6 else rng.uniform(0, 255, 3), 0, 255).astype(np.float32)
        plate[box] = plate[box] * (1 - a * rng.uniform(.5, 1.)) + a * rng.uniform(.5, 1.) * col


# MASK_QUOTA=<pools.json> (required; owner 1 December 2026: a balanced training set, so that a test group's kind of
# picture is never left to chance): fixed shares instead of independent dice. Every 10 batches have the
# same shapes, every 20 pictures the same background domains and the same text recipes, each in its own
# shuffled order. pools.json lists the background files of the 3d, 2d, flat and dense domains (split by
# source from the test set); the live domain is the film plates and the real captions' clean frames.
QUOTA = os.environ.get('MASK_QUOTA')
REAL_TITLES = os.environ.get('MASK_REAL_TITLES')
# The share of the real-caption domain that is a real title frame (MASK_REAL_TITLES).
REAL_TITLE_SHARE = .15
# The share of the subtitle recipe the bank renders (12-01: at .7 the old captions' more varied colours went
# missing, and grey serif credits with them).
BANK_SUB = .3
# The largest turn of a decorative title, in degrees.
OVERLAY_MAX = 4.
# 12-02 live test (short drama in a browser): what the candidate tore or missed, and what it took in the corners.
# MASK_OVERLAY_BANK_EXTRA=<dir>: overlay_bank.py's 'card', 'time' and 'deco' kinds, a bank of their own. With it,
# CARDS (share of the vertical recipe that is a character card) and TIMES (share of the title recipe that is a
# scene-change caption, two fifths of them on a darkened picture). See-through watermarks are not drawn (owner 12-02:
# free, text the model may protect; runs from round 4 have none). Small bright dots in the corners, and scene
# characters touching a brand mark (mark_neighbours), both not protected (the logo head took a star and the strokes
# of a flag's characters beside the mark).
EXTRA_BANK = os.environ.get('MASK_OVERLAY_BANK_EXTRA')
CARDS = .5
# DECO (owner 12-02: the vertical and decoration lines): the share of the vertical recipe's other items that are the
# bank's 'deco' columns, lines beside them or a frame around them (in full_synth's old labels all protected; in synth2's
# the lines and frames are graphics, not text).
DECO = .5
TIMES = .3
# Round 3 (12-02, after outside advice): FAINT_MIN (owner 12-02, with the outside advice): protected overlays are at
# least this opaque (a drawn faint title from it, a bank overlay rendered fainter, as a film credit's fade, raised to
# FAINT_MIN..1). Before, faint titles from .4 and watermarks up to .62 taught opposite answers for the same look.
FAINT_MIN = .75
# The free map (owner 12-02, the three-label rule of apply_labels.py: positive, negative, ignore): flat tilted text
# laid on the picture (distract's tilted lines) is overlay text the model is free to protect or not, so it is IGNORED
# (the item's 'free' map, before the logo's mark) instead of taught as not protected. So are words that look laid on
# the picture though drawn as the scene's: scene_text's level words with no board, and the flat characters beside a
# brand mark (mark_neighbours), which nothing tells from an overlay, and marks and logos fainter than FAINT_MIN. Text
# of the scene on a surface or in perspective stays negative; tilted titles (overlay_title) stay protected. The losses
# (train.py) take free cells as 'ignore'.
# RESTYLE: the share of the bank's protected overlays drawn in one flat colour without their outline: half of
# them a neutral grey, half a colour about as bright as the picture behind (told apart by its colour only, as the
# grey brush title of live frame 4 is from its orange sky).
RESTYLE = .3
# BOARD: the share of level scene text that stands on a board. Level scene text also stands alone, so that a frame
# around text is not what tells scene text from an overlay.
BOARD = .5
# SCENE_BLUR (audit 2 D1): the share of signs drawn out of focus by a share of their glyph height.
SCENE_BLUR = .4
# HUD: the share of items with a frame over the whole picture, as a game or a 'system' screen draws (live frame
# 6): corner brackets, broken edge lines and ticks, with a glow; half of them over a blurred picture. Graphics, not ink.
HUD = .15
# LINE_NEG (12-02, after round lx): the share of items with thin lines of the picture alone, away from any
# overlay text (a drawn figure's trouser legs, poles, chair legs, frames): not protected. With the protected
# divider lines of round lx, the model took the long upright strokes of explainer drawings as dividers.
LINE_NEG = .35
# DENSE_LINES (12-02, after round ly): the share of the flat domain's explainer scenes that also get a dense pen
# drawing (line_art_dense); with it, half the dense domain's synthetic scenes are such a drawing on white or paper.
DENSE_LINES = .6
# MARK_MIN (owner 12-02, with the host's least logo size): no mark narrower than this share of the height in either
# direction (the width's share scaled to the picture's shape); a smaller one is grown.
MARK_MIN = .025
# The overlay units (owner 12-02: the model gives the boxes): each item also gives the boxes of its overlay units, as
# the generator pastes them: a subtitle (one or two lines), a title, a credit block, a character card, a mark, a
# channel name, a notice, a column, a scene-change caption; not scene text or tilted text. The real
# frames' units are the connected parts of their labels, grown along their lines. Up to UNIT_LIMIT boxes, as
# (x0, y0, x1, y1) shares of the picture; -1 where there are fewer.
UNIT_LIMIT = 16


def unit_box(mask, dy=0, dx=0):
    """The box of a mask's set pixels, moved by (dy, dx), or None when it has fewer than 20."""
    ys, xs = np.nonzero(mask)
    if len(ys) < 20:
        return None
    return (xs.min() + dx, ys.min() + dy, xs.max() + 1 + dx, ys.max() + 1 + dy)


def unit_boxes(units, W, H):
    out = np.full((UNIT_LIMIT, 4), -1., np.float32)
    for i, b in enumerate([b for b in units if b is not None][:UNIT_LIMIT]):
        out[i] = (b[0] / W, b[1] / H, b[2] / W, b[3] / H)
    return out


def label_units(label, W, H):
    """The units of a real frame: its label's ink grown along lines (2% of the width, 1.2% of the height) and
    8-connected, each part's ink box."""
    ink = label > 127
    grown = cv2.dilate(ink.astype(np.uint8), np.ones((max(1, int(H * .012)), max(1, int(W * .02))), np.uint8))
    n, lab, st, _ = cv2.connectedComponentsWithStats(grown, connectivity=8)
    return [unit_box(ink & (lab == i)) for i in range(1, n)]


def scene_lines(rng, W, H, plate):
    """One to six thin strokes of the picture, mostly upright, single or in parallel pairs, a little wobbly
    and sometimes leaning, mostly dark on the picture: part of the picture, not ink."""
    for _ in range(int(rng.integers(1, 7))):
        m = np.zeros((H, W), np.uint8)
        length = H * float(rng.uniform(.06, .5))
        width = max(1, int(round(H * float(rng.uniform(.0015, .007)))))
        upright = rng.random() < .75
        lean = np.deg2rad(rng.uniform(-10, 10) if rng.random() < .6 else 0)
        x, y = float(rng.uniform(0, W)), float(rng.uniform(0, H))
        gaps = [0.] if rng.random() < .5 else [0., H * float(rng.uniform(.008, .06))]
        n = 8
        t = np.linspace(0, 1, n)
        wob = rng.normal(0, H * .002, n) if rng.random() < .6 else np.zeros(n)
        for g in gaps:
            if upright:
                xs = x + g + t * length * np.sin(lean) + wob
                ys = y + t * length
            else:
                xs = x + t * length
                ys = y + g + t * length * np.sin(lean) + wob
            pts = np.round(np.stack([xs, ys], 1) * 16).astype(np.int32)[None]
            cv2.polylines(m, pts, False, 255, width, cv2.LINE_AA, shift=4)
        bx, by, bw, bh = cv2.boundingRect(m)  # blended where the line is: the same picture, a frame's cost saved
        box = np.s_[by:by + bh, bx:bx + bw]
        a = (m[box].astype(np.float32) / 255 * float(rng.uniform(.7, 1.)))[..., None]
        c = np.array(rng.uniform(0, 60, 3) if rng.random() < .7 else rng.uniform(0, 255, 3), np.float32)
        plate[box] = plate[box] * (1 - a) + c * a


def corner_dots(rng, W, H, plate):
    """One to eight small bright dots (stars, bokeh, sparks) in the picture's corners: part of the picture."""
    for _ in range(int(rng.integers(1, 9))):
        x = W * (rng.uniform(0, .28) if rng.random() < .5 else rng.uniform(.72, 1))
        y = H * (rng.uniform(0, .28) if rng.random() < .5 else rng.uniform(.72, 1))
        r = max(1., W * float(rng.uniform(.0012, .006)))
        pad = int(r * 4) + 2
        x0, y0 = int(np.clip(x - pad, 0, W - 1)), int(np.clip(y - pad, 0, H - 1))
        x1, y1 = min(W, x0 + 2 * pad), min(H, y0 + 2 * pad)
        if x1 - x0 < 3 or y1 - y0 < 3:
            continue
        yy, xx = np.mgrid[y0:y1, x0:x1]
        d = np.hypot(xx - x, yy - y)
        a = (np.clip(r + .5 - d, 0, 1) * rng.uniform(.6, 1.))[..., None]
        a = cv2.GaussianBlur(a[..., 0], (0, 0), max(.3, r * float(rng.uniform(.1, .6))))[..., None]
        c = np.array([255, 255, 255] if rng.random() < .5 else rng.uniform(170, 255, 3), np.float32)
        plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - a) + c * a


def mark_neighbours(rng, W, H, plate, alpha, scene, box):
    """One to three big characters of the scene (a flag's, a sign's) touching a brand mark's box from the picture's
    inside, drawn before the mark, into alpha (synth2.py: text like any other, by its size and contrast)."""
    x0, y0, x1, y1 = box
    side = max(x1 - x0, y1 - y0)
    for _ in range(int(rng.integers(1, 4))):
        size = max(10, int(side * rng.uniform(.6, 1.6)))
        lang = 'zh' if rng.random() < .7 else 'en'
        fnt = font(str(rng.choice(ZH_FONTS if lang == 'zh' else EN_FONTS)), size)
        ch = (phrase(rng, 'zh').replace(' ', '') or '屠')[:1] if lang == 'zh' else str(rng.choice(list('AEKMRSWX')))
        bb = fnt.getbbox(ch)
        tw, th = bb[2] - bb[0] + 4, bb[3] - bb[1] + 4
        tile = Image.new('L', (tw, th), 0)
        ImageDraw.Draw(tile).text((2 - bb[0], 2 - bb[1]), ch, font=fnt, fill=255)
        ink = np.asarray(tile, np.float32) / 255
        gap = side * float(rng.uniform(-.15, .1))
        where = rng.random()
        if where < .4:  # left of the mark, towards the picture's middle when the mark is on the right
            px, py = (x0 - tw - gap if x0 > W / 2 else x1 + gap), y0 + rng.uniform(-.3, .8) * (y1 - y0)
        elif where < .8:  # above or below it
            px, py = x0 + rng.uniform(-.6, .6) * (x1 - x0), (y0 - th - gap if y0 > H / 2 else y1 + gap)
        else:  # diagonal
            px, py = (x0 - tw if x0 > W / 2 else x1), (y0 - th if y0 > H / 2 else y1)
        px, py = int(np.clip(px, 0, W - tw)), int(np.clip(py, 0, H - th))
        if tw >= W or th >= H:
            continue
        c = np.array(rng.uniform(0, 90, 3) if rng.random() < .6 else rng.uniform(0, 255, 3), np.float32)
        a = ink[..., None] * float(rng.uniform(.7, 1.))
        sl = np.s_[py:py + th, px:px + tw]
        plate[sl] = plate[sl] * (1 - a) + c * a
        alpha[sl] = np.maximum(alpha[sl], ink)
        scene[sl] = np.maximum(scene[sl], ink)


SHAPE_SLOTS = ['wide'] * 6 + ['portrait'] * 2 + ['other'] * 2  # 60% 16:9, 20% portrait video, 20% others
PORTRAIT = [(1080, 1920), (1080, 1920), (1080, 1350)]  # 9:16 shorts, 4:5
# 1:1 twice (round c21: a twentieth of the pictures; at one in 35 its batches of one shape came too seldom)
OTHER = [(1440, 1080), (1080, 1080), (1080, 1080), (1620, 1080), (2560, 1080), (1920, 1200), (3440, 1440),
         (3840, 1080)]
DOMAIN_SLOTS = ['live'] * 5 + ['3d'] * 3 + ['2d'] * 4 + ['flat'] * 3 + ['dense'] * 2 + ['realsub'] * 3
RECIPE_SLOTS = ['none'] * 4 + ['subtitle'] * 7 + ['title'] * 3 + ['logo'] * 4 + ['vertical'] * 2


def _slot(slots, seed, idx, salt):
    """The slot of item idx: blocks of len(slots) items, each block a shuffle of all the slots."""
    k, j = divmod(idx, len(slots))
    return slots[int(np.random.default_rng([seed, k, salt]).permutation(len(slots))[j])]


class Pictures(Bands):
    # The 16:9 widths (larger pictures, 5120x1440 and 3840x2400, ran the data workers out of memory).
    WIDTHS = [1280, 1920, 1920, 2560, 3840]

    def __init__(self, batch, seed=1):
        if not QUOTA:
            raise SystemExit('MASK_QUOTA is not set: the balanced sampler\'s pools.json (build_pools.py)')
        super().__init__(batch, seed)

    def size(self, i):
        r = np.random.default_rng([self.seed, i // self.batch, 7])
        shape = _slot(SHAPE_SLOTS, self.seed, i // self.batch, 50)
        if shape != 'wide':
            pool = PORTRAIT if shape == 'portrait' else OTHER
            return pool[int(r.integers(len(pool)))]
        W = self.WIDTHS[r.integers(len(self.WIDTHS))]
        return W, int(round(W * 9 / 16))

    @staticmethod
    def band_rows(W, H):
        return min(H, max(int(math.ceil(W / 6)), int(math.ceil(8 * H / 27))))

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
        elif W * 9 >= H * 16 and u < .26:
            # an upright video in a wide frame (9:16 in 16:9 leaves 34% a side): the picture's corners lie outside
            # the frame's corner zone, which the narrow bars above never did (Gemini's second review 12-07)
            b = int(W * rng.uniform(.3, .36))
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
        z = np.zeros((H, W), np.uint8)  # all-zero maps, in _finish's order
        return (np.ascontiguousarray(rgb), np.ascontiguousarray(alpha), 0, z, z, unit_boxes(label_units(alpha, W, H), W, H), z, z)

    def _background(self, rng, W, H, domain):
        """A background of the domain; (float32 HxWx3, kind: 3 drawn or rendered, 1 filmed)."""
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
                out = clipart_scene(rng, W, H, self.clips)
                if rng.random() < DENSE_LINES:
                    line_art_dense(rng, W, H, out, self.clips)
                return out, 3
            return self._crop(rng, W, H, pick(self.pools['flat'])), 3
        if domain == 'dense':  # real dense pictures, or dense drawings over a film plate
            if rng.random() < .6:
                return self._crop(rng, W, H, pick(self.pools['dense'])), 1
            out = self._crop(rng, W, H, pick(self.plates))
            if rng.random() < .5:  # the pen drawing on white or paper instead of the film plate
                out[:] = np.float32(rng.uniform(232, 255)) + rng.uniform(-6, 6, 3).astype(np.float32)
                line_art_dense(rng, W, H, out, self.clips)
                return out, 3
            dense_scene(rng, W, H, out, self.clips)
            return out, 1
        return self._crop(rng, W, H, pick(self.pools[domain])), 3  # 3d, 2d

    def _bank(self, kind):
        """MASK_OVERLAY_BANK: the libass-rendered overlays of the kind (overlay_bank.py) and
        MASK_LOGO_BANK the brand marks (logo_bank.py), the training split; their file lists, loaded once."""
        if not hasattr(self, 'banks'):
            self.banks = {}
            ob, lb = os.environ.get('MASK_OVERLAY_BANK'), os.environ.get('MASK_LOGO_BANK')
            if ob:
                for k in ('sub', 'short', 'lower', 'title', 'vert', 'credit', 'opening', 'roll'):
                    self.banks[k] = sorted(f for f in (Path(ob) / k).glob('*.png') if f.stem.isdigit())  # not _label, _plate
                meta = [json.loads(ln) for ln in (Path(ob) / 'meta.jsonl').read_text(encoding='utf-8').splitlines() if ln.strip()]
                self.bank_meta = {(m['kind'], m['n']): m for m in meta}
            if ob and EXTRA_BANK:
                for k in ('card', 'time', 'deco'):
                    self.banks[k] = sorted(f for f in (Path(EXTRA_BANK) / k).glob('*.png') if f.stem.isdigit())
                lines = (Path(EXTRA_BANK) / 'meta.jsonl').read_text(encoding='utf-8').splitlines()
                meta = [json.loads(ln) for ln in lines if ln.strip()]
                self.bank_meta.update({(m['kind'], m['n']): m for m in meta})
            if lb:
                self.banks['mark'] = sorted(Path(lb).glob('*.png'))
        return self.banks.get(kind) or []

    def _paste_bank(self, rng, kind, plate, alpha, W, H, extra=None):
        """One overlay of the bank kind onto the picture, where its kind stands on the canvas it was
        rendered for (scaled to the picture, the canvas's shape kept); its label into alpha (and extra), its box a
        unit."""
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
        top = float(a.max())
        if 0 < top < FAINT_MIN:  # FAINT_MIN
            a = np.minimum(a * (float(rng.uniform(FAINT_MIN, 1.)) / top), 1.)
        sl = np.s_[py:py + nh, px:px + nw]
        # RESTYLE: one flat colour, the outline gone into it; not when the overlay has more than its label (a bar
        # or a box behind the text, which would take the text's colour and hide it)
        if rng.random() < RESTYLE and ((a[..., 0] > .5) & (lab < .1)).mean() < .02:
            flat = np.broadcast_to(restyle_colour(rng, plate[sl]), look[..., :3].shape)
            look = np.concatenate((flat, look[..., 3:]), -1)
        plate[sl] = plate[sl] * (1 - a) + look[..., :3] * a
        alpha[sl] = np.maximum(alpha[sl], lab)
        if extra is not None:
            extra[sl] = np.maximum(extra[sl], lab)
        if getattr(self, 'units', None) is not None:
            self.units.append(unit_box(lab > .1, py, px))

    def _paste_mark(self, rng, plate, alpha, logo_alpha, W, H, scene=None, free=None):
        """A brand mark near one of the picture's corners, in one colour (now and then half see-through),
        with a channel name beside it half the time: the mark is the logo mask, the name is text. With scene
        given, half the time characters of the scene touch it first (mark_neighbours); with free given, a mark
        fainter than FAINT_MIN is free."""
        files = self._bank('mark')
        m = np.asarray(Image.open(files[int(rng.integers(len(files)))]), np.float32) / 255
        side = int(H * rng.uniform(.05, .12))
        k = side / max(m.shape)
        mw, mh = max(2, int(m.shape[1] * k)), max(2, int(m.shape[0] * k))
        if min(mh / H, mw / H) < MARK_MIN:  # grown to the least size
            g = MARK_MIN / min(mh / H, mw / H)
            mw, mh = min(W // 3, int(mw * g) + 1), min(H // 3, int(mh * g) + 1)
        m = cv2.resize(m, (mw, mh), interpolation=cv2.INTER_AREA)
        right, bottom = rng.random() < .6, rng.random() < .35
        px = int(W - mw - rng.uniform(.02, .06) * W) if right else int(rng.uniform(.02, .06) * W)
        py = int(H - mh - rng.uniform(.03, .08) * H) if bottom else int(rng.uniform(.03, .08) * H)
        u = rng.random()
        if u < .6:
            colr = np.array([255, 255, 255], np.float32)
        else:
            colr = rng.uniform(0, 255, 3).astype(np.float32)
        op = 1. if rng.random() < .6 else float(rng.uniform(.4, .8))
        sl = np.s_[py:py + mh, px:px + mw]
        if scene is not None and rng.random() < .5:
            mark_neighbours(rng, W, H, plate, alpha, scene, (px, py, px + mw, py + mh))
            # the mark is drawn over them: their ink under it is not seen and 'ignore'
            alpha[sl] = np.where(m > .02, 0, alpha[sl])
            scene[sl] = np.where(m > .02, 0, scene[sl])
        a = m[..., None] * op
        plate[sl] = plate[sl] * (1 - a) + colr * a
        # the mark is not text ink, as a font logo's icon is not (12-03): only the logo mask (or free) has it
        if free is not None and op < FAINT_MIN:  # a mark fainter than protected overlays is free
            free[sl] = np.maximum(free[sl], m)
        else:
            logo_alpha[sl] = np.maximum(logo_alpha[sl], m)
            if getattr(self, 'units', None) is not None:
                self.units.append(unit_box(m > .02, py, px))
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
        z = np.zeros((H, W), np.uint8)  # all-zero maps, in _finish's order
        return (np.ascontiguousarray(rgb), np.ascontiguousarray(a), 0, z, z, unit_boxes(label_units(a, W, H), W, H),
                z, z)

    def __getitem__(self, i):
        """The item's background domain and text recipe by their fixed shares; the not-protected look-alikes
        (scene text, tilted text, piles, blobs, scene graphics) drawn by chance on every recipe."""
        rng = np.random.default_rng([self.seed, i])
        W, H = self.size(i)
        synth.STRETCH[0] = (GH / H) / (GW / W)
        domain = _slot(DOMAIN_SLOTS, self.seed, i, 51)
        recipe = _slot(RECIPE_SLOTS, self.seed, i, 52)
        if domain == 'realsub':
            real = self._real_title(rng, W, H) if REAL_TITLES and rng.random() < REAL_TITLE_SHARE else None
            if real is None:
                real = self.real_whole(rng, W, H)
            if real is not None:
                return real
            domain = 'live'
        plate, kind = self._background(rng, W, H, domain)
        self.units = []
        alpha = np.zeros((H, W), np.float32)
        tilt_alpha = np.zeros((H, W), np.float32)
        free = np.zeros((H, W), np.float32)  # the free map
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
                self.units.append(unit_box(a > .1, s.start))
        # Look-alikes that are part of the picture, before the copy that tells drawn ink from the picture.
        if rng.random() < .3:
            stacks(rng, W, H, plate)
        if rng.random() < .3:
            blobs(rng, W, H, plate)
        rng.random()  # the draw of a removed trial (repeated drawings), kept so that the pictures stay as trained
        if rng.random() < .3:
            corner_dots(rng, W, H, plate)
        if rng.random() < LINE_NEG:
            scene_lines(rng, W, H, plate)
        extra = bool(self._bank('card'))
        if extra and recipe == 'title' and rng.random() < TIMES:
            recipe = 'time'
            if rng.random() < .4:  # a scene change over black or a darkened picture
                plate *= float(rng.uniform(0, .15))
        elif extra and recipe == 'vertical' and rng.random() < CARDS:
            recipe = 'card'
        elif extra and recipe == 'vertical' and self._bank('deco') and rng.random() < DECO:
            recipe = 'deco'
        if rng.random() < HUD:
            if rng.random() < .5:  # the picture behind out of focus
                plate[:] = cv2.GaussianBlur(plate, (0, 0), float(rng.uniform(2., 6.)) * H / 1080)
            hud_frame(rng, W, H, plate)
        before = plate.copy()
        if rng.random() < .14:  # graphics of the scene: their level words are text ink
            for _ in range(int(rng.integers(1, 3))):
                s, h = strip(rows, rng.uniform(0, H))
                a = np.ascontiguousarray(alpha[s])
                was = a.copy()
                fs = np.ascontiguousarray(free[s])
                weak = logo(rng, W, h, plate[s], None, word_alpha=a, free=fs, faint=FAINT_MIN)
                alpha[s], free[s] = a, fs
                if not weak:
                    self.units.append(unit_box(a - was > .1, s.start))
        if rng.random() < .35:  # text of the scene: ink, not protected
            scene_text(rng, W, H, plate, alpha, tilt_alpha, free)
        if rng.random() < .2:  # tilted text: free
            s, h = strip(rows, rng.uniform(0, H))
            a, t, v = (np.ascontiguousarray(x[s]) for x in (alpha, free, vert))
            distract(rng, W, h, plate[s], a, tilted=True, tilt_alpha=t, vert_alpha=v)
            alpha[s], free[s], vert[s] = a, t, v
        bank = bool(self._bank('sub'))
        if recipe == 'subtitle' and bank and rng.random() < BANK_SUB:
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
                was = alpha - tilt_alpha
                overlay_title(rng, W, H, plate, alpha, tilt_alpha)
                self.units.append(unit_box((alpha - tilt_alpha) - was > .1))
        elif recipe == 'time':
            self._paste_bank(rng, 'time', plate, alpha, W, H)
        elif recipe == 'card':
            self._paste_bank(rng, 'card', plate, alpha, W, H, extra=vert)
        elif recipe == 'deco':
            self._paste_bank(rng, 'deco', plate, alpha, W, H, extra=vert)
        elif recipe == 'logo' and self._bank('mark') and rng.random() < .6:
            # the scene characters beside the mark look laid on the picture: free
            self._paste_mark(rng, plate, alpha, logo_alpha, W, H, scene=free, free=free)
        elif recipe == 'vertical' and bank and rng.random() < .6:
            self._paste_bank(rng, 'vert', plate, alpha, W, H, extra=vert)
        elif recipe == 'logo':
            for _ in range(1 if rng.random() < .8 else 2):
                s, h = strip(rows, 0 if rng.random() < .5 else H)
                a, la = np.ascontiguousarray(alpha[s]), np.ascontiguousarray(logo_alpha[s])
                was, was_la = a.copy(), la.copy()
                fs = np.ascontiguousarray(free[s])
                weak = logo(rng, W, h, plate[s], a, la, free=fs, faint=FAINT_MIN)
                alpha[s], logo_alpha[s], free[s] = a, la, fs
                if not weak:  # the unit is the whole mark and its word, as a bank mark's and a real logo box are
                    self.units.append(unit_box((a - was > .1) | (la - was_la > .1), s.start))
            if rng.random() < .4:  # a level notice or clock near the top corners
                s, h = strip(rows, 0)
                a = np.ascontiguousarray(alpha[s])
                was = a.copy()
                distract(rng, W, h, plate[s], a, tilted=False)
                alpha[s] = a
                self.units.append(unit_box(a - was > .1, s.start))
        elif recipe == 'vertical':
            was = alpha.copy()
            vertical_text(rng, W, H, plate, alpha, vert)
            self.units.append(unit_box(alpha - was > .1))
        return self._finish(rng, plate, before, alpha, tilt_alpha, logo_alpha, vert, kind, W, H, free)

    def _finish(self, rng, plate, before, alpha, tilt_alpha, logo_alpha, vert, kind, W, H, free):
        """The visible ink, blur, noise, JPEG and the item's parts."""
        logo_alpha = visible(logo_alpha, plate, before, max(1, round(W / 960)))
        alpha = visible(alpha, plate, before, max(1, round(W / 960)))
        tilt_alpha = np.minimum(tilt_alpha, alpha)
        vert = np.minimum(vert, alpha)
        # free ink as it shows (a faint mark's shape is in no other map, so it is not cut to alpha)
        free = visible(free, plate, before, max(1, round(W / 960)))
        if rng.random() < .3:
            sigma = float(rng.uniform(.3, .8))
            plate = cv2.GaussianBlur(plate, (0, 0), sigma)
            alpha, tilt_alpha, logo_alpha, vert, free = (cv2.GaussianBlur(x, (0, 0), sigma)
                                                         for x in (alpha, tilt_alpha, logo_alpha, vert, free))
        if rng.random() < .3:
            noise = np.empty(plate.shape, np.float32)
            cv2.setRNGSeed(int(rng.integers(1 << 30)))
            cv2.randn(noise, 0, float(rng.uniform(.5, 3.)))
            plate = plate + noise
        rgb = np.clip(plate, 0, 255).astype(np.uint8)
        if rng.random() < .45:
            ok, buf = cv2.imencode('.jpg', rgb[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(45, 96))])
            rgb = cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1]
        u8 = lambda x: np.rint(x * 255).astype(np.uint8)  # noqa: E731
        boxes = unit_boxes(self.units, W, H)
        self.units = None
        # all ink, kind, ink of no line, ink of a column, the overlay units' boxes, the free map, a logo's whole mark
        return (np.ascontiguousarray(rgb), u8(alpha), kind, u8(tilt_alpha), u8(vert), boxes, u8(free), u8(logo_alpha))


if __name__ == '__main__':
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    ds = Pictures(1, seed=int(sys.argv[2]) if len(sys.argv) > 2 else 5)
    for i in range(int(sys.argv[3]) if len(sys.argv) > 3 else 16):
        item = ds[i * 3]
        rgb, a, kind, t, lg = item[:4] + item[-1:]
        # protected: ink of a line or a column, and a logo's whole mark
        a = np.maximum(np.maximum(a.astype(np.int16) - t, 0).astype(np.uint8), lg)
        show = rgb.copy()
        show[a >= 38] = (show[a >= 38] * .3 + np.array([40, 235, 40]) * .7).astype(np.uint8)
        show[(lg >= 38) & (a < 38)] = (show[(lg >= 38) & (a < 38)] * .3 + np.array([60, 120, 255]) * .7).astype(np.uint8)
        show[t >= 38] = (show[t >= 38] * .3 + np.array([255, 160, 40]) * .7).astype(np.uint8)
        side = np.concatenate([rgb, show], 1)
        scale = 1600 / side.shape[1]
        Image.fromarray(side).resize((1600, int(side.shape[0] * scale))).save(out / f'{i:02d}_{rgb.shape[1]}x{rgb.shape[0]}_k{kind}.jpg', quality=85)
