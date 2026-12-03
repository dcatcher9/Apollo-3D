"""A bank of real-style overlays rendered by libass (FFmpeg's ass filter), with exact alpha (owner,
1 December 2026: overlays drawn with real tools and styles, onto real backgrounds at training time).

Kinds, after the conventions of real video:
  sub      subtitles at the bottom (now and then the top): outlined white, YouTube's box, teletext's
           coloured text on black, a fansub's thick coloured outline, bilingual Chinese over English,
           Japanese and Korean TV captions with heavy rounded fonts and double outlines
  short    portrait video captions: big bold words, one or two highlighted, in the middle third
  lower    lower thirds: a bar (not protected) with a name and a role (protected)
  title    titles: one to three words, big and dressed (spaced, hollow, glowing, extruded, shadowed)
  vert     vertical CJK columns (upright characters, an @ font)
  credit   small level text near a corner: a channel name, a copyright line, a time
  opening  film credits over the picture: serif small capitals, no outline, dark, grey or white
  roll     end-credit blocks: a list of names, two aligned columns, a dense paragraph
  card     character cards of short dramas (12-02 live test): a big vertical name in a brush face, now and
           then dry-brushed, a smaller column beside it (a role, a rank), divider lines (protected, owner 12-02)
  deco     vertical columns with their decoration: lines beside them or a frame around them, all protected
  time     scene-change captions: a few big characters, most of them plain strokes (三日后, 一年后, 第二集), half of
           them with lines (beside, under, or bars at the ends), protected with the text
  wm       watermarks: a channel line ("原创@name / 禁止搬运") or a notice, a quarter to two thirds opaque; the
           label is their ink, which full_synth.py marks NOT protected (owner 12-02)
Each overlay is rendered on black and on white (alpha = 1 - (white - black) / 255, colour = black / alpha)
and once more as its label: glyphs and their outline only, no box, bar or shadow, white on black.
Fonts are split by family: the 32 families of $TEXT_MASK_OVERLAY_FONTS (fetch_assets.sh), the 'test'
families never in the 'train' bank; the train split also takes the common Windows faces
($TEXT_MASK_FONTS). FFmpeg is paths.ffmpeg() (it needs libass).

BANK_KINDS=roll,...: render only those kinds again (each from the split's seed); the other kinds' files
and meta lines are kept. BANK_THREADS: FFmpeg runs at a time (16).

Writes <out>/<split>/<kind>/<n>.png (RGBA look) and <n>_label.png (L), and <out>/<split>/meta.jsonl.
Usage: python -I overlay_bank.py <out-dir> <split: train|test> <count per kind> [seed]
"""
import json
import os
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


def rule(x, y, w, h, c):
    """An ASS drawing: a filled rectangle w x h with its top left at (x, y), in colour c."""
    return (r'{\an7\pos(' + f'{x:.0f},{y:.0f}' + r')\p1\bord0\shad0\1c' + col(c) + '}'
            + f'm 0 0 l {w:.1f} 0 l {w:.1f} {h:.1f} l 0 {h:.1f}' + r'{\p0}')


