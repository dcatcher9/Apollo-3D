"""Generated and real training bands for the subtitle mask.

One item is a native picture band (uint8 HxWx3, H = ceil(W / 6)) and its true opacity (uint8 HxW):
fill, outline and painted shadow of the caption, nothing else.  Text that is part of the scene,
a box behind a caption, logos and clocks have opacity 0.
"""
import json
import math
import os
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

import paths

LAB = paths.study()
FONTS = paths.fonts()
FIT = set(json.loads((LAB / 'stroke_field_protocol.json').read_text())['fit'])
REAL_PANELS = ['bitmap-real', 'edge-registered', 'material-player', 'union-zh-player', 'film-ink-heldout', 'film-broadcast-heldout']

ZH_FONTS = ['msyh.ttc', 'msyhbd.ttc', 'msyhl.ttc', 'simhei.ttf', 'simsun.ttc', 'simkai.ttf', 'simfang.ttf', 'Deng.ttf', 'Dengb.ttf', 'NotoSansSC-VF.ttf', 'NotoSerifSC-VF.ttf']
JA_FONTS = ['YuGothB.ttc', 'YuGothM.ttc', 'YuGothR.ttc', 'msgothic.ttc', 'msyh.ttc', 'msyhbd.ttc']
EN_FONTS = ['arial.ttf', 'arialbd.ttf', 'ariali.ttf', 'segoeui.ttf', 'segoeuib.ttf', 'segoeuisl.ttf', 'verdana.ttf', 'verdanab.ttf', 'tahoma.ttf', 'tahomabd.ttf',
            'trebuc.ttf', 'trebucbd.ttf', 'calibri.ttf', 'calibrib.ttf', 'georgia.ttf', 'georgiab.ttf', 'times.ttf', 'timesbd.ttf', 'impact.ttf', 'msyh.ttc', 'msyhbd.ttc']


def _hanzi():
    out = []
    for hi in range(0xB0, 0xD8):
        for lo in range(0xA1, 0xFF):
            try:
                out.append(bytes([hi, lo]).decode('gb2312'))
            except UnicodeDecodeError:
                pass
    return out


def _words():
    import argparse
    import email
    import logging
    import unittest
    text = ' '.join(filter(None, [argparse.__doc__, email.__doc__, logging.__doc__, unittest.__doc__, argparse.ArgumentParser.__doc__, logging.Logger.__doc__, unittest.TestCase.__doc__]))
    words = sorted({w for w in ''.join(c if c.isalpha() else ' ' for c in text).split() if 1 < len(w) < 11})
    return words + ['I', 'a', 'you', 'the', 'and', 'to', 'is', 'it', 'not', 'what', 'we', 'me', 'no', 'yes', 'this', 'that', 'do', "don't", "I'm", "it's", 'was', 'have', 'know', 'so', 'on', 'my', 'your', 'he', 'she', 'they', 'here', 'there', 'go', 'come', 'now', 'then', 'why', 'how', 'who', 'right', 'well', 'just', 'like', 'want', 'think', 'time', 'back', 'good', 'never', 'always', 'home', 'night', 'father', 'mother'] * 6


def _kanji():
    """The first level of the Japanese standard: characters every Japanese font has."""
    out = []
    for hi in range(0xB0, 0xD0):
        for lo in range(0xA1, 0xFF):
            try:
                out.append(bytes([hi, lo]).decode('euc_jp'))
            except UnicodeDecodeError:
                pass
    return out


HANZI = _hanzi()
KANJI = _kanji()
WORDS = _words()
KANA = [chr(c) for c in range(0x3042, 0x3094)] + [chr(c) for c in range(0x30A2, 0x30F4)]
HANGUL = [chr(c) for c in range(0xAC00, 0xD7A4, 7)]
CYR = [chr(c) for c in range(0x0430, 0x0450)]
THAI = [chr(c) for c in range(0x0E01, 0x0E2F)]
THAI_MARKS = [chr(c) for c in (0x0E31, 0x0E34, 0x0E35, 0x0E36, 0x0E37, 0x0E38, 0x0E39, 0x0E48, 0x0E49, 0x0E4A, 0x0E4B)]
LATIN_ACC = list('áéíóúñüçàèêôâäöß')
KO_FONTS = ['malgun.ttf', 'malgunbd.ttf', 'malgunsl.ttf']
TH_FONTS = ['LeelawUI.ttf', 'tahoma.ttf', 'tahomabd.ttf', 'micross.ttf']
LANGS = os.environ.get('MASK_LANGS', 'zh,zh,zh,zh,zh,en,en,en,en,en,ja,ja,ja,ja,ko,ru,th').split(',')  # MASK_LANGS=zh,zh,zh,en,en,en,ja,ja trains without the other scripts


