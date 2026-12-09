"""The drawing the text mask's generator (full_synth.py) is built on: scripts, fonts and phrases, captions
(fill, outline and painted shadow, with their true opacity), logos and icons, other text on the screen (tilted
lines, clocks, names), the visible-ink rule, and the background sources (Bands).
"""
import json
import math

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
LANGS = 'zh,zh,zh,zh,zh,en,en,en,en,en,ja,ja,ja,ja,ko,ru,th'.split(',')  # the captions' scripts and their shares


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


LEVEL_TILT = 4.  # degrees (caption)
_FONT_CACHE = {}


def font(name, size):
    key = (name, size)
    if key not in _FONT_CACHE:
        if len(_FONT_CACHE) > 600:
            _FONT_CACHE.clear()
        _FONT_CACHE[key] = ImageFont.truetype(str(FONTS / name), size)
    return _FONT_CACHE[key]


_GLYPH_CACHE = {}


def has_glyph(fnt, ch):
    """Whether the font draws ch as itself and not as its missing-glyph box (what it draws for U+10FFFD, a code
    point no font has): audit 5 F1, a separator six of the Chinese fonts lack was drawn as a box and labelled text."""
    key = (fnt.path, fnt.size, ch)
    if key not in _GLYPH_CACHE:
        m, ref = fnt.getmask(ch), fnt.getmask(chr(0x10FFFD))
        _GLYPH_CACHE[key] = m.size != ref.size or bytes(m) != bytes(ref)
    return _GLYPH_CACHE[key]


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


def matched_spacing(fnt, spacing, stroke, more):
    """The line spacing that puts the lines of text drawn with stroke width `stroke` where Pillow puts them when it
    draws with stroke width `more` and `spacing`. Pillow adds the stroke to every line's step (its height of 'A' with
    the stroke, plus the stroke, plus the spacing), so a fill drawn without its outline's stroke climbed out of its
    outline line by line, about 7 px a line at 60 px, and the label followed the outline (audit 4, items 459, 463)."""
    d = ImageDraw.Draw(Image.new('L', (1, 1)))

    def step(sw):
        return d.textbbox((0, 0), 'A', font=fnt, stroke_width=sw)[3] + sw
    return spacing + step(more) - step(stroke)


def layers(rng, lines, fnt, size, outline_px, spacing, canvas, origin, align, heavy):
    """Opacity of the fill and of fill plus outline, as float32 in 0..1, drawn at the canvas size."""
    w, h = canvas
    text = '\n'.join(lines)
    fill = Image.new('L', (w, h), 0)
    ImageDraw.Draw(fill).multiline_text(origin, text, font=fnt, fill=255, align=align, anchor='ma', stroke_width=heavy,
                                        spacing=matched_spacing(fnt, spacing, heavy, heavy + max(0, outline_px)),
                                        stroke_fill=255)
    if outline_px > 0:
        both = Image.new('L', (w, h), 0)
        ImageDraw.Draw(both).multiline_text(origin, text, font=fnt, fill=255, spacing=spacing, align=align, anchor='ma', stroke_width=heavy + outline_px, stroke_fill=255)
    else:
        both = fill
    return fill, both


def caption(rng, W, H, plate, box_alpha=None):
    """Draws one caption on the plate (float32 HxWx3, changed in place); returns the opacity. box_alpha, if given,
    takes the tinted box some captions have (synth2.py: a plate, not text)."""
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
    # A caption need not be level to the last degree: a quarter of the captions turned up to LEVEL_TILT degrees, so
    # that 'level' reaches the angle where 'tilted' (8 degrees and more) begins instead of leaving the angles between
    # 'ignore'.
    if rng.random() < .25:
        ang = float(rng.uniform(-LEVEL_TILT, LEVEL_TILT))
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
            if box_alpha is not None:
                box_alpha[y0:y1, x0:x1] = 1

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
        a_sh = up(shadow)
        lay(a_sh * rng.uniform(.45, 1.), rng.integers(0, 30, 3).astype(np.float32))  # its opacity: the look only
        alpha = 1 - (1 - a_sh) * (1 - a_both)  # the label: the shadow's shape (audit G3, G8)
    if both_im is not fill_im:
        lay(a_both, oc)
    lay(a_fill, fc)
    return alpha


