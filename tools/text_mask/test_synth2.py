"""synth2's label rules on drawn cases (audit 12-04, audit 2; owner 12-06): a plate is not text, a mark is text in
its line and ignored anywhere else, a line or frame is not text either, a drawn
sign is labelled as any drawn text, the close layouts' separate units and the keep-away distance;
audit 3: the rules at the picture's true shape, a
drawing's leftover ink."""
import unittest
from unittest import mock

import cv2
import numpy as np

import elements as E
import synth
import synth2

W, H = 2 * E.GW, 2 * E.GH
GREY = 90.


def word(s, scale, at=(400, 500), size=(W, H)):
    """White text drawn at full size, as alpha 0..1."""
    a = np.zeros(size[::-1], np.uint8)
    cv2.putText(a, s, at, cv2.FONT_HERSHEY_SIMPLEX, scale, 255, max(1, int(scale * 2)), cv2.LINE_AA)
    return a.astype(np.float32) / 255


def finish(*drawings, size=(W, H), seed=0, sep=False):
    """_finish2 over drawings [(text, plate map or None, scene[, mark map])] painted on a grey picture in
    order, each plate dark under its text, each mark white; by default a seed whose first draw (the
    final blur) is above 0.3, so no blur. sep: the plates are separator lines."""
    w, h = size
    plate = np.full((h, w, 3), GREY, np.float32)
    drawn = []
    for t, pl, scene, *mk in drawings:
        mk = mk[0] if mk else None
        before = plate.copy()
        if pl is not None:
            plate = plate * (1 - pl[..., None]) + 25 * pl[..., None]
        plate = plate * (1 - t[..., None]) + 240 * t[..., None]
        if mk is not None:
            plate = plate * (1 - mk[..., None]) + 240 * mk[..., None]
        drawn.append(dict(t=t, mk=mk, pl=pl, box=np.s_[0:h, 0:w], crop=before.copy(), scene=scene,
                          sep=sep))
    rng = np.random.default_rng(seed)
    assert seed != 0 or np.random.default_rng(0).random() >= .3
    ds = synth2.Pictures2.__new__(synth2.Pictures2)
    return ds._finish2(rng, plate, drawn, 'test', w, h, None)


def box_around(t, pad):
    ys, xs = np.nonzero(t > .1)
    b = np.zeros((H, W), np.float32)
    b[max(0, ys.min() - pad):ys.max() + pad, max(0, xs.min() - pad):xs.max() + pad] = 1
    return b


def h_full(t):
    """The text's glyph height in full-size pixels."""
    return E.measure(E.to_net(t))[1] * H / E.GH


def by_role(it, role):
    return [s for s in it['stats'] if s[4] == role]