def event(kind, W, H):
    """(fontname, size, style fields, override text, label override text[, dry-brush seed]) of one overlay."""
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
        bw, bh = W * rng.uniform(.25, .45), sz * rng.uniform(2.4, 3.)
        barc = tuple(int(v) for v in rng.integers(0, 256, 3))
        bar = r'{\an7\pos(' + f'{x - sz * .4:.0f},{y - sz * .3:.0f}' + r')\bord0\shad0\1c' + col(barc) + r'\1a&H' + \
            f'{int(rng.integers(0, 0x60)):02X}' + r'&\p1}m 0 0 l ' + f'{bw:.0f} 0 {bw:.0f} {bh:.0f} 0 {bh:.0f}' + r'{\p0}'
        name = r'{\an7\pos(' + f'{x:.0f},{y:.0f}' + r')\b1\fs' + f'{sz:.0f}' + r'}' + text(lang, words=int(rng.integers(2, 4)))
        role = r'{\an7\pos(' + f'{x:.0f},{y + sz * 1.25:.0f}' + r')\b0\fs' + f'{sz * .65:.0f}' + r'}' + text(lang, words=int(rng.integers(2, 6)))
        return fn, sz, (prim, outl, back, 1, sz * .04, 0, 0x80, 7, 0), [bar, name, role], ['', name, role]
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
        # smaller columns beside it, a thin divider line. All of it floats over the picture and is protected.
        def tint():
            return [(255, 255, 255), (255, 255, 255), (225, 35, 35), (232, 190, 95)][int(rng.integers(4))]
        bf = str(rng.choice(brush)) if rng.random() < .8 else face('zh')
        sz = H * rng.uniform(.06, .13)
        x = W * (rng.uniform(.04, .2) if rng.random() < .6 else rng.uniform(.72, .88))
        y = H * rng.uniform(.04, .25)
        name = ''.join(rng.choice(list(NAMES), size=int(rng.integers(2, 4))))
        evs = [r'{\an7\pos(' + f'{x:.0f},{y:.0f}' + r')\frz-90}' + name]
        xr = x + sz * rng.uniform(1.15, 1.5)
        lc = tint()
        if rng.random() < .9:  # the divider (owner 12-02: the vertical lines and decoration lines are protected)
            lw, lh = max(1.2, sz * rng.uniform(.01, .06)), sz * rng.uniform(1.5, 5.)
            evs.append(rule(x + sz * rng.uniform(1.02, 1.12), y + sz * rng.uniform(-.3, .3), lw, lh, lc))
            if rng.random() < .25:  # and one on the name's other side
                evs.append(rule(x - sz * rng.uniform(.1, .25), y + sz * rng.uniform(-.3, .3), lw, lh * rng.uniform(.6, 1.), lc))
        if rng.random() < .2:  # a short line under the name
            evs.append(rule(x, y + sz * rng.uniform(2.1, 3.3), sz * rng.uniform(.8, 1.4), max(1.2, sz * rng.uniform(.01, .05)), lc))
        for j in range(1 if rng.random() < .6 else 2):
            rs = sz * rng.uniform(.4, .65)
            rf = str(rng.choice(brush)) if rng.random() < .5 else face('zh')
            role = str(rng.choice(ROLES)) if rng.random() < .7 else text('zh', words=int(rng.integers(2, 7)))
            evs.append(r'{\an7\pos(' + f'{xr + j * rs * 1.4:.0f},{y + sz * rng.uniform(.2, 1.2):.0f}' + r')\frz-90\fn@' + rf
                       + r'\fs' + f'{rs:.0f}' + r'\1c' + col(tint()) + '}' + role)
        dry = int(rng.integers(1 << 30)) if rng.random() < .5 else None
        return ('@' + bf, sz, (tint(), (20, 20, 20), back, 1, sz * rng.choice([0, 0, rng.uniform(.01, .04)]), 0, 0x80, 7, 0),
                evs, evs, dry)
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
        if rng.random() < .5:  # its decoration: lines beside it, a line under it, or bars at its ends
            cx, cy = (float(v) for v in tags[tags.index('(') + 1:tags.index(')')].split(','))
            tw = len(body) * sz * (.55 if en else 1.) + (len(body) - 1) * (sz * .3 if r'\fsp' in tags else 0)
            lw = max(1.2, sz * rng.uniform(.02, .07))
            c = prim if rng.random() < .7 else bright()
            u = rng.random()
            if u < .45:
                ln, gap = sz * rng.uniform(.6, 3.), sz * rng.uniform(.2, .6)
                evs += [rule(cx - tw / 2 - gap - ln, cy - lw / 2, ln, lw, c), rule(cx + tw / 2 + gap, cy - lw / 2, ln, lw, c)]
            elif u < .75:
                evs.append(rule(cx - tw / 2 * rng.uniform(.8, 1.2), cy + sz * rng.uniform(.6, .9), tw * rng.uniform(.8, 1.2), lw, c))
            else:
                gap, bh = sz * rng.uniform(.2, .5), sz * rng.uniform(.8, 1.3)
                evs += [rule(cx - tw / 2 - gap - lw, cy - bh / 2, lw, bh, c), rule(cx + tw / 2 + gap, cy - bh / 2, lw, bh, c)]
        return fn, sz, (prim, (0, 0, 0), back, 1, ow, 0, 0x80, 5, 0), evs, evs, dry
    elif kind == 'deco':
        # Vertical columns with their decoration (owner 12-02): one or two columns of three to eight characters,
        # with lines beside them (one side or both) or a frame around them; lines and frame are protected.
        lang = str(rng.choice(['zh', 'zh', 'ja']))
        fn = str(rng.choice(brush)) if lang == 'zh' and rng.random() < .4 else face(lang)
        sz = H * rng.uniform(.035, .08)
        x = W * (rng.uniform(.04, .25) if rng.random() < .5 else rng.uniform(.7, .92))
        y = H * rng.uniform(.05, .35)
        ncol = 1 if rng.random() < .6 else 2
        cols = [text(lang, words=int(rng.integers(3, 9))) for _ in range(ncol)]
        step = sz * rng.uniform(1.25, 1.8)
        evs = [r'{\an7\pos(' + f'{x + j * step:.0f},{y:.0f}' + r')\frz-90}' + c for j, c in enumerate(cols)]
        span = max(len(c) for c in cols) * sz * 1.02
        lw = max(1.2, sz * rng.uniform(.015, .07))
        c = bright() if rng.random() < .6 else (225, 35, 35) if rng.random() < .5 else (232, 190, 95)
        if rng.random() < .7:  # lines beside: left, right or both, about as long as the column
            for side in ([-1], [1], [-1, 1])[int(rng.integers(3))]:
                lx = x - sz * rng.uniform(.15, .35) - lw if side < 0 else x + (ncol - 1) * step + sz * rng.uniform(1.05, 1.3)
                evs.append(rule(lx, y + span * rng.uniform(-.1, .1), lw, span * rng.uniform(.7, 1.15), c))
        else:  # a frame
            pad = sz * rng.uniform(.2, .45)
            x0, y0, w0, h0 = x - pad, y - pad, (ncol - 1) * step + sz + 2 * pad, span + 2 * pad
            evs += [rule(x0, y0, w0, lw, c), rule(x0, y0 + h0 - lw, w0, lw, c), rule(x0, y0, lw, h0, c), rule(x0 + w0 - lw, y0, lw, h0, c)]
        return '@' + fn, sz, (bright(), (0, 0, 0), back, 1, sz * rng.uniform(0, .05), 0, 0x80, 7, 0), evs, evs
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