ICON_FONTS = [('SegoeIcons.ttf', None, (0xE700, 0xF8C0)), ('segmdl2.ttf', None, (0xE700, 0xF8C0)), ('wingding.ttf', 'symb', (0xF021, 0xF100)),
              ('webdings.ttf', 'symb', (0xF021, 0xF100)), ('seguisym.ttf', None, (0x2190, 0x2C00)), ('seguisym.ttf', None, (0x1F300, 0x1F650))]
_ICONS = {}


def _spans(*xs):
    """Code points from single values and (first, last) pairs, both ends included."""
    out = set()
    for x in xs:
        out.update(range(x[0], x[1] + 1) if isinstance(x, tuple) else (x,))
    return out


# Glyphs of the icon fonts that are, or read as, letters, digits or punctuation (owner 12-04, audit G5.1: icons never
# hold text). The Segoe icon fonts' were picked by eye from a grid of every glyph (research/p1/icon_grid): language
# and keyboard icons (中 英 あ 한 简 繁 拼 ABC abc 가나다 字A), font icons (B I U A), digits (1-16, 10, 30), game pad
# letters, punctuation (。、?!「」¶ % @ ¥ $), and letters in circles; segmdl2 shares their code points. Segoe UI Symbol's by
# Unicode block: mathematical operators and APL (∀ ∑ ∏ ⍺), control pictures and enclosed alphanumerics (① ⓐ Ⓐ), box
# drawing (┼ reads as 十), trigrams (☰ reads as 三), dingbat brackets and digits (❶), braille, brackets and
# supplemental mathematics, letter-like astrological signs and the rest picked by eye (♭ ❓ ⏨ ⦼); of the emoji the
# input symbols and keycaps (🔠 🔢 🔟), zzz, money signs, DVD, AA, Om, a calendar's 1. Wingdings: zodiac signs (♍ reads as m),
# ampersands, Om, quotes, digits (① ❶), the swash letters; Webdings: AA, ?, a calendar's 1, P, i.
_SEGOE_TEXT = _spans(0xE775, (0xE843, 0xE845), (0xE848, 0xE84E), (0xE87C, 0xE87E), (0xE881, 0xE885), (0xE88B, 0xE88D),
                     0xE897, 0xE8AC, 0xE8C1, 0xE8C9, (0xE8D2, 0xE8D3), (0xE8DB, 0xE8DD), (0xE8E7, 0xE8E9),
                     (0xE910, 0xE911), (0xE933, 0xE934), 0xE946, (0xE94A, 0xE94E), 0xE783, (0xE97D, 0xE98A), 0xE98F,
                     (0xE9AA, 0xE9AB), (0xE9AD, 0xE9BD), 0xE9CE, 0xEA1F, 0xEA24, 0xEA51, 0xEA84, 0xEC00,
                     (0xED3C, 0xED3D), 0xED59, 0xEDB1, 0xEDE5, (0xEE41, 0xEE42), 0xEE45, 0xEF60, 0xF085,
                     (0xF093, 0xF096), (0xF10A, 0xF10D), (0xF110, 0xF112), (0xF13B, 0xF13C), 0xF13F, 0xF142,
                     (0xF146, 0xF155), 0xF167, 0xF17F, 0xF1D4, 0xF2B7, (0xF3CC, 0xF3CD), 0xF466, 0xF4A9,
                     (0xF683, 0xF684), 0xF698, 0xF6BA, 0xF714, 0xF7B5, 0xF7B9, (0xF87B, 0xF87E), 0xEA21, 0xEB41,
                     0xEDE0, 0xF12F, 0xF131, 0xF175, 0xEC34, 0xF285, 0xF2A8, 0xF4BD)
