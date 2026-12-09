"""A bank of real-style overlays rendered by libass (FFmpeg's ass filter), with exact alpha (owner,
1 December 2026: overlays drawn with real tools and styles, onto real backgrounds at training time).

Kinds, after the conventions of real video:
  sub      subtitles at the bottom (now and then the top): outlined white, YouTube's box, teletext's
           coloured text on black, a fansub's thick coloured outline, bilingual Chinese over English,
           Japanese and Korean TV captions with heavy rounded fonts and double outlines
  short    portrait video captions: big bold words, one or two highlighted, in the middle third
  lower    lower thirds: a name and a role on a bar fitted around them (the bar is a plate: not text, owner 12-06)
  title    titles: one to three words, big and dressed (spaced, hollow, glowing, extruded, shadowed)
  vert     vertical CJK columns (upright characters, an @ font)
  credit   small level text near a corner: a channel name, a copyright line, a time
  opening  film credits over the picture: serif small capitals, no outline, dark, grey or white
  roll     end-credit blocks: a list of names, two aligned columns, a dense paragraph
  card     character cards of short dramas (12-02 live test): a big vertical name in a brush face, now and
           then dry-brushed, a smaller column beside it (a role, a rank), divider lines (graphics since 12-06)
  deco     vertical columns with their decoration: lines beside them or a frame around them (both not text)
  time     scene-change captions: a few big characters, most of them plain strokes (三日后, 一年后, 第二集), half of
           them with lines (beside, under, or bars at the ends), graphics since 12-06
  wm       watermarks: a channel line ("原创@name / 禁止搬运") or a notice, a quarter to two thirds opaque; rendered
           only when asked (BANK_KINDS=wm): synth2.py draws none (see-through watermarks are free, owner 12-02)
Each overlay is rendered on black and on white (alpha = 1 - (white - black) / 255, colour = black / alpha)
and once more as its label, white on black and fully opaque: the glyphs with their dress, the outline, shadow, glow
and extrusion (owner 12-04, audit G3: part of the glyph; G8: the label is the shape, not its opacity). Boxes, bars,
lines and frames are a second label, the plate (owner 12-06, synth2.py: a box, bar or frame is not text; a line
beside, under or between text is a separator: a graphic, not text): a boxed style's box is rendered once more on its own; the bars, lines and frames
are drawn here from the rendered glyphs' bounds, so a line never runs far past its text (audit G4).
Fonts are split by family: the 32 families of $TEXT_MASK_OVERLAY_FONTS (fetch_assets.sh), the 'test'
families never in the 'train' bank; the train split also takes the common Windows faces
($TEXT_MASK_FONTS). FFmpeg is paths.ffmpeg() (it needs libass).

BANK_KINDS=roll,...: render only those kinds again (each from the split's seed); the other kinds' files
and meta lines are kept. BANK_THREADS: FFmpeg runs at a time (16).

Writes <out>/<split>/<kind>/<n>.png (RGBA look), <n>_label.png (L) and, when it has one, <n>_plate.png (L), and
<out>/<split>/meta.jsonl (with 'plate': it has a plate; 'dress': more than glyphs and outline, so never restyled).
Usage: python -I overlay_bank.py <out-dir> <split: train|test> <count per kind> [seed]
"""
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
if len(sys.argv) not in (4, 5):
    raise SystemExit(__doc__)
import numpy as np  # noqa: E402
from PIL import Image, ImageFont  # noqa: E402

import paths  # noqa: E402
import synth  # noqa: E402

FFMPEG = paths.ffmpeg()[0]
FONTS = paths.overlay_fonts()
WINDOWS = paths.fonts()
TEST_FAMILIES = {'notoserifjp', 'zcoolqingkehuangyou', 'longcang', 'oswald', 'playfairdisplay', 'bangers', 'nunito',
                 'zenmarugothic', 'merriweather'}
out, split, per = Path(sys.argv[1]), sys.argv[2], int(sys.argv[3])
seed = int(sys.argv[4]) if len(sys.argv) > 4 else (1 if split == 'train' else 2)
rng = np.random.default_rng(seed)
work = out / split
fdir = work / 'fonts'
fdir.mkdir(parents=True, exist_ok=True)

# The split's fonts in one folder for libass, with their family names and scripts.
fonts = []
serif = set()
brush = set()  # brush and kai faces, for the character cards
BRUSH_FAMILIES = {'mashanzheng', 'zhimangxing', 'liujianmaocao', 'longcang'}
for fam in sorted(p for p in FONTS.iterdir() if p.is_dir()):
    if (fam.name in TEST_FAMILIES) != (split == 'test'):
        continue
    for f in sorted(fam.glob('*.[to]tf')):
        if 'Italic' in f.name:
            continue
        dst = fdir / f.name
        if not dst.exists():
            shutil.copy(f, dst)
        name = ImageFont.truetype(str(f), 20).getname()[0]
        n = fam.name
        script = 'zh' if n in ('notosanssc', 'notoserifsc', 'notosanstc', 'zcoolkuaile', 'zcoolqingkehuangyou', 'mashanzheng',
                               'zhimangxing', 'longcang', 'liujianmaocao') else \
            'ja' if n in ('notosansjp', 'notoserifjp', 'zenmarugothic', 'mplusrounded1c', 'gothica1') else \
            'ko' if n == 'notosanskr' else 'en'
        fonts.append((name, script))
        if n in BRUSH_FAMILIES:
            brush.add(name)
        if n in ('notoserifsc', 'notoserifjp', 'playfairdisplay', 'merriweather'):
            serif.add(name)
