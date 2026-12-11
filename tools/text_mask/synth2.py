"""The redesign's pictures (REDESIGN.md section 4): full_synth's backgrounds, look-alikes and text drawers, every
piece of text recorded as an element and labelled by elements.py's table. No overlay-vs-scene rule: scene text,
tilted text and a logo or icon that stands alone are signs like any other; a
line, a frame or a decoration beside text is the second output's (deco); drawings and plates are neither.

item(i) -> dict:
  rgb        uint8 HxWx3, the picture
  stroke     uint8 HxW, the opacity of the 'yes' elements' strokes (the stroke target)
  ignore     uint8 HxW, 1 where the label is 'ignore' (the 'ignore' elements and their edges)
  element    int16 HxW, the 'yes' element a stroke pixel belongs to (0 none), for the per-element loss
  in_unit    uint8 136x240 (elements.cell_targets; 255 = 'ignore')
  area       int32 544x960, the units' areas at the network's size (0 none)
  stats      the elements: [(verdict, height, contrast, unit, role, direction, why, box)], role 'text', 'scene' (text
             of the scene), 'mark' or 'plate'; why: the rule that set the verdict ('edge', 'plate', 'alone',
             'size', 'line', 'leftover'), else ''; box: (x0, y0, x1, y1) of its ink at the network's size
  deco_net, deco_ignore   the second output's labels at the network's size (_finish2): the share of each pixel a
             drawn line, frame or decoration covers (0..255, 'yes' from GRAPHIC), and the pixels 'ignore'
  wordless   uint8 136x240: 1 in a unit of lone marks alone, 0 in a unit with letters, 255 elsewhere
  lone_net   uint8 544x960: the lone marks' ink (for a scorer that reads the letters apart)
  stroke_net, ignore_net, element_net, icon_net, plate_net
             stroke, ignore and the 'yes' elements' ink at the network's size (evaluate2.py); icon_net marks
             the lone marks left 'ignore' (too small or faint; reported apart from ignored text), plate_net all
             zero since 12-06 (no plate is ignored)
The picture shape, background domain and text recipe come by full_synth's fixed shares; a picture of the recipe
'none' draws no text. The sources (Pictures2) are one side of the train/test split.
"""
import json
import math
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

import elements as E  # noqa: E402
import full_synth as F  # noqa: E402
import paths  # noqa: E402
import synth  # noqa: E402
from model import LOGO_ZONE  # noqa: E402
from synth import caption, distract, logo, visible  # noqa: E402

# A lone text element whose pieces are all straight bars at least BAR times as long as wide is 'ignore' (owner
# 12-06): it has the pixels of a drawn line. It catches thick bars; a thin typed dash is already under the size line.
BAR = 3.
LOGO_EXTRA = .4  # of the pictures with text that are not the logo recipe's: a corner logo as well
GRAPHIC = E.GRAPHIC  # of 255: a network pixel at least this much covered by a drawn graphic is graphics 'yes'
# network pixels across: a drawing's lone marks are sized together as a glyph of that height is, 'yes' from LONE_MIN
# (owner 12-07 night, with Gemini's review: a band of 'ignore' up to 32 pixels was a grey zone between an icon in a
# text line and a logo, and left small channel icons untaught); a 'yes' piece of a line or frame under LINE_MIN is
# 'ignore'.
LONE_MIN, LINE_MIN = E.YES_H, 16
# A lone mark without letters is 'yes' from WORDLESS_MIN across and 'ignore' under it (Gemini's third review: a
# dot or a ring 8 pixels across has nothing to tell a pasted sign from an eye or a rivet of a drawn ground; a mark
# with letters, text_marks.json, keeps the glyph's line).
WORDLESS_MIN = 12
# The fill of a solid mark deeper than MARK_RIM network pixels from every edge of its ink is 'ignore' (owner with
# Gemini's third review: a filled badge with knocked-out letters and a pill with letters painted on it look the
# same, and the pill is 'no'; the rim and the letters' edges, where the eyes' pictures differ, stay 'yes').
MARK_RIM = 3
# A frame of the second output whose box spans over FRAME_SPAN of the picture's width and of its height inside
# the black bars, or that encloses over WALLED of it, is 'ignore' whoever drew it (owner with Gemini's third
# review: by size, not by drawer, as a real frame's would be; a HUD's frame was 'ignore' and a card's 'yes').
FRAME_SPAN = .6
MARK_SIDE = (.08, .2)  # a pasted logo's longer side, of the picture's height (was .05 to .12: too small, owner 12-06)
# The share of pictures with full_synth.blobs. None now (owner 12-06): drawn as flat, sharp-edged colour shapes in
# the corners they read as stickers or logos, and 'no' on them contradicts the logos' 'yes'.
BLOBS = 0.
GAP = 9  # a break under this many picture pixels in a frame's line does not open the frame
# Owner 12-07, after the 500-step error analysis (the false pieces lay on flat, hard-edged anime pictures; a
# repeated pattern was protected whole): BARE of the pictures are a drawn or rendered background with nothing on
# it, BARE_TILED of them a small copy of it repeated over the picture. Two thirds of them clip art and line
# drawings ('flat', 'dense'; a dense one may be doodles over a film plate), owner 12-07: the text output's false
# pieces that last through long training are thin strokes of line art (one in five were 'flat', none 'dense').
# The share of the drawings with a filled plate behind letters whose plate gets a thin line of another colour
# along its rim (Gemini's review 12-07: the graphics output traced the rims of plates and small buttons; a framed
# plate's rim is locally a frame line, and the plate with its rim is the background of text, 'no').
BORDERED = .3
LETTER = .25  # a letter's opacity from which the graphics labels leave it and 2 px around it to the text output
# The share of the pictures with text on a drawn ground ('2d', 'flat', 'dense') whose ground is tiled as a bare one
# may be (Gemini's review 12-07: repeated line art only on pictures without text teaches "no subtitle, protect
# nothing"; the false pieces on line art are wanted gone beside real text).
# 12-08 (owner, round c19's audit): about half of the largest false blobs on the ground were copies of a small
# drawing on a tiled ground, each called a logo; the tiled shares doubled (.15 to .3 here, .25 to .5 of the
# bare pictures), about a fifth of all pictures for a tenth.
# 12-08 (round c20 on text-free 2D drawings: 1.35 to 1.86 false pixels per mille, drawn hands and hair on the real
# frames; Gemini's eighth answer, a guess the numbers fit): a drawing shrunk 3 to 8 times to be tiled shows no hand
# or lock of hair at its size, and the doubled share left fewer whole drawings. So a 2d ground is tiled half as
# often as the others (TILED_2D), and two of seven bare pictures are 2d for one of six.
TILED_TEXT, TILED_DOMAINS, TILED_2D = .3, ('2d', 'flat', 'dense'), .5  # TILED_2D: of the share, on a 2d ground
# BARE was .25 by a draw per picture: with the 'none' recipe's fifth, 40% of the pictures had no text and a batch's
# count of text pictures varied (Gemini's review 12-07; owner: its share, 4 of 24). Now by slot: of every BARE_BLOCK
# pictures in a row the same number is bare, so each batch holds about the same text pictures.
BARE, BARE_BLOCK, BARE_TILED, BARE_DOMAINS = 1 / 6, 6, .5, ['2d', '2d', '3d', 'flat', 'flat', 'dense', 'dense']
# Hard grounds (round c21, Gemini's seventh and eighth answers, owner): TEXT_MASK_HARD_GROUNDS names a file
# {domain: [pictures]} of the training side's ground pictures on which the last net protected most, each domain
# mined apart (pooled, a wallpaper's 15,000 false pixels crowd out a drawing's hand of 800) and seen by eye for
# real text. HARD of a training picture's ground draws read its domain's list instead of the whole pool, fewer for
# a short list: no picture is more than HARD_EACH of its domain's draws (the c20 net left a blob on 127 of the 1,715
# 2d pictures, 45 dense, 25 flat and 12 3d). The test side never does.
HARD, HARD_EACH = .3, .01
# A mark that stands alone (a logo, an icon over a name, a graphic of the scene) is the text output's, as letters
# and the icons in a text line are (owner 12-07 night, after Gemini's answer: letters, emoji and logos are all
# compact signs with no clear line between them). 'yes' with an element of its own when its drawing's marks
# together are at least LONE_MIN network pixels across and it shows by YES_C, wherever in the picture it stands;
# 'ignore' otherwise, never 'no'. The lone marks of one drawing are one unit, and a lone mark bridges as text
# LONE_H network pixels high does (by its own height a logo took the lines around it into its unit). A unit with
# no letters in it is marked in the wordless map (the unit head's sixth plane): the host keeps such a unit only in
# the corners of the picture inside its black bars. A trial of that morning had failed on faults of its own: the
# merged marks had no element and no unit, one shape was 'yes' in a corner and 'no' in the middle, and the lines
# went into the text output as well.
LONE_H = 8
BACK = .1  # a piece of a plate map with this share of its drawing's letter ink on it is their background
WALLED = .25  # the most of the picture a frame may enclose with the picture's edge as one of its sides
# A mark (an icon, a brand mark) is a stroke of the text next to it when it lies within NEAR glyph heights of it
# (audit G2). A leftover joins its text when it reaches no farther than NEAR glyph heights past it (per side, D5).
NEAR = 1.5
# The icon rule (owner 12-04, audit 4 D6): a mark within NEAR glyph heights of its text joins it when it is no larger
# than ICON glyph heights along and across the text's line.
ICON = 2.
# One block, one size verdict (owner 12-04, audit 4 D4): text of a drawing whose glyph height is within BLOCK network
# pixels of the drawing's takes the drawing's size verdict, so a block does not split on a pixel of measuring noise.
BLOCK = 1.5
# The owner's rule of 12-06 (REDESIGN section 4): the text mask is letters only. A plate, box, card or bar is "not
# text" ('no'). A mark is judged by where it sits and how
# large it is: in a text line (within NEAR glyph heights, no larger than ICON heights) it is a stroke of that text;
# every other mark (larger, alone, above or below its text) is a lone mark (above): a logo can look like letters, so
# it is never taught as "not text" (owner 12-06, after the audit): 'yes' from LONE_MIN across, else 'ignore'. A
# frame around text and a line beside, under or between text are "not text" as a plate is (owner 12-06: lines belong
# to the graphics layer; this reverses the 12-03 ruling that a short separator is part of its text). A separator
# typed as a character of the text (·, ｜, —) is a glyph and stays text. Text the generator draws is overlay text by
# nature, a sign or board too: the focus rule and the rule for small isolated scene text (owner 12-04) are gone with
# the blur, wear and cover the signs were drawn with.
# Drawings keep at least this many pixels of the true-shape grid between their inks; one too near is drawn anew up to
# TRIES times in all (draw()).
AWAY, TRIES = 8, 3
# A piece cut by the picture's edge (owner 12-04, pictures 8 and 41 of the test tier): a tilted line the edge cuts
# that shows fewer than EDGE_GLYPHS glyphs is too little to read; its text is 'ignore'. A glyph is shown when at
# least GLYPH_SHOWN of its own ink is inside the picture (owner 12-04, audit 5 D1: counted per glyph, not as the
# line's share of ink, which kept a line cut along its length and dropped light glyphs beside a heavy one cut off).
EDGE_GLYPHS, GLYPH_SHOWN = 1.5, .75


def is_piece(shown):
    """Whether a drawing is a piece: one of its lines (each glyph's share of its ink inside the picture, from
    synth.distract) is cut by the picture's edge and shows fewer than EDGE_GLYPHS glyphs."""
    return any(s and min(s) < 1. and sum(v >= GLYPH_SHOWN for v in s) < EDGE_GLYPHS for s in shown)


# The bank's flat restyle (full_synth.RESTYLE) keeps an overlay's fill and drops its outline; fill and edge colours
# closer than OUTLINE_APART (RGB distance) are one colour: no outline, all of it kept.
OUTLINE_APART = 40.
# An outline surrounds its fill: the split is made only when under RIM_FILL of the glyph's rim pixels are of the fill's
# colour (audit 5 F2: thin text without an outline, its anti-aliased edge baked dark at full alpha, read as an outline
# around a darker 'fill' and faded; outlines of a pixel or less, as end credits have, are kept with their glyphs).
# Measured over the restyled pastes of items 600-1199: real outlines 0-2%, thin and unoutlined text 13-29%.
RIM_FILL = .05
# The common mix (owner 12-04, after the audit 2 sheets: the hard cases came far more often than in real video, plain
# overlay text on a filmed picture was 14% of the pictures). Backgrounds: filmed 55% (was 40%), the drawn and graphic
# pools 45% (each kept, as the negatives the text-free test groups need); recipes: one vertical slot of two goes to
# subtitles. Each picture with text gets the extras below about half as often as before.
DOMAIN_SLOTS = ['live'] * 11 + ['3d'] * 2 + ['2d'] * 3 + ['flat'] * 2 + ['dense'] * 2
RECIPE_SLOTS = ['none'] * 4 + ['subtitle'] * 7 + ['title'] * 3 + ['logo'] * 3 + ['vertical'] * 3
# More vertical text, some with separators (owner 12-04): three vertical slots of twenty (one each from subtitles
# and logos). A vertical item is a character card (VERT_CARD), the bank's decorated columns (VERT_DECO: lines beside
# them or a frame), the bank's plain columns (VERT_BANK) or drawn columns; SEPARATED of the drawn ones have
# separators: a mark between the pieces of each column (张三·李四) or, with two to four columns, thin lines between
# the columns, which go into the plate map and are 'no' (lines are graphics, owner 12-06).
VERT_CARD, VERT_DECO, VERT_BANK = .25, .2, .2
SEPARATED = .6
SEPARATORS = ['·', '・', '｜']
# Separators (owner 12-05, after measuring 300 vertical items: the lines between columns were found 68-74% while the
# columns beside them were found 96%; drawn columns with lines were in about 1.7% of the pictures, and level text had
# no separators): RULES of the pictures with text get one more drawing with separators, RULES_UPRIGHT of them drawn
# columns with a line in each gap between them (_vertical's), the rest level text with rules between rows, a title
# between two rules, an underline or bars between items on one line (_level_rules). It is drawn from a random stream
# of its own, so a picture that draws none is the same as without it (one that draws it places its other text
# around it). The separator test part
# (Pictures2(separators=True), evaluate2's sep part) draws every picture from SEP_SLOTS: drawn columns with lines
# between them, or level text with separators.
# RULES_TRIES: draw()s of the separator drawing, each placed anew up to TRIES times.
# RULES .16 since 12-05 (with SEP_FAINT and SEP_THICK: separators found 92% and 90% on seeds 27 and 28 at 2000
# steps, 73% and 72% without the extra, blob shares within seed noise).
# Owner 12-10, after a survey of 394 frames of 26 real videos (three readers): real video has no rule under, over
# or between lines of text; it has short bars and dots between two items, a bracket pair or corner marks round a
# block, and a thick bar at the start of a line. RULES .16 before: 13% of the bank's pictures had a line, and three
# drawn pictures fewer in a batch of twenty lost the lines (88% to 68% found). The upright half stays (owner 12-10:
# real video commonly has two columns of upright text with an upright line between them; the survey's 26 videos
# had none, they are not all video).
RULES, RULES_UPRIGHT, RULES_TRIES = .3, .5, 3
# Of the upright separator drawings, the share drawn as a character introduction (_intro). Found in the owner's
# clips 12-10 (16 frames of one series, at 2 s a frame): s2 and the simple net protect its letters and miss its
# hairline in every frame looked at, though they find 96% and 88% of the bank's lines.
INTRO = .5
# 'strip' (12-10): a chapter strip, titles in cells across the bottom with an upright bar between two cells. The
# real-line test found its bars 30% of 44 (clips c10, c17); no drawing had that layout.
RULE_KINDS = ['rows', 'divider', 'underline', 'bars', 'dots', 'bracket', 'corners', 'accent', 'strip']
RULE_SHARES = [.07, .07, .07, .17, .1, .17, .09, .12, .14]  # the survey's order: bars, brackets, dots; rules rare
# The kinds whose marks are lines, not text, that the separator test part draws (the strip is not among them, so
# that part stays as it was; the real-line test measures the strip).
LINE_KINDS = ['rows', 'divider', 'underline', 'bracket', 'corners', 'accent']
# glyph heights: a dash or bar on a line of text shorter than this is text (_level_rules, _short_dashes). 2.4, not
# 2 (owner 12-08): the double dash of Chinese text is two glyphs long and was called a line 71% of the time
DASH = 2.4
DASH_BAND = (2.1, 2.8)  # glyph heights: no stroke is drawn this long, so none sits at the boundary (Gemini 9)
# A corner name or a title pasted from the bank is see-through in SHEER of the pastes, its opacity SHEER_A of what
# it was drawn with (owner 12-08: every one was opaque, and a channel's pale name beside its logo was found in
# pieces on the real frames; what the contrast then leaves under the label table's lines is 'ignore' as ever).
SHEER, SHEER_A, SHEER_KINDS = .38, (.3, .75), ('credit', 'title')
# Glitch titles (owner 12-08): this share of the bank's titles, short captions and openings (never one with a
# plate) is torn; its red and cyan copies stand this far apart each way, in glyph sizes.
GLITCH, GLITCH_APART, GLITCH_KINDS = .25, (.03, .1), ('title', 'short', 'opening')
# Small captions (round c24): SIDE of the pictures with text get one to four of them, SIDE_VERT a bank column of
# upright characters, the rest a credit line in a Latin face turned a quarter either way; SIDE_SIZE their glyph
# size in network pixels (a column's width, a line's ink height; the size line is 8). Several stand in a row, as
# names under portraits do; SIDE_PAIR of the pictures draw one tight beside a bigger column instead (SIDE_BIG
# network pixels, SIDE_GAP of the small one's size apart), as a poster sets a name's caption or a title's
# English line (Gemini's review 12-09).
SIDE, SIDE_VERT, SIDE_SIZE = .08, .65, (9.5, 18.)
SIDE_PAIR, SIDE_BIG, SIDE_GAP = .4, (16., 40.), (.4, 1.2)
CJK_FACES = ('Noto', 'Gothic A1', 'Yu Gothic', 'Malgun', 'Mplus', 'YaHei', 'KaiTi', 'SimHei', 'Liu Jian',
             'Zhi Mang', 'ZCOOL', 'DengXian', 'Ma Shan')