def ass(evs, W, H, label):
    """The ASS file of the events: as they look, or as their label (glyphs and outline, white)."""
    lines = ['[Script Info]', 'ScriptType: v4.00+', f'PlayResX: {W}', f'PlayResY: {H}', 'WrapStyle: 0', '',
             '[V4+ Styles]',
             'Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, '
             'Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, '
             'MarginR, MarginV, Encoding']
    body = []
    for k, ev in enumerate(evs):
        fn, sz, (prim, outl, back, bst, ow, sh, back_a, align, mv), texts, ltexts = ev[:5]
        if label:  # glyphs and outline, white on black: no box (a boxed style's 'outline' is its box), no shadow, no bar
            lines.append(f'Style: S{k},{fn},{sz:.0f},&H00FFFFFF,&H00FFFFFF,&H00FFFFFF,&HFF000000,0,0,0,0,100,100,0,0,1,'
                         f'{0 if bst == 3 else ow:.1f},0,{align},{W * .05:.0f},{W * .05:.0f},{mv:.0f},1')
        else:
            lines.append(f'Style: S{k},{fn},{sz:.0f},{col(prim)},&H000000FF,{col(outl)},{col(back, back_a)},0,0,0,0,100,100,0,0,'
                         f'{bst},{ow:.1f},{sh:.1f},{align},{W * .05:.0f},{W * .05:.0f},{mv:.0f},1')
        t0 = f'0:00:{k // 10:02d}.{(k % 10) * 10:02d}'
        t1 = f'0:00:{(k + 1) // 10:02d}.{((k + 1) % 10) * 10:02d}'
        for t in (ltexts if label else texts):
            if not t:
                continue
            if label:  # colour, alpha and blur overrides made plain white, the box drawing left out above
                for tag in (r'\1a&HFF&',):
                    t = t.replace(tag, r'\1a&H00&')
                t = t.replace(r'\c&H', r'\c&H00FFFFFF&\x&H').replace(r'\3c&H', r'\3c&H00FFFFFF&\x&H')
                t = t.replace(r'\1c&H', r'\1c&H00FFFFFF&\x&H')
            body.append(f'Dialogue: 0,{t0},{t1},S{k},,0,0,0,,{t}')
    lines += ['', '[Events]', 'Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text'] + body
    return '\n'.join(lines) + '\n'