# Film credits are mostly set in serif faces (12-01: Sintel's grey serif credits were what the bank lacked):
# Windows' own serif faces join the train split; the test split's serifs are Playfair, Merriweather, Noto Serif JP.
if split == 'train':
    for f in ('georgia.ttf', 'georgiab.ttf', 'times.ttf', 'timesbd.ttf', 'cambria.ttc', 'constan.ttf', 'pala.ttf', 'palab.ttf'):
        src = WINDOWS / f
        if src.exists():
            if not (fdir / f).exists():
                shutil.copy(src, fdir / f)
            name = ImageFont.truetype(str(src), 20).getname()[0]
            fonts.append((name, 'en'))
            serif.add(name)
    # The common Windows faces the old caption drawer uses, and handwriting (12-01: the bank's 32 families
    # left out the plain sans and marker faces of real credits; Big Buck Bunny's and Wing It's were missed).
    WIN = {'en': ('arial.ttf', 'arialbd.ttf', 'verdana.ttf', 'verdanab.ttf', 'tahoma.ttf', 'tahomabd.ttf', 'trebuc.ttf',
                  'trebucbd.ttf', 'calibri.ttf', 'calibrib.ttf', 'segoeui.ttf', 'segoeuib.ttf', 'segoeuisl.ttf', 'impact.ttf',
                  'comic.ttf', 'comicbd.ttf', 'segoepr.ttf', 'segoesc.ttf', 'Inkfree.ttf', 'gabriola.ttf', 'bahnschrift.ttf',
                  'candara.ttf', 'candarab.ttf', 'corbel.ttf', 'corbelb.ttf', 'framd.ttf', 'l_10646.ttf'),
           'zh': ('msyh.ttc', 'msyhbd.ttc', 'simhei.ttf', 'simkai.ttf', 'Deng.ttf'),
           'ja': ('YuGothB.ttc', 'YuGothM.ttc'), 'ko': ('malgun.ttf', 'malgunbd.ttf')}
    for script, files in WIN.items():
        for f in files:
            src = WINDOWS / f
            if src.exists():
                if not (fdir / f).exists():
                    shutil.copy(src, fdir / f)
                fonts.append((ImageFont.truetype(str(src), 20).getname()[0], script))
    # Kai and FangSong for the cards (12-02); not in the other kinds' zh list, so those stay as they were.
    for f in ('simkai.ttf', 'simfang.ttf'):
        src = WINDOWS / f
        if src.exists():
            if not (fdir / f).exists():
                shutil.copy(src, fdir / f)
            brush.add(ImageFont.truetype(str(src), 20).getname()[0])
fonts = sorted(set(fonts))
brush = sorted(brush)
by = {s: sorted({n for n, sc in fonts if sc == s}) for s in ('zh', 'ja', 'ko', 'en')}
# Latin text also in CJK fonts (they carry Latin glyphs), so every script has fonts in either split.
by['en'] = by['en'] or by['zh']
for s in ('zh', 'ja', 'ko'):
    by[s] = by[s] or by['zh'] or by['ja']
print(split, {s: len(v) for s, v in by.items()})


def face(lang):
    """A face for the language."""
    return str(rng.choice(by[lang]))


def col(c, a=0):
    """ASS colour &HAABBGGRR from an RGB triple."""
    return f'&H{a:02X}{int(c[2]):02X}{int(c[1]):02X}{int(c[0]):02X}'


def text(lang, words=None):
    s = synth.phrase(rng, lang)
    if lang == 'en':
        w = s.split()
        k = int(words or rng.integers(2, 9))
        s = ' '.join(w[:k]) or 'Hello'
    else:
        s = s.replace(' ', '')[:int(words or rng.integers(4, 16))] or '你好'
    return s.replace('{', '').replace('}', '').replace('\\', '')


def bright():
    return [(255, 255, 255), (255, 255, 255), (255, 235, 60), (90, 240, 255), (255, 255, 255)][int(rng.integers(5))]


# Character cards and scene-change captions (12-02): what short dramas put over the picture.
NAMES = '林苏沈顾陆萧叶楚白秦江温宋许韩李王张赵阿狸云月风雪寒霜灵儿青玄墨言辰逸凌天尘夜离若兮瑶琪婉清玉龙虎鹤九三'
ROLES = ['狐妖', '练气九层', '筑基三层', '金丹大圆满', '青云宗宗主', '魔尊', '太子妃', '天下第一剑', '镇北王', '皇后',
         '大理寺卿', '药王谷弟子', '剑仙', '妖王', '女帝', '少主', '三皇子', '丞相', '护法', '圣女', '散修', '元婴初期']
TIMES = ['三日后', '一年后', '十年后', '次日', '第二天', '三个月后', '二十年前', '七日后', '半年后', '三年后', '第一集', '第二集',
         '上集回顾', '五年前', '十日后', '一月后', '当晚', '翌日', '三天前', '百年后', '千年前', '三十年后', '一个时辰后', '王府',
         '三月初三', '十五年前', '二十三年后']
TIMES_EN = ['THREE DAYS LATER', 'ONE YEAR LATER', '10 YEARS AGO', 'THE NEXT DAY', 'EPISODE 1', 'MEANWHILE', 'LATER THAT NIGHT']
NOTICES = ['仅供娱乐', '剧情演绎 仅供娱乐', '未经授权禁止转载', '本故事纯属虚构', '禁止搬运', '短剧推荐']