HUD_MOVED = 6.  # a pixel a look-alike moved by this many levels is its own (E.NO_C's value until round c24)
# What is not judged as a line of text keeps the 'yes' line of before round c24 (E.YES_C then): a drawn line or
# decoration, per native pixel, and a stroke of protected text too thin to be an element, whose contrast at the
# network's size is a fraction of its own.
SHOWS_C = 18.
# ... and a piece under 15% of whose pixels move it by FAINT_C is hardly seen: 'ignore' (owner 12-08)
FAINT_C = 25.
SEP_SLOTS = ['vertical', 'rules']
# Hard separators (12-05): of the separator extra's drawings (hard=True), SEP_FAINT get a
# line colour 20-45 levels from the mean of what lies under the lines, SEP_THICK lines .08-.16 of the glyph size
# thick (the lines missed most: contrast under 20 found 57%, width 6 px or more 71%).
SEP_FAINT, SEP_THICK = .5, .5
# Low-contrast text (P2 step B, owner 12-05: by the labels' contrast measure plain lines at 18-36 were found 82-92%
# and lines on busy grounds 58-73%, while the labels ask from 18; the generator's own mix is mostly high-contrast
# text): LOW of
# the pictures with text get one more plain line (low_line) in the colour of what lies under it moved by LOW_DELTA
# levels, LOW_SIZE network pixels high. Drawn from a random stream of its own after the separator drawing, so a
# picture that draws none is the same as without it. 0: off (an arm of step B sets it for its bank).
# Round c24 (owner 12-08: text not read clearly is 'no'): on, from far under the 'no' line to well over 'yes';
# without it 5 of 547 drawn text elements changed verdict when the contrast lines moved from 18/6 to 35/18.
LOW, LOW_DELTA, LOW_SIZE = .1, (6., 80.), (8., 24.)
SCENE_GRAPHIC = .07  # graphics of the scene, half with a word (was .14)
SCENE_TEXT = .18     # signs and boards (was .35)
TILTED = .1          # a tilted line (was .2)
CLOSE = .08          # a close layout (_close_layout, audit 2 D4; was .15)
LINES = .15          # thin scene lines, 'no' (full_synth.scene_lines; was full_synth.LINE_NEG .35)


