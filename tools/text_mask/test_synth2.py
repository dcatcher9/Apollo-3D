"""synth2's label rules on drawn cases (audit 12-04, audit 2): the badge rule for plates and marks (a joined one takes
its text's element), the focus and small-text rules for text of the scene (no below SMALL_NO, ignore up to SMALL_H),
the close layouts' separate units and the keep-away distance; audit 3: the rules at the picture's true shape, a
drawing's leftover ink and the units a separator joins."""
import unittest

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
    """_finish2 over drawings [(text, plate map or None, scene, defocus[, mark map])] painted on a grey picture in
    order, each plate dark under its text, each mark white; by default a seed whose first draw (the
    final blur) is above 0.3, so no blur. sep: the plates are separator lines."""
    w, h = size
    plate = np.full((h, w, 3), GREY, np.float32)
    drawn = []
    for t, pl, scene, defocus, *mk in drawings:
        mk = mk[0] if mk else None
        before = plate.copy()
        if pl is not None:
            plate = plate * (1 - pl[..., None]) + 25 * pl[..., None]
        plate = plate * (1 - t[..., None]) + 240 * t[..., None]
        if mk is not None:
            plate = plate * (1 - mk[..., None]) + 240 * mk[..., None]
        drawn.append(dict(t=t, mk=mk, pl=pl, box=np.s_[0:h, 0:w], crop=before.copy(), scene=scene, defocus=defocus,
                          sep=sep))
    rng = np.random.default_rng(seed)
    assert seed != 0 or np.random.default_rng(0).random() >= .3
    ds = synth2.Pictures2.__new__(synth2.Pictures2)
    return ds._finish2(rng, plate, drawn, 'test', w, h)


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
    def test_tight_box_is_part_of_its_text(self):
        t = word('SUBTITLE LINE', 2.)
        it = finish((t, box_around(t, int(.5 * h_full(t))), False, 0.))
        self.assertTrue(by_role(it, 'plate'))
        for s in by_role(it, 'plate'):
            self.assertEqual((s[0], s[6]), ('yes', ''), s)
        units = {s[3] for s in it['stats'] if s[0] == 'yes'}
        self.assertEqual(len(units), 1, it['stats'])

    def test_wide_box_is_ignored_as_a_whole(self):
        t = word('SUBTITLE LINE', 2.)
        it = finish((t, box_around(t, int(3 * h_full(t))), False, 0.))
        for s in by_role(it, 'plate'):
            self.assertEqual((s[0], s[6]), ('ignore', 'reach'), s)
        self.assertTrue(all(s[0] == 'yes' for s in by_role(it, 'text')), it['stats'])

    def test_blurred_scene_text_is_no(self):
        t = word('OPEN TODAY', 2.)
        h_net = E.measure(E.to_net(t))[1]
        sharp = finish((t, None, True, 0.))
        self.assertTrue(all(s[0] == 'yes' for s in by_role(sharp, 'scene')), sharp['stats'])
        to_net = (E.GW / W * E.GH / H) ** .5
        blurred = finish((t, None, True, 1.2 * synth2.BLUR_NO * h_net / to_net))
        self.assertTrue(all(s[0] == 'no' and s[6] == 'focus' for s in by_role(blurred, 'scene')), blurred['stats'])
        between = finish((t, None, True, (synth2.BLUR_YES + synth2.BLUR_NO) / 2 * h_net / to_net))
        self.assertTrue(all(s[0] == 'ignore' for s in by_role(between, 'scene')), between['stats'])

    def test_small_isolated_scene_text_is_no(self):
        t = word('AB', .9)
        h_net = E.measure(E.to_net(t))[1]
        self.assertTrue(E.YES_H <= h_net < synth2.SMALL_H, h_net)
        scene = finish((t, None, True, 0.))
        self.assertEqual([(s[0], s[6]) for s in by_role(scene, 'scene')], [('no', 'small')])
        overlay = finish((t, None, False, 0.))
        self.assertEqual([s[0] for s in by_role(overlay, 'text')], ['yes'])
        long = finish((word('A LONGER SIGN TEXT', .9), None, True, 0.))
        self.assertTrue(all(s[6] != 'small' for s in by_role(long, 'scene')), long['stats'])

    def test_blurred_scene_text_halo_is_no_not_ignore(self):
        # a sign blurred by half its glyph height (the sheet's case): its halo, which no element claims, is no too
        t = word('OPEN TODAY', 2.)
        h_net = E.measure(E.to_net(t))[1]
        to_net = (E.GW / W * E.GH / H) ** .5
        sigma = .5 * h_net / to_net
        it = finish((cv2.GaussianBlur(t, (0, 0), sigma), None, True, sigma))
        self.assertTrue(it['stats'] and all(s[0] == 'no' for s in it['stats']), it['stats'])
        self.assertEqual(int(it['ignore_net'].sum()), 0)

    def test_joined_plate_takes_its_texts_element(self):
        t = word('SUBTITLE LINE', 2.)
        pl = box_around(t, int(.5 * h_full(t)))
        it = finish((t, pl, False, 0.))
        on_text = it['element'][t > .5]
        only_plate = it['element'][(pl > 0) & (t == 0)]
        self.assertTrue(on_text.min() > 0 and len(set(on_text.tolist())) == 1, set(on_text.tolist()))
        self.assertEqual(set(only_plate.tolist()) - {0}, set(on_text.tolist()))

    def test_mark_reach(self):
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        for gap, want in ((.5, 'yes'), (4., 'ignore')):
            mk = np.zeros((H, W), np.float32)
            x = int(xs.max() + gap * h)
            cv2.circle(mk, (x + int(h / 2), int((ys.min() + ys.max()) / 2)), int(h / 2), 1., -1)
            it = finish((t, None, False, 0., mk))
            self.assertEqual([s[0] for s in by_role(it, 'mark')], [want], (gap, it['stats']))
            if want == 'yes':
                self.assertEqual(len({s[3] for s in it['stats'] if s[0] == 'yes'}), 1, it['stats'])

    def test_small_band_is_ignored(self):
        for scale in np.arange(.9, 2., .05):
            t = word('AB', float(scale))
            if synth2.SMALL_NO <= E.measure(E.to_net(t))[1] < synth2.SMALL_H:
                break
        else:
            self.fail('no scale gives a height in the band')
        it = finish((t, None, True, 0.))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'scene')], [('ignore', 'small')])
        h_net = E.measure(E.to_net(t))[1]
        to_net = (E.GW / W * E.GH / H) ** .5
        blurred = finish((t, None, True, 1.2 * synth2.BLUR_NO * h_net / to_net))  # small, blurred: focus too
        self.assertEqual([(s[0], s[6]) for s in by_role(blurred, 'scene')], [('no', 'focus')])

    def test_close_layouts_are_separate_units(self):
        many = 0
        for seed in range(6):
            rng = np.random.default_rng(seed)
            plate = np.full((H, W, 3), GREY, np.float32)
            a = np.zeros((H, W), np.float32)
            synth2._close_layout(rng, W, H, plate, a)
            it = finish((a, None, False, 0.))
            many += len({s[3] for s in it['stats'] if s[0] == 'yes'}) >= 2
        self.assertGreaterEqual(many, 4)

    def test_lines_between_columns_join_their_text(self):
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
        it = finish((t, pl, False, 0.))
        self.assertEqual({s[0] for s in by_role(it, 'plate')}, {'yes'}, it['stats'])
        on_text = set(it['element'][t > .5].tolist()) - {0}
        on_line = set(it['element'][(pl > .5) & (t < .02)].tolist())
        self.assertTrue(on_line and on_line <= on_text, (on_line, on_text))
        # the lines join the columns they separate into one unit (REDESIGN section 4; audit 3 S3)
        self.assertEqual(len({s[3] for s in it['stats'] if s[0] == 'yes'}), 1, it['stats'])

    def test_level_separators_join_their_text(self):
        """Every kind of level separator (owner 12-05) is a stroke of its text, takes its element and joins the text
        it separates into one unit, at several seeds."""
        for kind in synth2.RULE_KINDS:
            drawn = 0
            for seed in range(6):
                plate = np.full((H, W, 3), GREY, np.float32)
                t, pl = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
                synth2._level_rules(np.random.default_rng(seed), W, H, plate, t, pl, kind=kind)
                if pl.max() < .5:
                    continue
                drawn += 1
                it = finish((t, pl, False, 0.))
                self.assertEqual({s[0] for s in by_role(it, 'plate')}, {'yes'}, (kind, seed, it['stats']))
                on_text = set(it['element'][t > .5].tolist()) - {0}
                on_line = set(it['element'][(pl > .5) & (t < .02)].tolist())
                self.assertTrue(on_line and on_line <= on_text, (kind, seed, on_line, on_text))
                self.assertEqual(len({s[3] for s in it['stats'] if s[0] == 'yes'}), 1, (kind, seed, it['stats']))
            self.assertGreaterEqual(drawn, 4, kind)

    def test_separator_pictures_label_their_lines(self):
        """The separator test part: most pictures hold separator lines, nearly all of their pixels 'yes'."""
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
        self.assertGreater(yes, .95 * line)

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

    def test_separator_map_is_blurred_as_the_stroke(self):
        """Under the final blur the separator map spreads as the stroke does, so a line's blurred fringe counts as
        the line, not as glyph pixels (audit 12-05: a smoothed edge's network pixel, under the cut, the blur lifts
        past it in the stroke; 6% of the combined trial's yes line pixels)."""
        def strong(s):  # the final blur drawn, near its widest (a 1-px-wide fringe reaches the cut)
            r = np.random.default_rng(s)
            return r.random() < .3 and r.uniform(.3, .8) > .75
        seed = next(s for s in range(1000) if strong(s))
        t = word('CHANNEL', 2.)
        ys, xs = np.nonzero(t > .1)
        x = int(xs.max() + .4 * h_full(t))
        text = cv2.dilate((E.to_net(t) > 0).astype(np.uint8), np.ones((7, 7), np.uint8)) > 0
        seen = 0
        for dx in range(4):  # the line at every offset to the network's pixels
            pl = np.zeros((H, W), np.float32)
            pl[ys.min():ys.max() + 1, x + dx:x + dx + 4] = 1.
            pl[ys.min():ys.max() + 1, x + dx + 4] = .22  # a smoothed edge: a network pixel under the cut
            it = finish((t, pl, False, 0.), seed=seed, sep=True)
            near = cv2.dilate((E.to_net(pl) > 0).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
            line = (it['stroke_net'] >= E.CUT) & near & ~text
            seen += int(line.sum())
            self.assertEqual(int((line & (it['sep_net'] < E.CUT)).sum()), 0, dx)
        self.assertGreater(seen, 0)

    def test_thin_line_beside_text_joins_it(self):
        t = word('CHANNEL', 2.)
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        x = int(xs.max() + .4 * h)
        pl[ys.min():ys.max() + 1, x:x + 2] = 1.  # one network pixel wide at half size
        it = finish((t, pl, False, 0.))
        self.assertEqual([s[0] for s in by_role(it, 'plate')], ['yes'], it['stats'])
        self.assertEqual(set(it['element'][pl > .5].tolist()) - {0}, set(it['element'][t > .5].tolist()) - {0})
        self.assertFalse(it['ignore'][pl > .5].any())

    def test_portrait_dashes_join_their_title(self):
        # a 9:16 picture's title with dashes 0.3 glyph heights out and 0.6 long (item 353, -THE NEXT DAY-): within
        # the badge reach at the picture's true shape, though 2.7 heights at the network's squeezed size (audit 3 D0)
        size = (1080, 1920)
        t = word('THE NEXT DAY', 2., at=(200, 900), size=size)
        ys, xs = np.nonzero(t > .1)
        h = ys.max() - ys.min() + 1
        pl = np.zeros(size[::-1], np.float32)
        y = int((ys.min() + ys.max()) / 2)
        for x0, x1 in ((xs.min() - .9 * h, xs.min() - .3 * h), (xs.max() + .3 * h, xs.max() + .9 * h)):
            pl[y - 4:y + 4, int(x0):int(x1)] = 1.
        it = finish((t, pl, False, 0.), size=size)
        self.assertEqual(it['squeeze'], synth2.squeeze(*size))
        self.assertTrue(by_role(it, 'text') and all(s[0] == 'yes' for s in by_role(it, 'text')), it['stats'])
        self.assertTrue(by_role(it, 'plate') and all(s[0] == 'yes' for s in by_role(it, 'plate')), it['stats'])
        self.assertEqual(len({s[3] for s in it['stats'] if s[0] == 'yes'}), 1, it['stats'])
        self.assertFalse(it['ignore'][pl > .5].any())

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
        it = finish((t, None, False, 0.))
        line = (t > 0) & (t0 == 0)
        t = t0
        self.assertFalse(it['ignore'][line].any(), it['stats'])
        self.assertEqual(set(it['element'][line].tolist()) - {0}, set(it['element'][t > .5].tolist()) - {0})
        self.assertIn('leftover', {s[6] for s in it['stats']})

    def test_unreadable_scene_text_is_no(self):
        # scene text faint past reading, with no element at all: 'no' everywhere, not 'ignore' (audit 3 S2)
        t = word('OPEN TODAY', 2.) * .2
        it = finish((t, None, True, 0.))
        self.assertEqual(int(it['ignore'].sum()), 0, it['stats'])

    def test_distance_is_a_disc(self):
        ink = np.zeros((E.GH, E.GW), bool)
        ink[100, 200] = True
        d = synth2._distance(ink)
        self.assertEqual(d[100, 210], 10.)
        self.assertAlmostEqual(float(d[106, 208]), 10., places=4)
        self.assertTrue(np.isinf(synth2._distance(np.zeros_like(ink))).all())

    def test_icon_before_its_word_joins_it(self):
        # an icon 1.2 h wide 0.5 h before its word joins it; one wider than ICON heights is ignored for size (audit 4
        # D6)
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mid = int((ys.min() + ys.max()) / 2)
        for side, want, why in ((1.2, 'yes', ''), (2.6, 'ignore', 'size')):
            mk = np.zeros((H, W), np.float32)
            x1 = int(xs.min() - .5 * h)
            r = int(side * h / 2)
            cv2.rectangle(mk, (x1 - 2 * r, mid - r), (x1, mid + r), 1., -1)
            it = finish((t, None, False, 0., mk))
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

    def test_pill_behind_a_letterless_icon_is_ignored(self):
        # a logo with no word: the pill takes its icon's verdict, not 'no' (audit 4 F5 put the pill in the plates)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (300, 300), 40, 1., -1)
        pl = np.zeros((H, W), np.float32)
        pl[240:360, 230:370] = 1.
        it = finish((np.zeros((H, W), np.float32), pl, False, 0., mk))
        self.assertEqual(sorted((s[4], s[0]) for s in it['stats']), [('mark', 'ignore'), ('plate', 'ignore')],
                         it['stats'])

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
        it = finish((t, None, False, 0., mk))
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
        drawn = [dict(t=t, mk=mk, pl=None, box=np.s_[0:h, 0:w], crop=before, scene=False, defocus=0.)]
        assert np.random.default_rng(0).random() >= .3
        ds = synth2.Pictures2.__new__(synth2.Pictures2)
        it = ds._finish2(np.random.default_rng(0), page, drawn, 'test', w, h)
        marks = by_role(it, 'mark')
        self.assertEqual([m[0] for m in marks], ['no'], it['stats'])
        self.assertEqual(int(it['stroke'][mk > 0].max()), 0, it['stats'])

    def test_a_piece_cut_by_the_edge_is_ignored(self):
        # owner 12-04 (test pictures 8 and 41): a tilted line with under EDGE_GLYPHS glyphs inside the picture
        t = word('AB', 2.5, at=(W - 30, 500))
        it = finish((t, None, False, 0.))
        self.assertEqual({s[0] for s in by_role(it, 'text')}, {'yes'}, it['stats'])  # not marked: asked
        h, w = H, W
        page = np.full((h, w, 3), GREY, np.float32) * (1 - t[..., None]) + 240 * t[..., None]
        drawn = [dict(t=t, mk=None, pl=None, box=np.s_[0:h, 0:w], crop=np.full((h, w, 3), GREY, np.float32),
                      scene=False, defocus=0., piece=True)]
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


if __name__ == '__main__':
    unittest.main()