NOT_ICONS = {'SegoeIcons.ttf': _SEGOE_TEXT, 'segmdl2.ttf': _SEGOE_TEXT,
             'seguisym.ttf': _spans((0x2200, 0x22FF), 0x2300, (0x2303, 0x2304), (0x2308, 0x230B), (0x2329, 0x232A),
                                    (0x2336, 0x2383), (0x239B, 0x23B3), 0x23B7, 0x23E8, (0x2400, 0x24FF),
                                    (0x2500, 0x257F), 0x2621, 0x2627, (0x2630, 0x2637), (0x2643, 0x2653),
                                    (0x266D, 0x266F), (0x2673, 0x267A), (0x268A, 0x268F), (0x26B3, 0x26BC),
                                    (0x2753, 0x2757), (0x275B, 0x2762), (0x2768, 0x2793), 0x2797,
                                    (0x27C0, 0x27EF), (0x2800, 0x28FF), (0x2980, 0x2999), 0x29BC, (0x29E3, 0x2AFF),
                                    0x2BC9, (0x2BD1, 0x2BFF), 0x1F3B0, 0x1F3E3, 0x1F4A4, 0x1F4AF, (0x1F4B1, 0x1F4B2),
                                    (0x1F4B4, 0x1F4B7), 0x1F4C0, 0x1F4E7, (0x1F519, 0x1F524), 0x1F545, 0x1F549,
                                    0x1F5D3, (0x1F5DA, 0x1F5DB)),
             'wingding.ttf': _spans(0xF05C, (0xF05E, 0xF06B), (0xF07D, 0xF07E), (0xF080, 0xF099), 0xF0B4),
             'webdings.ttf': _spans(0xF03E, 0xF069, 0xF073, 0xF0A6, 0xF0E8)}


def icon_glyphs(k):
    """The code points of icon font k that draw something and are not text (NOT_ICONS)."""
    if k not in _ICONS:
        name, enc, (lo, hi) = ICON_FONTS[k]
        f = ImageFont.truetype(str(FONTS / name), 40, encoding=enc) if enc else ImageFont.truetype(str(FONTS / name), 40)
        ref = bytes(f.getmask(chr(0xF001 if enc else 0x10FFFE)))
        drop = NOT_ICONS.get(name, set())
        _ICONS[k] = [c for c in range(lo, hi) if c not in drop and f.getmask(chr(c)).size[0] > 6
                     and f.getmask(chr(c)).size[1] > 6 and bytes(f.getmask(chr(c))) != ref]
    return _ICONS[k]