class Synth2Rules(unittest.TestCase):
    def test_plate_is_not_text(self):
        # owner 12-06: the text mask is letters only; a box behind a caption, tight or wide, is 'no' in whole
        t = word('SUBTITLE LINE', 2.)
        for pad in (.5, 3.):
            pl = box_around(t, int(pad * h_full(t)))
            it = finish((t, pl, False))
            self.assertTrue(by_role(it, 'plate'))
            for s in by_role(it, 'plate'):
                self.assertEqual((s[0], s[6]), ('no', 'plate'), s)
            self.assertTrue(all(s[0] == 'yes' for s in by_role(it, 'text')), it['stats'])
            only_plate = (pl > 0) & (cv2.dilate(t, np.ones((9, 9), np.uint8)) == 0)
            self.assertEqual(int(it['stroke'][only_plate].max()), 0)
            self.assertFalse(it['ignore'][only_plate].any())
            self.assertEqual(set(it['element'][only_plate].tolist()), {0})

    def test_drawn_sign_is_labelled_as_any_drawn_text(self):
        # owner 12-06: text the generator draws is overlay text, a sign too; the focus and small-text rules are gone
        for s, scale in (('OPEN TODAY', 2.), ('AB', .9)):
            t = word(s, scale)
            sign = finish((t, None, True))
            overlay = finish((t, None, False))
            self.assertEqual([x[0] for x in by_role(sign, 'scene')], [x[0] for x in by_role(overlay, 'text')])
            self.assertTrue(all(x[0] == 'yes' for x in by_role(sign, 'scene')), sign['stats'])
            self.assertTrue(np.array_equal(sign['stroke_net'], overlay['stroke_net']))

    def test_mark_reach(self):
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        for gap, want in ((.5, 'yes'), (4., 'ignore')):
            mk = np.zeros((H, W), np.float32)
            x = int(xs.max() + gap * h)
            cv2.circle(mk, (x + int(h / 2), int((ys.min() + ys.max()) / 2)), int(h / 2), 1., -1)
            it = finish((t, None, False, mk))
            self.assertEqual([s[0] for s in by_role(it, 'mark')], [want], (gap, it['stats']))
            if want == 'yes':
                self.assertEqual(len({s[3] for s in it['stats'] if s[0] == 'yes'}), 1, it['stats'])

    def test_close_layouts_are_separate_units(self):
        many = 0
        for seed in range(6):
            rng = np.random.default_rng(seed)
            plate = np.full((H, W, 3), GREY, np.float32)
            a = np.zeros((H, W), np.float32)
            synth2._close_layout(rng, W, H, plate, a)
            it = finish((a, None, False))
            many += len({s[3] for s in it['stats'] if s[0] == 'yes'}) >= 2
        self.assertGreaterEqual(many, 4)

    def not_text(self, it, t, pl, why):
        """The plate map's pixels away from the text are 'no': no stroke, no element, not ignored."""
        self.assertTrue(by_role(it, 'text') and all(s[0] == 'yes' for s in by_role(it, 'text')), (why, it['stats']))
        self.assertEqual({(s[0], s[6]) for s in by_role(it, 'plate')} - {('no', 'plate')}, set(), (why, it['stats']))
        away = (pl > .5) & (cv2.dilate(t, np.ones((9, 9), np.uint8)) == 0)
        self.assertTrue(away.any(), why)
        self.assertEqual(int(it['stroke'][away].max()), 0, why)
        self.assertEqual(set(it['element'][away].tolist()), {0}, why)
        self.assertFalse(it['ignore'][away].any(), why)

    def test_lines_between_columns_are_not_text(self):
        # owner 12-06: lines are graphics, the text mask is letters only (the 12-03 ruling reversed)
        for seed in range(200):
            rng = np.random.default_rng(seed)
            if rng.random() < synth2.SEPARATED and rng.random() >= .45:  # _vertical's own first draws: lines
                break
        else:
            self.fail('no seed draws lines between columns')
        plate = np.full((H, W, 3), GREY, np.float32)
        t, pl = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
        synth2._vertical(np.random.default_rng(seed), W, H, plate, t, pl)
        self.assertGreater(pl.max(), .5, 'no line drawn')
        it = finish((t, pl, False), sep=True)
        self.not_text(it, t, pl, 'columns')
        self.assertTrue((it['sep_net'] >= E.CUT).any())  # still mapped, for the evaluator's count of lines protected

    def test_level_separators_are_not_text(self):
        """No kind of level separator (rules, dividers, underlines, bars) is text (owner 12-06), at several seeds."""
        for kind in synth2.RULE_KINDS:
            drawn = 0
            for seed in range(6):
                plate = np.full((H, W, 3), GREY, np.float32)
                t, pl = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
                synth2._level_rules(np.random.default_rng(seed), W, H, plate, t, pl, kind=kind)
                if pl.max() < .5:
                    continue
                drawn += 1
                self.not_text(finish((t, pl, False), sep=True), t, pl, (kind, seed))
            self.assertGreaterEqual(drawn, 4, kind)

    def test_separator_pictures_map_their_lines(self):
        """The separator test part: most pictures hold separator lines, none of their pixels 'yes' but where a glyph
        crosses them."""
        import paths  # noqa: F401 (the generator's sources must be set: TEXT_MASK_* variables)
        ds = synth2.Pictures2(1, seed=900777, split='test', separators=True)
        held = line = yes = 0
        for i in range(8):
            it = ds[i]
            L = it['sep_net'] >= E.CUT
            held += bool(L.any())
            line += int(L.sum())
            yes += int((L & (it['stroke_net'] >= E.CUT)).sum())
        self.assertGreaterEqual(held, 5)
        self.assertLess(yes, .1 * line)

    def test_rules_leave_the_rest_of_a_picture(self):
        """The separator drawings come from a random stream of their own: with stand-in drawers that draw nothing
        (and use random numbers as the real ones do), every picture is the same as without them, so a picture that
        draws none is the same as before they existed."""
        def nothing(rng, W, H, plate, alpha, plates, kind=None, force=False, hard=False):
            rng.random(7)

        ds = synth2.Pictures2(1, seed=900001, split='test')
        keep = synth2.RULES, synth2._level_rules, synth2._vertical
        try:
            synth2._level_rules = synth2._vertical = nothing
            got = {}
            for rules in (0., 1.):
                synth2.RULES = rules
                got[rules] = [ds[i]['rgb'] for i in range(4)]
        finally:
            synth2.RULES, synth2._level_rules, synth2._vertical = keep
        for i in range(4):
            self.assertTrue(np.array_equal(got[0.][i], got[1.][i]), i)

    def test_low_contrast_line_leaves_the_rest_of_a_picture(self):
        """The low-contrast line comes from a random stream of its own: with a stand-in that draws nothing every
        picture is the same as with LOW off; with the real one most pictures with text change."""
        def nothing(rng, plate, lang, size, delta):
            rng.random(5)

        ds = synth2.Pictures2(1, seed=900001, split='test')
        keep = synth2.LOW, synth2.low_line
        bare = mock.patch.object(synth2, 'BARE', 0.)  # no bare pictures: they draw no text
        bare.start()
        self.addCleanup(bare.stop)
        try:
            off = [ds[i]['rgb'] for i in range(6)]
            synth2.LOW = 1.
            on = [ds[i]['rgb'] for i in range(6)]
            synth2.low_line = nothing
            stand_in = [ds[i]['rgb'] for i in range(6)]
        finally:
            synth2.LOW, synth2.low_line = keep
        for i in range(6):
            self.assertTrue(np.array_equal(off[i], stand_in[i]), i)
        self.assertGreaterEqual(sum(not np.array_equal(a, b) for a, b in zip(off, on)), 3)

    def test_line_beside_text_is_not_text_under_the_final_blur(self):
        """A line beside a word stays out of the stroke target at every offset to the network's pixels, also under
        the widest final blur."""
        def strong(s):  # the final blur drawn, near its widest
            r = np.random.default_rng(s)
            return r.random() < .3 and r.uniform(.3, .8) > .75
        seed = next(s for s in range(1000) if strong(s))
        t = word('CHANNEL', 2.)
        ys, xs = np.nonzero(t > .1)
        x = int(xs.max() + .4 * h_full(t))
        text = cv2.dilate((E.to_net(t) > 0).astype(np.uint8), np.ones((7, 7), np.uint8)) > 0
        for dx in range(4):
            pl = np.zeros((H, W), np.float32)
            pl[ys.min():ys.max() + 1, x + dx:x + dx + 4] = 1.
            it = finish((t, pl, False), seed=seed, sep=True)
            near = cv2.dilate((E.to_net(pl) > 0).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
            self.assertEqual(int(((it['stroke_net'] >= E.CUT) & near & ~text).sum()), 0, dx)
            self.assertTrue((it['sep_net'] >= E.CUT).any())

    def test_portrait_dashes_are_not_text(self):
        # a 9:16 picture's title with drawn dashes beside it (-THE NEXT DAY-): the dashes are lines, not text
        size = (1080, 1920)
        t = word('THE NEXT DAY', 2., at=(200, 900), size=size)
        ys, xs = np.nonzero(t > .1)
        h = ys.max() - ys.min() + 1
        pl = np.zeros(size[::-1], np.float32)
        y = int((ys.min() + ys.max()) / 2)
        for x0, x1 in ((xs.min() - .9 * h, xs.min() - .3 * h), (xs.max() + .3 * h, xs.max() + .9 * h)):
            pl[y - 4:y + 4, int(x0):int(x1)] = 1.
        it = finish((t, pl, False), size=size, sep=True)
        self.assertEqual(it['squeeze'], synth2.squeeze(*size))
        self.not_text(it, t, pl, 'dashes')

    def test_thin_stroke_under_text_is_its_leftover(self):
        # a stroke of the text's own ink too thin to be an element (one row at twice the network's size: alpha .2
        # there, under elements.INK) just under a caption joins the caption, not 'ignore' inside protected text
        # (audit 3 S2; the 二 of item 46)
        t0 = word('SUBTITLE LINE', 2.)
        h = h_full(t0)
        ys, xs = np.nonzero(t0 > .1)
        t = t0.copy()
        y = int(ys.max() + .3 * h)
        t[y, xs.min():xs.max()] = .4
        it = finish((t, None, False))
        line = (t > 0) & (t0 == 0)
        t = t0
        self.assertFalse(it['ignore'][line].any(), it['stats'])
        self.assertEqual(set(it['element'][line].tolist()) - {0}, set(it['element'][t > .5].tolist()) - {0})
        self.assertIn('leftover', {s[6] for s in it['stats']})

    def test_thin_stroke_on_a_plate_is_still_text(self):
        # review 12-06: a plate claims no ink, so a stroke of the text too thin to be an element joins its caption on
        # a box as it does without one, and is never 'no'
        t0 = word('SUBTITLE LINE', 2.)
        h = h_full(t0)
        ys, xs = np.nonzero(t0 > .1)
        t = t0.copy()
        t[int(ys.max() + .3 * h), xs.min():xs.max()] = .4
        line = (t > 0) & (t0 == 0)
        for pad in (.5, 3.):
            it = finish((t, box_around(t0, int(pad * h)), False))
            self.assertEqual(set(it['element'][line].tolist()) - {0}, set(it['element'][t0 > .5].tolist()) - {0}, pad)
            self.assertFalse(it['ignore'][line].any())

    def test_thin_part_of_a_drawing_is_not_text(self):
        # review 12-06: a large mark beside a word is not part of it; a thin part of it under the word does not join
        # the word as a leftover
        t = word('CHANNEL', 2., at=(700, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (int(xs.min() - 3.2 * h), int(ys.mean())), int(2.6 * h), 1., -1)
        mk[int(ys.max() + .3 * h), xs.min():xs.max()] = .4
        it = finish((t, None, False, mk))
        self.assertNotIn('leftover', {s[6] for s in it['stats']}, it['stats'])
        self.assertEqual(int(it['stroke'][(mk > 0) & (t == 0)].max()), 0)
        self.assertTrue((it['icon_net'] > 0).any())  # the logo plane's target

    def test_mark_above_its_word_is_not_in_its_line(self):
        # owner 12-06: a mark is text only in a text line; an icon over a name is judged as a mark alone
        t = word('CHANNEL', 2., at=(700, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (int(xs.mean()), int(ys.min() - 1.1 * h)), int(.5 * h), 1., -1)
        it = finish((t, None, False, mk))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('ignore', 'alone')], it['stats'])

    def test_frame_and_line_around_text_are_not_text(self):
        # owner 12-06: a frame around text and a line beside it are graphics, "not text" like a plate
        t = word('CHANNEL', 2.)
        h = int(h_full(t))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        cv2.rectangle(pl, (xs.min() - h, ys.min() - h // 2), (xs.max() + 2 * h, ys.max() + h // 2), 1., 3)
        x = int(xs.max() + .4 * h)
        pl[ys.min():ys.max() + 1, x:x + 4] = 1.
        self.not_text(finish((t, pl, False), sep=True), t, pl, 'frame')

    def test_distance_is_a_disc(self):
        ink = np.zeros((E.GH, E.GW), bool)
        ink[100, 200] = True
        d = synth2._distance(ink)
        self.assertEqual(d[100, 210], 10.)
        self.assertAlmostEqual(float(d[106, 208]), 10., places=4)
        self.assertTrue(np.isinf(synth2._distance(np.zeros_like(ink))).all())

    def test_icon_before_its_word_joins_it(self):
        # an icon 1.2 h wide 0.5 h before its word joins it; one wider than ICON heights is ignored for size (audit 4
        # D6), at any size (owner 12-06: a logo is never taught as not text)
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mid = int((ys.min() + ys.max()) / 2)
        for side, want, why in ((1.2, 'yes', ''), (2.6, 'ignore', 'size'), (5., 'ignore', 'size')):
            mk = np.zeros((H, W), np.float32)
            x1 = int(xs.min() - .5 * h)
            r = int(side * h / 2)
            cv2.rectangle(mk, (x1 - 2 * r, mid - r), (x1, mid + r), 1., -1)
            it = finish((t, None, False, mk))
            got = [(s[0], s[6]) for s in by_role(it, 'mark')]
            self.assertEqual(got, [(want, why)], (side, it['stats']))

    def test_reach_is_per_side(self):
        # a plate padded the same on every side reaches that far, not 1.41 times it at its corners (audit 4 D5)
        geo = np.zeros((300, 600), np.float32)
        geo[100:130, 100:400] = 1.
        plate = np.zeros((300, 600), bool)
        plate[80:150, 80:420] = True
        t = dict(geo=geo, direction=0.)
        got, past = synth2._past(plate, [t])
        self.assertIs(got, t)
        self.assertAlmostEqual(past, 20., delta=1.)

    def test_badge_holes_are_part_of_it(self):
        # a disc with a knocked-out letter: the letter is part of the badge; a wordmark of separate letters keeps its
        # counters (audit 4 D8)
        disc = np.zeros((80, 80), np.uint8)
        cv2.circle(disc, (40, 40), 35, 255, -1)
        cv2.putText(disc, 'A', (25, 55), cv2.FONT_HERSHEY_SIMPLEX, 1.2, 0, 4)
        m = disc.astype(np.float32) / 255
        filled = synth2._badge(m)
        self.assertTrue((filled[disc == 0] == 0).sum() < (m[disc == 0] == 0).sum())
        inside = np.zeros((80, 80), np.uint8)
        cv2.circle(inside, (40, 40), 30, 1, -1)
        self.assertTrue((filled[inside > 0] >= .5).all())
        letters = np.zeros((80, 160), np.uint8)
        cv2.putText(letters, 'OO', (10, 60), cv2.FONT_HERSHEY_SIMPLEX, 2., 255, 6)
        lm = letters.astype(np.float32) / 255
        self.assertTrue(np.array_equal(synth2._badge(lm), lm))

    def test_claim_joins_a_lost_stroke_to_its_unit(self):
        # a stroke past every unit takes the nearest unit's area and the path to it (audit 4 F7)
        area = np.zeros((E.GH, E.GW), np.int32)
        area[100:120, 100:200] = 1
        area[300:320, 100:200] = 2
        strokes = np.zeros((E.GH, E.GW), bool)
        strokes[130, 150] = True
        out = synth2._claim(area, strokes)
        self.assertEqual(out[130, 150], 1)
        self.assertTrue((out[120:131, 150] == 1).all())
        self.assertTrue(np.array_equal(out[area > 0], area[area > 0]))

    def test_one_element_per_unit(self):
        # an element whose ink lies in two units is split by unit, the larger part keeps its id (audit 4 F6)
        area = np.zeros((E.GH, E.GW), np.int32)
        area[100:120, 100:300] = 1
        area[130:150, 100:200] = 2
        el = np.zeros((E.GH, E.GW), np.int16)
        el[105:115, 110:290] = 1
        el[135:145, 110:190] = 1
        full = cv2.resize(el, (W, H), interpolation=cv2.INTER_NEAREST)
        net, big = synth2._one_unit_each(el, full, area)
        self.assertEqual(set(np.unique(net[area == 1]).tolist()) - {0}, {1})
        self.assertEqual(set(np.unique(net[area == 2]).tolist()) - {0}, {2})
        self.assertEqual(set(np.unique(big).tolist()), {0, 1, 2})

    def test_fill_stays_inside_its_outline(self):
        # multi-line outlined text: the fill drawn with the outline's line spacing lies inside it (audit 4 F2)
        from PIL import Image, ImageDraw, ImageFont

        import synth
        fnt = ImageFont.truetype('C:/Windows/Fonts/arial.ttf', 60)
        lines = chr(10).join(['ABC', 'DEF', 'GHI'])
        for stroke in (2, 6):
            out, fill = Image.new('L', (600, 400)), Image.new('L', (600, 400))
            ImageDraw.Draw(out).multiline_text((20, 20), lines, font=fnt, fill=255, spacing=4, stroke_width=stroke,
                                               stroke_fill=255)
            ImageDraw.Draw(fill).multiline_text((20, 20), lines, font=fnt, fill=255,
                                                spacing=synth.matched_spacing(fnt, 4, 0, stroke))
            o, f = np.asarray(out) > 0, np.asarray(fill) > 0
            self.assertEqual(int((f & ~o).sum()), 0, stroke)

    def test_lone_typed_bar_is_ignore(self):
        # owner 12-06: a typed dash or bar standing alone has the pixels of a drawn line ('no'), so it is ignored; a
        # dash inside a word stays text with its word
        t = np.zeros((H, W), np.float32)
        t[400:424, 300:460] = 1.
        it = finish((t, None, False))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'text')], [('ignore', 'line')], it['stats'])
        it = finish((word('CO-OP', 2., at=(400, 500)), None, False))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'text')], [('yes', '')], it['stats'])

    def test_thin_ink_on_a_box_is_not_no(self):
        # review 12-06: text too thin to be an element is 'ignore', with a box behind it as without one (the box's
        # own 'no' made its whole drawing 'no')
        t = np.zeros((H, W), np.float32)
        t[400:402, 300:500] = .2
        pl = np.zeros((H, W), np.float32)
        pl[370:430, 270:530] = 1.
        for plate in (None, pl):
            it = finish((t, plate, False))
            self.assertTrue((it['ignore'][400:402, 300:500] > 0).all(), plate is None)
            self.assertEqual(float(it['stroke'].max()), 0.)

    def test_thin_mark_above_a_word_does_not_join_it(self):
        # review 12-06: a mark too thin to be an element is in no line, so it is no stroke of the word under it
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        y = int(ys.min() - .6 * h)
        mk = np.zeros((H, W), np.float32)
        mk[y:y + 1, xs.min():xs.min() + 270] = 1.
        it = finish((t, None, False, mk))
        self.assertEqual(float(it['stroke'][y:y + 1].max()), 0., it['stats'])
        self.assertTrue((it['ignore'][y, xs.min():xs.min() + 270] > 0).all())

    def test_a_bare_picture_has_nothing_on_it(self):
        # owner 12-07: BARE of the pictures are a drawn or rendered ground with nothing on it, all 'no'. The choice
        # has its own draws: a picture that is not bare is the same as with a share of 0
        ds = synth2.Pictures2(1, seed=900001, split='test')
        with mock.patch.object(synth2, 'BARE', 1.):
            bare = [ds[i] for i in range(16)]  # the look-alikes are left out too (review 12-07: a HUD frame was drawn)
            lined = synth2.Pictures2(1, seed=900001, split='test', separators=True)
            self.assertTrue(any((lined[i]['stroke_net'] > 0).any() for i in range(3)))  # not the separator extra
        for it in bare:
            self.assertFalse((it['stroke_net'] > 0).any() or (it['ignore_net'] > 0).any())
            self.assertFalse((it['graphic_net'] > 0).any() or (it['graphic_ignore'] > 0).any())
        with mock.patch.object(synth2, 'BARE', 0.):
            off = [ds[i] for i in range(12)]
        now = [ds[i] for i in range(12)]
        same = [np.array_equal(a['rgb'], b['rgb']) for a, b in zip(off, now)]
        self.assertTrue(0 < sum(same) < 12, same)
        for b, s_ in zip(now, same):
            if not s_:
                self.assertFalse((b['stroke_net'] > 0).any())
        self.assertFalse(np.array_equal(off[0]['rgb'], bare[0]['rgb']))

    def test_graphics_labels(self):
        # the graphics output (owner 12-06, 12-07): the box behind text is 'no' (a large flat background is not
        # protected), a line beside the text and a lone mark are graphics, letters are 'ignore' on a box or off
        # it (the text output owns them), the picture's own background is 'no'
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        pl[ys.min() - 20:ys.max() + 20, xs.min() - 30:xs.max() + 30] = 1.
        it = finish((t, pl, False))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        letters = it['stroke_net'] >= E.CUT
        self.assertFalse(g.any())
        self.assertTrue(ig[letters].all())
        self.assertLess(ig[E.to_net(pl) > .99].mean(), .5)  # the box itself is 'no'
        self.assertFalse(ig[ys.min() // 2 - 8, xs.min() // 2 - 12])
        # a rule under the text, and the lines of a frame around it, carry no letters: graphics
        rule = np.zeros((H, W), np.float32)
        rule[ys.max() + 14:ys.max() + 20, xs.min():xs.max()] = 1.
        it = finish((t, rule, False))
        g = it['graphic_net'] >= synth2.GRAPHIC
        want = rule.sum() * it['graphic_net'].size / rule.size
        self.assertTrue(.5 * want < g.sum() < 1.5 * want, (int(g.sum()), want))
        # a box and a rule in one drawing: only the rule
        it = finish((t, np.maximum(pl, np.roll(rule, 40, 0)), False))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        self.assertTrue(.5 * want < g.sum() < 1.5 * want, (int(g.sum()), want))
        self.assertFalse(g[:20, :20].any() or ig[:20, :20].any())
        it = finish((t, None, False))
        self.assertFalse((it['graphic_net'] > 0).any())
        self.assertTrue((it['graphic_ignore'] > 0)[it['stroke_net'] >= E.CUT].all())
        # a lone mark is a logo in a corner of the picture; in the middle it is 'no' (owner 12-06)
        for at, want in (((200, 150), True), ((W // 2, H // 2), False)):
            mk = np.zeros((H, W), np.float32)
            cv2.circle(mk, at, 60, 1., -1)
            it = finish((np.zeros((H, W), np.float32), None, False, mk))
            self.assertEqual(int((it['graphic_net'] >= synth2.GRAPHIC).sum()) > 1500, want, at)
            self.assertEqual(bool((it['graphic_net'] > 0).any() or (it['graphic_ignore'] > 0).any()), want, at)
        # a logo's 'yes' is its own ink, the rest of its solid shape 'no' (owner 12-07: the host only reads the
        # output): a ring's inside
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 60, 1., 9)
        it = finish((np.zeros((H, W), np.float32), None, False, mk))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        ring = E.to_net(mk) > .99
        self.assertTrue(ring.sum() > 300 and g[ring].all())
        self.assertFalse(ig[75, 100] or g[75, 100])
        self.assertLess(g.sum(), 2 * ring.sum())
        self.assertFalse(g[300:].any() or ig[300:].any())
        # a badge's filled hole (the mark map holds it, nothing is drawn there) is 'no' like a ring's inside
        mk, drawn_mk = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 60, 1., -1)
        cv2.circle(drawn_mk, (200, 150), 60, 1., 12)
        page = np.full((H, W, 3), GREY, np.float32)
        drawn = [dict(t=np.zeros((H, W), np.float32), mk=mk, pl=None, box=np.s_[0:H, 0:W], crop=page.copy(),
                      scene=False, sep=False)]
        ds = synth2.Pictures2.__new__(synth2.Pictures2)
        it = ds._finish2(np.random.default_rng(0), page * (1 - drawn_mk[..., None]) + 240 * drawn_mk[..., None],
                         drawn, 'test', W, H)
        self.assertFalse((it['graphic_ignore'] > 0)[75, 100] or (it['graphic_net'] > 0)[75, 100])
        self.assertTrue((it['graphic_net'] >= synth2.GRAPHIC).any())
        # a logo without a word on a pill of its own: the pill is its background, 'no' (owner 12-07)
        mk, pill = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 60, 1., -1)
        pill[70:230, 100:500] = 1.
        it = finish((np.zeros((H, W), np.float32), pill, False, mk))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        self.assertTrue(g[75, 100] and not g[75, 200] and not ig[75, 200], 'the mark yes, the pill beside it no')
        self.assertLess(g.sum(), 1.2 * (E.to_net(mk) > .5).sum())
        # a dot is not a graphic: 'no' under GRAPHIC_NO network pixels across, 'ignore' under GRAPHIC_YES
        for r, asked in ((12, True), (22, False)):
            mk = np.zeros((H, W), np.float32)
            cv2.circle(mk, (200, 150), r, 1., -1)
            it = finish((np.zeros((H, W), np.float32), None, False, mk))
            self.assertFalse((it['graphic_net'] > 0).any(), r)
            self.assertEqual(bool((it['graphic_ignore'] > 0).any()), not asked, r)

    def test_graphics_size_rule_is_the_logos(self):
        # audit 12-06: a separator of text is a graphic however short (the size rule is the logos'); only a stub
        # under GRAPHIC_NO network pixels is left, and it is 'ignore', never 'no'
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        for long, want in ((int(24 * H / E.GH), True), (int(8 * H / E.GH), False)):
            pl = np.zeros((H, W), np.float32)
            pl[ys.max() + 12:ys.max() + 18, xs.min():xs.min() + long] = 1.
            it = finish((t, pl, False), sep=True)
            g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
            self.assertEqual(bool(g.any()), want, long)
            line = E.to_net(pl) > .5
            self.assertTrue((g | ig)[line].all(), long)

    def test_letters_on_a_see_through_plate_are_not_graphics(self):
        # audit 12-06: a plate that barely shows is 'ignore', and neither are the letters on it (their ink moved
        # the picture, the plate did not)
        t = word('CHANNEL', 2., at=(400, 500))
        it = finish((t, .05 * box_around(t, 20), False))
        self.assertFalse((it['graphic_net'] > 0).any())
        self.assertTrue((it['graphic_ignore'] > 0)[it['stroke_net'] >= E.CUT].all())

    def test_a_small_logo_on_a_faint_plate_is_no(self):
        # a small corner logo is 'no', and so is the plate under it, its background (owner 12-07; until then the
        # see-through plate was 'ignore' and the logo on it with it, fourth audit)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 12, 1., -1)
        pl = np.zeros((H, W), np.float32)
        pl[100:200, 120:280] = .05
        it = finish((np.zeros((H, W), np.float32), pl, False, mk))
        self.assertFalse((it['graphic_net'] > 0).any() or (it['graphic_ignore'] > 0).any())

    def test_the_bright_bit_of_a_faint_logo_is_ignore(self):
        # fourth audit: a logo's size is the whole drawn logo's, so the small part of a large faint one that shows
        # is 'ignore' (measured on the part alone it would be a small logo: 'no')
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 80, .04, -1)
        cv2.circle(mk, (200, 150), 10, 1., -1)
        it = finish((np.zeros((H, W), np.float32), None, False, mk))
        self.assertFalse((it['graphic_net'] > 0).any())
        self.assertTrue((it['graphic_ignore'] > 0)[E.to_net((mk > .5).astype(np.float32)) > .99].all())

    def test_the_letter_marks_are_text_marks(self):
        # the by-eye list of marks that are letters alone names marks of the bank that read as text
        import json
        for split in ('train', 'test'):
            files = synth2.Pictures2(1, seed=0, split=split)._bank('mark')
            if not files:
                self.skipTest('no mark bank')
            folder = files[0].parent
            letters = set(json.loads((folder / 'letter_marks.json').read_text(encoding='utf-8')))
            text = set(json.loads((folder / 'text_marks.json').read_text(encoding='utf-8')))
            self.assertTrue(letters and letters <= text and letters <= {f.stem for f in files}, split)

    def test_a_frame_cut_by_the_picture_or_broken_is_still_a_box(self):
        # fifth audit, through the labels: a frame open at the picture's right edge, and one with a small break
        t = word('CHANNEL', 2., at=(W - 260, 500))
        ys, xs = np.nonzero(t > .1)
        x0, y0, y1 = int(xs.min()) - 40, int(ys.min()) - 40, int(ys.max()) + 40
        inside = np.zeros((H, W), np.float32)
        inside[y0 + 10:y1 - 10, x0 + 10:W - 12] = 1.
        cut = np.zeros((H, W), np.float32)
        cut[y0:y0 + 6, x0:] = cut[y1 - 6:y1, x0:] = cut[y0:y1, x0:x0 + 6] = 1.
        broken = cut.copy()
        broken[y0:y1, W - 6:] = 1.
        broken[y0:y0 + 6, x0 + 60:x0 + 65] = 0.
        for pl in (cut, broken):
            it = finish((t, pl, False))
            g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
            self.assertTrue(g.any())
            self.assertTrue((g | ig)[E.to_net(inside) > .99].all())
            self.assertFalse(ig[:20, :20].any())
        # a lone rule across the picture and the picture's edges are not a box
        rule = np.zeros((H, W), np.float32)
        rule[int(ys.max()) + 20:int(ys.max()) + 26] = 1.
        it = finish((t, rule, False))
        self.assertLess((it['graphic_ignore'] > 0).mean(), .1)
        # nor is half the picture a box because a rule from top to bottom and a stub at the left edge wall it in
        rule = np.zeros((H, W), np.float32)
        rule[:, W // 2:W // 2 + 6] = 1.
        rule[300:306, :50] = 1.
        it = finish((t, rule, False))
        self.assertLess((it['graphic_ignore'] > 0).mean(), .1)

    def test_a_mark_on_a_plate_is_not_the_plate(self):
        # fifth audit: a mark's ink on a bar is not the bar's 'yes' (in the middle it is no logo either); owner
        # 12-07: the bar under a mark without a word is its background, 'no' like the plate behind text
        t = word('CHANNEL', 2., at=(W // 2, H // 2))
        pl = box_around(t, 60)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (int(xs.max()) + 35, int(ys.min()) - 30), 14, 1., -1)
        it = finish((np.zeros((H, W), np.float32), pl, False, mk))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        on_mark = E.to_net(mk) > .99
        self.assertTrue(on_mark.any() and not g.any())
        self.assertLess(ig.mean(), .01)

    def test_only_the_letter_marks_are_pasted_as_text(self):
        # fifth audit: a mark of the by-eye list goes into the text map with its own ink (its counters stay open);
        # a mark that reads as text but has a body or frame stays a mark
        import json
        ds = synth2.Pictures2(1, seed=0, split='train')
        files = ds._bank('mark')
        if not files:
            self.skipTest('no mark bank')
        folder = files[0].parent
        letters = set(json.loads((folder / 'letter_marks.json').read_text(encoding='utf-8')))
        text = set(json.loads((folder / 'text_marks.json').read_text(encoding='utf-8')))
        by = {f.stem: f for f in files}
        for stem, typed in (('asda', True), (sorted(text - letters)[0], False), (sorted(set(by) - text)[0], False)):
            self.assertEqual(stem in letters, typed, stem)
            ds._bank = lambda kind, f=by[stem]: [f] if kind == 'mark' else []
            for seed in range(4):
                plate = np.full((H, W, 3), GREY, np.float32)
                tx, mk = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
                badge, synth2._badge = synth2._badge, np.ones_like  # letters keep their own ink: no badge fill
                try:
                    ds._paste_mark(np.random.default_rng(seed), plate, tx, mk, W, H, np.zeros((H, W), np.float32))
                finally:
                    synth2._badge = badge
                self.assertEqual(bool(mk.any()), not typed, (stem, seed))
                if typed:
                    ys, xs = np.nonzero(tx > .5)
                    self.assertLess(len(ys), .8 * (np.ptp(ys) + 1) * (np.ptp(xs) + 1), seed)

    def test_letters_across_another_drawings_graphic_are_ignore(self):
        # fifth audit: a credit line across a corner logo's solid shape, or over another drawing's plate
        zero = np.zeros((H, W), np.float32)
        mk = zero.copy()
        cv2.circle(mk, (220, 160), 70, 1., 8)
        pl = zero.copy()
        pl[420:580, 200:620] = 1.
        dot = zero.copy()  # a small logo is 'no', but not the other drawing's letters on it
        cv2.circle(dot, (220, 160), 12, 1., -1)
        for first in ((zero, None, False, mk), (zero, pl, False), (zero, None, False, dot)):
            at = (220, 160) if len(first) == 4 else (400, 500)
            it = finish(first, (word('ON', 1.5, at=at), None, False))
            g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
            letters = it['stroke_net'] >= E.CUT
            self.assertTrue(letters.any() and (first[-1] is dot or g.sum() > 1000))
            self.assertTrue(ig[letters].all() and not g[letters].any())
        # and in the logo's own drawing, painted over its ink (a credit line pasted after the mark)
        disc = zero.copy()
        cv2.circle(disc, (220, 160), 70, 1., -1)
        it = finish((word('ON', 1.5, at=(220, 160)), None, False, disc))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        letters = it['stroke_net'] >= E.CUT
        self.assertTrue(letters.any() and g.sum() > 1000)
        self.assertTrue(ig[letters].all() and not g[letters].any())

    def test_inside_of_a_frame_is_ignore(self):
        # audit 12-06: a frame's lines are graphics, what it encloses is 'ignore' (never 'no')
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        cv2.rectangle(pl, (int(xs.min()) - 40, int(ys.min()) - 40), (int(xs.max()) + 40, int(ys.max()) + 40), 1., 6)
        it = finish((t, pl, False))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        self.assertTrue(g.any())
        inside = np.zeros((H, W), np.float32)
        inside[ys.min() - 30:ys.max() + 30, xs.min() - 30:xs.max() + 30] = 1.
        self.assertTrue((g | ig)[E.to_net(inside) > .99].all())
        self.assertFalse(ig[:20, :20].any())

    def test_a_filled_badge_is_a_mark(self):
        # audit 12-06: a badge with knocked-out letters is one solid piece with holes; separate letters are not
        m = np.zeros((80, 80), np.float32)
        cv2.rectangle(m, (5, 5), (74, 74), 1., -1)
        cv2.rectangle(m, (30, 20), (48, 60), 0., -1)
        self.assertIsNot(synth2._badge(m), m)
        m = np.zeros((80, 160), np.float32)
        cv2.rectangle(m, (5, 5), (40, 74), 1., -1)
        cv2.rectangle(m, (80, 5), (120, 74), 1., -1)
        self.assertIs(synth2._badge(m), m)

    def test_a_frame_with_a_gap_or_cut_by_the_edge_still_encloses(self):
        # fourth audit: a 4 px gap in a frame's line, or a side off the picture, turned its inside to 'no'
        on = np.zeros((200, 300), bool)
        on[20:26, 20:280] = on[170:176, 20:280] = on[20:176, 20:26] = on[20:176, 274:280] = True
        whole = synth2._enclosed(on)
        self.assertTrue(whole[100, 150] and not whole[5, 5])
        for wide, shut in ((4, True), (synth2.GAP - 1, True), (synth2.GAP + 12, False)):
            gap = on.copy()
            gap[20:26, 140:140 + wide] = False
            self.assertEqual(synth2._enclosed(gap).sum() > .95 * whole.sum(), shut, wide)
        # each wall is its own side
        for k, sl in enumerate((np.s_[26:, :], np.s_[:170, :], np.s_[:, 26:], np.s_[:, :274])):
            for j in range(4):
                walls = tuple(i == j for i in range(4))
                self.assertEqual(bool(synth2._enclosed(on[sl], walls)[80, 120]), j == k, (k, j))
        slit = np.zeros((60, 100), bool)  # a slit narrower than the gap between two bars is not 'no'
        slit[10:20] = slit[24:40] = True
        self.assertTrue(synth2._enclosed(slit)[21, 50])
        cut = on[:, :270]  # the right side is off the picture
        self.assertFalse(synth2._enclosed(cut)[100, 150])
        got = synth2._enclosed(cut, (False, False, False, True))
        self.assertTrue(got[100, 150] and not got[5, 5])
        lines = np.zeros((200, 300), bool)  # two lines enclose nothing
        lines[50:56] = lines[150:156] = True
        self.assertFalse(synth2._enclosed(lines).any())

    def test_a_drawn_ground_is_no_for_the_graphics(self):
        # owner 12-07, whole pictures: clip art and line drawings behind text were all 'ignore' from 12-06
        import paths  # noqa: F401 (the generator's sources must be set: TEXT_MASK_* variables)
        ds = synth2.Pictures2(1, seed=900003, split='test')
        with mock.patch.object(synth2, 'BARE', 0.), mock.patch.object(synth2, 'DOMAIN_SLOTS', ['flat', 'dense']):
            for i in range(4):
                self.assertLess((ds[i]['graphic_ignore'] > 0).mean(), .5, i)

    def test_a_plates_border_line_is_its_background(self):
        # Gemini's review 12-07: a box behind text with a thin line along its rim; the line is no frame
        t = word('CHANNEL', 2., at=(400, 500))
        box, rule = box_around(t, 30), np.zeros((H, W), np.float32)
        rule[300:306, 200:900] = 1.
        pl = np.maximum(box, rule)
        page = np.full((H, W, 3), GREY, np.float32)
        before = page.copy()
        page = page * (1 - pl[..., None]) + 25 * pl[..., None]
        page = page * (1 - t[..., None]) + 240 * t[..., None]
        plain = page.copy()
        synth2._border(np.random.default_rng(3), page, t, None, pl, H)
        changed = np.abs(page - plain).max(2) > 50
        self.assertTrue(changed.any())
        self.assertFalse(changed[rule > 0].any() or changed[(t > .02)].any() or changed[box == 0].any())
        ys, xs = np.nonzero(box > 0)
        self.assertTrue(changed[ys.min(), xs.min():xs.max()].all() and not changed[ys.min() + 12, xs.min() + 12])
        drawn = [dict(t=t, mk=None, pl=pl, box=np.s_[0:H, 0:W], crop=before, scene=False, sep=False)]
        ds = synth2.Pictures2.__new__(synth2.Pictures2)
        it = ds._finish2(np.random.default_rng(0), page, drawn, 'test', W, H)
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        rim = E.to_net(changed.astype(np.float32)) > .2
        self.assertFalse(g[rim].any())
        self.assertLess(ig[rim & (E.to_net(t) == 0)].mean(), .2)
        self.assertGreater(int(g[E.to_net(rule) > .99].sum()), 100)  # the rule is still a graphic

    def test_the_corners_are_those_of_the_picture_inside_black_bars(self):
        # review 12-07: a pillarboxed video's logo sits in the corner of the picture, not on the bar
        page = np.full((H, W, 3), GREY, np.float32)
        bar = int(.2 * W)
        page[:, :bar] = page[:, W - bar:] = 3.
        self.assertEqual(synth2._active(page), (bar, 0, W - bar, H))
        self.assertEqual(synth2._active(np.full((H, W, 3), GREY, np.float32)), (0, 0, W, H))
        self.assertEqual(synth2._active(np.zeros((H, W, 3), np.float32)), (0, 0, W, H))
        night = page.copy()
        night[:40, bar:bar + 30] = 2.  # a dark corner of the film beside a bar
        night[:, bar:bar + 6] = 2.  # and a dark column of it: the left run is longer than the right one
        self.assertEqual(synth2._active(night), (bar, 0, W - bar, H))
        at = (bar + int(.2 * (W - 2 * bar)), 120)  # outside the whole picture's corner zone, inside the inner one
        self.assertGreater(at[0] - 60, .28 * W)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, at, 60, 1., -1)
        for active, want in (((bar, 0, W - bar, H), True), ((0, 0, W, H), False)):
            before = page.copy()
            drawn = [dict(t=np.zeros((H, W), np.float32), mk=mk, pl=None, box=np.s_[0:H, 0:W], crop=before,
                          scene=False, sep=False)]
            ds = synth2.Pictures2.__new__(synth2.Pictures2)
            ds.active = active
            it = ds._finish2(np.random.default_rng(0), page * (1 - mk[..., None]) + 240 * mk[..., None], drawn,
                             'test', W, H)
            self.assertEqual(bool((it['graphic_net'] >= synth2.GRAPHIC).any()), want, active)

    def test_the_box_of_a_short_line_is_a_background_too(self):
        # Gemini's review 12-07: a short line's own box carries under BACK of its drawing's letters
        long_, short = word('CHANNEL NAME HERE', 2., at=(700, 400)), word('A', 2., at=(700, 600))
        t = np.maximum(long_, short)
        self.assertLess((short > .02).sum(), synth2.BACK * (t > .02).sum())
        box = box_around(short, 20)
        it = finish((t, np.maximum(box_around(long_, 20), box), False))
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        self.assertFalse(g.any())
        self.assertLess(ig[E.to_net(box) > .99].mean(), .5)
        # the same when an outline or glow joins each word into one piece (audit 12-07)
        fat = [cv2.dilate(x, np.ones((13, 13), np.uint8)) for x in (long_, short)]
        it = finish((np.maximum(*fat), np.maximum(box_around(fat[0], 20), box_around(fat[1], 20)), False))
        self.assertFalse((it['graphic_net'] >= synth2.GRAPHIC).any())
        # a rule that only the foot of a letter touches stays a graphic
        ys, xs = np.nonzero(long_ > .1)
        rule = np.zeros((H, W), np.float32)
        rule[ys.max() - 2:ys.max() + 6, xs.min():xs.max()] = 1.
        it = finish((long_, rule, False))
        self.assertGreater(int((it['graphic_net'] >= synth2.GRAPHIC).sum()), 100)

    def test_the_ground_off_the_graphics_is_no(self):
        # owner 12-07: the ground is 'no' for the graphics output on every kind of background (a drawn ground was
        # all 'ignore' from 12-06); a stub of a line is 'ignore' with its fringe, a line 'yes'
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        pl[ys.max() + 12:ys.max() + 18, xs.min():xs.min() + int(8 * H / E.GH)] = 1.
        pl[ys.min() - 60:ys.min() - 50, xs.min():xs.max()] = 1.
        it = finish((t, pl, False), sep=True)
        g, ig = it['graphic_net'] >= synth2.GRAPHIC, it['graphic_ignore'] > 0
        self.assertTrue(g.any())
        self.assertLess((g | ig).mean(), .05)
        self.assertFalse((g | ig)[:100].any() or (g | ig)[400:].any())
        self.assertTrue(ig[(ys.max() + 15) * E.GH // H, (xs.min() + 8) * E.GW // W])

    def test_lone_mark_alone_at_any_size(self):
        # owner 12-06: a mark alone is ignored at any size (a logo can look like letters); the pill behind it is a
        # plate, 'no'
        for r, want in ((30, ('ignore', 'alone')), (120, ('ignore', 'alone'))):
            mk = np.zeros((H, W), np.float32)
            cv2.circle(mk, (400, 400), r, 1., -1)
            pl = np.zeros((H, W), np.float32)
            pl[400 - r - 20:400 + r + 20, 400 - r - 30:400 + r + 30] = 1.
            it = finish((np.zeros((H, W), np.float32), pl, False, mk))
            self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [want], it['stats'])
            self.assertEqual([(s[0], s[6]) for s in by_role(it, 'plate')], [('no', 'plate')], it['stats'])

    def test_each_icon_is_judged_on_its_own(self):
        # two icons before a word: the near one joins it, the far one is a lone icon (audit 4 D6, item 458)
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mid = int((ys.min() + ys.max()) / 2)
        r = int(.4 * h)
        mk = np.zeros((H, W), np.float32)
        near_x = int(xs.min() - .4 * h) - r
        far_x = near_x - int(1.9 * h)
        for x in (near_x, far_x):
            cv2.circle(mk, (x, mid), r, 1., -1)
        it = finish((t, None, False, mk))
        got = sorted((s[7][0], s[0]) for s in by_role(it, 'mark'))
        self.assertEqual([v for _, v in got], ['ignore', 'yes'], it['stats'])

    def test_white_icon_on_a_white_page_is_no(self):
        # a white icon on a white page shows only where it hides a doodle's lines: it is judged on its drawn shape
        # ('no' as a whole), not as bits that read as icons against the lines (owner 12-04, item 475)
        w, h = W, H
        page = np.full((h, w, 3), 240., np.float32)
        for y in range(420, 600, 12):
            cv2.line(page, (300, y), (790, y + 30), (20., 20., 20.), 2)
        t = word('CHANNEL', 2., at=(800, 520))
        before = page.copy()
        page = page * (1 - t[..., None]) + 20 * t[..., None]
        mk = np.zeros((h, w), np.float32)
        cv2.circle(mk, (755, 505), 40, 1., -1)  # beside the word, over the lines' ends
        page = page * (1 - mk[..., None]) + 240 * mk[..., None]
        drawn = [dict(t=t, mk=mk, pl=None, box=np.s_[0:h, 0:w], crop=before, scene=False)]
        assert np.random.default_rng(0).random() >= .3
        ds = synth2.Pictures2.__new__(synth2.Pictures2)
        it = ds._finish2(np.random.default_rng(0), page, drawn, 'test', w, h)
        marks = by_role(it, 'mark')
        self.assertEqual([m[0] for m in marks], ['no'], it['stats'])
        self.assertEqual(int(it['stroke'][mk > 0].max()), 0, it['stats'])

    def test_a_piece_cut_by_the_edge_is_ignored(self):
        # owner 12-04 (test pictures 8 and 41): a tilted line with under EDGE_GLYPHS glyphs inside the picture
        t = word('AB', 2.5, at=(W - 30, 500))
        it = finish((t, None, False))
        self.assertEqual({s[0] for s in by_role(it, 'text')}, {'yes'}, it['stats'])  # not marked: asked
        h, w = H, W
        page = np.full((h, w, 3), GREY, np.float32) * (1 - t[..., None]) + 240 * t[..., None]
        drawn = [dict(t=t, mk=None, pl=None, box=np.s_[0:h, 0:w], crop=np.full((h, w, 3), GREY, np.float32),
                      scene=False, piece=True)]
        ds = synth2.Pictures2.__new__(synth2.Pictures2)
        it = ds._finish2(np.random.default_rng(0), page, drawn, 'test', w, h)
        self.assertEqual({(s[0], s[6]) for s in by_role(it, 'text')}, {('ignore', 'edge')}, it['stats'])
        self.assertEqual(int(it['area'].max()), 0)
        self.assertTrue(it['ignore'][t > .5].all())

    def test_tilted_lines_run_out_of_their_band(self):
        # owner 12-04: a tilted line placed by a band of the picture is cut only by the picture's edge
        past = 0
        for seed in range(30):
            alpha = np.zeros((300, 800), np.float32)
            synth.distract(np.random.default_rng(seed), 800, 300, np.full((300, 800, 3), GREY, np.float32), alpha,
                           tilted=True, lines=1, tilt_alpha=np.zeros_like(alpha), vert_alpha=np.zeros_like(alpha),
                           band=(130, 40))
            past += bool((alpha[:130] > .1).any() or (alpha[170:] > .1).any())
        self.assertGreater(past, 5)

    def test_restyle_keeps_the_fill_and_drops_the_outline(self):
        # owner 12-04, test picture 22: yellow glyphs in a thick green outline
        from PIL import Image, ImageDraw
        fnt = synth.font(str(synth.EN_FONTS[0]), 60)
        both, fill = Image.new('L', (400, 100), 0), Image.new('L', (400, 100), 0)
        ImageDraw.Draw(both).text((10, 10), 'Hello', font=fnt, fill=255, stroke_width=7, stroke_fill=255)
        ImageDraw.Draw(fill).text((10, 10), 'Hello', font=fnt, fill=255)
        lab = np.asarray(both, np.float32) / 255
        f = np.asarray(fill, np.float32) / 255
        rgb = f[..., None] * np.array([250, 230, 40], np.float32) + (1 - f[..., None]) * np.array([40, 110, 40])
        keep = synth2._fill_share(rgb, lab, lab)
        self.assertGreater(float(keep[f > .9].mean()), .95)
        self.assertLess(float(keep[(lab > .9) & (f < .1)].mean()), .05)
        plain = synth2._fill_share(np.broadcast_to(np.float32([200, 200, 200]), rgb.shape), lab, lab)  # no outline
        self.assertTrue((plain == 1).all())

    def test_glyph_shares(self):
        # audit 5 D1 (owner 12-04): each glyph's own share of its ink inside the picture, from its advance
        from PIL import Image, ImageDraw
        fnt = synth.font(str(synth.EN_FONTS[0]), 40)
        box = fnt.getbbox('Ra i')
        tile = Image.new('L', (box[2] - box[0] + 8, box[3] - box[1] + 8), 0)
        ImageDraw.Draw(tile).text((4 - box[0], 4 - box[1]), 'Ra i', font=fnt, fill=255)
        ink = np.asarray(tile, np.float32) / 255
        cells = synth._glyph_cells(ink, fnt, 'Ra i', 4 - box[0], False)
        self.assertEqual(int(cells.max()), 3)  # the space is no glyph
        self.assertEqual(synth._glyph_shares(ink, np.s_[:, :], cells), [1., 1., 1.])
        cut = int(4 - box[0] + fnt.getlength('R'))  # R cut off, a and i whole
        self.assertEqual([round(v, 2) for v in synth._glyph_shares(ink, np.s_[:, cut:], cells)], [0., 1., 1.])
        turned = synth._turned_cells(cells, 30.)
        self.assertEqual(turned.shape, np.asarray(tile.rotate(30., expand=True)).shape)
        col = np.zeros((90, 20), np.float32)
        col[5:85, 5:15] = 1  # a column of four upright characters, cut along its length: every glyph half shown
        cells = synth._glyph_cells(col, fnt, '一\n二\n三\n四', 0, True)
        shares = synth._glyph_shares(col, np.s_[:, 10:], cells)
        self.assertEqual([round(v, 2) for v in shares], [.5, .5, .5, .5])

    def test_a_piece_is_counted_per_glyph(self):
        # audit 5 D1 (owner 12-04): a line cut along its length shows no glyph (item 765 counted 1.91 by its ink)
        self.assertTrue(synth2.is_piece([[0., 0., 0., .17, .35, .56, .79]]))
        self.assertTrue(synth2.is_piece([[0., .63, 1.]]))  # 1174: 'a' 63% inside does not count
        self.assertFalse(synth2.is_piece([[0., .8, 1.]]))
        self.assertFalse(synth2.is_piece([[1.]]))  # a whole one-glyph line is not cut
        self.assertFalse(synth2.is_piece([]))

    def test_separators_are_drawn_in_their_font(self):
        # audit 5 F1 (item 746): a separator the font lacks is drawn as its missing-glyph box
        self.assertFalse(synth.has_glyph(synth.font('simhei.ttf', 30), '・'))
        self.assertTrue(synth.has_glyph(synth.font('simhei.ttf', 30), '·'))
        for name in synth.ZH_FONTS + synth.JA_FONTS:
            self.assertTrue(synth.has_glyph(synth.font(name, 30), '·'), name)  # the stand-in every font has
        for name in synth.ZH_FONTS + synth.JA_FONTS:
            for sep in synth2.SEPARATORS:
                fnt = synth.font(name, 30)
                self.assertTrue(synth.has_glyph(fnt, synth2.F.separator(fnt, sep)), (name, sep))

    def test_restyle_keeps_thin_text_without_an_outline(self):
        # audit 5 F2 (item 654): thin glyphs whose anti-aliased edge is baked dark at full alpha are no outline
        from PIL import Image, ImageDraw
        fnt = synth.font(str(synth.EN_FONTS[0]), 16)
        im = Image.new('L', (200, 30), 0)
        ImageDraw.Draw(im).text((4, 4), 'www.why.com', font=fnt, fill=255)
        f = np.asarray(im, np.float32) / 255
        lab = (f > .05).astype(np.float32)
        rgb = f[..., None] * np.float32([235, 235, 235])  # the rim dark, at full alpha (before: 41% of it kept)
        keep = synth2._fill_share(rgb, lab, lab)
        self.assertTrue((keep == 1).all())


class TwoGraphicsMaps(unittest.TestCase):
    """12-07 late (Gemini's review; the owner let the host apply the corner zone): beside the combined graphics
    labels, 'deco' (lines, frames, decorations) and 'mark' (every mark's ink wherever it stands)."""

    def test_a_mark_is_a_mark_anywhere_and_a_line_is_not(self):
        none = np.zeros((H, W), np.float32)
        for at, corner in (((200, 150), True), ((W // 2, H // 2), False)):
            mk = none.copy()
            cv2.circle(mk, at, 60, 1., -1)
            it = finish((none, None, False, mk))
            self.assertGreater(int((it['mark_net'] >= synth2.GRAPHIC).sum()), 1500, at)
            self.assertEqual(int((it['graphic_net'] >= synth2.GRAPHIC).sum()) > 1500, corner, at)
            # the mark's ink is not a decoration: 'no' there, asked
            ink = it['mark_net'] >= synth2.GRAPHIC
            self.assertFalse((it['deco_net'] > 0).any() or (it['deco_ignore'] > 0)[ink].any(), at)
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        rule = none.copy()
        rule[ys.max() + 14:ys.max() + 20, xs.min():xs.max()] = 1.
        it = finish((t, rule, False))
        line = it['deco_net'] >= synth2.GRAPHIC
        self.assertTrue(np.array_equal(it['deco_net'], it['graphic_net']) and line.sum() > 100)
        self.assertFalse((it['mark_net'] > 0).any() or (it['mark_ignore'] > 0)[line].any())
        # letters are 'ignore' in all three
        letters = it['stroke_net'] >= E.CUT
        for k in ('graphic', 'deco', 'mark'):
            self.assertTrue((it[k + '_ignore'] > 0)[letters].all(), k)

    def test_the_combined_map_is_the_lines_and_the_corners_marks(self):
        # on generated pictures: nothing is 'yes' in both new maps, the combined 'yes' is 'yes' in one of them, and
        # a decoration is 'yes' in the combined map wherever it is 'yes'
        ds = synth2.Pictures2(1, seed=900005, split='test')
        seen = 0
        for i in range(12):
            it = ds[i]
            g, d, m = (it[k + '_net'] >= synth2.GRAPHIC for k in ('graphic', 'deco', 'mark'))
            self.assertFalse((d & m).any(), i)
            self.assertFalse((g & ~d & ~m).any(), i)
            self.assertFalse((d & ~g).any(), i)
            for k in ('graphic', 'deco', 'mark'):
                self.assertFalse(((it[k + '_net'] >= synth2.GRAPHIC) & (it[k + '_ignore'] > 0)).any(), (i, k))
            seen += int(g.any())
        self.assertGreater(seen, 0)

    def test_a_pasted_corner_mark_lies_in_the_zone(self):
        # also on a portrait picture, where a mark sized by the height is wide (audit 12-07 late)
        ds = synth2.Pictures2(1, seed=900006, split='test')
        ds.active = (0, 0, 1080, 1920)
        marks = 0
        for seed in range(12):
            plate = np.full((1920, 1080, 3), GREY, np.float32)
            text, mark = np.zeros((1920, 1080), np.float32), np.zeros((1920, 1080), np.float32)
            ds._paste_mark(np.random.default_rng(seed), plate, text, mark, 1080, 1920, [])
            ink = mark > .02  # a mark that is letters goes into the text map, with the words beside any mark
            marks += int(ink.any())
            self.assertTrue(synth2.corner_zone(1920, 1080)[ink].all(), seed)
        self.assertGreater(marks, 3)

    def test_wide_side_bars_are_found_and_a_logo_strip_lies_inside_them(self):
        # an upright video in a wide frame: 34% a side (second review 12-07: over 30% the bars were not seen)
        plate = np.full((H, W, 3), GREY, np.float32)
        b = int(.34 * W)
        plate[:, :b] = plate[:, W - b:] = 3.
        self.assertEqual(synth2._active(plate), (b, 0, W - b, H))
        plate[:, :int(.45 * W)] = plate[:, W - int(.45 * W):] = 3.
        self.assertEqual(synth2._active(plate), (0, 0, W, H))  # no bars that wide: the picture's own dark sides
        tall = np.full((H, W, 3), GREY, np.float32)
        tall[:int(.34 * H)] = tall[H - int(.34 * H):] = 3.
        self.assertEqual(synth2._active(tall), (0, 0, W, H))
        # the logo recipe's strips: no mark's ink on a bar
        ds = synth2.Pictures2(1, seed=900008, split='test')
        barred = 0
        with mock.patch.object(synth2, 'BARE', 0.), mock.patch.object(synth2, 'RECIPE_SLOTS', ['logo']), \
                mock.patch.object(synth2, 'DOMAIN_SLOTS', ['live']):
            for i in range(60):
                if barred >= 4:
                    break
                it = ds[i]
                h, w = it['rgb'].shape[:2]
                x0, y0, x1, y1 = ds.active
                if (x0, y0, x1, y1) == (0, 0, w, h):
                    continue
                barred += 1
                inside = np.zeros((synth2.GH, synth2.GW), bool)
                inside[int(np.ceil(y0 * synth2.GH / h)):y1 * synth2.GH // h,
                       int(np.ceil(x0 * synth2.GW / w)):x1 * synth2.GW // w] = True
                out = cv2.erode((~inside).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
                self.assertFalse((it['mark_net'] >= synth2.GRAPHIC)[out].any(), i)
        self.assertGreaterEqual(barred, 2)

    def test_a_marks_fine_gaps_are_ignore_and_a_rings_inside_is_no(self):
        none = np.zeros((H, W), np.float32)
        mk = none.copy()
        mk[100:220, 100:160] = 1.
        mk[100:220, 162:222] = 1.  # two bars 2 px apart: one network pixel
        it = finish((none, None, False, mk))
        gap = np.zeros((synth2.GH, synth2.GW), bool)
        gap[55:105, 80:81] = True
        self.assertTrue(((it['mark_net'] >= synth2.GRAPHIC) | (it['mark_ignore'] > 0))[gap].all())
        ring = none.copy()
        cv2.circle(ring, (200, 180), 90, 1., 14)
        it = finish((none, None, False, ring))
        mid = np.s_[80:100, 90:110]
        self.assertFalse((it['mark_net'] > 0)[mid].any() or (it['mark_ignore'] > 0)[mid].any())
        self.assertGreater(int((it['mark_net'] >= synth2.GRAPHIC).sum()), 1000)

    def test_a_mark_beside_text_in_the_middle_is_a_mark(self):
        # by the corner zone it is 'ignore' (a decoration of the text, perhaps); the marks' map has no zone
        t = word('CHANNEL', 2., at=(W // 2, H // 2))
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (W // 2 - 120, H // 2 - 20), 60, 1., -1)
        it = finish((t, None, False, mk))
        self.assertFalse((it['graphic_net'] >= synth2.GRAPHIC).any())
        self.assertGreater(int((it['mark_net'] >= synth2.GRAPHIC).sum()), 1500)

    def test_a_glows_faint_surround_is_no(self):
        # opacity under LETTER around the letters: asked, 'no' (from .02 a blurred title's whole halo was 'ignore')
        t = word('TITLE', 3., at=(500, 500))
        glow = np.maximum(t, .15 * (cv2.GaussianBlur(t, (0, 0), 25) > .02))
        it = finish((glow, None, False))
        halo = (E.to_net(((glow > .1) & (glow < .2)).astype(np.float32)) > .99)
        far = cv2.erode(halo.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0
        self.assertGreater(int(far.sum()), 500)
        self.assertFalse((it['graphic_ignore'] > 0)[far].any() or (it['graphic_net'] > 0)[far].any())
        self.assertTrue((it['graphic_ignore'] > 0)[E.to_net((t > .9).astype(np.float32)) > .99].all())

    def test_a_drawn_ground_under_text_may_be_tiled(self):
        # its own draws: with a share of 0 every picture is as before, with 1 the drawn grounds with text change
        ds = synth2.Pictures2(1, seed=900003, split='test')
        with mock.patch.object(synth2, 'BARE', 0.), mock.patch.object(synth2, 'DOMAIN_SLOTS', ['flat', 'live']):
            with mock.patch.object(synth2, 'TILED_TEXT', 0.):
                off = [(ds[i]['rgb'], ds.domain) for i in range(8)]
            with mock.patch.object(synth2, 'TILED_TEXT', 1.):
                on = [(ds[i], ds.domain) for i in range(8)]
        for (a, dom), (b, _) in zip(off, on):
            self.assertEqual(np.array_equal(a, b['rgb']), dom == 'live', dom)
        self.assertTrue(any((b['stroke_net'] >= E.CUT).any() for b, dom in on if dom == 'flat'))


if __name__ == '__main__':
    unittest.main()