def render(evs, W, H, tag):
    """Frames k of the events on black, on white, and their labels: three FFmpeg runs at 10 frames/s."""
    n = len(evs)
    res = {}
    for name, label, bg in (('black', False, 'black'), ('white', False, 'white'), ('label', True, 'black')):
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


def chunk(kind, W, H, done, evs):
    """Render one chunk of events and save its overlays; returns its meta lines."""
    dirs = render(evs, W, H, f'{kind}{done}')
    lines = []
    for k, ev in enumerate(evs):
        f = f'{k + 1:05d}.png'
        b = np.asarray(Image.open(dirs['black'] / f).convert('RGB'), np.float32)
        w = np.asarray(Image.open(dirs['white'] / f).convert('RGB'), np.float32)
        lab = np.asarray(Image.open(dirs['label'] / f).convert('L'))
        a = np.clip(1 - (w - b).mean(2) / 255, 0, 1)
        # The colour from the stroke's whole opacity, before a dry brush thins it (else the streaks come out pale).
        c = np.clip(b / np.maximum(a[..., None], 1e-3), 0, 255)
        if len(ev) > 5 and ev[5] is not None:  # dry brush: streaks of the stroke left thin; the label keeps the glyph
            a = a * dry_brush(ev[5], H, W)
        ys, xs = np.nonzero(a > .02)
        if len(ys) < 20 or (lab > 128).sum() < 20:
            continue
        y0, y1, x0, x1 = max(0, ys.min() - 4), min(H, ys.max() + 5), max(0, xs.min() - 4), min(W, xs.max() + 5)
        rgba = np.dstack([c, a * 255]).astype(np.uint8)[y0:y1, x0:x1]
        n = done + k
        Image.fromarray(rgba, 'RGBA').save(work / kind / f'{n:05d}.png')
        Image.fromarray(lab[y0:y1, x0:x1]).save(work / kind / f'{n:05d}_label.png')
        lines.append(json.dumps(dict(kind=kind, n=n, font=ev[0], box=[int(x0), int(y0), int(x1), int(y1)], canvas=[W, H])) + '\n')
    for d in dirs.values():
        shutil.rmtree(d)
    for f in work.glob(f'{kind}{done}_*.ass'):
        f.unlink()
    return lines


# All chunks of all kinds rendered in parallel (FFmpeg runs in its own process); the events are drawn here,
# in order, so the bank is the same whatever the order the chunks finish in. Meta is written per chunk.
only = [k for k in os.environ.get('BANK_KINDS', '').split(',') if k]
kinds = only or ['sub', 'short', 'lower', 'title', 'vert', 'credit', 'opening', 'roll', 'card', 'time', 'wm', 'deco']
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
        jobs.append((kind, W, H, done, [event(kind, W, H) for _ in range(min(50, per - done))]))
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