def logo(rng, W, H, plate, alpha, logo_alpha=None, word_alpha=None, free=None, faint=0., shape_alpha=None,
         plate_alpha=None):
    """A logo, an icon or a watermark on the screen: ink, added to alpha. With alpha None it is a graphic
    of the scene away from the corners; word_alpha, if given, then takes its word as text ink. With free given
    (the free map of full_synth.py), a mark drawn less opaque than faint is ignored: its shape goes to free, not to logo_alpha.
    shape_alpha, if given, takes the whole mark's shape wherever it stands (synth2.py). plate_alpha, if given
    (synth2.py, audit 4 F5), takes the mark's plate, and the mark's shape (logo_alpha, shape_alpha) holds its icon
    alone: not its word (text, judged on its own) nor its plate (a plate, by the plate rule).
    Returns whether it was so faint (the caller then gives it no unit)."""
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
    itile = Image.new('L', tile.size, 0)  # the icon alone
    draw, wdraw, idraw = ImageDraw.Draw(tile), ImageDraw.Draw(wtile), ImageDraw.Draw(itile)
    x = pad
    for (t, ff), b in zip(parts, boxes):
        at = (x - b[0], pad + (th - (b[3] - b[1])) // 2 - b[1])
        draw.text(at, t, font=ff, fill=255)
        if ff is not f:
            wdraw.text(at, t, font=ff, fill=255)
        else:
            idraw.text(at, t, font=ff, fill=255)
        x += b[2] - b[0] + gap
    mark = np.asarray(tile, np.float32) / 255
    word = np.asarray(wtile, np.float32) / 255
    icon = np.asarray(itile, np.float32) / 255
    tw, th = tile.size
    if tw >= W or th >= H:
        return False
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
    own = icon if plate_alpha is not None else mark  # what the mark's shape holds
    shape = own
    if body is not None:
        bc = (255 - col if rng.random() < .6 else rng.integers(0, 256, 3)).astype(np.float32)
        plate[ss] = plate[ss] * (1 - k_op * body[..., None]) + k_op * body[..., None] * bc
        if plate_alpha is not None:
            plate_alpha[ss] = np.maximum(plate_alpha[ss], body)
        else:
            shape = np.maximum(mark, body)
    elif rng.random() < .3:  # a soft dark edge under a light mark, as watermarks have
        sh = cv2.GaussianBlur(mark, (0, 0), max(.6, size * .03))
        plate[ss] = plate[ss] * (1 - .6 * k_op * sh[..., None])
        edge = sh if plate_alpha is None else cv2.GaussianBlur(icon, (0, 0), max(.6, size * .03))
        # (the whole soft edge: cut at .35 its skirt darkened the picture by up to 50 levels with no label, 'no'
        # beside the mark; Gemini's fifth answer. Where it does not show, visible() drops it.)
        shape = np.maximum(own, np.clip(edge * 1.5, 0, 1))
    plate[ss] = plate[ss] * (1 - k_op * mark[..., None]) + k_op * mark[..., None] * col
    if alpha is not None and logo_alpha is None:
        alpha[ss] = np.maximum(alpha[ss], shape)
    elif alpha is not None:  # the word of a logo is text ink; the whole mark, word and plate included, is the logo
        alpha[ss] = np.maximum(alpha[ss], word)
        if free is None or k_op >= faint:
            logo_alpha[ss] = np.maximum(logo_alpha[ss], shape)
    elif word_alpha is not None:  # a level word on a sign of the scene is text like any other
        word_alpha[ss] = np.maximum(word_alpha[ss], word)
    if shape_alpha is not None:
        shape_alpha[ss] = np.maximum(shape_alpha[ss], shape)
    weak = free is not None and k_op < faint
    if weak:  # owner 12-02: overlays fainter than the protected ones' least opacity are free to protect or not
        # a corner logo's whole mark; of a graphic of the scene only its word: its icon is not text and stays
        # negative however faint (owner 12-03)
        free[ss] = np.maximum(free[ss], shape if alpha is not None else word)
    return weak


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


# The stretch of the current picture on its way to the network, (GH / H) / (GW / W); full_synth.Pictures sets it for
# each item.
STRETCH = [1.]


def picture_angle(ang):
    """A tilt meant as the network sees it: the picture is stretched to 960x544 on its way to the network, more in
    one direction than the other unless it is 960:544, which changes a slanted line's angle; the angle drawn is
    changed the other way by as much, so that 'level' and 'tilted' mean the same in every picture shape."""
    if abs(STRETCH[0] - 1) < 1e-3:
        return ang
    r = math.radians(ang)
    return math.degrees(math.atan2(math.sin(r), math.cos(r) / STRETCH[0]))


def distract(rng, W, H, plate, alpha=None, tilted=None, tilt_alpha=None, vert_alpha=None, lines=None, shown=None,
             band=None):
    """Other text: tilted text of the scene, or level text drawn on the screen (a clock, a name, a credit).
    With alpha given the text is ink and is added to it; without, it is part of the picture. With
    vert_alpha given, characters standing upright in a column are a protected column of
    text, added there and not to tilt_alpha. lines: how many lines (1 to 3 at random when None). shown: a list
    that takes, for each tilted line drawn, each glyph's share of its own ink inside the picture (a tilted line may
    run past the picture's edge; synth2 ignores a piece that shows too little to read, owner 12-04).
    band: (top, height) of the rows the lines are sized by and placed in, on a picture H high: the lines may run out
    of the band but are cut only by the picture's edge (owner 12-04: drawn in a strip of the picture, a third of the
    tilted lines were cut along the strip's edges, slices of glyphs in the middle of the picture)."""
    top, Hb = band if band is not None else (0, H)
    for _ in range(lines or int(rng.integers(1, 4))):
        lang = str(rng.choice(['zh', 'en', 'en', 'ja']))
        corner = (rng.random() < .5) if tilted is None else not tilted
        size = int(Hb * (rng.uniform(.04, .085) if corner else rng.uniform(.06, .3)))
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
                size = max(9, int(Hb * rng.uniform(.06, .16)))
                fnt = font(str(rng.choice({'zh': ZH_FONTS, 'ja': JA_FONTS}[lang])), size)
            txt = '\n'.join(s.replace(' ', '')[:7]) if stacked else s
            ow = max(1, int(size * rng.uniform(.03, .1)))
            gap = int(size * .08)
            box = ImageDraw.Draw(Image.new('L', (8, 8))).multiline_textbbox((0, 0), txt, font=fnt, stroke_width=ow, spacing=gap)
            tw, th = int(box[2] - box[0]) + 8, int(box[3] - box[1]) + 8
            fill_t, both_t = Image.new('L', (tw, th), 0), Image.new('L', (tw, th), 0)
            ImageDraw.Draw(fill_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, align='center',
                                                  spacing=matched_spacing(fnt, gap, 0, ow))
            ImageDraw.Draw(both_t).multiline_text((4 - box[0], 4 - box[1]), txt, font=fnt, fill=255, spacing=gap, align='center', stroke_width=ow, stroke_fill=255)
            ang = 0. if stacked else picture_angle(tilt_angle(rng))
            cells = _turned_cells(_glyph_cells(np.asarray(both_t), fnt, txt, 4 - box[0], stacked), ang)
            fill_t = np.asarray(fill_t.rotate(ang, expand=True, resample=Image.Resampling.BICUBIC), np.float32) / 255
            both_t = np.asarray(both_t.rotate(ang, expand=True, resample=Image.Resampling.BICUBIC), np.float32) / 255
            th, tw = both_t.shape
            x, y = int(rng.uniform(-.1, 1) * max(1, W - tw)), top + int(rng.uniform(-.2, 1) * max(1, Hb - th))
            x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + tw), min(H, y + th)
            if x1 <= x0 or y1 <= y0:
                continue
            cut = np.s_[y0 - y:y1 - y, x0 - x:x1 - x]
            if shown is not None:
                shown.append(_glyph_shares(both_t, cut, cells))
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
            y = top + int(rng.uniform(0, 1) * max(1, Hb - th))
        else:
            ang = picture_angle(tilt_angle(rng))
            cells = _turned_cells(_glyph_cells(np.asarray(tile), fnt, s, 4 - box[0], False), ang)
            tile = tile.rotate(ang, expand=True, resample=Image.Resampling.BICUBIC)
            if rng.random() < .6:
                tile = tile.filter(ImageFilter.GaussianBlur(float(rng.uniform(.3, 1.6))))
            tw, th = tile.size
            x, y = int(rng.uniform(-.2, 1) * W), top + int(rng.uniform(-.3, 1) * Hb)
        a = np.asarray(tile, np.float32) / 255 * rng.uniform(.5, 1.)
        x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + tw), min(H, y + th)
        if x1 <= x0 or y1 <= y0:
            continue
        if shown is not None and not corner:
            shown.append(_glyph_shares(a, np.s_[y0 - y:y1 - y, x0 - x:x1 - x], cells))
        a = a[y0 - y:y1 - y, x0 - x:x1 - x, None]
        if alpha is not None:
            a = (a > 0) * np.asarray(tile, np.float32)[y0 - y:y1 - y, x0 - x:x1 - x, None] / 255
            alpha[y0:y1, x0:x1] = np.maximum(alpha[y0:y1, x0:x1], a[..., 0])
            if tilt_alpha is not None and not corner:
                tilt_alpha[y0:y1, x0:x1] = np.maximum(tilt_alpha[y0:y1, x0:x1], a[..., 0])
        plate[y0:y1, x0:x1] = plate[y0:y1, x0:x1] * (1 - a) + a * rng.integers(0, 256, 3).astype(np.float32)