class Pictures2(F.Pictures):
    """full_synth.Pictures with element labels, drawn from one side of the data's train/test split: split 'train'
    for the training bank, 'test' for the synthetic test (audit 2 D6, E4). Its sources, all required:
      TEXT_MASK_POOLS        pools_split.json (split_pools.py): the background pools, film plates and clip art of each
                             side
      TEXT_MASK_OVERLAY_BANK overlay_bank.py's bank, its <split>/ folder; TEXT_MASK_LOGO_BANK logo_bank.py's
      TEXT_MASK_PLATE_DROP   the screen's result, {"drop": [paths], "not_text_free": [paths]}: background pictures
                             with real text of their own (they would be trained as 'no'; research/p0/screen_plates.py:
                             the text detector's strongest region scores at least 0.92) and drawings with readable
                             letters (audit G9) are left out; a text-free picture skips not_text_free."""

    def __init__(self, batch, seed=1, split='train', separators=False):
        # full_synth.Pictures' sources (its MASK_* switches and the study's captions) are not used
        self.batch, self.seed, self.split, self.separators = batch, seed, split, separators
        screen = json.loads(paths.outside('TEXT_MASK_PLATE_DROP', 'the screen of the background pictures for real '
                                          'text').read_text(encoding='utf-8'))
        self.dropped = {_key(p) for p in screen['drop']}
        self.not_free = {_key(p) for p in screen.get('not_text_free', [])}
        side = json.loads((paths.pools() / 'pools_split.json').read_text(encoding='utf-8'))[split]
        keep = {k: [Path(p) for p in v if _key(p) not in self.dropped] for k, v in side.items()}
        self.plates, self.clips = keep.pop('plates'), keep.pop('clips')
        self.pools_all = keep
        self.pools_free = {k: [p for p in v if _key(p) not in self.not_free] for k, v in keep.items()}
        self.overlay_root = paths.outside('TEXT_MASK_OVERLAY_BANK', "overlay_bank.py's bank (train/ and test/)") / split
        self.logo_root = paths.outside('TEXT_MASK_LOGO_BANK', "logo_bank.py's bank (train/ and test/)") / split
        self.text_free = False  # set per picture: a text-free picture skips not_text_free
        self.hard = {}
        mined = os.environ.get('TEXT_MASK_HARD_GROUNDS')
        if mined and split == 'train':
            got = {k: {_key(p) for p in v} for k, v in json.loads(Path(mined).read_text(encoding='utf-8')).items()}
            self.hard = {k: [p for p in self.pools_free[k] if _key(p) in got.get(k, ())] for k in keep}
            self.hard = {k: v for k, v in self.hard.items() if v}

    def _background(self, rng, W, H, domain):
        self.pools = self.pools_free if self.text_free else self.pools_all
        mined = self.hard.get(domain)  # (no draw without a list: the pictures of a run without one stay)
        if mined and rng.random() < min(HARD, HARD_EACH * len(mined)):
            self.pools = dict(self.pools, **{domain: mined})
        return super()._background(rng, W, H, domain)

    def _bank(self, kind):
        """The bank's files of the kind on this side of the split ('mark': the logo bank's), loaded once; a missing
        bank folder stops the run (a silent fallback would change the pictures' mix)."""
        if not hasattr(self, 'banks'):
            self.banks = {}
            ob, lb = self.overlay_root, self.logo_root
            if not (ob / 'meta.jsonl').exists() or not lb.is_dir():
                raise SystemExit(f'no overlay bank at {ob} or no logo bank at {lb}')
            for k in ('sub', 'short', 'lower', 'title', 'vert', 'credit', 'opening', 'roll', 'card', 'time', 'deco'):
                self.banks[k] = sorted(f for f in (ob / k).glob('*.png') if f.stem.isdigit())  # not _label, _plate
                if not self.banks[k]:
                    raise SystemExit(f'the overlay bank {ob} has no {k}')
            meta = [json.loads(ln) for ln in (ob / 'meta.jsonl').read_text(encoding='utf-8').splitlines() if ln.strip()]
            self.bank_meta = {(m['kind'], m['n']): m for m in meta}
            self.banks['mark'] = sorted(lb.glob('*.png'))
        return self.banks.get(kind) or []

    def _paste_bank(self, rng, kind, plate, alpha, W, H, plates=None, small=None):
        """As full_synth's, without the authored-opacity floor: how clear an overlay is, is measured. Its glyphs (with
        their outline, shadow, glow, extrusion) go into alpha, its plate into plates: a box or bar behind the text
        (kinds sub, short, lower: not text, owner 12-06) or lines and frames beside it (kinds card, deco, time).
        Neither is text (owner 12-06).
        An overlay with more than glyphs and outline (meta 'dress') is never restyled
        into one flat colour.
        small (round c24): (glyph size in network pixels, centre or None for anywhere, quarter turns):
        an overlay without a plate at that size and place; turned ones are of a Latin face."""
        files = self._bank(kind)
        for _ in range(30 if small else 1):
            f = files[int(rng.integers(len(files)))]
            m = self.bank_meta[(kind, int(f.stem))]
            if not small or not m['plate'] and not (small[2] and (m['font'].startswith('@') or any(
                    c in m['font'] for c in CJK_FACES))):
                break
        else:
            return
        cw, ch = m['canvas']
        x0, y0, x1, y1 = m['box']
        look = np.asarray(Image.open(f), np.float32)
        lab = np.asarray(Image.open(f.with_name(f.stem + '_label.png')), np.float32) / 255
        s = min(W / cw, H / ch) * float(rng.uniform(.85, 1.15))
        if small:
            # the ink's own size: one column's width, else the rows the line's ink covers (the box holds margins
            # and may hold two columns)
            cols = _columns(lab)
            rows = np.flatnonzero((lab > .5).any(1))
            if not len(cols) or not len(rows):
                return
            one = float(np.median(cols[:, 1] - cols[:, 0])) if kind == 'vert' else rows[-1] + 1. - rows[0]
            s = small[0] * W / E.net_size(H, W)[1] / one
        nw, nh = max(2, int(round((x1 - x0) * s))), max(2, int(round((y1 - y0) * s)))
        if nw >= W or nh >= H:
            return
        look = cv2.resize(look, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        lab = cv2.resize(lab, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        pla = None
        if m['plate']:
            pla = np.asarray(Image.open(f.with_name(f.stem + '_plate.png')), np.float32) / 255
            pla = cv2.resize(pla, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        if pla is not None and (kind in ('time', 'deco') or kind == 'card' and m['font'].startswith('@')):
            # a stroke at the boundary of DASH is not drawn: its label would fall either way (final audit 12-08:
            # the time card's line under 2 or 3 characters and the lines beside a 'deco' column were left at it,
            # and 'deco' had no short dashes at all)
            gone = _band_pieces(lab, pla, columns=kind != 'time')
            look, pla = look.copy(), np.where(gone, 0, pla)
            look[gone, 3] = 0
            lab, pla = _short_dashes(lab, pla, columns=kind != 'time')
        cx, cy = (x0 + x1) / 2 / cw * W, (y0 + y1) / 2 / ch * H
        px = int(np.clip(cx - nw / 2 + rng.uniform(-.03, .03) * W, 0, W - nw))
        py = int(np.clip(cy - nh / 2, 0, H - nh))
        if small:
            if small[2]:
                look, lab = np.rot90(look, small[2]).copy(), np.rot90(lab, small[2]).copy()
                nw, nh = nh, nw
            if nw >= W or nh >= H:
                return
            cx, cy = small[1] or (rng.uniform(.08, .92) * W, rng.uniform(.12, .88) * H)
            px, py = int(np.clip(cx - nw / 2, 0, W - nw)), int(np.clip(cy - nh / 2, 0, H - nh))
            if len(small) > 3:  # its near edge at cx, right of it (1) or left (-1); not drawn past the picture
                px = int(round(cx if small[3] > 0 else cx - nw))
                if px < 0 or px + nw > W:
                    return
        a = look[..., 3:] / 255
        torn = small is None and pla is None and kind in GLITCH_KINDS and rng.random() < GLITCH
        if torn:
            look, a, lab = _glitch(rng, look, lab)
        if small is None and kind in SHEER_KINDS and rng.random() < SHEER:
            a = a * float(rng.uniform(*SHEER_A))
        sl = np.s_[py:py + nh, px:px + nw]
        if not torn and rng.random() < F.RESTYLE and not m['dress']:
            # one flat colour without the outline (owner 12-04, test picture 22: a fansub's yellow text in a thick
            # green outline, both painted one grey, was a blob nobody reads): the fill alone is drawn and labelled
            flat = np.broadcast_to(F.restyle_colour(rng, plate[sl]), look[..., :3].shape)
            keep = _fill_share(look[..., :3], lab, a[..., 0])
            a, lab = a * keep[..., None], lab * keep
            look = np.concatenate((flat, look[..., 3:]), -1)
        plate[sl] = plate[sl] * (1 - a) + look[..., :3] * a
        alpha[sl] = np.maximum(alpha[sl], lab)
        if pla is not None:
            plates[sl] = np.maximum(plates[sl], pla)

    def _paste_mark(self, rng, plate, text, mark, W, H, plates):
        """A brand mark near a corner (its shape into mark, or into text when it is a wordmark), near a corner of
        the picture inside black letterbox or pillarbox bars (self.active), where a video carries it. Until 12-08
        half of them had one to three big characters of the scene drawn under them first, as text
        (full_synth.mark_neighbours): dark letters 50 to 170 network pixels high partly under a channel's mark are
        no overlay anyone makes, and they were most of the missed text 48 pixels high or more (31 elements, 58.6%
        found on the first baseline; Gemini's sixth answer, owner)."""
        files = self._bank('mark')
        if not hasattr(self, 'letter_marks'):
            # Wordmarks and monograms that are letters alone are drawn as text (owner 12-04, audit G6; the bank
            # split's letter_marks.json, sorted by eye on 12-06). Every mark that holds letters, a badge with a body,
            # a frame, a ring or a shield too, is a unit with letters (text_marks.json; owner 12-07 night with
            # Gemini's review: a wordmark and a lettered badge are one kind of sign, kept anywhere; only a mark
            # without letters is wordless).
            self.letter_marks = set(json.loads((files[0].parent / 'letter_marks.json').read_text(encoding='utf-8')))
            self.text_marks = set(json.loads((files[0].parent / 'text_marks.json').read_text(encoding='utf-8')))
        for _ in range(8):  # not a mark that is plain bars (15 of the bank's 3,041: a drawn bar is 'no' as text is
            f = files[int(rng.integers(len(files)))]  # not, and a pasted one would be 'yes'; Gemini's third review)
            m = np.asarray(Image.open(f), np.float32) / 255
            if not _bars(m >= .5):
                break
        typed = f.stem in self.letter_marks
        self.lettered = f.stem in self.text_marks  # for draw(): the drawing's marks hold letters
        if typed:
            mark = text
        side = int(H * rng.uniform(*MARK_SIDE))
        k = side / max(m.shape)
        mw, mh = max(2, int(m.shape[1] * k)), max(2, int(m.shape[0] * k))
        if min(mh / H, mw / H) < F.MARK_MIN:
            g = F.MARK_MIN / min(mh / H, mw / H)
            mw, mh = min(W // 3, int(mw * g) + 1), min(H // 3, int(mh * g) + 1)
        right, bottom = rng.random() < .6, rng.random() < .35
        ax0, ay0, ax1, ay1 = getattr(self, 'active', (0, 0, W, H))
        aw, ah = ax1 - ax0, ay1 - ay0  # the margins by its size too (audit 12-07: by the whole picture's, a large
        mw, mh = min(mw, aw // 3), min(mh, ah // 3)  # mark under bars crossed the corner zone's edge)
        # the whole mark inside the corner zone with its margin (audit 12-07 late: on a portrait picture a mark a
        # third of the width across crossed the zone's edge, 2 of 17 lone corner marks; the host keeps a
        # wordless unit only inside the zone)
        mx, my = int(rng.uniform(.02, .06) * aw), int(rng.uniform(.03, .08) * ah)
        fit = min(1., (LOGO_ZONE * aw - mx - 1) / mw, (LOGO_ZONE * ah - my - 1) / mh)
        mw, mh = max(2, int(mw * fit)), max(2, int(mh * fit))
        m = cv2.resize(m, (mw, mh), interpolation=cv2.INTER_AREA)
        px = ax1 - mw - mx if right else ax0 + mx
        py = ay1 - mh - my if bottom else ay0 + my
        colr = np.array([255, 255, 255], np.float32) if rng.random() < .6 else rng.uniform(0, 255, 3).astype(np.float32)
        op = 1. if rng.random() < .6 else float(rng.uniform(.4, .8))
        sl = np.s_[py:py + mh, px:px + mw]
        a = m[..., None] * op
        plate[sl] = plate[sl] * (1 - a) + colr * a
        # the mark's own ink, as it is painted: the holes of a badge (its knocked-out letters) are not filled
        # (owner 12-07 night, with Gemini's review, over the ruling of 12-04: the label is what was drawn)
        mark[sl] = np.maximum(mark[sl], m)

    def __getitem__(self, i):
        rng = np.random.default_rng([self.seed, i])
        W, H = self.size(i)
        GH, GW = E.net_size(H, W)  # the network shape nearest the picture's (owner 12-08)
        synth.STRETCH[0] = (GH / H) / (GW / W)
        domain = F._slot(DOMAIN_SLOTS, self.seed, i, 51)
        recipe = F._slot(SEP_SLOTS if self.separators else RECIPE_SLOTS, self.seed, i, 52)
        bare, tiled = False, 0
        # its own draws: the rest unchanged; the separator extra's pictures all keep their separators
        if not self.separators and F._slot(range(BARE_BLOCK), self.seed, i, 77) < round(BARE * BARE_BLOCK):
            rb = np.random.default_rng([self.seed, i, 78])
            bare, recipe, domain = True, 'none', str(rb.choice(BARE_DOMAINS))
            tiled = int(rb.integers(3, 9)) if rb.random() < BARE_TILED * (TILED_2D if domain == '2d' else 1) else 0
        elif not self.separators and domain in TILED_DOMAINS:
            rb = np.random.default_rng([self.seed, i, 79])
            tiled = int(rb.integers(3, 9)) if rb.random() < TILED_TEXT * (TILED_2D if domain == '2d' else 1) else 0
        self.domain, self.bare = domain, bare  # of the picture just drawn, for the scores by domain
        self.text_free = recipe == 'none'
        plate, kind = self._background(rng, W, H, domain)
        self.active = _active(plate)
        rim = np.random.default_rng([self.seed, i, 58])  # the plates' border lines: draws of their own
        if tiled:
            # each copy the mirror of its neighbours: a plain repeat has a hard seam every copy, a grid of rules
            # that no picture has (Gemini's review 12-07)
            small = cv2.resize(plate, (max(8, W // tiled), max(8, H // tiled)), interpolation=cv2.INTER_AREA)
            pair = np.concatenate((small, small[:, ::-1]), 1)
            four = np.concatenate((pair, pair[::-1]), 0)
            plate = np.ascontiguousarray(np.tile(four, (tiled // 2 + 1, tiled // 2 + 1, 1))[:H, :W])
            self.active = _active(plate)  # the copies' bars inside the picture are part of the picture
        drawn = []  # per drawing: its maps, the picture before it, and whether it is text of the scene
        Gw, Gh, s_geo = _geo(W, H)  # the true-shape grid (audit 3 D0): the picture scaled the same both ways
        taken = np.zeros((Gh, Gw), np.uint8)  # the drawings' ink so far, on the true-shape grid
        clear = np.zeros((Gh, Gw), bool)  # within NEAR glyph heights of a drawing's ink: no 'no' look-alike there

        def draw(fn, *, mark=False, plates=False, scene=False, direction=None, shown=None, sep=False,
                 out=False):
            """Runs fn(text, mark) or, with plates, fn(text, mark, plates) on fresh full-size maps (mark None unless
            asked); scene: the drawing is a sign or a graphic's word (labelled as any drawn text, owner 12-06; the
            stats call its text 'scene');
            direction: the drawer's line direction (0 level, 90 upright columns), or None where it varies (signs in
            perspective, tilted lines): measure() then reads it from the ink alone (audit 3 S4). Keeps the maps with
            the picture as it was before, at full size around what was drawn. A drawing whose ink comes within reach
            of an earlier drawing's is undone: text objects are not stacked on or beside each other (real frames
            rarely do it, and the unit rule would join them into one). Each drawing's reach is half the unit rule's
            gap along a line, ALONG * h / 2, and at least AWAY pixels of the true-shape grid. An undone drawing is
            tried again, TRIES times in all (its drawer places it anew). shown: the list the drawer fills with each
            line's glyph shares inside the picture (synth.distract); a drawing with a line cut to under EDGE_GLYPHS
            shown glyphs is a piece cut by the picture's edge, its text ignored (_finish2); the shares are kept
            ('shares') for the label gate. sep: the drawing's plates are lines (its map 'sep_net'; 'no' like any
            plate, 12-06). out: overlay text out of the owner's scope (12-09: a copyright line, a web address, a clock
            and such small corner text are not what the mask is for): its text is ignored, as a piece's is."""
            before = plate.copy()
            for _ in range(TRIES):
                t = np.zeros((H, W), np.float32)
                mk = np.zeros((H, W), np.float32) if mark else None
                pl = np.zeros((H, W), np.float32) if plates else None
                if shown is not None:
                    shown.clear()
                self.lettered = False
                fn(t, mk, pl) if plates else fn(t, mk)
                both = t
                for x in (mk, pl):
                    if x is not None:
                        both = np.maximum(both, x)
                g = E.area_mean(both, Gw, Gh)
                m = E.measure(g, direction=direction)
                dist = _distance(g > .02)
                reach = (dist <= (max(AWAY, math.ceil(E.ALONG * m[1] / 2)) if m else AWAY)).astype(np.uint8)
                if not (reach & taken).any():
                    break
                plate[:] = before
            else:
                return
            taken[:] |= reach
            clear[:] |= dist <= (max(AWAY, math.ceil(NEAR * m[1])) if m else AWAY)
            if pl is not None and not sep and rim.random() < BORDERED:
                _border(rim, plate, t, mk, pl, H)
            ys, xs = np.flatnonzero(both.max(1) > 0), np.flatnonzero(both.max(0) > 0)
            if len(ys):
                m = 8
                box = np.s_[max(0, ys[0] - m):ys[-1] + 1 + m, max(0, xs[0] - m):xs[-1] + 1 + m]
                drawn.append(dict(t=t, mk=mk, pl=pl, box=box, crop=before[box].copy(), direction=direction,
                                  scene=scene, lettered=self.lettered,
                                  piece=is_piece(shown or []) or out, shares=[list(x) for x in shown or []], sep=sep))

        def strip(height, y0):
            height = int(min(H, max(16, height)))
            y0 = int(np.clip(y0, 0, H - height))
            return np.s_[y0:y0 + height], height

        def corner_strip(r):
            """A strip along the top or the bottom of the picture inside its black bars (the whole picture without
            bars), its height and its width: a logo recipe's place (second review 12-07: at the frame's edge it
            lay on a bar, outside the picture's corners)."""
            ax0, ay0, ax1, ay1 = self.active
            h = int(min(ay1 - ay0, max(16, band)))
            y0 = ay0 if r.random() < .5 else ay1 - h
            return np.s_[y0:y0 + h, ax0:ax1], h, ax1 - ax0

        def lines(s, h):
            def fn(t, _, pl):
                kept = plate[s].copy()
                box = np.zeros(t[s].shape, np.float32)
                a = caption(rng, W, h, plate[s], box)
                if a is not None and s.start > 0 and a[0].max() > .05:  # cut by the strip's top: not kept
                    plate[s] = kept
                    return
                if a is not None:
                    t[s], pl[s] = a, box
            draw(fn, plates=True, direction=0.)

        def corner_mark(r):
            """A brand mark near a corner and, half the time, a credit line somewhere: a drawing of its own (review
            12-07: drawn into the mark's maps, a credit in another corner made the mark one "beside text")."""
            draw(lambda t, mk, pl: self._paste_mark(r, plate, t, mk, W, H, pl), mark=True, plates=True, direction=0.)
            if self._bank('credit') and r.random() < .5:
                draw(lambda t, _, pl: self._paste_bank(r, 'credit', plate, t, W, H, pl), plates=True, direction=0.,
                     out=True)

        def in_strip(s, f, plates=False):
            """f(text_strip, mark_strip[, plate_strip]) on a strip of the picture."""
            def fn(t, mk, pl=None):
                ts = np.zeros(t[s].shape, np.float32)
                ms = np.zeros(t[s].shape, np.float32)
                ps = np.zeros(t[s].shape, np.float32)
                f(ts, ms, ps) if plates else f(ts, ms)
                t[s] = ts
                if mk is not None:
                    mk[s] = ms
                if pl is not None:
                    pl[s] = ps
            return fn

        # Look-alikes that are part of the picture (drawings and graphics: 'no'). Rows and columns of one repeated
        # icon or shape are not drawn (owner 12-04: labelled 'ignore' by audit G5.2 they taught nothing either way).
        # The 'no' look-alikes (shapes, corner dots, lines, a HUD frame) are drawn after the text and left out within
        # NEAR glyph heights of it (audit 2 L4; kept after 12-06, when a line next to text became 'no' as well: the
        # drawings stay apart).
        looks = [F.blobs] if rng.random() < BLOBS else []
        if rng.random() < .3:
            looks.append(F.corner_dots)
        if rng.random() < LINES:
            looks.append(F.scene_lines)
        extra = bool(self._bank('card'))
        if extra and recipe == 'title' and rng.random() < F.TIMES:
            recipe = 'time'
            if rng.random() < .4:
                plate *= float(rng.uniform(0, .15))
        elif extra and recipe == 'vertical' and not self.separators:
            u = rng.random()
            if u < VERT_CARD:
                recipe = 'card'
            elif u < VERT_CARD + VERT_DECO and self._bank('deco'):
                recipe = 'deco'
        if rng.random() < F.HUD:
            if rng.random() < .5 and not bare:  # the picture behind a game's frame blurred now, under the text
                plate[:] = cv2.GaussianBlur(plate, (0, 0), float(rng.uniform(2., 6.)) * H / 1080)
            looks.append(F.hud_frame)
        if bare:  # nothing on it: the draws above are made all the same, so the rest of the picture does not change
            looks = []
        band = self.band_rows(W, H)
        wide = W * 9 >= H * 16
        # A 'none' picture has no text at all (its look-alikes above stay): the pictures with every pixel a negative.
        text_free = self.text_free
        # The separator drawing (RULES), from a random stream of its own, before the other text: columns are large,
        # and drawn after a title or subtitles the keep-away undid 6 of 11 of them (12-05); the text after it is placed
        # around it.
        rr = np.random.default_rng([self.seed, i, 53])
        if not text_free and not self.separators and rr.random() < RULES:
            upright, n0 = rr.random() < RULES_UPRIGHT, len(drawn)
            for _ in range(RULES_TRIES):
                if upright and rr.random() < INTRO:  # a character introduction: name, hairline, small column
                    draw(lambda t, _, pl: _intro(rr, W, H, plate, t, pl), plates=True, direction=90., sep=True)
                elif upright:  # columns with lines between them
                    draw(lambda t, _, pl: _vertical(rr, W, H, plate, t, pl, force=True, hard=True), plates=True,
                         direction=90., sep=True)
                else:
                    draw(lambda t, _, pl: _level_rules(rr, W, H, plate, t, pl, hard=True), plates=True, direction=0.,
                         sep=True)
                if len(drawn) > n0:
                    break
        rl = np.random.default_rng([self.seed, i, 54])
        if LOW and not text_free and not self.separators and rl.random() < LOW:
            size = max(8, int(round(rl.uniform(*LOW_SIZE) * H / GH * 1.25)))
            lang, delta = str(rl.choice(['zh', 'en', 'ja'])), float(rl.uniform(*LOW_DELTA))

            def faint(t, _):
                a = low_line(rl, plate, lang, size, delta)
                if a is not None:
                    t[:] = a
            draw(faint, direction=0.)
        if not text_free and rng.random() < SCENE_GRAPHIC:
            # graphics of the scene, half with a word: the word is text, the icon a mark
            for _ in range(int(rng.integers(1, 3))):
                s, h = strip(band, rng.uniform(0, H))
                draw(in_strip(s, lambda ts, ms, ps, h=h, s=s: _scene_graphic(rng, W, h, plate[s], ts, ms, ps),
                              plates=True), mark=True, plates=True, scene=True)
        if not text_free and rng.random() < SCENE_TEXT:  # text of the scene
            # its level words without a board go to the free map: text like the rest, so the same map; one draw per
            # board, so draw() keeps boards apart
            for _ in range(int(rng.integers(1, 3))):
                draw(lambda t, _, pl: F.scene_text(rng, W, H, plate, t, np.zeros((H, W), np.float32), t, n=1,
                                                   board_alpha=pl, editor=True), plates=True, scene=True)
        if not text_free and rng.random() < TILTED:  # tilted text: each line its own drawing, at its own angle
            for _ in range(int(rng.integers(1, 4))):
                s, h = strip(band, rng.uniform(0, H))
                shown = []  # sized and placed by a band of the picture, cut only by its edge (owner 12-04)
                draw(lambda t, _, s=s, h=h, shown=shown: distract(
                    rng, W, H, plate, t, tilted=True, lines=1, tilt_alpha=np.zeros_like(t), vert_alpha=np.zeros_like(t),
                    shown=shown, band=(s.start, h)), shown=shown)
        if not text_free and rng.random() < CLOSE:  # separate pieces of text just past the unit rule's gaps
            draw(lambda t, _: _close_layout(rng, W, H, plate, t), direction=0.)
        bank = bool(self._bank('sub'))
        if recipe == 'subtitle' and bank and rng.random() < F.BANK_SUB:
            # (a portrait picture took the short captions alone until 12-08: a 9:16 video's ordinary subtitles
            # were not drawn, and the real frames' were missed; half of them now)
            which = 'short' if H > W and rng.random() < .5 else 'sub'
            draw(lambda t, _, pl: self._paste_bank(rng, which, plate, t, W, H, pl), plates=True, direction=0.)
        elif recipe == 'subtitle':
            for _ in range(int(rng.choice([1, 1, 2]))):
                if wide:
                    y0 = H - band - rng.uniform(0, .06) * H if rng.random() < .85 else rng.uniform(0, .1) * H
                else:
                    y0 = rng.uniform(.3, 1.) * (H - band)
                lines(*strip(band, y0))
        elif recipe == 'title':
            u = rng.random()
            opening, roll = bool(self._bank('opening')), bool(self._bank('roll'))
            if bank and roll and u < .75:
                k = 'title' if u < .25 else 'roll' if u < .45 else 'opening' if u < .6 else 'lower'
                draw(lambda t, _, pl: self._paste_bank(rng, k, plate, t, W, H, pl), plates=True, direction=0.)
            elif bank and u < .75:
                k = 'title' if u < (.35 if opening else .5) else 'opening' if opening and u < .6 else 'lower'
                draw(lambda t, _, pl: self._paste_bank(rng, k, plate, t, W, H, pl), plates=True, direction=0.)
            elif u < (.9 if roll else .875) or not bank and u < .5:
                lines(*strip(band * rng.uniform(1., 2.2), rng.uniform(0, H)))
            else:
                draw(lambda t, _: F.overlay_title(rng, W, H, plate, t, np.zeros((H, W), np.float32)))
        elif recipe in ('time', 'card', 'deco'):
            # these kinds' plates are lines beside, under or between the text and frames around it (overlay_bank.py):
            # 'no' like any plate (owner 12-06); sep puts them in the separator map (evaluate2: lines protected)
            draw(lambda t, _, pl: self._paste_bank(rng, recipe, plate, t, W, H, pl), plates=True,
                 direction=0. if recipe == 'time' else 90., sep=True)
        elif recipe == 'logo' and self._bank('mark') and rng.random() < .6:
            corner_mark(rng)
        elif recipe == 'vertical' and bank and not self.separators and \
                rng.random() < VERT_BANK / (1 - VERT_CARD - VERT_DECO):
            draw(lambda t, _, pl: self._paste_bank(rng, 'vert', plate, t, W, H, pl), plates=True, direction=90.)
        elif recipe == 'logo':
            for _ in range(1 if rng.random() < .8 else 2):
                s, h, w = corner_strip(rng)
                draw(in_strip(s, lambda ts, ms, ps, h=h, s=s, w=w: logo(rng, w, h, plate[s], ts, ms, plate_alpha=ps),
                              plates=True), mark=True, plates=True, direction=0.)
            if rng.random() < .4:  # a level notice or clock near the top corners
                s, h = strip(band, 0)
                draw(in_strip(s, lambda ts, ms: distract(rng, W, h, plate[s], ts, tilted=False)), direction=0.,
                     out=True)
        elif recipe == 'vertical':
            draw(lambda t, _, pl: _vertical(rng, W, H, plate, t, pl, force=self.separators), plates=True,
                 direction=90., sep=True)
        elif recipe == 'rules':
            # the separator part's pictures are for counting lines: none of the kinds whose marks are text
            lk = str(rng.choice(LINE_KINDS)) if self.separators else None
            draw(lambda t, _, pl: _level_rules(rng, W, H, plate, t, pl, kind=lk), plates=True, direction=0., sep=True)
        # A channel's corner logo beside the picture's other text, as videos carry one over their subtitles and
        # titles (owner 12-06: the logo recipe alone gave the graphics output too few logos). From a random stream
        # of its own, drawn last: the rest of the picture is as it was without it.
        rs = np.random.default_rng([self.seed, i, 61])  # the small captions: draws of their own
        if not text_free and not self.separators and self._bank('vert') and rs.random() < SIDE:
            n = int(rs.choice([1, 2, 3, 4]))
            if rs.random() < SIDE_PAIR:
                n = 0
                per = W / E.net_size(H, W)[1]  # native pixels a network pixel
                size, turn = float(rs.uniform(*SIDE_SIZE)), 0 if rs.random() < .5 else int(rs.choice([1, 3]))

                def pair(t, _, pl):
                    self._paste_bank(rs, 'vert', plate, t, W, H, pl, small=(float(rs.uniform(*SIDE_BIG)), None, 0))
                    ys, xs = np.flatnonzero(t.max(1) > .5), np.flatnonzero(t.max(0) > .5)
                    if not len(xs):
                        return
                    away, right = rs.uniform(*SIDE_GAP) * size * per, rs.random() < .5
                    at = (xs[-1] + 1 + away if right else xs[0] - away, float(rs.uniform(ys[0], ys[-1])))
                    self._paste_bank(rs, 'credit' if turn else 'vert', plate, t, W, H, pl,
                                     small=(size, at, turn, 1 if right else -1))

                draw(pair, plates=True, direction=90.)
            row = n > 1 and rs.random() < .6
            y, x, gap = rs.uniform(.2, .8) * H, rs.uniform(.1, .4) * W, rs.uniform(.12, .2) * W
            for j in range(n):
                turn = 0 if rs.random() < SIDE_VERT else int(rs.choice([1, 3]))
                how = (float(rs.uniform(*SIDE_SIZE)), (x + j * gap, y) if row else None, turn)
                if row and x + j * gap > .94 * W:
                    break
                k = 'credit' if turn else 'vert'
                draw(lambda t, _, pl, how=how, k=k: self._paste_bank(rs, k, plate, t, W, H, pl, small=how),
                     plates=True, direction=90.)
        rk = np.random.default_rng([self.seed, i, 56])
        if not text_free and recipe != 'logo' and rk.random() < LOGO_EXTRA:
            if self._bank('mark') and rk.random() < .8:
                corner_mark(rk)
            else:
                s, h, w = corner_strip(rk)
                draw(in_strip(s, lambda ts, ms, ps, h=h, s=s, w=w: logo(rk, w, h, plate[s], ts, ms, plate_alpha=ps),
                              plates=True), mark=True, plates=True, direction=0.)
        look = None
        if looks:
            base = plate.copy()
            hud = np.zeros((H, W), bool)  # the HUD frame's pixels: laid on the screen, unlike the other look-alikes
            for f in looks:
                prev = plate.copy() if f is F.hud_frame else None
                f(rng, W, H, plate)
                if prev is not None:
                    hud |= np.abs(plate - prev).max(2) >= HUD_MOVED
            keep = cv2.resize(clear.astype(np.float32), (W, H), interpolation=cv2.INTER_LINEAR)[..., None]
            plate[:] = base * keep + plate * (1 - keep)
            look = hud & (np.abs(plate - base).max(2) >= HUD_MOVED)
        return self._finish2(rng, plate, drawn, kind, W, H, look)

    def _finish2(self, rng, plate, drawn, kind, W, H, look=None):
        """Elements of every drawing, measured on the picture as finally drawn, then blur, noise and JPEG. The
        geometry (elements, heights, reach, gaps, units) is read on the true-shape grid (_geo, audit 3 D0), the size
        and contrast of the label table at the network's picture, where the network reads them."""
        r = max(1, round(W / 960))
        final = float(rng.uniform(.3, .8)) if rng.random() < .3 else 0.
        Gw, Gh, s = _geo(W, H)
        GH, GW = E.net_size(H, W)
        fx, fy = GW / W / s, GH / H / s  # true-shape grid pixels to network pixels, per axis (each at most 1)

        def net_h(h, direction):
            """A glyph height on the true-shape grid in network pixels: scaled as the network scales the picture
            across the line."""
            t = math.radians(direction)
            return h * math.hypot(fx * math.sin(t), fy * math.cos(t))

        def foot(e):
            """The full-size pixels an element holds: its footprint on the true-shape grid, widened by r."""
            f = cv2.resize((e['geo'] > 0).astype(np.uint8), (W, H), interpolation=cv2.INTER_NEAREST)
            bx, by, bw, bh = cv2.boundingRect(f)
            b = np.s_[max(0, by - r):min(H, by + bh + r), max(0, bx - r):min(W, bx + bw + r)]
            return b, cv2.dilate(f[b], np.ones((2 * r + 1, 2 * r + 1), np.uint8)) > 0

        rc = max(1, round(W / 1920))  # contrast is read on the picture at its own size (elements.contrast)
        gy = np.minimum(((np.arange(H) + .5) * Gh / H).astype(int), Gh - 1)
        gx = np.minimum(((np.arange(W) + .5) * Gw / W).astype(int), Gw - 1)

        def reads(piece, alpha, change=None):
            """An element's contrast. piece: its part of the true-shape grid; alpha: the full-size alpha it is a
            part of; change: how far its drawing moved the picture (full size), or None for what covers its own
            background, read against a ring around it."""
            near = cv2.dilate((piece > 0).astype(np.uint8), np.ones((3, 3), np.uint8))
            x, y, w, h = cv2.boundingRect(near)
            pad = 0 if change is not None else 8 * rc
            y0, y1 = (int(v) for v in np.searchsorted(gy, [y, y + h]))
            x0, x1 = (int(v) for v in np.searchsorted(gx, [x, x + w]))
            sl = np.s_[max(0, y0 - pad):min(H, y1 + pad), max(0, x0 - pad):min(W, x1 + pad)]
            own = np.where(near[gy[sl[0]]][:, gx[sl[1]]] > 0, alpha[sl], 0)
            if change is None:
                return E.ring_contrast(own, plate[sl], rc)
            return E.level(change[sl], E.footprint(own), rc)

        els = []  # dict(verdict, full-size alpha, grid and net alpha, direction, h (grid), hn (net), contrast, ...)
        fulls = []  # every drawing's visible alpha, with the drawing's index and its role
        changes = []  # how far each drawing moved the picture, full size
        for d, dr in enumerate(drawn):
            box, crop = dr['box'], dr['crop']
            change = np.zeros((H, W), np.float32)  # how far the drawing moved the picture
            change[box] = np.abs(plate[box] - crop).max(2)
            changes.append(change)
            hint = dr.get('direction')
            for full, role in ((dr['t'], 'text'), (dr['mk'], 'mark'), (dr['pl'], 'plate')):
                if full is None or full.max() <= 0:
                    continue
                seen = np.zeros((H, W), np.float32)
                seen[box] = visible(full[box], plate[box], crop, r)
                # a mark is judged on its drawn shape, icon by icon; what shows of it is its stroke (a white icon on
                # a white page shows only where it covers a doodle's lines: measured bit by bit, those bits read as
                # icons of their own against the lines, 'yes' on the doodle; owner 12-04, item 475)
                g_drawn, drawn_full = (E.area_mean(full, Gw, Gh), full) if role == 'mark' else (None, None)
                full = seen
                fulls.append((full, d, role))
                g_full = E.area_mean(full, Gw, Gh)
                shape = g_full if g_drawn is None else g_drawn
                # the drawer's direction where it has one (audit 4 F4: a search window around it chained from the
                # drawing to its elements drifted 26-36 degrees), else read from the ink
                whole = E.measure(shape, direction=hint)
                plate_g = E.area_mean(dr['pl'], Gw, Gh) if role == 'text' and dr['pl'] is not None else None
                # a mark's icons each on their own (a heart and a car before a word are two icons, audit 4 D6)
                for a in E.split(shape, hint if hint is not None else whole and whole[0],
                                 E.ACROSS if role == 'mark' else E.ALONG):
                    m = E.measure(a, direction=hint, near=whole[0] if whole else None)
                    if m is None:  # too thin to measure alone: the leftover rule below decides its pixels
                        continue
                    shape_a = a
                    if g_drawn is not None:  # the icon's stroke: what shows of it, where it is drawn
                        a = np.where(cv2.dilate((a > 0).astype(np.uint8), np.ones((3, 3), np.uint8)) > 0, g_full,
                                     0).astype(np.float32)
                        if a.max() <= 0:
                            continue
                    a_net = E.area_mean(a)
                    # what covers its own background (text on its drawing's plate, a mark) is measured against a
                    # ring around it, as real frames are (owner 12-04, audit 4 D7)
                    ink = a >= E.INK
                    on_plate = plate_g is not None and ink.any() and float(np.mean(plate_g[ink] >= .1)) >= .5
                    c = reads(shape_a, drawn_full) if role == 'mark' else reads(a, full, None if on_plate else change)
                    hn = net_h(m[1], m[0])
                    block = whole and net_h(whole[1], whole[0])
                    size = block if block and abs(hn - block) <= BLOCK else hn  # one block, one verdict (D4)
                    els.append(dict(geo=a, net=a_net, full=full, direction=m[0], h=m[1], hn=hn, c=c, role=role,
                                    drawing=d, why='',  # a mark's verdict: by the rules below
                                    verdict=E.verdict(size, c, block) if role == 'text' else 'ignore'))
        # A piece of a line the picture's edge cut, too little of it inside to read, is 'ignore' (owner 12-04).
        for e in els:
            if drawn[e['drawing']].get('piece') and e['role'] == 'text' and e['verdict'] == 'yes':
                e['verdict'], e['why'] = 'ignore', 'edge'
        # A text element that is nothing but straight bars (a typed dash or bar standing alone: '—', '｜', '-', '=')
        # has the pixels of a drawn line, and a drawn line is 'no': it is 'ignore' (owner 12-06). A dash inside a
        # word is part of the word's element and stays text.
        for e in els:
            if e['role'] == 'text' and e['verdict'] == 'yes' and _bars(e['geo'] >= E.INK):
                # ... on the native ink too: small glyphs in an outline run together at the grid's size, and a
                # clear column of six characters 13 pixels wide was a 'bar' (round c24's audit)
                near = cv2.dilate((e['geo'] > 0).astype(np.uint8), np.ones((3, 3), np.uint8))
                own = (e['full'] >= .5) & (cv2.resize(near, (W, H), interpolation=cv2.INTER_NEAREST) > 0)
                if own.any() and not _bars(own):
                    continue
                e['verdict'], e['why'] = 'ignore', 'line'
        # Marks and plates (owner 12-06; the constants above). A mark within NEAR glyph heights of a 'yes' text
        # element of its own drawing (audit 3 S8), in its line (across the line the mark and the text block overlap by
        # at least half of the shorter of the two) and no larger than ICON heights each way is a stroke of that text:
        # its verdict by its own contrast, its pixels part of the text's element and unit. Every other mark is
        # a lone mark, an element and a unit of its own ('yes' or 'ignore' by its size and contrast, below): in the
        # line but larger ('size'), alone, or above or below its text, an icon over a name ('alone').
        # Everything in a drawing's plate map is 'no': a box, bar or card behind text, a frame
        # around it, and a line beside, under or between text (a drawing with sep; owner 12-06: lines are graphics,
        # the text mask is letters only).
        texts = [e for e in els if e['role'] == 'text' and e['verdict'] == 'yes']

        def lone(e, why):  # a mark no text line took: its verdict by the size rule, after the loop
            e['verdict'], e['why'], e['lone'] = 'ignore', why, False
            loose.append(e)

        loose = []
        for e in els:
            if e['role'] == 'mark':
                near = [t for t in texts if t['drawing'] == e['drawing'] and _gap(e['geo'], t['geo']) <= NEAR * t['h']]
                if not near:
                    lone(e, 'alone')
                    continue
            else:
                if e['role'] == 'plate':
                    e['verdict'], e['why'] = 'no', 'plate'
                continue
            # the icon rule (D6): in its text's line and no larger than ICON heights each way
            t, _ = _past(e['geo'] >= E.INK, near)
            _, mv = _uv(e['geo'] >= E.INK, t['direction'])
            _, bv = _uv(np.any([o['geo'] >= E.INK for o in near], 0), t['direction'])
            if min(mv.max(), bv.max()) - max(mv.min(), bv.min()) + 1 < .5 * min(np.ptp(mv), np.ptp(bv)) + .5:
                lone(e, 'alone')
            elif max(_extents(e['geo'] >= E.INK, t['direction'])) <= ICON * max(o['h'] for o in near):
                e['h'], e['hn'], e['direction'] = t['h'], t['hn'], t['direction']
                e['verdict'], e['why'] = E.verdict(t['hn'], e['c']), ''
                e['join'] = t
            else:
                lone(e, 'size')
        # the lone marks of each drawing together, network pixels across, as a glyph of that height (an icon that
        # joined its text line does not count); under it or faint 'ignore', never 'no'
        for d in sorted({e['drawing'] for e in loose}):
            mine = [e for e in loose if e['drawing'] == d]
            ys, xs = np.nonzero(np.any([e['geo'] >= E.INK for e in mine], 0))
            least = LONE_MIN if drawn[d].get('lettered') else WORDLESS_MIN
            wide = len(ys) and max((np.ptp(xs) + 1) * GW / Gw, (np.ptp(ys) + 1) * GH / Gh) >= least
            for e in mine:
                e['lone'] = bool(wide and e['c'] >= E.YES_C)
                e['verdict'] = 'yes' if e['lone'] else 'ignore'
        # Leftovers (audit 3 S2): ink of a text or mark map that no element holds (a stroke-only glyph like 二
        # alone, a stroke too thin or faint to reach INK) joins the nearest 'yes' text of its own drawing by the
        # reach rule: 'yes' with its contrast, else 'ignore' (never 'no' inside text); the rest is decided below.
        # A plate claims nothing: text ink too thin to be an element is still text where it lies on its plate
        # (review 12-06: a thin stroke under a caption was 'yes' alone and 'no' on a box). A mark's leftover joins
        # text only when its drawing has a mark that joined and none that did not: a thin part of a drawing is not a
        # stroke of the text, and a mark too thin to be an element is not in a line (review 12-06).
        feet = [foot(e) for e in els]
        claimed = np.zeros((H, W), bool)
        for e, (b, f) in zip(els, feet):
            if e['role'] != 'plate':
                claimed[b] |= f
        apart = {e['drawing'] for e in els if e['role'] == 'mark' and 'join' not in e}
        inline = {e['drawing'] for e in els if e['role'] == 'mark' and 'join' in e}
        for full, d, role in fulls:
            mine = [t for t in texts if t['drawing'] == d]
            left = (full > .02) & ~claimed
            if not mine or not left.any() or role == 'plate' or role == 'mark' and (d in apart or d not in inline):
                continue
            g = E.area_mean(np.where(left, full, 0), Gw, Gh)
            n, comp = cv2.connectedComponents((g > 0).astype(np.uint8), connectivity=8)
            for k in range(1, n):
                piece = comp == k
                near = [t for t in mine if _gap(piece, t['geo']) <= NEAR * t['h']]
                if not near:
                    continue
                t, past = _past(piece, near)
                if past > NEAR * max(o['h'] for o in near):
                    continue
                pg = np.where(piece, g, 0).astype(np.float32)
                pn = E.area_mean(pg)
                c = reads(pg, full, None if role == 'mark' else changes[d])
                e = dict(geo=pg, net=pn, full=full, direction=t['direction'], h=t['h'], hn=t['hn'], c=c, role=role,
                         drawing=d, why='leftover', join=t, verdict='yes' if c >= E.NO_C else 'ignore')
                els.append(e)
                feet.append(foot(e))
                claimed[feet[-1][0]] |= feet[-1][1]
        yes = [e for e in els if e['verdict'] == 'yes' and (e['role'] == 'text' or e.get('lone')) and 'join' not in e]
        for k, e in enumerate(yes):
            e['index'] = k
        joined = [e for e in els if e['verdict'] == 'yes' and 'join' in e]
        for e in joined:
            e['index'] = e['join']['index']
        # each text element with the marks and leftovers joined to it, one element for the units; a joined piece
        # unites the text of its drawing it lies within NEAR glyph heights of (audit 3 S3)
        nets = [e['geo'] for e in yes]
        groups = []
        for e in joined:
            nets[e['index']] = np.maximum(nets[e['index']], e['geo'])
            groups.append([e['index']] + [u['index'] for u in yes if u is not e['join'] and u['drawing'] == e['drawing']
                                          and _gap(e['geo'] > 0, u['geo']) <= NEAR * u['h']])
        # the lone marks of one drawing are one unit (a logo of several pieces)
        for d in sorted({e['drawing'] for e in yes if e.get('lone')}):
            groups.append([e['index'] for e in yes if e.get('lone') and e['drawing'] == d])
        # (a lone mark bridges as text LONE_H network pixels high does: by its own height a logo took the lines
        # around it into its unit)
        parts = [(n, e['direction'], min(e['h'], LONE_H * Gh / GH) if e.get('lone') else e['h'])
                 for n, e in zip(nets, yes)]
        ids, area_g = E.units(parts, groups, shape=(Gh, Gw))
        area = E.area_to_net(area_g)
        yes = yes + joined
        # Full-size maps: each element's own pixels, cut from its drawing's map by its footprint.
        stroke = np.zeros((H, W), np.float32)
        element = np.zeros((H, W), np.int16)
        ignore = np.zeros((H, W), np.float32)
        icon = np.zeros((H, W), bool)  # the lone marks left 'ignore', and the deep fill of those kept
        for e, (b, f) in zip(els, feet):
            a = np.where(f, e['full'][b], 0)
            if e['verdict'] == 'yes' and e['role'] == 'mark':
                # a solid mark's deep fill is 'ignore' (MARK_RIM above); its rim and what borders a hole stay
                # (the distance in network pixels each way: the width is brought to the height's scale first, so
                # a picture of another shape than the network's keeps the same rim, Gemini's fourth review)
                solid = (a >= .5).astype(np.uint8)
                wide = max(1, int(round(solid.shape[1] * (GW / W) / (GH / H))))
                even = wide == solid.shape[1]
                if not even:
                    solid = cv2.resize(solid, (wide, solid.shape[0]), interpolation=cv2.INTER_NEAREST)
                deep = cv2.distanceTransform(np.pad(solid, 1), cv2.DIST_L2, 3)[1:-1, 1:-1] > MARK_RIM * H / GH
                if not even:
                    deep = cv2.resize(deep.astype(np.uint8), a.shape[::-1], interpolation=cv2.INTER_NEAREST) > 0
                ignore[b] = np.maximum(ignore[b], deep.astype(np.float32))
                icon[b] |= deep  # counted with the ignored marks, not as ignored text (evaluate2's ignore share)
                a = np.where(deep, 0, a)
            if e['verdict'] == 'yes':
                own = a > stroke[b]
                stroke[b][own] = a[own]
                element[b][own & (a > 0)] = e['index'] + 1
            elif e['verdict'] == 'ignore':
                ignore[b] = np.maximum(ignore[b], (a > .02).astype(np.float32))
            if e['role'] == 'mark' and e['verdict'] == 'ignore' and 'join' not in e:
                icon[b] |= a > .02
        # Drawn pixels no element holds and no text took (strokes too faint or thin to read, apart from any text)
        # are 'ignore': never 'no', like the weak pixels inside a real box. But a drawing whose elements are all
        # 'no' stays 'no' everywhere, and so does every pixel of a plate, frame or line (owner 12-06: not text).
        for full, d, role in fulls:
            # (a plate's own 'no' does not count: thin text or a thin mark on a box is not 'no', review 12-06)
            mine = [e['verdict'] for e in els if e['drawing'] == d and e['role'] != 'plate']
            if mine and all(v == 'no' for v in mine) or role == 'plate':
                continue
            ignore[(full > .02) & ~claimed] = 1
        # The second output's labels: the lines, frames and decorations beside text (owner 12-06, 12-07). 'yes':
        # the pixels of a plate map that carry no letters (a frame or line of a text drawing, a separator, a
        # decoration), wherever the drawing moved the picture by YES_C levels or more. 'ignore': a drawn pixel that
        # moved it less (a faint or see-through part, a soft edge); letters and marks wherever they lie (the text
        # output owns them); a HUD frame (laid on the screen as a graphic is, but no line of text). 'no': a piece of
        # a plate map that carries letters or, without letters, the mark (a box, bar, card or board behind text, a
        # logo's pill: the background of text is not protected, owner 12-07), the background's own content and
        # the look-alikes that are part of the picture (full_synth's corner dots and scene lines: sparks, wires),
        # on every kind of background.
        gfx = np.zeros((H, W), np.float32)  # the lines, frames and decorations
        gig = np.zeros((H, W), bool)  # their 'ignore', and the letters' and marks'
        typed = np.zeros((H, W), bool)  # every drawing's letters and marks
        for dr in drawn:
            b = dr['box']
            # (5 wide, as on a plate: at the network's size a thin letter is still 'yes' for text where half the
            # pixel is graphic)
            # From LETTER of a letter's opacity: the faint surround of a glow or soft shadow is asked and 'no'
            # (Gemini's review 12-07: from .02 a blurred title's whole halo was 'ignore', and a graphics output
            # that fired on halos or bridged from a title to the line beside it cost nothing).
            typed[b] |= cv2.dilate((dr['t'][b] > LETTER).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
            moved = np.abs(plate[b] - dr['crop']).max(2)
            if dr['pl'] is not None:
                # The plate's own change is read beside its letters and marks: under them the picture moved by
                # their ink, not the plate's (audit 12-06: the letters on a see-through plate came out as
                # letter-shaped 'yes'). Their own pixels are 'ignore': the text output owns letters, on a plate
                # as off one (fourth audit: asked 'yes' on a plate and 'ignore' off it, the trained net left
                # every plate's letters out).
                on = dr['pl'][b] > .02
                ink = dr['t'][b] > .02
                if dr['mk'] is not None:
                    ink = ink | (dr['mk'][b] > .02)
                ink = cv2.dilate(ink.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
                # The background of text is not protected (owner 12-07: a large flat area pinned to the screen is
                # not wanted; separators, logos and decorations are): a piece of the plate map that letters are
                # drawn on is 'no', however clearly it shows. The pieces without letters on them (a line beside,
                # under or between text, the lines of a frame, a bar) are the graphics.
                # A logo without a word on a pill or badge of its own: the piece under the mark is its background
                # and 'no' as well (owner 12-07, after Gemini's review: it was 'yes' in 3.5% of the pictures, and
                # the trained net traced plates' rims and small buttons).
                back = np.zeros(on.shape, bool)
                letters = dr['t'][b] > .02
                if not letters.any() and dr['mk'] is not None:
                    letters = dr['mk'][b] > .02
                if letters.any():
                    n, lab = cv2.connectedComponents(on.astype(np.uint8), connectivity=8)
                    carried = np.bincount(lab[letters], minlength=n)
                    behind = carried >= BACK * letters.sum()
                    # A piece that a whole letter is drawn on is a background too, however little of the drawing's
                    # ink that is (Gemini's review 12-07: the box of a short line beside a long one, under BACK of
                    # the letters, would be 'yes'; none in 400 pictures of the bank then). A whole letter: a piece
                    # of the ink, four fifths of it on the plate piece, not under half as thick as the middle one
                    # (the lesser side of its box, a glyph's height whether the letters stand apart or an outline
                    # or glow joins a word into one piece: audit 12-07, by area a joined word made a lone letter
                    # small); a line that a descender or a full stop touches carries no such letter.
                    gn, glab, gst, _ = cv2.connectedComponentsWithStats(letters.astype(np.uint8), connectivity=8)
                    gsize = gst[1:, cv2.CC_STAT_AREA]
                    thick = np.minimum(gst[1:, cv2.CC_STAT_WIDTH], gst[1:, cv2.CC_STAT_HEIGHT])
                    pair = np.bincount(glab[letters] * n + lab[letters], minlength=gn * n).reshape(gn, n)[1:]
                    behind |= ((pair >= .8 * gsize[:, None]) & (thick[:, None] >= .5 * np.median(thick))).any(0)
                    # and the tile under a mark of the drawing (an icon on a tile of its own beside the text)
                    if dr['mk'] is not None and (dr['mk'][b] > .02).any():
                        mark = dr['mk'][b] > .02
                        behind |= np.bincount(lab[mark], minlength=n) >= .5 * mark.sum()
                    back = behind[lab] & on
                shows = on & ~back & ~ink & (moved >= SHOWS_C)
                if shows.any():  # a piece hardly seen is 'ignore', as hardly seen text is (owner 12-08)
                    pieces = (on & ~back & ~ink).astype(np.uint8)
                    n, lab, st, _ = cv2.connectedComponentsWithStats(pieces, connectivity=8)
                    for k in range(1, n):
                        x, y, w, h = (int(v) for v in st[k, :4])
                        box = np.s_[y:y + h, x:x + w]
                        piece = lab[box] == k
                        if (piece & shows[box]).any() and np.percentile(moved[box][piece], 85) < FAINT_C:
                            shows[box] &= ~piece
                gfx[b][shows] = 1.
                gig[b] |= on & ~back
                # what a frame encloses is 'ignore': the eye reads frame and inside as one box, and the first
                # trained net filled it (audit 12-06); the frame's own lines are 'yes'
                # A side the picture's edge cut off still closes the box, where the plate itself (not just its
                # text) runs off the picture; but a lone rule and the edges are not a box (fifth audit).
                # The frame is the plate map without the backgrounds of text (Gemini's third review: with them a
                # box near two edges of the picture, or two pills a few pixels apart, closed and went 'ignore').
                frame = on & ~back
                if frame.any():
                    whole = dr['pl'] > .02
                    whole[b] &= ~back
                    walls = (whole[0].any(), whole[-1].any(), whole[:, 0].any(), whole[:, -1].any())
                    inside = _enclosed(frame, walls)
                    if any(walls) and inside.sum() > WALLED * H * W:
                        inside = _enclosed(frame)
                    gig[b] |= inside
                    # a frame as large as the picture is 'ignore' (FRAME_SPAN above)
                    ax0, ay0, ax1, ay1 = getattr(self, 'active', (0, 0, W, H))
                    n, lab, st, _ = cv2.connectedComponentsWithStats(frame.astype(np.uint8), connectivity=8)
                    big = (st[:, cv2.CC_STAT_WIDTH] > FRAME_SPAN * (ax1 - ax0)) & \
                        (st[:, cv2.CC_STAT_HEIGHT] > FRAME_SPAN * (ay1 - ay0))
                    if inside.sum() > WALLED * (ax1 - ax0) * (ay1 - ay0):
                        edge = cv2.dilate(inside.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
                        big |= np.bincount(lab[edge & frame], minlength=n) > 0
                    big[0] = False
                    gfx[b][big[lab]] = 0.
            if dr['mk'] is not None:  # a mark is the text output's: a stroke of its line, or a sign of its own
                typed[b] |= cv2.dilate((dr['mk'][b] > .02).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
        # Letters and marks are the text output's wherever they lie: on another drawing's plate or across its line
        # they are 'ignore' (fifth audit: a credit line across a graphic was 'yes').
        gfx[typed] = 0.
        gig |= typed
        if look is not None:
            gig |= look
        gig &= gfx == 0  # the rest, on a drawn ground as on any other, stays 'no'
        if final:
            plate = cv2.GaussianBlur(plate, (0, 0), final)
            stroke = cv2.GaussianBlur(stroke, (0, 0), final)
            gfx = cv2.GaussianBlur(gfx, (0, 0), final)
        if rng.random() < .3:
            noise = np.empty(plate.shape, np.float32)
            cv2.setRNGSeed(int(rng.integers(1 << 30)))
            cv2.randn(noise, 0, float(rng.uniform(.5, 3.)))
            plate = plate + noise
        rgb = np.clip(plate, 0, 255).astype(np.uint8)
        if rng.random() < .45:
            ok, buf = cv2.imencode('.jpg', rgb[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(45, 96))])
            rgb = cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1]
        # stroke ink both 'yes' and 'ignore' (overlapping drawings) is asked: the 'yes' wins
        ignore = (ignore > 0) & (stroke < .02)
        stroke_net = np.rint(E.to_net(stroke) * 255).astype(np.uint8)
        # a network pixel is ignored where any of its window is, but not where it holds stroke ink: text on an
        # ignored board or pill is asked (audit 4 F3: 96% of item 166's text was never trained)
        asked = stroke_net > 5
        ignore_net = (E.to_net(ignore.astype(np.float32)) > 0) & ~asked
        # strokes the final blur or faint ink put past every unit's area take the nearest unit's (audit 4 F7)
        area = _claim(area, stroke_net >= E.CUT)
        in_unit = E.cell_targets(area, ignore_net)
        # The same at the network's size, for evaluate2.py: each 'yes' element's ink, the stroke target, ignore. Where
        # elements overlap the larger alpha holds the pixel, as in the full-size map.
        element_net = np.zeros((GH, GW), np.int16)
        best = np.zeros((GH, GW), np.float32)
        for e in yes:
            own = (e['net'] >= E.INK) & (e['net'] > best)
            element_net[own] = e['index'] + 1
            best[own] = e['net'][own]
        # the lone marks' ink (for a scorer that reads the letters apart), and the cells of the
        # units without letters: 1 there, 0 in a unit with letters, 255 off the units and where in_unit is ignored
        lone_net = np.isin(element_net, [e['index'] + 1 for e in yes if e.get('lone')])
        # (audit 12-07: a unit a lone mark only partly falls in is no element's own; the cells holding lone ink name it)
        cell_unit = E._cells(area)[0]
        # A lone mark that holds letters (a pasted wordmark's badge) counts as letters.
        bare = [e for e in yes if e.get('lone') and not drawn[e['drawing']].get('lettered')]
        CH, CW = GH // E.CELL, GW // E.CELL
        lone_cells = np.isin(element_net, [e['index'] + 1 for e in bare]).reshape(CH, E.CELL, CW, E.CELL).any((1, 3))
        wordless = {ids[e['index']] for e in bare} | set(np.unique(cell_unit[lone_cells]).tolist())
        mine = {e['index'] for e in bare}
        # (and a unit that letters reach, by their element's own unit or by a cell of their ink, is not wordless)
        letter_cells = ((element_net > 0) & ~np.isin(element_net, [k + 1 for k in mine])
                        ).reshape(CH, E.CELL, CW, E.CELL).any((1, 3))
        wordless -= {ids[e['index']] for e in yes if e['index'] not in mine}
        wordless -= set(np.unique(cell_unit[letter_cells]).tolist())
        wordless_unit = np.full(in_unit.shape, 255, np.uint8)
        wordless_unit[in_unit == 1] = np.isin(cell_unit[in_unit == 1], sorted(wordless - {0}))
        element_net, element = _one_unit_each(element_net, element, area)
        # the separator lines' own pixels (drawings with sep: their plates), for evaluate2's separator recall, blurred
        # as the stroke is (audit 12-05: a line's blurred fringe counted as glyph pixels)
        sep = np.zeros((H, W), np.float32)
        for dr in drawn:
            if dr.get('sep') and dr['pl'] is not None:
                np.maximum(sep, dr['pl'], out=sep)
        if final:
            sep = cv2.GaussianBlur(sep, (0, 0), final)
        # the graphics labels at the network's size: 'yes' where at least half of the pixel is a graphic, 'ignore'
        # where less of it is or where an 'ignore' pixel lies
        deco_net, deco_ignore = _graphic_net(gfx, gig)
        # each thing has one owner at the network's size too: where the stroke output is 'yes' the lines are
        # 'ignore' (a line of another drawing under a soft glow of letters; Gemini's third review)
        deco_ignore |= (stroke_net >= E.CUT) & (deco_net > 0)
        deco_net[stroke_net >= E.CUT] = 0
        # the stats' heights in network pixels (the label table's), their boxes on the network's picture
        stats = [(e['verdict'], round(e['hn'], 1), round(e['c'], 1), ids[e['index']] if e['verdict'] == 'yes' else 0,
                  'scene' if e['role'] == 'text' and drawn[e['drawing']]['scene'] else e['role'], round(e['direction']),
                  e['why'], _box(e['net'])) for e in els]
        # each unit's drawing (one each: the label gate's keep-away), the one whose text holds most of its area (an
        # element the unit rule cut in pieces gives units no element's id names): evaluate2.py tells a merge of two
        # drawings, whose text can stand at two depths, from one within a drawing (owner 12-04)
        unit_drawing = [-1] * int(area_g.max())
        for u in range(1, int(area_g.max()) + 1):
            mine = area_g == u
            cover = [float(n[mine].sum()) for n in nets]
            if max(cover, default=0.) > 0:
                unit_drawing[u - 1] = yes[int(np.argmax(cover))]['drawing']
        return dict(unit_drawing=unit_drawing, rgb=np.ascontiguousarray(rgb),
                    stroke=np.rint(stroke * 255).astype(np.uint8),
                    ignore=ignore.astype(np.uint8), element=element, in_unit=in_unit, area=area,
                    kind=kind, stats=stats, element_net=element_net,
                    stroke_net=stroke_net, ignore_net=ignore_net.astype(np.uint8),
                    sep_net=np.rint(E.to_net(sep) * 255).astype(np.uint8),
                    icon_net=((E.to_net((icon & (stroke < .02)).astype(np.float32)) > 0) & ~asked).astype(np.uint8),
                    deco_net=deco_net, deco_ignore=deco_ignore.astype(np.uint8),
                    lone_net=lone_net.astype(np.uint8), wordless=wordless_unit,
                    plate_net=np.zeros((GH, GW), np.uint8))  # no plate is ignored any more (kept for the tier's shape)


READOUTS = {'en': ['HP', 'MP', 'SP', 'ATK', 'DEF', 'LV', 'EXP', 'GOLD', 'AMMO', 'SPD', 'STR', 'INT'],
            'zh': ['生命', '法力', '攻击', '防御', '等级', '经验', '金币', '速度'],
            'ja': ['体力', '魔力', '攻撃', '防御', 'レベル', '経験値', 'ゴールド']}


def _vertical(rng, W, H, plate, alpha, plates, force=False, hard=False):
    """Drawn columns of upright characters (full_synth.vertical_text), SEPARATED of them with separators (owner
    12-04): a mark between each column's pieces, or two to four columns with a thin line in each gap between them,
    about as long as the columns beside it, in the text's colour or a decoration colour. The lines go into plates:
    within NEAR glyph heights of the text and no longer than it, they are lines: 'no' (owner 12-06).
    force: always the columns with lines (the separator test part); hard: the separator extra's, SEP_FAINT and
    SEP_THICK apply."""
    if not force and rng.random() >= SEPARATED:
        F.vertical_text(rng, W, H, plate, alpha, np.zeros((H, W), np.float32))
        return
    if not force and rng.random() < .45:
        F.vertical_text(rng, W, H, plate, alpha, np.zeros((H, W), np.float32), sep=str(rng.choice(SEPARATORS)))
        return
    sep = str(rng.choice(SEPARATORS)) if rng.random() < .3 else None
    boxes, fc = F.vertical_text(rng, W, H, plate, alpha, np.zeros((H, W), np.float32), columns=int(rng.integers(2, 5)),
                                sep=sep, spread=(.7, 1.4))
    if len(boxes) < 2:
        return
    boxes = sorted(boxes)
    size = min(b[2] - b[0] for b in boxes) - 8  # a column's width is about its glyph size (8: its padding)
    colour = np.asarray(fc, np.float32) if rng.random() < .6 else \
        np.array([(255, 255, 255), (225, 35, 35), (232, 190, 95)][int(rng.integers(3))], np.float32)
    lw = max(1, int(round(size * rng.uniform(.03, .08))))
    if hard and SEP_THICK and rng.random() < SEP_THICK:
        lw = max(2, int(round(size * rng.uniform(.08, .16))))
    share = rng.uniform(.85, 1.05)
    m = np.zeros((H, W), np.uint8)
    for a, b in zip(boxes, boxes[1:]):
        gap = b[0] - a[2] + 8  # the ink's gap: each box is 4 px wider than its ink on either side
        if gap < 3 * lw:
            continue
        x = (a[2] + b[0]) // 2
        top, bottom = min(a[1], b[1]) + 4, max(a[3], b[3]) - 4
        mid, half = (top + bottom) / 2, (bottom - top) * share / 2
        if 2 * half < DASH_BAND[1] * size:  # between columns of two or three characters: a short dash or at the
            continue                        # boundary of DASH, and a line here is 'no': not drawn (final audit)
        cv2.line(m, (x, int(mid - half)), (x, int(mid + half)), 255, lw, cv2.LINE_AA)
    if hard and SEP_FAINT and m.any() and rng.random() < SEP_FAINT:
        colour = _faint(rng, plate[m > 0])
    a = m.astype(np.float32) / 255
    plate[:] = plate * (1 - a[..., None]) + colour * a[..., None]
    plates[:] = np.maximum(plates, a)


def _intro(rng, W, H, plate, alpha, plates):
    """A character introduction as real video sets it (owner 12-10; measured on 1080p frames): a name of two or three
    large upright characters, beside it a hairline about as long as the name, and past the line a column of small
    upright characters (a third to a half of the name's size) in two pieces with a blank between them. The line is
    2 or 3 px at 1080p whatever the sizes, a quarter to half a large glyph from the name and a third to two thirds
    of a small glyph from the small column; all three in one colour, most often white. The text goes into alpha, the
    line into plates."""
    big = max(28, int(H * rng.uniform(.06, .115)))
    small = max(12, int(big * rng.uniform(.33, .5)))
    fonts = F.FONTS['zh']
    name = synth.phrase(rng, 'zh').replace(' ', '')[:int(rng.integers(2, 4))] or '张三'
    a, b = (synth.phrase(rng, 'zh').replace(' ', '')[:int(rng.integers(2, 5))] or '修士' for _ in range(2))

    def column(chars, fnt, size):
        txt = '\n'.join(chars)
        box = ImageDraw.Draw(Image.new('L', (8, 8))).multiline_textbbox((0, 0), txt, font=fnt, spacing=int(size * .1))
        im = Image.new('L', (int(box[2] - box[0]) + 4, int(box[3] - box[1]) + 4), 0)
        ImageDraw.Draw(im).multiline_text((2 - box[0], 2 - box[1]), txt, font=fnt, fill=255, align='center',
                                          spacing=int(size * .1))
        return np.asarray(im, np.float32) / 255

    tn = column(name, synth.font(str(rng.choice(fonts)), big), big)
    ts = column(a + ' ' + b, synth.font(str(rng.choice(fonts)), small), small)
    lw = max(1, int(round(H * rng.uniform(.0017, .003))))
    g1, g2 = int(big * rng.uniform(.2, .5)), int(small * rng.uniform(.3, .7))
    drop = int(big * rng.uniform(0., .5))  # the small column and the line start a little below the name's top
    ln = int(max(ts.shape[0], tn.shape[0] - drop) * rng.uniform(.95, 1.08))
    cw, ch = tn.shape[1] + g1 + lw + g2 + ts.shape[1], max(tn.shape[0], drop + max(ln, ts.shape[0]))
    if cw >= W * .9 or ch >= H * .95:
        return
    px = int(rng.uniform(.02, .3) * (W - cw)) if rng.random() < .7 else int(rng.integers(0, W - cw))
    py = int(rng.uniform(.03, .4) * (H - ch))
    text, line = np.zeros((ch, cw), np.float32), np.zeros((ch, cw), np.float32)
    text[:tn.shape[0], :tn.shape[1]] = tn
    x = tn.shape[1] + g1
    line[drop:drop + ln, x:x + lw] = 1.
    x += lw + g2
    text[drop:drop + ts.shape[0], x:x + ts.shape[1]] = ts
    if rng.random() < .3:  # the name on the right
        text, line = text[:, ::-1].copy(), line[:, ::-1].copy()
        text[:tn.shape[0], cw - tn.shape[1]:] = tn
        text[drop:drop + ts.shape[0], :ts.shape[1]] = ts
    sl = np.s_[py:py + ch, px:px + cw]
    under = plate[sl].reshape(-1, 3).mean(0)
    fc = np.array([245, 245, 245], np.float32) if rng.random() < .7 else rng.uniform(0, 255, 3).astype(np.float32)
    if abs(fc.mean() - under.mean()) < 60:
        fc = 255 - fc
    if rng.random() < .5:  # a soft dark shadow, as most have over footage
        sh = cv2.GaussianBlur(np.maximum(text, line), (0, 0), max(1., big * .04)) * .6
        plate[sl] = plate[sl] * (1 - sh[..., None]) + (255 - fc) * .15 * sh[..., None]
    both = np.maximum(text, line)
    plate[sl] = plate[sl] * (1 - both[..., None]) + fc * both[..., None]
    alpha[sl] = np.maximum(alpha[sl], text)
    plates[sl] = np.maximum(plates[sl], line)


def low_line(rng, plate, lang, size, delta):
    """One plain line drawn on plate (HxWx3 float32, changed in place) in the colour of what lies under it moved by
    delta levels (lighter on a dark ground, darker on a light one). Returns its alpha (HxW float32) or None when the
    line does not fit."""
    H, W = plate.shape[:2]
    fnt = synth.font(str(rng.choice({'zh': synth.ZH_FONTS, 'ja': synth.JA_FONTS, 'en': synth.EN_FONTS}[lang])), size)
    s = ''
    while len(s) < 8 * (2 if lang == 'en' else 1):
        s += synth.phrase(rng, lang) + (' ' if lang == 'en' else '')
    s = s[:12 * (2 if lang == 'en' else 1)].strip()
    box = fnt.getbbox(s)
    tw, th = box[2] - box[0] + 8, box[3] - box[1] + 8
    if tw >= W - 16 or th >= H // 3:
        return None
    tile = Image.new('L', (tw, th), 0)
    ImageDraw.Draw(tile).text((4 - box[0], 4 - box[1]), s, font=fnt, fill=255)
    a = np.asarray(tile, np.float32) / 255
    x, y = int(rng.integers(8, W - tw - 8)), min(int(H * rng.uniform(.15, .85)), H - th - 8)
    ss = np.s_[y:y + th, x:x + tw]
    if not (a > .5).any():
        return None
    mean = plate[ss][a > .5].mean(0)
    colour = np.clip(mean + (delta if mean.mean() < 128 else -delta), 0, 255)
    plate[ss] = plate[ss] * (1 - a[..., None]) + a[..., None] * colour
    alpha = np.zeros((H, W), np.float32)
    alpha[ss] = a
    return alpha


def _shift(x, d):
    """x moved d pixels to the right (to the left under 0), 0 where nothing comes from."""
    out = np.zeros_like(x)
    if d > 0:
        out[:, d:] = x[:, :-d]
    elif d < 0:
        out[:, :d] = x[:, -d:]
    else:
        out[:] = x
    return out


def _glitch(rng, look, lab):
    """A bank overlay (look HxWx4 of 0..255, label HxW of 0..1) as a glitch title: up to three level bands torn
    sideways, then its red apart from its green and blue by GLITCH_APART of the glyph size each way, so a red and
    a cyan copy stand beside the text. Returns (look, opacity HxWx3 per channel, label): all of it is the text's
    ink, the label the two copies together."""
    ys, xs = np.nonzero(lab > .5)
    if not len(ys):
        return look, look[..., 3:] / 255, lab
    size = min(ys.max() - ys.min(), xs.max() - xs.min()) + 1
    look, lab = look.copy(), lab.copy()
    for _ in range(int(rng.integers(0, 4))):
        y0, hh = int(rng.integers(lab.shape[0])), max(1, int(rng.uniform(.04, .2) * size))
        d = int(round(rng.uniform(-.15, .15) * size))
        look[y0:y0 + hh], lab[y0:y0 + hh] = _shift(look[y0:y0 + hh], d), _shift(lab[y0:y0 + hh], d)
    d = max(2, int(round(rng.uniform(*GLITCH_APART) * size)))
    red, cyan = _shift(look, d), _shift(look, -d)
    out = np.stack((red[..., 0], cyan[..., 1], cyan[..., 2], np.maximum(red[..., 3], cyan[..., 3])), -1)
    a = np.stack((red[..., 3], cyan[..., 3], cyan[..., 3]), -1) / 255
    return out, a, np.maximum(_shift(lab, d), _shift(lab, -d))


def _columns(lab):
    """Each label column's first x and the x past its last (a character card's upright columns)."""
    on = np.concatenate(([False], (lab > .5).any(0), [False]))
    return np.flatnonzero(on[1:] != on[:-1]).reshape(-1, 2)


def _band_pieces(lab, pla, columns=True):
    """A bank overlay's plate pieces whose longer side lies in DASH_BAND glyph sizes, measured as _short_dashes
    measures (columns: the width of the column nearest the piece, the bar beside a name of two characters; else
    the shorter side of the glyphs' bounds, a time card's line): bool, with their soft edge."""
    edge, gone = _columns(lab), np.zeros(lab.shape, bool)
    ys, xs = np.nonzero(lab > .5)
    if not len(edge):
        return gone
    one = min(xs.max() + 1 - xs.min(), ys.max() + 1 - ys.min())
    n, comp, st, _ = cv2.connectedComponentsWithStats((pla >= E.CUT / 255).astype(np.uint8), connectivity=8)
    for k in range(1, n):
        cx, w, hh = (int(st[k, c]) for c in (cv2.CC_STAT_LEFT, cv2.CC_STAT_WIDTH, cv2.CC_STAT_HEIGHT))
        near = edge[int(np.maximum(np.maximum(edge[:, 0] - (cx + w), cx - edge[:, 1]), 0).argmin())]
        size = near[1] - near[0] if columns else one
        if DASH_BAND[0] * size <= max(w, hh) < DASH_BAND[1] * size:
            gone |= cv2.dilate((comp == k).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
    return gone


def _short_dashes(lab, pla, columns=False):
    """A bank overlay's label and plate (float 0..1) with the plate's short dashes made text (DASH above): a piece
    of the plate whose longer side is under DASH glyph heights (the time card's lines beside it, about one glyph
    long, the bars at its ends, a short stroke under it: as _level_rules has it). The glyph height is the shorter side
    of the glyphs' bounds: a time card is one line. columns: a character card, columns of upright characters of
    several sizes; there any piece of the plate shorter than DASH widths of the column nearest it is text (the
    stroke under a name is one character wide, as 一 at the column's foot is; Gemini's ninth answer). A piece
    is the plate from the label's cut up, so a thin dash of an overlay made small is seen too."""
    ys, xs = np.nonzero(lab > .5)
    if not len(ys):
        return lab, pla
    if columns:
        edge = _columns(lab)
        n, comp, st, _ = cv2.connectedComponentsWithStats((pla >= E.CUT / 255).astype(np.uint8), connectivity=8)
        lab, pla = lab.copy(), pla.copy()
        for k in range(1, n):
            cx, w, hh = (int(st[k, c]) for c in (cv2.CC_STAT_LEFT, cv2.CC_STAT_WIDTH, cv2.CC_STAT_HEIGHT))
            gap = np.maximum(np.maximum(edge[:, 0] - (cx + w), cx - edge[:, 1]), 0)
            near = edge[int(gap.argmin())]
            if max(w, hh) < DASH * (near[1] - near[0]):
                piece = cv2.dilate((comp == k).astype(np.uint8), np.ones((3, 3), np.uint8)) > 0
                lab[piece] = np.maximum(lab[piece], pla[piece])
                pla[piece] = 0
        return lab, pla
    x0, x1, y0, y1 = xs.min(), xs.max() + 1, ys.min(), ys.max() + 1
    level = (x1 - x0) >= (y1 - y0)  # a level line (a column otherwise)
    h = y1 - y0 if level else x1 - x0
    n, comp, st, _ = cv2.connectedComponentsWithStats((pla >= E.CUT / 255).astype(np.uint8), connectivity=8)
    lab, pla = lab.copy(), pla.copy()
    for k in range(1, n):
        w, hh = int(st[k, cv2.CC_STAT_WIDTH]), int(st[k, cv2.CC_STAT_HEIGHT])
        if max(w, hh) < DASH * h:
            piece = cv2.dilate((comp == k).astype(np.uint8), np.ones((3, 3), np.uint8)) > 0  # with its soft edge
            lab[piece] = np.maximum(lab[piece], pla[piece])
            pla[piece] = 0
    return lab, pla


def _faint(rng, under):
    """A line colour 20-45 levels from the mean of what lies under it (darker on a light ground), SEP_FAINT's."""
    bg = under.reshape(-1, 3).mean(0)
    d = float(rng.uniform(20, 45)) * (-1 if bg.mean() > 128 else 1)
    return np.clip(bg + d, 0, 255).astype(np.float32)


def _level_rules(rng, W, H, plate, alpha, plates, kind=None, hard=False):
    """Level text with separators drawn as lines (owner 12-05): 'rows', two to five rows of a list or menu with a rule
    in each gap between two rows, about as long as the rows; 'divider', a title with a rule on either side on its
    middle line (── TITLE ──), each reaching about one glyph height past it; 'underline', a phrase over a rule about
    as long as it; 'bars', two to four items on one line with an upright bar about a glyph height tall in each gap;
    'strip', a chapter strip: three to six cells of one or two rows of short titles across the bottom (or top) of the
    picture, an upright bar at each border between two cells as tall as the rows or a little more, and in half of
    them a darkened band behind (background, so 'no').
    The text goes into alpha, the lines into plates: within NEAR glyph heights of the text and reaching no farther
    past it, they are lines: 'no' (owner 12-06). But a dash on the text's middle line or an upright bar on it,
    shorter than DASH glyph heights, is text (owner 12-08: it is the character 一, a long mark or a bar | to the eye,
    and labelled 'no' it took 一 out of every tenth subtitle; text and lines are protected alike, and are told apart
    only where they look apart): the bars of 'bars' always, and the rules of 'divider' in half the drawings, the
    other half reaching 2.2 to 3.5 glyph heights, which is a line. A line is
    .03-.08 of the glyph size thick (as _vertical's), in the text's colour or a decoration colour; hard: as
    _vertical's."""
    kind = kind or str(rng.choice(RULE_KINDS, p=RULE_SHARES))
    lang = str(rng.choice(['en', 'en', 'zh', 'ja']))
    size = max(12, int(H * (rng.uniform(.022, .045) if kind == 'strip' else rng.uniform(.025, .07))))
    fnt = synth.font(str(rng.choice(F.FONTS[lang])), size)
    hg = size * (.72 if lang == 'en' else .85)
    lw = max(1, int(round(size * rng.uniform(.03, .08))))
    if hard and SEP_THICK and rng.random() < SEP_THICK:
        lw = max(2, int(round(size * rng.uniform(.08, .16))))

    def phrase(n):
        p = synth.phrase(rng, lang)
        return (' '.join(p.split(' ')[:n]) if lang == 'en' else p.replace(' ', '')[:n + 2]).strip() or 'OK'

    def tile(text):
        bb = fnt.getbbox(text)
        im = Image.new('L', (bb[2] - bb[0] + 4, bb[3] - bb[1] + 4), 0)
        ImageDraw.Draw(im).text((2 - bb[0], 2 - bb[1]), text, font=fnt, fill=255)
        return np.asarray(im, np.float32) / 255

    n = int(rng.integers(2, 6)) if kind == 'rows' else int(rng.integers(2, 5)) if kind in ('bars', 'dots') else \
        int(rng.integers(1, 3)) if kind in ('bracket', 'corners', 'accent') else 1
    tiles = [] if kind == 'strip' else [tile(phrase(int(rng.integers(1, 4)))) for _ in range(n)]
    at, segs = [], []  # each tile's top left; each line's two ends (x, y), in the layout's own pixels
    polys, rects, dots = [], [], []  # open lines of several points; filled boxes (lines); round dots (text)
    if kind == 'rows':
        centre, wide, y = rng.random() < .5, max(t.shape[1] for t in tiles), 0.
        for t in tiles:
            at.append(((wide - t.shape[1]) / 2 if centre else 0., y))
            y += t.shape[0] + hg * float(rng.uniform(.6, 1.2))  # the gap holds the rule
        share = float(rng.uniform(.85, 1.05))
        for k in range(n - 1):
            ym = (at[k][1] + tiles[k].shape[0] + at[k + 1][1]) / 2
            a, b = min(at[k][0], at[k + 1][0]), max(at[k][0] + tiles[k].shape[1], at[k + 1][0] + tiles[k + 1].shape[1])
            segs.append((((a + b) / 2 - (b - a) * share / 2, ym), ((a + b) / 2 + (b - a) * share / 2, ym)))
    elif kind == 'dots':  # A · B · C: a round dot a sixth of a glyph height across, as the character · (text)
        x = 0.
        for t in tiles:
            at.append((x, 0.))
            x += t.shape[1] + hg * float(rng.uniform(.8, 1.4))
        mid, r = max(t.shape[0] for t in tiles) / 2, hg * float(rng.uniform(.07, .11))
        dots = [((at[k][0] + tiles[k].shape[1] + at[k + 1][0]) / 2, mid, r) for k in range(n - 1)]
    elif kind in ('bracket', 'corners', 'accent'):  # one or two lines of a caption with marks round or before them
        y = 0.
        for t in tiles:
            at.append((0., y))
            y += t.shape[0] + hg * float(rng.uniform(.25, .5))
        tw, th = max(t.shape[1] for t in tiles), at[-1][1] + tiles[-1].shape[0]
        g = hg * float(rng.uniform(.2, .45))
        if kind == 'accent':  # a thick bar before the block, as tall as it
            rects.append((-g - hg * float(rng.uniform(.15, .3)), 0., -g, th))
        else:
            arm = hg * float(rng.uniform(.25, .6))
            a, b, c, d = -g, tw + g, -g * .6, th + g * .6
            if kind == 'bracket':
                polys += [[(a + arm, c), (a, c), (a, d), (a + arm, d)], [(b - arm, c), (b, c), (b, d), (b - arm, d)]]
            elif rng.random() < .5:
                polys += [[(a + arm, c), (a, c), (a, c + arm)], [(b - arm, d), (b, d), (b, d - arm)]]
            else:
                polys += [[(b - arm, c), (b, c), (b, c + arm)], [(a + arm, d), (a, d), (a, d - arm)]]
    elif kind == 'strip':
        cells, rows = int(rng.integers(3, 7)), 1 if rng.random() < .6 else 2
        cell = W * float(rng.uniform(.8, .98)) / cells
        gap = hg * float(rng.uniform(.25, .5))
        for c in range(cells):
            block = []
            for _ in range(rows):
                t = tile(phrase(int(rng.integers(1, 3))))
                if t.shape[1] > cell * .85:  # too long for its cell: one word, or two characters
                    t = tile(phrase(1) if lang == 'en' else phrase(0))
                if t.shape[1] > cell * .85:
                    return
                block.append(t)
            y = 0.
            for t in block:
                tiles.append(t)
                at.append((c * cell + (cell - t.shape[1]) / 2, y))
                y += t.shape[0] + gap
        tall = max(at[k][1] + tiles[k].shape[0] for k in range(len(tiles)))
        half = tall / 2 * float(rng.uniform(.9, 1.25))
        segs += [((c * cell, tall / 2 - half), (c * cell, tall / 2 + half)) for c in range(1, cells)]
    elif kind == 'bars':
        x = 0.
        for t in tiles:
            at.append((x, 0.))
            x += t.shape[1] + hg * float(rng.uniform(1., 2.))
        mid, half = max(t.shape[0] for t in tiles) / 2, hg * float(rng.uniform(.4, .6))
        for k in range(n - 1):
            xm = (at[k][0] + tiles[k].shape[1] + at[k + 1][0]) / 2
            segs.append(((xm, mid - half), (xm, mid + half)))
    else:
        th, tw = tiles[0].shape
        at.append((0., 0.))
        if kind == 'underline':
            y, half = th + hg * float(rng.uniform(.05, .3)), tw * float(rng.uniform(.9, 1.05)) / 2
            segs.append(((tw / 2 - half, y), (tw / 2 + half, y)))
        else:
            # at most one estimated glyph height past the text: the measured height of kana or lower case is
            # smaller, and the reach rule ignores a rule past NEAR measured heights
            gap, length = hg * float(rng.uniform(.2, .35)), hg * float(rng.uniform(.35, .65))
            if rng.random() < .5:
                length = hg * float(rng.uniform(DASH_BAND[1], 3.5))
            segs += [((-gap - length, th / 2), (-gap, th / 2)), ((tw + gap, th / 2), (tw + gap + length, th / 2))]
    for k, ((ax, ay), (bx, by)) in enumerate(segs):  # none at the boundary of DASH: a longer one about its middle
        length = math.hypot(bx - ax, by - ay)  # (an underline of one or two characters, a rule between short rows)
        if DASH_BAND[0] * hg <= length < DASH_BAND[1] * hg:
            f = hg * float(rng.uniform(DASH_BAND[1], DASH_BAND[1] + .5)) / length
            mx, my = (ax + bx) / 2, (ay + by) / 2
            segs[k] = ((mx + (ax - mx) * f, my + (ay - my) * f), (mx + (bx - mx) * f, my + (by - my) * f))
    more = [q for g in polys for q in g] + [q for r in rects for q in (r[:2], r[2:])] + [d[:2] for d in dots]
    xs = [p[0] for p in at] + [p[0] + t.shape[1] for p, t in zip(at, tiles)] + [q[0] for g in segs for q in g] + \
        [q[0] for q in more]
    ys = [p[1] for p in at] + [p[1] + t.shape[0] for p, t in zip(at, tiles)] + [q[1] for g in segs for q in g] + \
        [q[1] for q in more]
    pad = lw + 2
    x0, y0 = min(xs) - pad, min(ys) - pad
    cw, ch = int(max(xs) - x0 + pad) + 1, int(max(ys) - y0 + pad) + 1
    if (cw >= W - 2 if kind == 'strip' else cw >= W * .9) or ch >= H * .9:
        return
    px, py = int(rng.integers(0, W - cw)), int(rng.integers(0, H - ch))
    if kind == 'strip':  # along the bottom edge, or the top one in a fifth, about centred
        px = (W - cw) // 2 + int(rng.integers(-((W - cw) // 4), (W - cw) // 4 + 1))
        edge = int(H * rng.uniform(0, .03))
        py = edge if rng.random() < .2 else H - ch - edge
        if rng.random() < .5:  # a darkened band behind the strip, the picture's width or the strip's
            a = 0 if rng.random() < .6 else px
            band = np.s_[max(0, py - int(hg * .3)):min(H, py + ch + int(hg * .3)), a:W - a]
            plate[band] = plate[band] * float(rng.uniform(.2, .6))
    canvas = np.zeros((ch, cw), np.float32)
    for (ax, ay), t in zip(at, tiles):
        cx, cy = int(round(ax - x0)), int(round(ay - y0))
        canvas[cy:cy + t.shape[0], cx:cx + t.shape[1]] = np.maximum(canvas[cy:cy + t.shape[0], cx:cx + t.shape[1]], t)
    m, dash = np.zeros((ch, cw), np.uint8), np.zeros((ch, cw), np.uint8)  # the lines; the dashes that are text
    for (ax, ay), (bx, by) in segs:
        short = math.hypot(bx - ax, by - ay) < DASH * hg  # of any kind: a stroke this short looks like one of 一
        cv2.line(dash if short else m, (int(round((ax - x0) * 16)), int(round((ay - y0) * 16))),
                 (int(round((bx - x0) * 16)), int(round((by - y0) * 16))), 255, lw, cv2.LINE_AA, shift=4)
    for g in polys:
        cv2.polylines(m, [np.array([(round((x - x0) * 16), round((y - y0) * 16)) for x, y in g], np.int32)], False,
                      255, lw, cv2.LINE_AA, shift=4)
    for ax, ay, bx, by in rects:
        cv2.rectangle(m, (int(round(ax - x0)), int(round(ay - y0))), (int(round(bx - x0)), int(round(by - y0))),
                      255, -1)
    for x, y, r in dots:
        cv2.circle(dash, (int(round((x - x0) * 16)), int(round((y - y0) * 16))), max(16, int(round(r * 16))), 255, -1,
                   cv2.LINE_AA, shift=4)
    sl = np.s_[py:py + ch, px:px + cw]
    under = plate[sl].reshape(-1, 3).mean(0)
    fc = np.array([20, 20, 20] if under.mean() > 128 else [240, 240, 240], np.float32)
    if rng.random() < .4:
        fc = rng.uniform(0, 255, 3).astype(np.float32)
        if abs(fc.mean() - under.mean()) < 60:
            fc = 255 - fc
    lc = fc if rng.random() < .5 else \
        np.array([(255, 255, 255), (225, 35, 35), (232, 190, 95), (250, 215, 50)][int(rng.integers(4))], np.float32)
    if hard and SEP_FAINT and m.any() and rng.random() < SEP_FAINT:
        lc = _faint(rng, plate[sl][m > 0])
    la, da = m.astype(np.float32) / 255, dash.astype(np.float32) / 255
    both = np.maximum(la, da)
    plate[sl] = plate[sl] * (1 - both[..., None]) + lc * both[..., None]
    plate[sl] = plate[sl] * (1 - canvas[..., None]) + fc * canvas[..., None]
    alpha[sl] = np.maximum(alpha[sl], np.maximum(canvas, da))
    plates[sl] = np.maximum(plates[sl], la)


def _close_layout(rng, W, H, plate, alpha):
    """Separate pieces of text set just past the unit rule's gaps (audit 2 D4: merges are measured only where units
    come close): readouts side by side (HP 120  MP 45), a label over its value, menu items one row apart, or map labels
    scattered. Each piece is its own unit by the geometric rule; the glyph height is estimated from the size (.72 of it
    for Latin capitals and digits, .85 for CJK), so a few land on the other side of the rule, as real layouts do."""
    lang = str(rng.choice(['en', 'en', 'zh', 'ja']))
    size = max(12, int(H * rng.uniform(.025, .06)))
    fnt = synth.font(str(rng.choice(F.FONTS[lang])), size)
    hg = size * (.72 if lang == 'en' else .85)
    kind = str(rng.choice(['readout', 'label', 'menu', 'map']))

    def word():
        return (synth.phrase(rng, lang).split(' ')[0] if lang == 'en' else synth.phrase(rng, lang).replace(' ', '')[:4]
                ).strip('.,?!-') or 'OK'

    def readout():
        return f"{rng.choice(READOUTS[lang])} {int(rng.integers(1, 10000 if rng.random() < .5 else 1000))}"

    along = lambda: hg * float(rng.uniform(2.1, 3.))  # noqa: E731 - past ALONG (1.8)
    across = lambda: hg * float(rng.uniform(1.2, 1.6))  # noqa: E731 - well past ACROSS
    texts = {'readout': lambda: [readout() for _ in range(int(rng.integers(2, 5)))],
             'label': lambda: [word(), readout().split(' ')[1] if rng.random() < .6 else word()],
             'menu': lambda: [word() for _ in range(int(rng.integers(3, 6)))],
             'map': lambda: [word() for _ in range(int(rng.integers(2, 5)))]}[kind]()
    tiles = []
    for s in texts:
        bb = fnt.getbbox(s)
        tw, th = bb[2] - bb[0] + 4, bb[3] - bb[1] + 4
        tile = Image.new('L', (tw, th), 0)
        ImageDraw.Draw(tile).text((2 - bb[0], 2 - bb[1]), s, font=fnt, fill=255)
        tiles.append(np.asarray(tile, np.float32) / 255)
    at, x, y = [], 0., 0.
    for k, tile in enumerate(tiles):
        th, tw = tile.shape
        if kind == 'readout':
            at.append((x, 0.))
            x += tw + along()
        elif kind in ('label', 'menu'):
            at.append((0. if kind == 'menu' or rng.random() < .5 else (tiles[0].shape[1] - tw) / 2, y))
            y += th + across()
        else:  # map: each next label past the last one along or across, shifted a little the other way
            at.append((x, y))
            if rng.random() < .5:
                x, y = x + tw + along(), y + hg * float(rng.uniform(-.5, .5))
            else:
                x, y = x + hg * float(rng.uniform(-1., 1.)), y + th + across()
    xs = [p[0] for p in at]
    ys = [p[1] for p in at]
    x0, y0 = min(xs), min(ys)
    cw = int(max(p[0] + t.shape[1] for p, t in zip(at, tiles)) - x0) + 1
    ch = int(max(p[1] + t.shape[0] for p, t in zip(at, tiles)) - y0) + 1
    if cw >= W * .9 or ch >= H * .9:
        return
    px, py = int(rng.integers(0, W - cw)), int(rng.integers(0, H - ch))
    canvas = np.zeros((ch, cw), np.float32)
    for (ax, ay), tile in zip(at, tiles):
        cx, cy = int(ax - x0), int(ay - y0)
        canvas[cy:cy + tile.shape[0], cx:cx + tile.shape[1]] = np.maximum(
            canvas[cy:cy + tile.shape[0], cx:cx + tile.shape[1]], tile)
    sl = np.s_[py:py + ch, px:px + cw]
    under = plate[sl].reshape(-1, 3).mean(0)
    colour = np.array([20, 20, 20] if under.mean() > 128 else [240, 240, 240], np.float32)
    if rng.random() < .4:
        colour = rng.uniform(0, 255, 3).astype(np.float32)
        if abs(colour.mean() - under.mean()) < 60:
            colour = 255 - colour
    a = canvas[..., None]
    plate[sl] = plate[sl] * (1 - a) + colour * a
    alpha[sl] = np.maximum(alpha[sl], canvas)


def _border(rng, plate, t, mk, pl, H):
    """Paints a thin line (1 to 3 px of a 1080-row picture) of a colour far from the plate's along the rim of each
    filled piece of the plate map pl that letters of t are drawn on, inside the piece, not over letters or marks."""
    letters = t > .02
    n, lab, st, _ = cv2.connectedComponentsWithStats((pl > .5).astype(np.uint8), connectivity=8)
    w = max(1, int(round(rng.uniform(1., 3.) * H / 1080)))
    for k in range(1, n):
        x, y, bw, bh, a = st[k]
        piece = lab[y:y + bh, x:x + bw] == k
        if a < .8 * bw * bh or min(bw, bh) < 8 * w or not letters[y:y + bh, x:x + bw][piece].any():
            continue  # a line, a frame, a round badge, a plate without letters: not a box behind text
        inner = cv2.erode(np.pad(piece, w).astype(np.uint8), np.ones((2 * w + 1, 2 * w + 1), np.uint8))[w:-w, w:-w] > 0
        line = piece & ~inner & ~letters[y:y + bh, x:x + bw]
        if mk is not None:
            line &= ~(mk[y:y + bh, x:x + bw] > .02)
        dark = plate[y:y + bh, x:x + bw][piece].mean() < 128
        plate[y:y + bh, x:x + bw][line] = rng.uniform(190, 255, 3) if dark else rng.uniform(0, 65, 3)


def _active(plate):
    """(x0, y0, x1, y1) of the picture inside black letterbox or pillarbox bars (full_synth._crop's: flat, at most 6
    of 255, the same on both sides); the whole picture without bars."""
    H, W = plate.shape[:2]
    dark = plate.max(2) <= 6.5
    rows, cols = dark.all(1), dark.all(0)

    def bar(v):
        # the shorter of the two dark runs: a dark row of the film beside one bar does not hide the bars (audit)
        n = 0 if v.all() else min(int(np.argmin(v)), int(np.argmin(v[::-1])))
        return n if .03 * len(v) <= n <= cap * len(v) else 0
    cap = .3
    y = bar(rows)
    cap = .4  # an upright video in a wide frame: up to 36% a side (full_synth._crop)
    x = bar(cols)
    return x, y, W - x, H - y


def _graphic_net(fx, ig):
    """A graphics label pair at the network's size from the picture's ('yes' share HxW float, 'ignore' HxW bool):
    (0..255, 'yes' from GRAPHIC; 'ignore' bool) - 'yes' where at least half of the pixel is a graphic, 'ignore' where
    less of it is or where an 'ignore' pixel lies. A 'yes' piece under LINE_MIN network pixels across is 'ignore',
    with its fringe: what the contrast gate leaves of a faint line, a stub of a line, a dot. Nothing 'ignore' is
    made 'no' here."""
    net = np.rint(E.to_net(fx) * 255).astype(np.uint8)
    ignore = ((E.to_net(ig.astype(np.float32)) > 0) | (net > 0)) & (net < GRAPHIC)
    n, lab, st, _ = cv2.connectedComponentsWithStats((net >= GRAPHIC).astype(np.uint8), connectivity=8)
    for k in range(1, n):
        across = max(st[k, cv2.CC_STAT_WIDTH], st[k, cv2.CC_STAT_HEIGHT])
        if across >= LINE_MIN:
            continue
        x, y = st[k, cv2.CC_STAT_LEFT], st[k, cv2.CC_STAT_TOP]
        b = np.s_[max(0, y - 2):y + st[k, cv2.CC_STAT_HEIGHT] + 2, max(0, x - 2):x + st[k, cv2.CC_STAT_WIDTH] + 2]
        near = cv2.dilate((lab[b] == k).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
        near &= (lab[b] == k) | (lab[b] == 0)
        net[b][near] = 0
        ignore[b][near] = True
    return net, ignore


def _scene_graphic(rng, W, h, plate, ts, ms, ps):
    """synth.logo away from the corners (a graphic of the scene): its word into ts, its icon into ms, its plate into
    ps (the mark by the rule: in its word's line a stroke of the word, else a lone mark)."""
    logo(rng, W, h, plate, None, word_alpha=ts, shape_alpha=ms, plate_alpha=ps)


def _distance(ink):
    """Each pixel's Euclidean distance to the nearest True of ink (a network-size bool map): 'within r of the ink' is
    distance <= r, a disc of radius r around every ink pixel (a distance transform, not a dilation by a disc, whose
    cost grows with the disc: a title's 1.5-height reach took 0.2 s). Infinite everywhere without ink."""
    if not ink.any():
        return np.full(ink.shape, np.inf, np.float32)
    return cv2.distanceTransform((~ink).astype(np.uint8), cv2.DIST_L2, cv2.DIST_MASK_PRECISE)


def _geo(W, H):
    """The true-shape grid of a W x H picture (audit 3 D0): the picture scaled by s, the larger of the network's two
    scales, both ways, so it is as fine as the network's picture at least each way. Returns (width, height, s)."""
    gh, gw = E.net_size(H, W)
    s = max(gw / W, gh / H)
    return int(round(W * s)), int(round(H * s)), s


def _box(a):
    """(x0, y0, x1, y1) of an element's ink (alpha >= INK, else any) on its grid."""
    ys, xs = np.nonzero(a >= E.INK)
    if not len(ys):
        ys, xs = np.nonzero(a > 0)
    return (int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1)


def _enclosed(on, walls=(False, False, False, False)):
    """The pixels a mask encloses: off, and not reachable from the map's border. A gap of a few pixels in a line
    does not open a frame, and neither does a side (top, bottom, left, right in walls) where the picture's own
    edge cut it off: the eye still reads a box."""
    shut = cv2.morphologyEx(on.astype(np.uint8), cv2.MORPH_CLOSE, np.ones((GAP, GAP), np.uint8))
    if all(walls):  # cut on every side: only what the lines close off themselves
        walls = (False,) * 4
    off = np.pad(1 - shut, 1, constant_values=0)
    for wall, edge in zip(walls, (np.s_[0, :], np.s_[-1, :], np.s_[:, 0], np.s_[:, -1])):
        if not wall:
            off[edge] = 1
    _, lab = cv2.connectedComponents(off, connectivity=4)
    rim = np.ones(off.shape, bool)
    rim[1:-1, 1:-1] = False
    reached = np.zeros(int(lab.max()) + 1, bool)
    reached[lab[rim & (off > 0)]] = True
    # with what the closing itself filled: a slit narrower than GAP between two lines is nobody's 'no'
    return ((off > 0) & ~reached[lab])[1:-1, 1:-1] | ((shut > 0) & ~on.astype(bool))


def _uv(mask, direction):
    """A mask's pixels along and across a line direction (degrees), on its grid."""
    t = math.radians(direction)
    ys, xs = np.nonzero(mask)
    return xs * math.cos(t) + ys * math.sin(t), -xs * math.sin(t) + ys * math.cos(t)


def _bars(mask):
    """Whether every piece of the mask is a straight bar: at least BAR times as long as wide and filling its own
    turned box."""
    n, lab = cv2.connectedComponents(mask.astype(np.uint8))
    for k in range(1, n):
        (_, _), (w, h), _ = cv2.minAreaRect(np.argwhere(lab == k)[:, ::-1].astype(np.float32))
        w, h = w + 1, h + 1
        if max(w, h) < BAR * min(w, h) or (lab == k).sum() < .8 * w * h:
            return False
    return n > 1


def _extents(mask, direction):
    """(along, across) extent of a mask in a line direction, in its grid's pixels."""
    u, v = _uv(mask, direction)
    return (float(u.max() - u.min() + 1), float(v.max() - v.min() + 1)) if len(u) else (0., 0.)


def _past(mask, near):
    """(the nearest of the text elements `near` to mask, how far mask reaches past their block per side: past the box
    of all their ink along and across that element's line direction, the farthest of the four sides; owner 12-04,
    audit 4 D5: a straight distance reached 1.41 times farther at the block's corners), on the true-shape grid."""
    t = min(near, key=lambda t: _gap(mask, t['geo']))
    bu, bv = _uv(np.any([o['geo'] >= E.INK for o in near], 0), t['direction'])
    mu, mv = _uv(mask, t['direction'])
    return t, float(max(0., (mu - bu.max()).max(), (bu.min() - mu).max(), (mv - bv.max()).max(),
                        (bv.min() - mv).max()))


def _fill_share(rgb, label, alpha):
    """Per pixel, how much of an outlined overlay's glyph fill it is (1) rather than its outline (0): the outline's
    colour is the label's edge pixels', the fill's that of the label's pixels farthest in colour from it (a thick
    outline's merged middles lie deepest, so depth does not find the fill); each pixel goes by its distance to the
    two. The colours are read on opaque pixels only (a thin line's half-covered rim pixels carry no colour of
    their own). All 1 when the two are within OUTLINE_APART, or when more than RIM_FILL of the rim pixels are of the
    fill's colour (no outline around the fill)."""
    on = label > .5
    solid = on & (alpha > .9)
    if not solid.any():
        return np.ones(label.shape, np.float32)
    depth = cv2.distanceTransform(on.astype(np.uint8), cv2.DIST_L2, 3)
    edge = solid & (depth <= 1.5)
    if not edge.any():
        return np.ones(label.shape, np.float32)
    out = np.median(rgb[edge], 0)
    away = np.linalg.norm(rgb[solid] - out, axis=-1)
    fill = np.median(rgb[solid][away >= np.percentile(away, 80)], 0)
    if float(np.linalg.norm(fill - out)) < OUTLINE_APART:
        return np.ones(label.shape, np.float32)
    to_fill = np.linalg.norm(rgb - fill, axis=-1)
    to_out = np.linalg.norm(rgb - out, axis=-1)
    if float((edge & (to_fill < to_out)).sum()) > RIM_FILL * float(edge.sum()):
        return np.ones(label.shape, np.float32)
    return np.clip(to_out / (to_fill + to_out + 1e-6), 0, 1).astype(np.float32)


def _key(p):
    return os.path.normcase(os.path.abspath(str(p)))


def _one_unit_each(element_net, element, area):
    """The element maps (network size, full size) with every element whose ink lies in several units split by unit:
    the unit holding most of it keeps its id, the others take new ones (audit 4 F6: split() sizes its pieces before
    the line height is known, so an element can bridge a little wider than the unit rule)."""
    pairs = {}
    nxt = int(element_net.max()) + 1
    for e in range(1, nxt):
        mine = element_net == e
        us, cnt = np.unique(area[mine & (area > 0)], return_counts=True)
        for u in us[np.argsort(-cnt)][1:]:
            pairs[(e, int(u))] = nxt
            nxt += 1
    if not pairs:
        return element_net, element
    net, full = element_net.copy(), element.copy()
    H, W = element.shape
    area_full = cv2.resize(area.astype(np.int32), (W, H), interpolation=cv2.INTER_NEAREST)
    for (e, u), new in pairs.items():
        net[(element_net == e) & (area == u)] = new
        full[(element == e) & (area_full == u)] = new
    return net, full


def _claim(area, strokes):
    """area with each stroke pixel outside every unit given the unit of the nearest area pixel, joined to it by the
    straight path between them where no unit lies, so the unit stays one piece (audit 4 F7: the final blur and faint
    ink put a few strokes past every unit's dilation; every stroke the host keeps lies in a unit)."""
    lost = strokes & (area == 0)
    if not lost.any() or not area.any():
        return area
    d, lab = cv2.distanceTransformWithLabels((area == 0).astype(np.uint8), cv2.DIST_L2, 3,
                                             labelType=cv2.DIST_LABEL_PIXEL)
    ys, xs = np.nonzero(area > 0)
    at = np.zeros((int(lab.max()) + 1, 2), np.int32)
    at[lab[ys, xs]] = np.stack([xs, ys], 1)
    out = area.copy()
    for y, x in zip(*np.nonzero(lost)):
        tx, ty = at[lab[y, x]]
        path = np.zeros(area.shape, np.uint8)
        cv2.line(path, (int(x), int(y)), (int(tx), int(ty)), 1)
        out[(path > 0) & (out == 0)] = area[ty, tx]
    return out


def _gap(a, b):
    """The least distance between two elements' ink (alpha >= INK; a bool map is ink as it is), on their grid."""
    ia = (a if a.dtype == bool else a >= E.INK).astype(np.uint8)
    ib = b >= E.INK
    if not ia.any() or not ib.any():
        return 1e9
    d = cv2.distanceTransform(1 - ia, cv2.DIST_L2, 3)
    return float(d[ib].min())


def sheet(it):
    """The picture and, beside it at the network's size, its labels: each unit's strokes in a colour of its own,
    its area outlined; ignored pixels blue; every element's verdict, glyph height and contrast written at it."""
    net = E.net_picture(it['rgb'])
    show = (net * .35).astype(np.uint8)
    area = it['area']
    pal = np.array([[255, 80, 80], [80, 220, 80], [255, 200, 40], [200, 90, 255], [40, 200, 255], [255, 120, 200],
                    [160, 255, 120], [255, 160, 60]], np.uint8)
    stroke = it['stroke_net'] >= 38
    ignore = it['ignore_net'] > 0
    show[ignore] = (60, 90, 255)
    for u in range(1, int(area.max()) + 1):
        inside = area == u
        show[stroke & inside] = pal[(u - 1) % len(pal)]
        edge = inside & ~(cv2.erode(inside.astype(np.uint8), np.ones((3, 3), np.uint8)) > 0)
        show[edge] = pal[(u - 1) % len(pal)] // 2 + 60
    show[stroke & (area == 0)] = (255, 255, 255)  # strokes outside every area: should not happen
    im = Image.fromarray(np.concatenate([net, show], 1))
    d = ImageDraw.Draw(im)
    for k, (v, h, c, u, role, a, why, _) in enumerate(it['stats']):
        d.text((net.shape[1] + 4, 4 + 12 * k),
               f"{role[0].upper()} {v:6s} h={h:5.1f} c={c:5.1f} dir={a:4d} unit={u} {why}", fill=(255, 255, 255))
    return im


if __name__ == '__main__':
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    ds = Pictures2(1, seed=int(sys.argv[2]) if len(sys.argv) > 2 else 5)
    for i in range(int(sys.argv[3]) if len(sys.argv) > 3 else 16):
        it = ds[i]
        sheet(it).save(out / f'{i:03d}.jpg', quality=88)
        print(i, it['rgb'].shape, it['stats'])