def event(kind, W, H):
    """(fontname, size, style fields, override text, label override text[, dry-brush seed[, decoration]]) of one
    overlay. The decoration (decorate()) is drawn after rendering, from the glyphs' bounds; its sizes are drawn here."""
    lang = str(rng.choice(['en', 'en', 'zh', 'zh', 'ja', 'ko']))
    fn = face(lang)
    sz = H * rng.uniform(.04, .065)
    prim, outl, back = (255, 255, 255), (0, 0, 0), (0, 0, 0)
    bstyle, ow, sh, back_a, align, mv = 1, sz * rng.uniform(.03, .08), sz * rng.choice([0, 0, .03]), 0x80, 2, H * rng.uniform(.03, .1)
    tags, body = '', text(lang)
    if kind == 'sub':
        look = str(rng.choice(['outline', 'outline', 'box', 'teletext', 'fansub', 'bilingual', 'telop']))
        if look == 'box':
            bstyle, ow, back_a = 3, sz * .15, int(rng.integers(0x20, 0x90))
        elif look == 'teletext':
            bstyle, ow, back_a, prim = 3, sz * .1, 0, bright()
        elif look == 'fansub':
            prim, outl, ow = bright(), tuple(int(v) for v in rng.integers(0, 140, 3)), sz * rng.uniform(.08, .14)
            tags = r'{\be1}' if rng.random() < .5 else ''
        elif look == 'bilingual':
            zh = str(rng.choice(by['zh']))
            fn = zh
            body = text('zh') + r'\N{\fs' + f'{sz * .7:.0f}' + r'}' + text('en')
        elif look == 'telop':
            lang = str(rng.choice(['ja', 'ko']))
            fn, body = str(rng.choice(by[lang])), text(lang)
            prim, outl, ow, sz = bright(), tuple(int(v) for v in rng.integers(0, 256, 3)), sz * .12, sz * 1.3
            tags = r'{\3c' + col(outl) + r'\4c' + col((0, 0, 0)) + r'\shad' + f'{sz * .06:.1f}' + '}'
        if rng.random() < .25:
            body = body + r'\N' + text(lang)
        if rng.random() < .1:
            align = 8
        if look == 'outline' and rng.random() < .3:
            sh = sz * .05
    elif kind == 'short':
        lang = str(rng.choice(['en', 'en', 'en', 'zh', 'ja', 'ko']))
        fn = face(lang)
        sz = W * rng.uniform(.06, .11)
        ow = sz * rng.uniform(.06, .12)
        words = text(lang, words=int(rng.integers(1, 5))).split(' ') if lang == 'en' else [text(lang, words=int(rng.integers(2, 8)))]
        hi = int(rng.integers(len(words)))
        hc = col([(255, 230, 0), (0, 255, 120), (255, 80, 200), (60, 200, 255)][int(rng.integers(4))])
        body = ' '.join(r'{\c' + hc + '}' + w + r'{\c' + col(prim) + '}' if j == hi and rng.random() < .6 else w for j, w in enumerate(words))
        body = (body.upper() if lang == 'en' and rng.random() < .6 else body)
        align, mv = 2, H * rng.uniform(.25, .45)
        tags = r'{\b1}'
    elif kind == 'lower':
        fn = face(lang)
        sz = H * rng.uniform(.035, .055)
        x, y = W * rng.uniform(.04, .1), H * rng.uniform(.72, .86)
        # The bar fitted around the name and role (audit G2, G4: no bar running far past its text).
        bar = dict(kind='bar', colour=tuple(int(v) for v in rng.integers(0, 256, 3)),
                   opacity=1 - int(rng.integers(0, 0x60)) / 255,
                   pad=(sz * rng.uniform(.3, .8), sz * rng.uniform(.15, .4), sz * rng.uniform(.3, 1.4), sz * rng.uniform(.15, .4)))
        name = r'{\an7\pos(' + f'{x:.0f},{y:.0f}' + r')\b1\fs' + f'{sz:.0f}' + r'}' + text(lang, words=int(rng.integers(2, 4)))
        role = r'{\an7\pos(' + f'{x:.0f},{y + sz * 1.25:.0f}' + r')\b0\fs' + f'{sz * .65:.0f}' + r'}' + text(lang, words=int(rng.integers(2, 6)))
        return fn, sz, (prim, outl, back, 1, sz * .04, 0, 0x80, 7, 0), [name, role], [name, role], None, bar
    elif kind == 'title':
        # Film and video titles (12-01: real title cards are big, short and dressed): one to three words,
        # up to 30% of the height, mostly in the middle; spaced, hollow, glowing, extruded, dropped shadow,
        # thick outline. The dress (outline, extrusion) is part of the title and protected with it.
        lang = str(rng.choice(['en', 'en', 'zh', 'ja']))
        fn = face(lang)
        sz = H * (rng.uniform(.07, .16) if rng.random() < .5 else rng.uniform(.16, .3))
        look = str(rng.choice(['spaced', 'plain', 'hollow', 'glow', 'extrude', 'shadow', 'thick']))
        body = text(lang, words=int(rng.integers(1, 4)) if lang == 'en' else int(rng.integers(2, 7)))
        if lang == 'en' and rng.random() < .7:
            body = body.upper()
        prim = bright() if rng.random() < .6 else tuple(int(v) for v in rng.integers(0, 256, 3))
        ow, sh = sz * rng.uniform(0, .05), 0
        dark = tuple(int(v) for v in rng.integers(0, 90, 3))
        tags = {'spaced': r'{\fsp' + f'{sz * rng.uniform(.1, .6):.0f}' + '}', 'plain': '',
                'hollow': r'{\1a&HFF&\bord' + f'{sz * .04:.1f}' + r'\3c' + col(bright()) + '}',
                'glow': r'{\blur' + f'{sz * .05:.1f}' + r'\3c' + col(bright()) + '}',
                'extrude': '', 'shadow': r'{\shad' + f'{sz * rng.uniform(.05, .12):.1f}' + r'\4c' + col(dark) + r'\4a&H40&}',
                'thick': r'{\bord' + f'{sz * rng.uniform(.08, .15):.1f}' + r'\3c' + col(dark) + '}'}[look]
        align = int(rng.choice([5, 5, 5, 2, 8, 1, 3]))
        mv = H * rng.uniform(.05, .3)
        if look == 'extrude':  # copies stepped down and aside in a darker colour, the face on top
            step = sz * rng.uniform(.006, .012)
            dx, dy = (step if rng.random() < .5 else -step), step
            x, y = W * rng.uniform(.3, .7), H * rng.uniform(.3, .7)
            depth = int(rng.integers(6, 14))
            layers = [r'{\an5\pos(' + f'{x + dx * j:.0f},{y + dy * j:.0f}' + r')\bord0\shad0\1c' + col(dark) + '}' + body
                      for j in range(depth, 0, -1)]
            front = r'{\an5\pos(' + f'{x:.0f},{y:.0f}' + r')}' + body
            return fn, sz, (prim, (0, 0, 0), back, 1, ow, 0, 0x80, 5, 0), layers + [front], layers + [front]
    elif kind == 'opening':
        # Film opening and end credits over the picture: serif (mostly), no outline or shadow, dark, grey or
        # white, now and then faded in; small capitals made by a bigger first letter; one or two lines, the
        # first ('presents', 'a ... production') often smaller; anywhere in the middle of the picture.
        lang = str(rng.choice(['en', 'en', 'en', 'zh', 'ja']))
        sers = sorted(serif & set(by[lang]))
        fn = str(rng.choice(sers if sers and rng.random() < .8 else by[lang]))
        sz = H * rng.uniform(.025, .06)
        g = float(rng.choice([rng.uniform(20, 90), rng.uniform(110, 180), rng.uniform(215, 255)]))
        prim = (g, g, g) if rng.random() < .8 else tuple(int(v) for v in rng.integers(0, 256, 3))
        fade = int(rng.integers(0, 0x70)) if rng.random() < .4 else 0

        def caps(s):
            if lang != 'en':
                return s
            small = f'{sz:.0f}'
            big = f'{sz * 1.35:.0f}'
            return ' '.join(r'{\fs' + big + '}' + w[:1].upper() + r'{\fs' + small + '}' + w[1:].upper() for w in s.split())
        body = caps(text(lang, words=int(rng.integers(2, 5))))
        if rng.random() < .5:
            body = r'{\fs' + f'{sz * .6:.0f}' + '}' + text(lang, words=int(rng.integers(2, 6))).upper() + r'\N' + body
        x, y = W * rng.uniform(.2, .8), H * rng.uniform(.2, .85)
        evs = [r'{\an5\pos(' + f'{x:.0f},{y:.0f}' + r')\1a&H' + f'{fade:02X}' + '&}' + body]
        return fn, sz, ((int(prim[0]), int(prim[1]), int(prim[2])), (0, 0, 0), back, 1, 0, 0, 0x80, 5, 0), evs, evs
    elif kind == 'roll':
        # End-credit blocks (12-01: q's models covered them, the bank's missed whole columns): a centred list of
        # names, roles and names in two aligned columns (now and then dot leaders), or a dense paragraph of
        # names; small, plain or lightly outlined, any face; in the middle, the left or the right of the picture.
        lang = str(rng.choice(['en', 'en', 'en', 'zh', 'ja']))
        fn = face(lang)
        sz = H * rng.uniform(.018, .04)
        prim = bright() if rng.random() < .5 else tuple(int(v) for v in rng.integers(0, 256, 3)) \
            if rng.random() < .5 else (205, 205, 205)
        ow = 0 if rng.random() < .7 else sz * .05
        look = str(rng.choice(['list', 'columns', 'paragraph']))
        x = W * float(rng.choice([rng.uniform(.3, .7), rng.uniform(.12, .3), rng.uniform(.7, .88)]))
        y = H * rng.uniform(.08, .45)
        n = int(rng.integers(3, 15))

        def name():
            t = text(lang, words=2)
            return t.upper() if lang == 'en' and rng.random() < .4 else t
        style = (prim, (0, 0, 0), back, 1, ow, 0, 0x80, 8, 0)
        if look == 'list':
            role = r'{\fs' + f'{sz * .7:.0f}' + '}' + text(lang, words=int(rng.integers(1, 4))) + r'\N{\fs' + f'{sz:.0f}' + '}'
            evs = [r'{\an8\pos(' + f'{x:.0f},{y:.0f}' + ')}' + role + r'\N'.join(name() for _ in range(n))]
        elif look == 'columns':
            gap = sz * rng.uniform(.6, 1.5)
            roles = [text(lang, words=int(rng.integers(1, 4))) for _ in range(n)]
            if rng.random() < .3:
                roles = [r + ' ' + '.' * int(rng.integers(6, 24)) for r in roles]
            evs = [r'{\an9\pos(' + f'{x - gap / 2:.0f},{y:.0f}' + ')}' + r'\N'.join(roles),
                   r'{\an7\pos(' + f'{x + gap / 2:.0f},{y:.0f}' + ')}' + r'\N'.join(name() for _ in range(n))]
        else:
            per = int(rng.integers(4, 9))
            names = [name() for _ in range(n * per)]
            sep = str(rng.choice(['   ', ' · ', '  •  ', ', ']))
            body = r'\N'.join(sep.join(names[i:i + per]) for i in range(0, len(names), per))
            evs = [r'{\an8\pos(' + f'{x:.0f},{y:.0f}' + r')\fs' + f'{sz * .75:.0f}' + '}' + body]
        return fn, sz, style, evs, evs
    elif kind == 'vert':
        lang = str(rng.choice(['zh', 'ja']))
        fn = face(lang)
        sz = H * rng.uniform(.04, .08)
        x = W * (rng.uniform(.05, .2) if rng.random() < .5 else rng.uniform(.8, .95))
        cols = [text(lang, words=int(rng.integers(3, 10))) for _ in range(int(rng.choice([1, 1, 2])))]
        evs = [r'{\an7\pos(' + f'{x + j * sz * 1.3:.0f},{H * rng.uniform(.05, .3):.0f}' + r')\frz-90}' + c for j, c in enumerate(cols)]
        return '@' + fn, sz, (bright(), (0, 0, 0), back, 1, sz * rng.uniform(.03, .08), 0, 0x80, 7, 0), evs, evs
    elif kind == 'card':
        # A character card: a big vertical name (two or three characters, a brush face mostly), one or two
        # smaller columns beside it, a thin divider line. All of it floats over the picture: the glyphs are text, the divider a graphic.
        def tint():
            return [(255, 255, 255), (255, 255, 255), (225, 35, 35), (232, 190, 95)][int(rng.integers(4))]
        bf = str(rng.choice(brush)) if rng.random() < .8 else face('zh')
        sz = H * rng.uniform(.06, .13)
        x = W * (rng.uniform(.04, .2) if rng.random() < .6 else rng.uniform(.72, .88))
        y = H * rng.uniform(.04, .25)
        name = ''.join(rng.choice(list(NAMES), size=int(rng.integers(2, 4))))
        evs = [r'{\an7\pos(' + f'{x:.0f},{y:.0f}' + r')\frz-90}' + name]
        xr = x + sz * rng.uniform(1.15, 1.5)
        # The lines (owner 12-02: the vertical lines and decoration lines are overlays; since 12-06 graphics, not text), placed from the glyphs:
        # the divider between the name and its columns, as long as they are; now and then one on the name's other
        # side and a short one under it.
        deco = dict(kind='card', colour=tint(), width=max(1.2, sz * rng.uniform(.01, .06)),
                    divider=(sz * rng.uniform(-.1, .25), sz * rng.uniform(-.1, .25)) if rng.random() < .9 else None)
        # the divider goes between the name and its columns when they stand within `near` of each other (the
        # columns' place follows the fonts' metrics), else beside the name at `gap`: never far from both (audit G2)
        deco.update(gap=sz * rng.uniform(.1, .3), near=sz * 1.2)
        deco['left'] = (sz * rng.uniform(.1, .25), rng.uniform(.6, 1.)) if deco['divider'] and rng.random() < .25 else None
        deco['under'] = (sz * rng.uniform(.15, .4), rng.uniform(.8, 1.1)) if rng.random() < .2 else None
        for j in range(1 if rng.random() < .6 else 2):
            rs = sz * rng.uniform(.4, .65)
            rf = str(rng.choice(brush)) if rng.random() < .5 else face('zh')
            role = str(rng.choice(ROLES)) if rng.random() < .7 else text('zh', words=int(rng.integers(2, 7)))
            evs.append(r'{\an7\pos(' + f'{xr + j * rs * 1.4:.0f},{y + sz * rng.uniform(.2, 1.2):.0f}' + r')\frz-90\fn@' + rf
                       + r'\fs' + f'{rs:.0f}' + r'\1c' + col(tint()) + '}' + role)
        dry = int(rng.integers(1 << 30)) if rng.random() < .5 else None
        return ('@' + bf, sz, (tint(), (20, 20, 20), back, 1, sz * rng.choice([0, 0, rng.uniform(.01, .04)]), 0, 0x80, 7, 0),
                evs, evs, dry, deco)
    elif kind == 'time':
        # A scene-change caption: a few big characters, mostly plain strokes, mostly in the middle (often on black,
        # which full_synth decides).
        en = rng.random() < .2
        brushed = not en and rng.random() < .4
        fn = str(rng.choice(brush)) if brushed else face('en' if en else 'zh')
        sz = H * rng.uniform(.05, .15)
        body = str(rng.choice(TIMES_EN if en else TIMES))
        tags = r'{\an5\pos(' + f'{W * rng.uniform(.35, .65):.0f},{H * rng.uniform(.3, .72):.0f}' + ')'
        if rng.random() < .4:
            tags += r'\fsp' + f'{sz * rng.uniform(.05, .5):.0f}'
        tags += '}'
        prim = (255, 255, 255) if rng.random() < .75 else bright()
        ow = 0 if rng.random() < .5 else sz * rng.uniform(.02, .06)
        dry = int(rng.integers(1 << 30)) if brushed and rng.random() < .4 else None
        evs = [tags + body]
        deco = None
        if rng.random() < .5:  # its decoration, from the glyphs' bounds: lines beside it, a line under it, bars at its ends
            u = rng.random()
            deco = dict(kind='time', colour=prim if rng.random() < .7 else bright(), width=max(1.2, sz * rng.uniform(.02, .07)),
                        style='beside' if u < .45 else 'under' if u < .75 else 'ends')
            # every line reaches no farther than ~1.5 glyph heights past the text (the reach rule, audit G2/G4); the
            # lines beside it in the rendered text's height (a face's capitals are 0.5-0.7 of its size), about one
            # glyph long (—— 三日后 ——)
            deco['gap'] = rng.uniform(.15, .35) if u < .45 else sz * (rng.uniform(.1, .35) if u < .75 else rng.uniform(.2, .5))
            deco['length'] = rng.uniform(.5, .9)
            deco['share'] = rng.uniform(.9, 1.1) if u < .75 else rng.uniform(.9, 1.2)  # of the text's width or height
        return fn, sz, (prim, (0, 0, 0), back, 1, ow, 0, 0x80, 5, 0), evs, evs, dry, deco
    elif kind == 'deco':
        # Vertical columns with their decoration (owner 12-02): one or two columns of three to eight characters,
        # with lines beside them (one side or both) or a frame around them; lines and frame are graphics, not text (12-06).
        lang = str(rng.choice(['zh', 'zh', 'ja']))
        fn = str(rng.choice(brush)) if lang == 'zh' and rng.random() < .4 else face(lang)
        sz = H * rng.uniform(.035, .08)
        x = W * (rng.uniform(.04, .25) if rng.random() < .5 else rng.uniform(.7, .92))
        y = H * rng.uniform(.05, .35)
        ncol = 1 if rng.random() < .6 else 2
        cols = [text(lang, words=int(rng.integers(3, 9))) for _ in range(ncol)]
        step = sz * rng.uniform(1.25, 1.8)
        evs = [r'{\an7\pos(' + f'{x + j * step:.0f},{y:.0f}' + r')\frz-90}' + c for j, c in enumerate(cols)]
        # Lines beside the columns (left, right or both, about as long as they are) or a frame around them, from
        # the glyphs' bounds.
        deco = dict(kind='deco', colour=bright() if rng.random() < .6 else (225, 35, 35) if rng.random() < .5 else (232, 190, 95),
                    width=max(1.2, sz * rng.uniform(.015, .07)))
        if rng.random() < .7:
            deco.update(style='beside', sides=([-1], [1], [-1, 1])[int(rng.integers(3))], gap=sz * rng.uniform(.15, .35),
                        share=rng.uniform(.85, 1.1), shift=rng.uniform(-.05, .05))
        else:
            deco.update(style='frame', pad=sz * rng.uniform(.2, .45))
        return '@' + fn, sz, (bright(), (0, 0, 0), back, 1, sz * rng.uniform(0, .05), 0, 0x80, 7, 0), evs, evs, None, deco
    elif kind == 'wm':
        # A watermark: a channel line or a notice, a quarter to two thirds opaque, anywhere at the sides.
        u = rng.random()
        if u < .5:
            body = '原创@' + ''.join(rng.choice(list(NAMES), size=int(rng.integers(2, 4)))) + str(rng.choice(['', '天尊', '剧场', '短剧'])) \
                + (r'\N禁止搬运' if rng.random() < .7 else '')
        elif u < .7:
            body = '@' + text('zh', words=int(rng.integers(3, 7)))
        else:
            body = str(rng.choice(NOTICES))
        fn = face('zh')
        sz = H * rng.uniform(.025, .05)
        pos = r'{\an5\pos(' + f'{W * (rng.uniform(.08, .35) if rng.random() < .5 else rng.uniform(.65, .92)):.0f},{H * rng.uniform(.1, .9):.0f}' + ')'
        a = int(rng.integers(0x60, 0xC0))
        prim = (255, 255, 255) if rng.random() < .6 else (200, 200, 200) if rng.random() < .5 else (220, 40, 40)
        return (fn, sz, (prim, (0, 0, 0), back, 1, sz * rng.uniform(0, .06), 0, 0x80, 5, 0),
                [pos + r'\alpha&H' + f'{a:02X}' + '&}' + body], [pos + '}' + body])
    elif kind == 'credit':
        sz = H * rng.uniform(.018, .03)
        align = int(rng.choice([1, 3, 7, 9]))
        mv = H * rng.uniform(.02, .05)
        body = str(rng.choice(['© 20%02d ' % rng.integers(0, 27) + text('en', 2), text(lang, 3),
                               '%02d:%02d' % (rng.integers(0, 24), rng.integers(0, 60)), 'www.' + text('en', 1).lower().replace(' ', '') + '.com']))
        ow, prim = sz * rng.uniform(0, .06), (255, 255, 255) if rng.random() < .7 else (200, 200, 200)
    return fn, sz, (prim, outl, back, bstyle, ow, sh, back_a, align, mv), [tags + body], [tags + body]