def _glyph_cells(ink, fnt, text, ox, stacked):
    """Which glyph of a line each pixel of its unturned tile belongs to (1, 2, ... over its characters that are not
    spaces; 0 none): along a line, from each character's advance (fnt.getlength of the text before it, from the
    text's origin ox); in a column of upright characters, the column's ink split evenly over its characters (their
    lines are evenly spaced). Pixels before the first glyph go to it, those after the last to the last."""
    cells = np.zeros(ink.shape, np.int32)
    if stacked:
        n = sum(not c.isspace() for c in text)
        rows = np.flatnonzero(ink.max(1) > 0)
        if not n or not len(rows):
            return cells
        cuts = np.linspace(rows[0], rows[-1] + 1, n + 1).astype(int)
        for k in range(n):
            cells[0 if k == 0 else cuts[k]:len(cells) if k == n - 1 else cuts[k + 1]] = k + 1
        return cells
    k, last = 0, 0
    for j, ch in enumerate(text):
        if ch.isspace():
            continue
        k += 1
        a = 0 if k == 1 else max(0, int(ox + fnt.getlength(text[:j])))
        cells[:, a:max(a, int(ox + fnt.getlength(text[:j + 1])))] = k
        last = int(ox + fnt.getlength(text[:j + 1]))
    if k:
        cells[:, max(0, last):] = k
    return cells