def phrase(rng, lang):
    if lang == 'en':
        n = int(rng.integers(1, 9))
        s = ' '.join(rng.choice(WORDS) for _ in range(n))
        if rng.random() < .12:
            s = ''.join(str(rng.choice(LATIN_ACC)) if c in 'aeiou' and rng.random() < .25 else c for c in s)
        s = s[0].upper() + s[1:] if rng.random() < .8 else s.upper() if rng.random() < .3 else s
        return s + str(rng.choice(['', '', '.', '?', '!', ',', '...', ' -']))
    if lang in ('ru', 'th', 'ko'):
        words = []
        for _ in range(int(rng.integers(1, 7))):
            k = int(rng.integers(1, 9))
            if lang == 'ru':
                w = ''.join(rng.choice(CYR) for _ in range(k))
            elif lang == 'ko':
                w = ''.join(rng.choice(HANGUL) for _ in range(max(1, k // 2)))
            else:
                w = ''.join(str(rng.choice(THAI)) + (str(rng.choice(THAI_MARKS)) if rng.random() < .35 else '') for _ in range(k))
            words.append(w)
        s = ' '.join(words)
        return (s[0].upper() + s[1:] if lang == 'ru' else s) + str(rng.choice(['', '', '.', '?', '!']))
    n = int(rng.integers(2, 19))
    if lang == 'zh':
        s = ''.join(rng.choice(HANZI[:2600] if rng.random() < .85 else HANZI) for _ in range(n))
    else:
        s = ''.join(rng.choice(KANA) if rng.random() < .62 else rng.choice(KANJI) for _ in range(n))
    if n > 6 and rng.random() < .35:
        k = int(rng.integers(2, n - 2))
        s = s[:k] + str(rng.choice(['，', '、', ' ', '。', '！', '？'])) + s[k:]
    if rng.random() < .15:
        s += str(rng.choice(['。', '！', '？', '…', '0123', '1']))
    return s


_FONT_CACHE = {}


def font(name, size):
    key = (name, size)
    if key not in _FONT_CACHE:
        if len(_FONT_CACHE) > 600:
            _FONT_CACHE.clear()
        _FONT_CACHE[key] = ImageFont.truetype(str(FONTS / name), size)
    return _FONT_CACHE[key]


def colours(rng):
    """Fill and outline colour of one caption."""
    u = rng.random()
    if u < .50:
        v = rng.integers(205, 256)
        fill = np.array([v, v, v]) + rng.integers(-6, 7, 3)
    elif u < .60:
        fill = np.array([rng.integers(225, 256), rng.integers(200, 256), rng.integers(0, 90)])
    elif u < .76:
        fill = rng.integers(120, 256, 3)
    elif u < .86:
        fill = rng.integers(0, 60, 3)
    else:
        fill = rng.integers(0, 256, 3)
    fill = np.clip(fill, 0, 255).astype(np.float32)
    if rng.random() < .10:  # a dull caption: grey fill inside a grey outline of little contrast
        v = rng.integers(110, 215)
        fill = np.clip(np.array([v, v, v]) + rng.integers(-10, 11, 3), 0, 255).astype(np.float32)
        return fill, np.clip(fill + rng.choice([-1, 1]) * rng.integers(50, 130) + rng.integers(-10, 11, 3), 0, 255).astype(np.float32)
    if rng.random() < .82:
        dark = fill.mean() > 110
        outline = rng.integers(0, 40, 3) if dark else rng.integers(215, 256, 3)
    else:
        outline = rng.integers(0, 256, 3)
        if np.abs(outline - fill).max() < 70:
            outline = 255 - fill
    return fill, np.asarray(outline, np.float32)


def layers(rng, lines, fnt, size, outline_px, spacing, canvas, origin, align, heavy):
    """Opacity of the fill and of fill plus outline, as float32 in 0..1, drawn at the canvas size."""
    w, h = canvas
    text = '\n'.join(lines)
    fill = Image.new('L', (w, h), 0)
    ImageDraw.Draw(fill).multiline_text(origin, text, font=fnt, fill=255, spacing=spacing, align=align, anchor='ma', stroke_width=heavy, stroke_fill=255)
    if outline_px > 0:
        both = Image.new('L', (w, h), 0)
        ImageDraw.Draw(both).multiline_text(origin, text, font=fnt, fill=255, spacing=spacing, align=align, anchor='ma', stroke_width=heavy + outline_px, stroke_fill=255)
    else:
        both = fill
    return fill, both


def caption(rng, W, H, plate):
    """Draws one caption on the plate (float32 HxWx3, changed in place); returns the opacity."""
    lang = str(rng.choice(LANGS))
    nlines = 1 if rng.random() < .66 else 2
    u = rng.random()
    rel = rng.uniform(.055, .10) if u < .10 else rng.uniform(.10, .21) if u < .78 or nlines == 2 else rng.uniform(.21, .34) if u < .93 else rng.uniform(.34, .62)
    # The caption may have been drawn into a smaller picture that was enlarged afterwards.
    factor = 1.0
    if W >= 1920 and rng.random() < .45:
        factor = float(rng.choice([1.25, 1.5, 2.0, 2.0, 3.0])) if W > 1920 else float(rng.choice([1.25, 1.5]))
    w, h = int(round(W / factor)), int(round(H / factor))
    size = max(9, int(round(rel * h)))
    name = str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS, 'ru': EN_FONTS[:18], 'ko': KO_FONTS, 'th': TH_FONTS}[lang]))
    fnt = font(name, size)
    lines = [phrase(rng, lang) for _ in range(nlines)]
    ou = rng.random()
    outline_px = 0 if ou < .17 else max(1, int(round(size * rng.uniform(.02, .11))))
    heavy = max(1, int(round(size * rng.uniform(.015, .05)))) if rng.random() < .14 else 0
    spacing = int(size * rng.uniform(.05, .35))
    probe = ImageDraw.Draw(Image.new('L', (8, 8)))
    for _ in range(6):
        box = probe.multiline_textbbox((0, 0), '\n'.join(lines), font=fnt, spacing=spacing, anchor='ma', stroke_width=heavy + outline_px)
        tw, th = box[2] - box[0], box[3] - box[1]
        if tw <= w * .97:
            break
        lines = [s[:max(2, int(len(s) * .8))] for s in lines]
    else:
        return None
    cx = w / 2 + (rng.normal(0, .03) * w if rng.random() < .8 else rng.uniform(-.5, .5) * max(0., w - tw))
    cx = float(np.clip(cx, tw / 2 + 2, w - tw / 2 - 2)) if tw + 4 < w else w / 2
    if rng.random() < .10:
        top = rng.uniform(-.45 * th, 0)  # a caption cut by the top of the band
    else:
        room = max(1., h - th - 4)
        top = rng.uniform(.35, 1.) * room if rng.random() < .7 else rng.uniform(0, 1) * room
    origin = (cx, top - box[1])
    fill_im, both_im = layers(rng, lines, fnt, size, outline_px, spacing, (w, h), origin, 'center', heavy)
    # A caption need not be level to the last degree. MASK_LEVEL_TILT=a (a trial): a quarter of the
    # captions turned up to a degrees, so that 'level' reaches the angle where 'tilted' (8 degrees and
    # more) begins instead of leaving the angles between unasked.
    level_tilt = float(os.environ.get('MASK_LEVEL_TILT', '0'))
    if rng.random() < (.25 if level_tilt else .10):
        ang = float(rng.uniform(-level_tilt, level_tilt) if level_tilt else rng.uniform(-2., 2.))
        same = both_im is fill_im
        fill_im = fill_im.rotate(ang, resample=Image.Resampling.BICUBIC)
        both_im = fill_im if same else both_im.rotate(ang, resample=Image.Resampling.BICUBIC)
    shadow = None
    if rng.random() < .33:
        d = max(1, int(round(size * rng.uniform(.02, .09))))
        dx, dy = (d, d) if rng.random() < .8 else (int(rng.integers(-d, d + 1)), d)
        shadow = Image.new('L', (w, h), 0)
        shadow.paste(both_im, (dx, dy))
        if rng.random() < .5:
            shadow = shadow.filter(ImageFilter.GaussianBlur(float(rng.uniform(.4, 2.2))))
    if rng.random() < .12:
        both_im = both_im.filter(ImageFilter.GaussianBlur(float(rng.uniform(.3, .9))))
        fill_im = fill_im.filter(ImageFilter.GaussianBlur(float(rng.uniform(.2, .6))))

    def up(im):
        a = np.asarray(im, np.float32) / 255
        if factor != 1.0:
            a = cv2.resize(a, (W, H), interpolation=int(rng.choice([cv2.INTER_LINEAR, cv2.INTER_CUBIC, cv2.INTER_LANCZOS4])))
        return np.clip(a, 0, 1)
    state = rng.bit_generator.state
    a_fill = up(fill_im)
    rng.bit_generator.state = state  # the same enlargement for every layer
    a_both = up(both_im) if both_im is not fill_im else a_fill
    fc, oc = colours(rng)
    if rng.random() < .08:  # a tinted box behind the caption; not part of the opacity
        ys, xs = np.where(a_both > .05)
        if len(ys):
            m = int(size * factor * rng.uniform(.1, .5))
            y0, y1, x0, x1 = max(0, ys.min() - m), min(H, ys.max() + m), max(0, xs.min() - 2 * m), min(W, xs.max() + 2 * m)
            k = rng.uniform(.35, .85)
            plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - k) + rng.integers(0, 50, 3) * k

    def lay(a, colour):
        """Paints one layer, touching only the rectangle it occupies."""
        ys, xs = np.flatnonzero(a.max(1) > 0), np.flatnonzero(a.max(0) > 0)
        if len(ys):
            b = np.s_[ys[0]:ys[-1] + 1, xs[0]:xs[-1] + 1]
            m = a[b][..., None]
            plate[b] = plate[b] * (1 - m) + m * colour
    alpha = a_both
    if shadow is not None:
        rng.bit_generator.state = state
        a_sh = up(shadow) * rng.uniform(.45, 1.)
        lay(a_sh, rng.integers(0, 30, 3).astype(np.float32))
        alpha = 1 - (1 - a_sh) * (1 - a_both)
    if both_im is not fill_im:
        lay(a_both, oc)
    lay(a_fill, fc)
    return alpha