def opaque_white(t):
    """An event's text for a label pass: every colour override white, every alpha override opaque (the label is the
    shape, however see-through it is drawn: audit G8) except a fully transparent one, which draws nothing: a hollow
    title's fill (audit 2 D3: the outline alone is labelled, the picture inside keeps its depth)."""
    t = re.sub(r'\\(?:[1234]a|alpha)&H[0-9A-Fa-f]{2}&',
               lambda m: m.group(0) if m.group(0)[-3:-1].upper() == 'FF' else m.group(0)[:-3] + '00&', t)
    for tag in ('c', '1c', '3c', '4c'):
        t = t.replace('\\' + tag + '&H', '\\' + tag + '&H00FFFFFF&\\x&H')
    return t


def ass(evs, W, H, label):
    """The ASS file of the events: as they look (label None), their label ('glyph': the glyphs with outline, shadow,
    glow and extrusion, white and opaque) or their plate ('plate': a boxed style's box alone, white)."""
    lines = ['[Script Info]', 'ScriptType: v4.00+', f'PlayResX: {W}', f'PlayResY: {H}', 'WrapStyle: 0', '',
             '[V4+ Styles]',
             'Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, '
             'Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, '
             'MarginR, MarginV, Encoding']
    body = []
    for k, ev in enumerate(evs):
        fn, sz, (prim, outl, back, bst, ow, sh, back_a, align, mv), texts, ltexts = ev[:5]
        if label == 'glyph':  # no box (a boxed style's 'outline' and shadow are its box's: the plate)
            lines.append(f'Style: S{k},{fn},{sz:.0f},&H00FFFFFF,&H00FFFFFF,&H00FFFFFF,&H00FFFFFF,0,0,0,0,100,100,0,0,1,'
                         f'{0 if bst == 3 else ow:.1f},{0 if bst == 3 else sh:.1f},{align},{W * .05:.0f},{W * .05:.0f},{mv:.0f},1')
        elif label == 'plate':  # the box alone: glyphs transparent, box and its shadow white
            lines.append(f'Style: S{k},{fn},{sz:.0f},&HFF000000,&HFF000000,&H00FFFFFF,&H00FFFFFF,0,0,0,0,100,100,0,0,3,'
                         f'{ow:.1f},{sh:.1f},{align},{W * .05:.0f},{W * .05:.0f},{mv:.0f},1')
        else:
            lines.append(f'Style: S{k},{fn},{sz:.0f},{col(prim)},&H000000FF,{col(outl)},{col(back, back_a)},0,0,0,0,100,100,0,0,'
                         f'{bst},{ow:.1f},{sh:.1f},{align},{W * .05:.0f},{W * .05:.0f},{mv:.0f},1')
        t0 = f'0:00:{k // 10:02d}.{(k % 10) * 10:02d}'
        t1 = f'0:00:{(k + 1) // 10:02d}.{((k + 1) % 10) * 10:02d}'
        if label == 'plate' and bst != 3:
            continue
        for t in (texts if label is None else ltexts):
            if not t:
                continue
            if label == 'glyph':
                t = opaque_white(t)
            elif label == 'plate':  # the glyphs invisible over their box
                t = r'{\1a&HFF&\3a&H00&\4a&H00&}' + re.sub(r'\\(?:1a|alpha)&H[0-9A-Fa-f]{2}&', '', t)
            body.append(f'Dialogue: 0,{t0},{t1},S{k},,0,0,0,,{t}')
    lines += ['', '[Events]', 'Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text'] + body
    return '\n'.join(lines) + '\n'