def _turned_cells(cells, ang):
    """The glyph cells turned as the tile is (PIL rotate with expand, nearest: the same shape as the turned tile)."""
    if not ang:
        return cells
    im = Image.fromarray(cells.astype(np.int32), 'I').rotate(ang, expand=True, resample=Image.Resampling.NEAREST)
    return np.asarray(im, np.int32)


def _glyph_shares(ink, cut, cells):
    """Each glyph's share of its own ink inside the picture (ink and cells on the line's tile; cut: the part of the
    tile inside the picture). synth2 counts a glyph shown from GLYPH_SHOWN of it (owner 12-04, audit 5 D1: the share
    of the whole line's ink let a line cut along its length, or a heavy glyph cut off beside light ones, miscount)."""
    inside = np.zeros_like(ink)
    inside[cut] = ink[cut]
    n = int(cells.max())
    whole = np.bincount(cells.ravel(), ink.ravel(), n + 1)[1:]
    kept = np.bincount(cells.ravel(), inside.ravel(), n + 1)[1:]
    return [float(k / w) for k, w in zip(kept, whole) if w > 0]


class Bands:
    """The background sources: the film plates (less the frames that carry text) and the study's real captions
    of the fitting rows. full_synth.Pictures builds its items on them; plate() cuts a background for the test
    scripts (tilt_test.py, small_test.py, logo_eval.py)."""

    def __init__(self, batch, seed=1):
        self.batch, self.seed = batch, seed
        self.plates = sorted((paths.work() / 'plates').glob('*.jpg'))
        drop = paths.PLATES_WITH_TEXT  # frames that already carry text are not pictures without ink
        if drop.exists():
            gone = set(json.loads(drop.read_text())['drop'])
            self.plates = [f for f in self.plates if f.name not in gone]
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

    def plate(self, rng, W, H):
        """A background of WxH (float32 HxWx3): a film plate or a real caption's clean frame, cut to the shape."""
        if rng.random() < .25:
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
        return out