ICON_FONTS = [('SegoeIcons.ttf', None, (0xE700, 0xF8C0)), ('segmdl2.ttf', None, (0xE700, 0xF8C0)), ('wingding.ttf', 'symb', (0xF021, 0xF100)),
              ('webdings.ttf', 'symb', (0xF021, 0xF100)), ('seguisym.ttf', None, (0x2190, 0x2C00)), ('seguisym.ttf', None, (0x1F300, 0x1F650))]
_ICONS = {}


def icon_glyphs(k):
    """The code points of icon font k that draw something."""
    if k not in _ICONS:
        name, enc, (lo, hi) = ICON_FONTS[k]
        f = ImageFont.truetype(str(FONTS / name), 40, encoding=enc) if enc else ImageFont.truetype(str(FONTS / name), 40)
        ref = bytes(f.getmask(chr(0xF001 if enc else 0x10FFFE)))
        _ICONS[k] = [c for c in range(lo, hi) if f.getmask(chr(c)).size[0] > 6 and f.getmask(chr(c)).size[1] > 6 and bytes(f.getmask(chr(c))) != ref]
    return _ICONS[k]


def logo(rng, W, H, plate, alpha, logo_alpha=None, word_alpha=None):
    """A logo, an icon or a watermark on the screen: ink, added to alpha. With alpha None it is a graphic
    of the scene away from the corners; word_alpha, if given, then takes its word as text ink."""
    k = int(rng.integers(len(ICON_FONTS)))
    name, enc, _ = ICON_FONTS[k]
    size = max(14, int(H * rng.uniform(.07, .34)))
    f = ImageFont.truetype(str(FONTS / name), size, encoding=enc) if enc else ImageFont.truetype(str(FONTS / name), size)
    glyphs = icon_glyphs(k)
    parts = [(chr(int(rng.choice(glyphs))), f) for _ in range(1 if rng.random() < .75 else 2)]
    if rng.random() < .45:  # a short word beside the mark
        lang = str(rng.choice(['en', 'en', 'zh', 'ja']))
        word = phrase(rng, lang)[:int(rng.integers(1, 7))].strip() or 'TV'
        tf = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}[lang])), max(10, int(size * rng.uniform(.45, .9))))
        parts.insert(int(rng.integers(len(parts) + 1)), (word.upper() if rng.random() < .5 else word, tf))
    gap = int(size * .12)
    boxes = [ff.getbbox(t) for t, ff in parts]
    tw = sum(b[2] - b[0] for b in boxes) + gap * (len(parts) - 1)
    th = max(b[3] - b[1] for b in boxes)
    pad = int(size * rng.uniform(.12, .4))
    tile = Image.new('L', (tw + 2 * pad, th + 2 * pad), 0)
    wtile = Image.new('L', tile.size, 0)  # the word alone: text ink, apart from the mark's shape
    draw, wdraw = ImageDraw.Draw(tile), ImageDraw.Draw(wtile)
    x = pad
    for (t, ff), b in zip(parts, boxes):
        at = (x - b[0], pad + (th - (b[3] - b[1])) // 2 - b[1])
        draw.text(at, t, font=ff, fill=255)
        if ff is not f:
            wdraw.text(at, t, font=ff, fill=255)
        x += b[2] - b[0] + gap
    mark = np.asarray(tile, np.float32) / 255
    word = np.asarray(wtile, np.float32) / 255
    tw, th = tile.size
    if tw >= W or th >= H:
        return
    body = None
    if rng.random() < .35:  # the mark sits on a plate of its own, which is part of the logo
        b = Image.new('L', (tw, th), 0)
        ImageDraw.Draw(b).rounded_rectangle((0, 0, tw - 1, th - 1), radius=int(min(tw, th) * rng.uniform(0, .45)), fill=255)
        body = np.asarray(b, np.float32) / 255
    if alpha is not None:  # a logo sits near a corner of the screen
        mx, my = int(W * rng.uniform(.01, .09)), int(H * rng.uniform(.03, .3))
        x0 = mx if rng.random() < .5 else W - tw - mx
        y0 = my if rng.random() < .5 else H - th - my
    else:  # the same kind of mark away from the corners is a graphic of the scene, not ink
        x0, y0 = int(rng.uniform(.14, .86) * W - tw / 2), int(rng.integers(0, H - th))
    x0, y0 = int(np.clip(x0, 0, W - tw)), int(np.clip(y0, 0, H - th))
    ss = np.s_[y0:y0 + th, x0:x0 + tw]
    k_op = rng.uniform(.3, .75) if rng.random() < .5 else 1.
    u = rng.random()
    col = (rng.integers(215, 256, 3) if u < .55 else rng.integers(0, 256, 3) if u < .9 else rng.integers(0, 40, 3)).astype(np.float32)
    shape = mark
    if body is not None:
        bc = (255 - col if rng.random() < .6 else rng.integers(0, 256, 3)).astype(np.float32)
        plate[ss] = plate[ss] * (1 - k_op * body[..., None]) + k_op * body[..., None] * bc
        shape = np.maximum(mark, body)
    elif rng.random() < .3:  # a soft dark edge under a light mark, as watermarks have
        sh = cv2.GaussianBlur(mark, (0, 0), max(.6, size * .03))
        plate[ss] = plate[ss] * (1 - .6 * k_op * sh[..., None])
        shape = np.maximum(mark, np.clip(sh * 1.5, 0, 1) * (sh > .35))
    plate[ss] = plate[ss] * (1 - k_op * mark[..., None]) + k_op * mark[..., None] * col
    if alpha is not None and logo_alpha is None:
        alpha[ss] = np.maximum(alpha[ss], shape)
    elif alpha is not None:  # the word of a logo is text ink; the whole mark, word and plate included, is the logo
        alpha[ss] = np.maximum(alpha[ss], word)
        logo_alpha[ss] = np.maximum(logo_alpha[ss], shape)
    elif word_alpha is not None:  # a level word on a sign of the scene is text like any other
        word_alpha[ss] = np.maximum(word_alpha[ss], word)


def as_hdr_desktop(rgb, white):
    """The picture as the host shows an HDR desktop to the model: SDR content scaled by the desktop's SDR
    white (1.0 = 80 nits), compressed by luminance / (1 + luminance) and encoded as sRGB (depth_color.hlsl)."""
    c = rgb.astype(np.float32) / 255
    lin = np.where(c <= .04045, c / 12.92, ((c + .055) / 1.055) ** 2.4) * white
    lin = lin / (1 + (lin * np.array([.2126, .7152, .0722], np.float32)).sum(2, keepdims=True))
    lin = lin / np.maximum(lin.max(2, keepdims=True), 1.)
    out = np.where(lin <= .0031308, lin * 12.92, 1.055 * np.clip(lin, 0, 1) ** (1 / 2.4) - .055)
    return np.rint(np.clip(out, 0, 1) * 255).astype(np.uint8)


def visible(alpha, now, before, r=2):
    """Ink that cannot be seen at all against what is behind it (a black outline on a black bar) is not ink
    to protect.  A thin part that happens to match the background between parts that show, such as the seam
    between fill and outline, stays ink: the map of what shows is closed over r pixels first."""
    out = np.zeros(alpha.shape, np.float32)
    ys, xs = np.flatnonzero(alpha.max(1) > 0), np.flatnonzero(alpha.max(0) > 0)
    if not len(ys):
        return out
    m = 2 * r + 2  # room for the closing, so that the rectangle's edge does not change the result
    b = np.s_[max(0, ys[0] - m):ys[-1] + 1 + m, max(0, xs[0] - m):xs[-1] + 1 + m]
    d = np.abs(now[b] - before[b]).max(2)
    g = np.clip((d - 3.) / 5., 0., 1.).astype(np.float32)
    g = cv2.morphologyEx(g, cv2.MORPH_CLOSE, np.ones((2 * r + 1, 2 * r + 1), np.uint8))
    out[b] = alpha[b] * g
    return out


def tilt_angle(rng):
    """Any angle that is clearly not level, up to upright."""
    return float(rng.choice([-1, 1]) * (rng.uniform(8, 55) if rng.random() < .65 else rng.uniform(55, 90)))


def picture_angle(ang, W, H):
    """With MASK_TILT_INPUT=1 a tilt is meant as the network sees it. A band taller than 6:1 (a narrower
    picture's) is squashed more in height than in width on its way to 960x160, which flattens a slanted
    line; the angle drawn in the band is steeper by as much, so that 'level' and 'tilted' mean the same
    in every picture shape. A 6:1 band, and every band with the switch off, is drawn as before."""
    if os.environ.get('MASK_TILT_INPUT') != '1' or H == int(math.ceil(W / 6)):
        return ang
    r = math.radians(ang)
    return math.degrees(math.atan2(math.sin(r), math.cos(r) * W / (6 * H)))


def distract(rng, W, H, plate, alpha=None, tilted=None, tilt_alpha=None, vert_alpha=None):
    """Other text: tilted text of the scene, or level text drawn on the screen (a clock, a name, a credit).
    With alpha given the text is ink and is added to it; without, it is part of the picture. With
    vert_alpha given (MASK_AXES), characters standing upright in a column are a protected column of
    text, added there and not to tilt_alpha."""
    for _ in range(int(rng.integers(1, 4))):
        lang = str(rng.choice(['zh', 'en', 'en', 'ja']))
        corner = (rng.random() < .5) if tilted is None else not tilted
        size = int(H * (rng.uniform(.04, .085) if corner else rng.uniform(.06, .3)))
        size = max(9, size)
        fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS, 'en': EN_FONTS}[lang])), size)
        s = phrase(rng, lang)[:int(rng.integers(2, 12))] if not corner or rng.random() < .5 else f'{rng.integers(0, 24):02d}:{rng.integers(0, 60):02d}'
        box = fnt.getbbox(s, stroke_width=2)
        tw, th = box[2] - box[0] + 8, box[3] - box[1] + 8
        tile = Image.new('L', (tw, th), 0)
        ImageDraw.Draw(tile).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255)
        if not corner and rng.random() < .5:
            # A tilted line in a caption's dress: light or coloured fill inside a contrasting outline.
            # One time in five (not for Latin) the characters stand in a column instead, upright.
            stacked = lang != 'en' and rng.random() < .2
            if stacked:
                size = max(9, int(H * rng.uniform(.06, .16)))
                fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS}[lang])), size)
            txt = '\n'.join(s.replace(' ', '')[:7]) if stacked else s
            ow = max(1, int(size * rng.uniform(.03, .1)))
            gap = int(size * .08)
            box = ImageDraw.Draw(Image.new('L', (8, 8))).multiline_textbbox((0, 0), txt, font=fnt, stroke_width=ow, spacing=gap)
            tw, th = int(box[2] - box[0]) + 8, int(box[3] - box[1]) + 8
            fill_t, both_t = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
            ImageDraw.Draw(fill_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, spacing=gap, align='center')
            ImageDraw.Draw(both_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, spacing=gap, align='center', stroke_width=ow, stroke_fill=255)
            ang = 0. if stacked else picture_angle(tilt_angle(rng), W, H)
            fill_t = np.asarray(fill_t.rotate(ang, expand=True, resample=Image.Resampling.BICUBIC), np.float32) / 255
            both_t = np.asarray(both_t.rotate(ang, expand=True, resample=Image.Resampling.BICUBIC), np.float32) / 255
            th, tw = both_t.shape
            x, y = int(rng.uniform(-.1, 1) * max(1, W - tw)), int(rng.uniform(-.2, 1) * max(1, H - th))
            x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + tw), min(H, y + th)
            if x1 <= x0 or y1 <= y0:
                continue
            cut = np.s_[y0 - y:y1 - y, x0 - x:x1 - x]
            fc, oc = colours(rng)
            plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - both_t[cut][..., None]) + both_t[cut][..., None] * oc
            plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - fill_t[cut][..., None]) + fill_t[cut][..., None] * fc
            if alpha is not None:
                alpha[y0:y1, x0:x1] = np.maximum(alpha[y0:y1, x0:x1], both_t[cut])
            if stacked and vert_alpha is not None:
                vert_alpha[y0:y1, x0:x1] = np.maximum(vert_alpha[y0:y1, x0:x1], both_t[cut])
            elif tilt_alpha is not None:
                tilt_alpha[y0:y1, x0:x1] = np.maximum(tilt_alpha[y0:y1, x0:x1], both_t[cut])
            continue
        if corner:
            u = rng.random()
            x = int(rng.uniform(0, .16) * W) if u < .3 else int(W - tw - rng.uniform(0, .16) * W) if u < .6 else int(rng.uniform(0, 1) * max(1, W - tw))
            y = int(rng.uniform(0, 1) * max(1, H - th))
        else:
            tile = tile.rotate(picture_angle(tilt_angle(rng), W, H), expand=True, resample=Image.Resampling.BICUBIC)
            if rng.random() < .6:
                tile = tile.filter(ImageFilter.GaussianBlur(float(rng.uniform(.3, 1.6))))
            tw, th = tile.size
            x, y = int(rng.uniform(-.2, 1) * W), int(rng.uniform(-.3, 1) * H)
        a = np.asarray(tile, np.float32) / 255 * rng.uniform(.5, 1.)
        x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + tw), min(H, y + th)
        if x1 <= x0 or y1 <= y0:
            continue
        a = a[y0 - y:y1 - y, x0 - x:x1 - x, None]
        if alpha is not None:
            a = (a > 0) * np.asarray(tile, np.float32)[y0 - y:y1 - y, x0 - x:x1 - x, None] / 255
            alpha[y0:y1, x0:x1] = np.maximum(alpha[y0:y1, x0:x1], a[..., 0])
            if tilt_alpha is not None and not corner:
                tilt_alpha[y0:y1, x0:x1] = np.maximum(tilt_alpha[y0:y1, x0:x1], a[..., 0])
        plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - a) + a * rng.integers(0, 256, 3).astype(np.float32)