def render(evs, W, H, tag):
    """Frames k of the events on black, on white, their labels and (when a boxed style is among them) their plates:
    three or four FFmpeg runs at 10 frames/s."""
    n = len(evs)
    res = {}
    runs = [('black', None, 'black'), ('white', None, 'white'), ('label', 'glyph', 'black')]
    if any(ev[2][3] == 3 for ev in evs):
        runs.append(('plate', 'plate', 'black'))
    for name, label, bg in runs:
        a = work / f'{tag}_{name}.ass'
        a.write_text(ass(evs, W, H, label), encoding='utf-8')
        d = work / f'{tag}_{name}'
        d.mkdir(exist_ok=True)
        rel = os.path.relpath(a, work).replace('\\', '/')
        fd = os.path.relpath(fdir, work).replace('\\', '/')
        subprocess.run([FFMPEG, '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i',
                        f'color=c={bg}:s={W}x{H}:r=10:d={n / 10:.1f},format=rgb24', '-vf', f"ass={rel}:fontsdir={fd}",
                        '-frames:v', str(n), str((d / '%05d.png').relative_to(work)).replace('\\', '/')],
                       cwd=work, check=True)
        res[name] = d
    return res


def dry_brush(seed, H, W):
    """A dry brush's streaks: a field of 1 with thin gaps along one direction (the brush's), soft at their edges."""
    import cv2
    r = np.random.default_rng(seed)
    low = r.random((max(2, H // int(r.integers(3, 7))), max(2, W // int(r.integers(30, 90))))).astype(np.float32)
    f = cv2.resize(low, (W, H), interpolation=cv2.INTER_CUBIC)
    ang = float(r.uniform(-60, 60))
    f = cv2.warpAffine(f, cv2.getRotationMatrix2D((W / 2, H / 2), ang, 1.), (W, H), borderMode=cv2.BORDER_REFLECT)
    cut = float(np.quantile(f, r.uniform(.15, .35)))
    return np.clip((f - cut) / .08 + .5, 0, 1)


def _bounds(m):
    """(x0, y0, x1, y1) of the True pixels of m."""
    ys, xs = np.nonzero(m)
    return float(xs.min()), float(ys.min()), float(xs.max() + 1), float(ys.max() + 1)


def _columns(m):
    """The bounds of each run of columns of m holding ink, left to right (a vertical text's columns)."""
    has = m.any(0)
    edges = np.flatnonzero(np.diff(np.concatenate(([0], has.astype(np.int8), [0]))))
    out = []
    for a, b in zip(edges[::2], edges[1::2]):
        x0, y0, x1, y1 = _bounds(m[:, a:b])
        out.append((x0 + a, y0, x1 + a, y1))
    return out


def decorate(deco, glyphs):
    """The decoration's rectangles [(x0, y0, x1, y1, under)] from the glyphs' label (> half): each line or frame
    placed against the bounds the glyphs were rendered to, as long as the text it goes with (audit G4); a bar under
    its text, padded by less than NEAR glyph heights (G2)."""
    if not glyphs.any():
        return []
    x0, y0, x1, y1 = _bounds(glyphs)
    cx, cy, w, h = (x0 + x1) / 2, (y0 + y1) / 2, x1 - x0, y1 - y0
    lw, out = deco.get('width', 0), []
    if deco['kind'] == 'bar':
        pl, pt, pr, pb = deco['pad']
        out.append((x0 - pl, y0 - pt, x1 + pr, y1 + pb, True))
    elif deco['kind'] == 'time':
        g = deco['gap']
        if deco['style'] == 'beside':  # gap and length in the text's height
            g, ln = g * h, deco['length'] * h
            out += [(x0 - g - ln, cy - lw / 2, x0 - g, cy + lw / 2, False), (x1 + g, cy - lw / 2, x1 + g + ln, cy + lw / 2, False)]
        elif deco['style'] == 'under':
            half = w * deco['share'] / 2
            out.append((cx - half, y1 + g, cx + half, y1 + g + lw, False))
        else:
            half = h * deco['share'] / 2
            out += [(x0 - g - lw, cy - half, x0 - g, cy + half, False), (x1 + g, cy - half, x1 + g + lw, cy + half, False)]
    elif deco['kind'] == 'deco':
        if deco['style'] == 'beside':
            cols = _columns(glyphs)
            for side in deco['sides']:  # each line as long as the column it stands beside
                c0, c1, c2, c3 = cols[0] if side < 0 else cols[-1]
                ln = (c3 - c1) * deco['share']
                top = (c1 + c3) / 2 - ln / 2 + deco['shift'] * (c3 - c1)
                lx = c0 - deco['gap'] - lw if side < 0 else c2 + deco['gap']
                out.append((lx, top, lx + lw, top + ln, False))
        else:
            p = deco['pad']
            a0, b0, a1, b1 = x0 - p, y0 - p, x1 + p, y1 + p
            out += [(a0, b0, a1, b0 + lw, False), (a0, b1 - lw, a1, b1, False), (a0, b0, a0 + lw, b1, False),
                    (a1 - lw, b0, a1, b1, False)]
    elif deco['kind'] == 'card':
        cols = _columns(glyphs)
        n0, n1, n2, n3 = cols[0]  # the name: the first column
        if deco['divider']:
            if len(cols) > 1 and cols[1][0] - n2 <= deco['near']:  # between the name and its columns, as long as all
                xm = (n2 + cols[1][0]) / 2
                top, bottom = min(c[1] for c in cols), max(c[3] for c in cols)
            else:  # beside the name, as long as it
                xm, top, bottom = n2 + deco['gap'] + lw / 2, n1, n3
            out.append((xm - lw / 2, top - deco['divider'][0], xm + lw / 2, bottom + deco['divider'][1], False))
        if deco['left']:
            g, share = deco['left']
            half, ncy = (n3 - n1) * share / 2, (n1 + n3) / 2
            if 2.1 * (n2 - n0) <= 2 * half < 2.8 * (n2 - n0):  # not at synth2.DASH's boundary (its DASH_BAND):
                half = (2.9 if half >= 1.2 * (n2 - n0) else 2.) * (n2 - n0) / 2  # plainly a line or a dash
            out.append((n0 - g - lw, ncy - half, n0 - g, ncy + half, False))
        if deco['under']:
            g, share = deco['under']
            half, ncx = (n2 - n0) * share / 2, (n0 + n2) / 2
            out.append((ncx - half, n3 + g, ncx + half, n3 + g + lw, False))
    return out


def _cover(W, H, x0, y0, x1, y1):
    """The share of each pixel the rectangle covers (its edges antialiased)."""
    xs, ys = np.arange(W, dtype=np.float32), np.arange(H, dtype=np.float32)
    cx = np.clip(np.minimum(x1, xs + 1) - np.maximum(x0, xs), 0, 1)
    cy = np.clip(np.minimum(y1, ys + 1) - np.maximum(y0, ys), 0, 1)
    return cy[:, None] * cx[None, :]


def chunk(kind, W, H, done, evs):
    """Render one chunk of events and save its overlays; returns its meta lines."""
    dirs = render(evs, W, H, f'{kind}{done}')
    lines = []
    for k, ev in enumerate(evs):
        f = f'{k + 1:05d}.png'
        b = np.asarray(Image.open(dirs['black'] / f).convert('RGB'), np.float32)
        w = np.asarray(Image.open(dirs['white'] / f).convert('RGB'), np.float32)
        lab = np.asarray(Image.open(dirs['label'] / f).convert('L'))
        plate = np.asarray(Image.open(dirs['plate'] / f).convert('L'), np.float32) / 255 if 'plate' in dirs else \
            np.zeros((H, W), np.float32)
        a = np.clip(1 - (w - b).mean(2) / 255, 0, 1)
        # The colour from the stroke's whole opacity, before a dry brush thins it (else the streaks come out pale).
        c = np.clip(b / np.maximum(a[..., None], 1e-3), 0, 255)
        if ev[5] is not None:  # dry brush: streaks of the stroke left thin; the label keeps the glyph
            a = a * dry_brush(ev[5], H, W)
        if (lab > 128).sum() < 20:
            continue
        deco = ev[6]
        for x0, y0, x1, y1, under in (decorate(deco, lab > 128) if deco else []):
            r = _cover(W, H, max(0., x0), max(0., y0), min(float(W), x1), min(float(H), y1))
            colour = np.array(deco['colour'], np.float32)
            if under:  # a bar under the text, at its own opacity
                o = r * deco.get('opacity', 1.)
                na = a + o * (1 - a)
                c = (c * a[..., None] + colour * (o * (1 - a))[..., None]) / np.maximum(na[..., None], 1e-3)
            else:  # a line over whatever is there
                na = r + a * (1 - r)
                c = (colour * r[..., None] + c * (a * (1 - r))[..., None]) / np.maximum(na[..., None], 1e-3)
            a = na
            plate = np.maximum(plate, r)  # the label is the shape (audit G8)
        ys, xs = np.nonzero((a > .02) | (plate > .02))
        if len(ys) < 20:
            continue
        y0, y1, x0, x1 = max(0, ys.min() - 4), min(H, ys.max() + 5), max(0, xs.min() - 4), min(W, xs.max() + 5)
        rgba = np.dstack([c, a * 255]).astype(np.uint8)[y0:y1, x0:x1]
        n = done + k
        Image.fromarray(rgba, 'RGBA').save(work / kind / f'{n:05d}.png')
        Image.fromarray(lab[y0:y1, x0:x1]).save(work / kind / f'{n:05d}_label.png')
        has_plate = bool((plate > .02).any())
        if has_plate:
            Image.fromarray(np.rint(plate[y0:y1, x0:x1] * 255).astype(np.uint8)).save(work / kind / f'{n:05d}_plate.png')
        # Dress: more than glyphs and outline (a plate, a shadow, a glow, an extrusion's layers), never restyled into
        # one flat colour, which would melt it into the glyphs.
        texts, sh = ev[3], ev[2][5]
        dress = has_plate or sh > 0 or any(r'\shad' in t or r'\blur' in t for t in texts) or kind == 'title' and len(texts) > 1
        lines.append(json.dumps(dict(kind=kind, n=n, font=ev[0], box=[int(x0), int(y0), int(x1), int(y1)], canvas=[W, H],
                                     plate=has_plate, dress=bool(dress))) + '\n')
    for d in dirs.values():
        shutil.rmtree(d)
    for f in work.glob(f'{kind}{done}_*.ass'):
        f.unlink()
    return lines


# All chunks of all kinds rendered in parallel (FFmpeg runs in its own process); the events are drawn here,
# in order, so the bank is the same whatever the order the chunks finish in. Meta is written per chunk.
only = [k for k in os.environ.get('BANK_KINDS', '').split(',') if k]
kinds = only or ['sub', 'short', 'lower', 'title', 'vert', 'credit', 'opening', 'roll', 'card', 'time', 'deco']
kept = []
if only and (work / 'meta.jsonl').exists():
    kept = [ln + '\n' for ln in (work / 'meta.jsonl').read_text(encoding='utf-8').splitlines()
            if ln.strip() and json.loads(ln)['kind'] not in only]
    for k in only:
        shutil.rmtree(work / k, ignore_errors=True)
jobs = []
for kind in kinds:
    W, H = (1080, 1920) if kind == 'short' else (1920, 1080)
    (work / kind).mkdir(exist_ok=True)
    for done in range(0, per, 50):
        # every event as (font, size, style, texts, label texts, dry-brush seed, decoration)
        jobs.append((kind, W, H, done, [(event(kind, W, H) + (None, None))[:7] for _ in range(min(50, per - done))]))
meta = open(work / 'meta.jsonl', 'w', encoding='utf-8')
meta.writelines(kept)
with ThreadPoolExecutor(int(os.environ.get('BANK_THREADS', '16'))) as ex:
    futs = [ex.submit(chunk, *j) for j in jobs]
    for k, fu in enumerate(as_completed(futs)):
        meta.writelines(fu.result())
        meta.flush()
        if (k + 1) % 20 == 0:
            print(f'{k + 1}/{len(jobs)} chunks', flush=True)
meta.close()
print('done', len(jobs), 'chunks', flush=True)