class Bands:
    """item(i) -> (rgb uint8 HxWx3, alpha uint8 HxW, kind).  The size of item i follows i // batch."""

    WIDTHS = [1280, 1920, 1920, 2560, 3840, 3840]
    # A picture narrower than 16:9 has as its band its bottom 8/27 (the host's rule), which the
    # network reads stretched to 6:1. MASK_ASPECT is the share of batches of such bands.
    NARROW_WIDTHS = [1080, 1440, 1920]
    # Half of the narrower pictures have a common shape (16:10 screens, 3:2, 4:3, 5:4, square, the
    # 4:5 and 9:16 of vertical video); the other half any shape from 9:16 to 16:9.
    NARROW_ASPECTS = [16 / 10, 3 / 2, 4 / 3, 5 / 4, 1., 4 / 5, 9 / 16]

    def __init__(self, batch, seed=1, real_share=.22):
        self.batch, self.seed, self.real_share = batch, seed, real_share
        self.plates = sorted((paths.work() / 'plates').glob('*.jpg'))
        drop = paths.PLATES_WITH_TEXT  # frames that already carry text are not pictures without ink
        if drop.exists():
            gone = set(json.loads(drop.read_text())['drop'])
            self.plates = [f for f in self.plates if f.name not in gone]
        self.drawn = sorted((paths.work() / 'plates-drawn').glob('*.jpg'))
        if float(os.environ.get('MASK_DRAWN', '0')) > 0:
            assert self.drawn, 'MASK_DRAWN needs plates-drawn/'
        # MASK_HARD_DIR (a trial): more text-free backgrounds, read as drawn ones in MASK_HARD of the pictures;
        # several folders separated by ';'.
        hard = os.environ.get('MASK_HARD_DIR')
        self.hard = sorted(f for d in hard.split(';') for f in Path(d).glob('*.jpg')) if hard else []
        assert not hard or self.hard, 'MASK_HARD_DIR holds no pictures'
        self.real = []
        for ds in REAL_PANELS:
            for row in json.loads((LAB / ds / 'alignment.json').read_text(encoding='utf8')):
                if row['source'] in FIT:
                    fd, t = LAB / ds / row['film'], row['time']
                    a = fd / f'glyph-alpha-{t}.png'
                    self.real.append((fd / f'caption-{t}.png', fd / f'clean-{t}.png', a if a.exists() else fd / f'authored-alpha-{t}.png'))
        assert self.plates and self.real, (len(self.plates), len(self.real))

    def __len__(self):
        return 1 << 30

    def size(self, i):
        """The band's width and height for item i: those of a picture 16:9 or wider (H = ceil(W / 6)),
        or, in a share MASK_ASPECT of the batches, the bottom 8/27 of a narrower picture."""
        r = np.random.default_rng([self.seed, i // self.batch, 7])
        W = self.WIDTHS[r.integers(len(self.WIDTHS))]
        narrow = float(os.environ.get('MASK_ASPECT', '0'))
        if narrow > 0 and r.random() < narrow:
            W = self.NARROW_WIDTHS[r.integers(len(self.NARROW_WIDTHS))]
            if r.random() < .5:
                aspect = self.NARROW_ASPECTS[r.integers(len(self.NARROW_ASPECTS))]
            else:
                aspect = math.exp(r.uniform(math.log(9 / 16), math.log(16 / 9)))
            picture_height = int(round(W / aspect))
            return W, max(int(math.ceil(W / 6)), int(math.ceil(8 * picture_height / 27)))
        return W, int(math.ceil(W / 6))

    def plate(self, rng, W, H, source=False):
        # MASK_DRAWN is the share of backgrounds taken from line drawings and flat illustration
        # (plates-drawn/), which the video frames lack; off, every item is as before. With source
        # the answer is (plate, whether it is drawn).
        drawn = float(os.environ.get('MASK_DRAWN', '0'))
        is_drawn = drawn > 0 and rng.random() < drawn
        if is_drawn:
            im = cv2.imread(str(self.drawn[int(rng.integers(len(self.drawn)))]))
        elif rng.random() < .25:
            im = cv2.imread(str(self.real[int(rng.integers(len(self.real)))][1]))
        else:
            im = cv2.imread(str(self.plates[int(rng.integers(len(self.plates)))]))
        im = cv2.cvtColor(im, cv2.COLOR_BGR2RGB)
        fh, fw = im.shape[:2]
        # The frame is cut to the band's own shape; a 6:1 band as always.
        wide = H == int(math.ceil(W / 6))

        def rows(cw):
            return int(math.ceil(cw / 6)) if wide else int(math.ceil(cw * H / W))
        if rng.random() < .6:
            cw = fw if wide or rows(fw) <= fh else int(fh * W / H)
            y0 = fh - rows(cw)
            x0 = 0 if wide else (fw - cw) // 2
        else:
            cw = int(fw * rng.uniform(.45, 1.))
            if not wide and rows(cw) > fh:
                cw = int(fh * W / H)
            ch = rows(cw)
            x0, y0 = int(rng.integers(0, fw - cw + 1)), int(rng.integers(0, fh - ch + 1))
        crop = im[y0:y0 + rows(cw), x0:x0 + cw]
        if rng.random() < .5:
            crop = crop[:, ::-1]
        out = cv2.resize(crop, (W, H), interpolation=cv2.INTER_AREA if cw > W else int(rng.choice([cv2.INTER_LINEAR, cv2.INTER_CUBIC])))
        out = out.astype(np.float32)
        if rng.random() < .10:  # a black bar under the picture, as letterboxed films have
            out[int(H * rng.uniform(.25, .8)):] = rng.uniform(0, 6)
        if rng.random() < .3:
            out = np.clip((out - 127) * rng.uniform(.6, 1.35) + 127 + rng.uniform(-35, 35), 0, 255)
        return (out, is_drawn) if source else out

    def real_narrow(self, rng, W, H):
        """A real caption in the band of a narrower picture: a window of its 16:9 frame as wide as such
        a picture of the frame's height, whose bottom 8/27 are the frame's bottom 320 rows. None when
        the caption is wider than the window or the picture would be taller than the frame allows."""
        cap, clean, af = self.real[int(rng.integers(len(self.real)))]
        caption = cv2.cvtColor(cv2.imread(str(cap)), cv2.COLOR_BGR2RGB)[-320:]
        fw = caption.shape[1]
        cw = int(round(320 * W / H))
        if cw >= fw:
            return None
        full = np.asarray(Image.open(af))[-320:].astype(np.float32)
        xs = np.flatnonzero(full.max(0) >= 5)
        if len(xs) and xs[-1] - xs[0] + 1 > cw:
            return None
        lo, hi = (max(0, xs[-1] - cw + 1), min(xs[0], fw - cw)) if len(xs) else (0, fw - cw)
        x0 = int(rng.integers(lo, hi + 1))
        cut = np.s_[:, x0:x0 + cw]
        bg = cv2.cvtColor(cv2.imread(str(clean)), cv2.COLOR_BGR2RGB)[-320:]
        if rng.random() < .25:  # the same picture without its caption
            rgb, alpha = bg[cut], np.zeros((320, cw), np.uint8)
        else:
            rgb = caption[cut]
            alpha = np.rint(visible(full[cut], rgb.astype(np.float32), bg[cut].astype(np.float32))).astype(np.uint8)
        if rng.random() < .5:
            rgb = np.clip(rgb.astype(np.float32) * rng.uniform(.8, 1.15) + rng.uniform(-12, 12), 0, 255).astype(np.uint8)
        if (W, H) != (cw, 320):
            inter = cv2.INTER_AREA if W < cw else int(rng.choice([cv2.INTER_LINEAR, cv2.INTER_CUBIC]))
            rgb, alpha = cv2.resize(np.ascontiguousarray(rgb), (W, H), interpolation=inter), cv2.resize(np.ascontiguousarray(alpha), (W, H), interpolation=inter)
        return np.ascontiguousarray(rgb), np.ascontiguousarray(alpha), 0, np.zeros(alpha.shape, np.uint8), np.zeros(alpha.shape, np.uint8)

    def remix(self, rng, W, H, plate):
        """A real caption's own pixels, lifted off its picture and laid on another one."""
        for _ in range(8):
            cap, clean, af = self.real[int(rng.integers(len(self.real)))]
            a = np.asarray(Image.open(af))[-320:].astype(np.float32) / 255
            ys, xs = np.where(a >= .02)
            if len(ys) > 200:
                break
        else:
            return np.clip(plate, 0, 255).astype(np.uint8), np.zeros((H, W), np.uint8), 1, np.zeros((H, W), np.uint8), np.zeros((H, W), np.uint8)
        sl = np.s_[max(0, ys.min() - 2):ys.max() + 3, max(0, xs.min() - 2):xs.max() + 3]
        rgb = cv2.cvtColor(cv2.imread(str(cap)), cv2.COLOR_BGR2RGB)[-320:][sl].astype(np.float32)
        bg = cv2.cvtColor(cv2.imread(str(clean)), cv2.COLOR_BGR2RGB)[-320:][sl].astype(np.float32)
        a = a[sl]
        pig = np.clip((rgb - bg * (1 - a[..., None])) / np.maximum(a[..., None], 1 / 255), 0, 255)
        u = rng.random()
        if u < .45:  # other paint, the same shape
            lum = pig.mean(2, keepdims=True) / 255
            light, dark = (rng.integers(190, 256, 3), rng.integers(0, 40, 3)) if u < .2 else (rng.integers(0, 60, 3), rng.integers(200, 256, 3)) if u < .3 else (rng.integers(100, 256, 3), rng.integers(0, 120, 3))
            pig = dark + lum * (light - dark)
        h, w = a.shape
        s = float(rng.choice([.6, .8, 1., 1., 1.25, 1.6, 2.2])) * W / 1920
        s = min(s, (W - 4) / w, (H - 4) / h)
        size = (max(2, round(w * s)), max(2, round(h * s)))
        inter = cv2.INTER_AREA if s < 1 else int(rng.choice([cv2.INTER_LINEAR, cv2.INTER_CUBIC]))
        a2 = np.clip(cv2.resize(a, size, interpolation=inter), 0, 1)
        fg = cv2.resize((pig * a[..., None]).astype(np.float32), size, interpolation=inter)
        h, w = a2.shape
        x = int(np.clip(round((W - w) * rng.uniform(.2, .8)), 0, W - w))
        y = int(rng.integers(0, H - h + 1)) if rng.random() < .4 else int((H - h) * rng.uniform(.5, 1.))
        ss = np.s_[y:y + h, x:x + w]
        before = plate[ss].copy()
        plate[ss] = fg + (1 - a2[..., None]) * plate[ss]
        alpha = np.zeros((H, W), np.float32)
        alpha[ss] = visible(a2, plate[ss], before, max(1, round(W / 960)))
        rgb8 = np.clip(plate, 0, 255).astype(np.uint8)
        if rng.random() < .35:
            ok, buf = cv2.imencode('.jpg', rgb8[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(50, 96))])
            rgb8 = cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1]
        return np.ascontiguousarray(rgb8), np.rint(alpha * 255).astype(np.uint8), 2, np.zeros((H, W), np.uint8), np.zeros((H, W), np.uint8)

    def __getitem__(self, i):
        """One item; with MASK_PAIR=1 the item and its twin on another picture, one after the other."""
        a = self._item(i)
        return a + self._item(i, 1) if os.environ.get('MASK_PAIR') == '1' else a

    def _item(self, i, view=0):
        rng = np.random.default_rng([self.seed, i])
        W, H = self.size(i)
        wide = H == int(math.ceil(W / 6))
        if not wide and rng.random() < self.real_share:
            real = self.real_narrow(rng, W, H)
            if real is not None:
                return real
        if wide and rng.random() < self.real_share:
            cap, clean, af = self.real[int(rng.integers(len(self.real)))]
            if rng.random() < .25:  # the same picture without its caption
                rgb = cv2.cvtColor(cv2.imread(str(clean)), cv2.COLOR_BGR2RGB)[-320:]
                alpha = np.zeros(rgb.shape[:2], np.uint8)
            else:
                rgb = cv2.cvtColor(cv2.imread(str(cap)), cv2.COLOR_BGR2RGB)[-320:]
                bg = cv2.cvtColor(cv2.imread(str(clean)), cv2.COLOR_BGR2RGB)[-320:]
                alpha = np.rint(visible(np.asarray(Image.open(af))[-320:].astype(np.float32), rgb.astype(np.float32), bg.astype(np.float32))).astype(np.uint8)
            if rng.random() < .5:
                rgb = np.clip(rgb.astype(np.float32) * rng.uniform(.8, 1.15) + rng.uniform(-12, 12), 0, 255).astype(np.uint8)
            if W != rgb.shape[1]:
                inter = cv2.INTER_AREA if W < rgb.shape[1] else int(rng.choice([cv2.INTER_LINEAR, cv2.INTER_CUBIC]))
                rgb, alpha = cv2.resize(rgb, (W, H), interpolation=inter), cv2.resize(alpha, (W, H), interpolation=inter)
            return np.ascontiguousarray(rgb), np.ascontiguousarray(alpha), 0, np.zeros(alpha.shape, np.uint8), np.zeros(alpha.shape, np.uint8)
        plate, drawn = self.plate(rng, W, H, True)
        # Kind 3: generated on a drawn background, whose strokes are ink of a kind but in no text line.
        drawn_kind = 3 if drawn else None
        if view and os.environ.get('MASK_TWIN', 'shift') == 'other':  # the twin on a different picture altogether
            plate, drawn = self.plate(np.random.default_rng([self.seed, i, 99]), W, H, True)
            drawn_kind = 3 if drawn else None
        elif view:  # the twin as the next frame would be: the picture behind has moved a little, the caption has not
            r2 = np.random.default_rng([self.seed, i, 99])
            move = np.float32([[1, 0, r2.uniform(-10, 10) * W / 1920], [0, 1, r2.uniform(-5, 5) * W / 1920]])
            plate = cv2.warpAffine(plate, move, (W, H), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REFLECT)
        tilt = os.environ.get('MASK_TILT', 'neg')  # neg: tilted text is picture; pos: it is ink; both: ink, and handed out apart
        any_angle = tilt in ('pos', 'both')
        tilt_alpha = np.zeros((H, W), np.float32)
        logo_alpha = np.zeros((H, W), np.float32)
        if tilt == 'neg' and rng.random() < .22:
            distract(rng, W, H, plate, None, tilted=True)  # tilted text of the scene: part of the picture
        if rng.random() < .16:
            item = self.remix(rng, W, H, plate)
            return item[:2] + (drawn_kind,) + item[3:] if drawn_kind else item
        logos = float(os.environ.get('MASK_LOGO', '.2'))
        if logos > 0 and rng.random() < .14:
            for _ in range(int(rng.integers(1, 4))):
                logo(rng, W, H, plate, None)  # graphics of the scene
        before = plate.copy()
        alpha = None
        if rng.random() > .14:
            alpha = caption(rng, W, H, plate)
            if alpha is not None and rng.random() < .07:
                second = caption(rng, W, H, plate)  # a second caption elsewhere, drawn over the first
                if second is not None:
                    alpha = np.maximum(alpha * (1 - second), second)
        if alpha is None:
            alpha = np.zeros((H, W), np.float32)
        if rng.random() < (.36 if any_angle else .16):  # level text on the screen is ink; text at any angle too unless MASK_TILT=neg
            alpha = np.ascontiguousarray(alpha)
            distract(rng, W, H, plate, alpha, tilted=None if any_angle else False, tilt_alpha=tilt_alpha)
        if rng.random() < logos:
            alpha = np.ascontiguousarray(alpha)
            logo(rng, W, H, plate, alpha, logo_alpha if tilt == 'both' else None)
        logo_alpha = visible(logo_alpha, plate, before, max(1, round(W / 960)))
        alpha = visible(alpha, plate, before, max(1, round(W / 960)))
        tilt_alpha = np.minimum(tilt_alpha, alpha)
        if rng.random() < .3:
            s = float(rng.uniform(.3, .8))
            plate = cv2.GaussianBlur(plate, (0, 0), s)
            alpha = cv2.GaussianBlur(alpha, (0, 0), s)
            tilt_alpha = cv2.GaussianBlur(tilt_alpha, (0, 0), s)
            logo_alpha = cv2.GaussianBlur(logo_alpha, (0, 0), s)
        if rng.random() < .3:
            noise = np.empty(plate.shape, np.float32)
            cv2.setRNGSeed(int(rng.integers(1 << 30)))
            cv2.randn(noise, 0, float(rng.uniform(.5, 3.)))
            plate = plate + noise
        rgb = np.clip(plate, 0, 255).astype(np.uint8)
        hard = os.environ.get('MASK_AUG', '1') == '1'  # the HDR desktop's look and strong compression, or neither
        if hard and rng.random() < .12:
            rgb = as_hdr_desktop(rgb, float(rng.uniform(1., 6.)))
        if rng.random() < .45:
            ok, buf = cv2.imencode('.jpg', rgb[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(18 if hard else 45, 96))])
            rgb = cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1]
        return np.ascontiguousarray(rgb), np.rint(alpha * 255).astype(np.uint8), drawn_kind or 1, np.rint(tilt_alpha * 255).astype(np.uint8), np.rint(logo_alpha * 255).astype(np.uint8)


if __name__ == '__main__':
    import sys
    import time
    ds = Bands(4, seed=5)
    print('plates', len(ds.plates), 'real', len(ds.real), 'hanzi', len(HANZI), 'words', len(WORDS))
    out = paths.work() / 'preview'
    out.mkdir(exist_ok=True)
    t = time.perf_counter()
    for i in range(int(sys.argv[1]) if len(sys.argv) > 1 else 16):
        rgb, a, kind, _, mark = ds[i * 4]
        a = np.maximum(a, mark // 2)  # the logo's shape shows grey in the preview
        h, w = a.shape
        sheet = np.concatenate([rgb, np.repeat(a[..., None], 3, 2)], 0)
        if w > 1920:
            sheet = cv2.resize(sheet, (1920, int(sheet.shape[0] * 1920 / w)), interpolation=cv2.INTER_AREA)
        cv2.imwrite(str(out / f'{i:02d}_{w}_{kind}.jpg'), sheet[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, 90])
    print('seconds per item', (time.perf_counter() - t) / 16)
