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
import model2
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


class Upright(unittest.TestCase):
    """A picture is read at the network shape nearest its own, a portrait upright (owner 12-08)."""

    def test_the_networks_size_follows_the_shape(self):
        self.assertEqual(E.net_size(1080, 1920), (E.GH, E.GW))
        self.assertEqual(E.net_size(1080, 1080), (704, 704))
        self.assertEqual(E.net_size(1080, 1440), (608, 832))
        self.assertEqual(E.net_size(1200, 1920), (E.GH, E.GW))
        self.assertEqual(E.net_size(1440, 3440), (448, 1088))
        self.assertEqual(E.net_size(1080, 3840), (384, 1344))
        self.assertEqual(E.net_size(1350, 1080), (832, 608))
        for r, c in E.SHAPES:
            self.assertEqual(E.net_size(r, c), (r, c))  # of the network's picture itself
            self.assertEqual(E.net_size(r // E.CELL, c // E.CELL), (r, c))  # and of its cells
            self.assertEqual((r % 32, c % 32), (0, 0))
            self.assertLessEqual(r * c, E.GH * E.GW)
        self.assertEqual(E.net_size(1920, 1080), (E.GW, E.GH))
        self.assertEqual(E.net_size(E.GW, E.GH), (E.GW, E.GH))  # of the network's picture itself
        self.assertEqual(E.area_mean(np.zeros((1920, 1080), np.float32)).shape, (E.GW, E.GH))
        self.assertEqual(E.net_picture(np.zeros((1350, 1080, 3), np.uint8)).shape, (832, 608, 3))
        self.assertAlmostEqual(synth2.squeeze(1080, 1080), 1., delta=.01)
        self.assertAlmostEqual(synth2.squeeze(3840, 1080), 1., delta=.03)
        self.assertAlmostEqual(synth2.squeeze(1080, 1920), 1., delta=.01)
        self.assertAlmostEqual(synth2.squeeze(1920, 1080), 1., delta=.01)
        self.assertEqual(synth2._geo(1080, 1920)[:2], (544, 967))

    def test_an_upright_pictures_labels_lie_on_its_picture(self):
        """Every map of a portrait item is upright, and its stroke target is the picture's strokes reduced as the
        picture is: the labels and the picture cannot be turned against each other."""
        ds = synth2.Pictures2(1, seed=27, split='train')
        seen = 0
        for k in range(60):
            W, H = ds.size(k)
            if H <= W:
                continue
            it = ds[k]
            size = E.net_size(H, W)
            self.assertGreater(size[0], size[1])
            cells = (size[0] // E.CELL, size[1] // E.CELL)
            for key in ('stroke_net', 'ignore_net', 'element_net', 'deco_net', 'deco_ignore', 'lone_net', 'area'):
                self.assertEqual(it[key].shape, size, key)
            self.assertEqual(it['in_unit'].shape, cells)
            self.assertEqual(it['wordless'].shape, cells)
            self.assertEqual(it['links'].shape, (4,) + cells)
            self.assertEqual(it['rgb'].shape[:2], (H, W))
            down = np.rint(E.area_mean(it['stroke'].astype(np.float32)))
            self.assertLessEqual(float(np.abs(down - it['stroke_net'].astype(np.float32)).max()), 1., k)
            if (it['stroke_net'] >= E.CUT).any():
                seen += 1
            if seen >= 3:
                break
        self.assertGreaterEqual(seen, 3)

    def test_the_tiers_fold_is_undone(self):
        import evaluate2 as V
        for r, c in E.SHAPES:
            a = 1 + np.arange(r * c).reshape(r, c)
            self.assertEqual(V._fold(a, 'stroke').shape, (E.GH, E.GW))
            self.assertTrue(np.array_equal(V._unfold(V._fold(a, 'stroke'), 'stroke', (r, c)), a))
            rgb = (1 + np.arange(r * c * 3) % 250).reshape(r, c, 3).astype(np.uint8)
            self.assertEqual(V._fold(rgb, 'rgb').shape, (E.GH, E.GW, 3))
            self.assertTrue(np.array_equal(V._unfold(V._fold(rgb, 'rgb'), 'rgb', (r, c)), rgb))
            links = 1 + np.arange(r * c // 4).reshape(4, r // 4, c // 4)
            self.assertEqual(V._fold(links, 'links').shape, (4, E.CH, E.CW))
            self.assertTrue(np.array_equal(V._unfold(V._fold(links, 'links'), 'links', (r, c)), links))
            cells = 1 + np.arange(r * c // 16).reshape(r // 4, c // 4)
            self.assertTrue(np.array_equal(V._unfold(V._fold(cells, 'in_unit'), 'in_unit', (r, c)), cells))
        level = np.zeros((E.GH, E.GW))
        self.assertIs(V._fold(level, 'stroke'), level)


class ShortDashes(unittest.TestCase):
    """A dash or bar on a line of text shorter than DASH glyph heights is text (owner 12-08)."""

    def all_painted_is_labelled(self, plate, alpha, plates, seed):
        painted = np.abs(plate - 90.).max(2) > 40  # the ground is grey 90
        self.assertFalse((painted & (alpha < .2) & (plates < .2)).any(), seed)

    def test_a_dividers_short_rules_are_text_and_its_long_ones_lines(self):
        short = long = 0
        for seed in range(40):
            rng = np.random.default_rng(seed)
            W, H = 1920, 1080
            plate = np.full((H, W, 3), 90., np.float32)
            alpha, plates = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
            synth2._level_rules(rng, W, H, plate, alpha, plates, kind='divider')
            if not alpha.any():
                continue
            self.all_painted_is_labelled(plate, alpha, plates, seed)
            if plates.any():  # the long rules: lines, each at least DASH glyph heights
                ys, xs = np.nonzero(plates > .5)
                glyph = np.ptp(np.nonzero(alpha > .5)[0]) + 1
                n, _, st, _ = cv2.connectedComponentsWithStats((plates > .5).astype(np.uint8))
                self.assertTrue(all(st[k, cv2.CC_STAT_WIDTH] >= 2. * glyph for k in range(1, n)), seed)
                long += 1
            else:  # the short rules are in the text label: its first piece from the left is a dash
                rows = np.nonzero(alpha > .5)[0]
                glyph = np.ptp(rows) + 1
                n, _, st, _ = cv2.connectedComponentsWithStats((alpha > .5).astype(np.uint8))
                first = min(range(1, n), key=lambda k: st[k, cv2.CC_STAT_LEFT])
                self.assertLess(st[first, cv2.CC_STAT_HEIGHT], .5 * glyph, seed)
                self.assertLess(st[first, cv2.CC_STAT_WIDTH], 2. * glyph, seed)
                short += 1
        self.assertGreater(short, 5)
        self.assertGreater(long, 5)

    def test_the_bars_between_items_are_text(self):
        rng = np.random.default_rng(3)
        W, H = 1920, 1080
        plate = np.full((H, W, 3), 90., np.float32)
        alpha, plates = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
        synth2._level_rules(rng, W, H, plate, alpha, plates, kind='bars')
        self.assertTrue(alpha.any())
        self.assertFalse(plates.any())
        self.all_painted_is_labelled(plate, alpha, plates, 3)
        glyph = np.ptp(np.nonzero(alpha > .5)[0]) + 1
        n, _, st, _ = cv2.connectedComponentsWithStats((alpha > .5).astype(np.uint8))
        bars = [k for k in range(1, n) if st[k, cv2.CC_STAT_HEIGHT] >= .6 * glyph
                and st[k, cv2.CC_STAT_WIDTH] <= .2 * st[k, cv2.CC_STAT_HEIGHT]]
        self.assertGreaterEqual(len(bars), 1)  # the bars themselves are in the label, not the words alone

    def test_a_time_cards_dashes_become_text_and_its_underline_stays(self):
        lab, pla = np.zeros((60, 400), np.float32), np.zeros((60, 400), np.float32)
        lab[20:40, 150:250] = 1.  # the glyphs: 20 high
        pla[29:31, 110:140] = 1.  # a dash 30 long on the middle line, before the text
        pla[29:31, 260:290] = 1.  # and after it
        pla[46:48, 150:250] = 1.  # a line under the text
        pla[29:31, 300:390] = 1.  # a rule 90 long on the middle line: 4.5 glyph heights, a line
        got_lab, got_pla = synth2._short_dashes(lab, pla)
        self.assertTrue(got_lab[30, 120] > .5 and got_lab[30, 270] > .5)
        self.assertFalse(got_pla[29:31, 110:140].any() or got_pla[29:31, 260:290].any())
        self.assertTrue(got_pla[47, 200] > .5 and got_lab[47, 200] == 0)
        self.assertTrue(got_pla[30, 350] > .5 and got_lab[30, 350] == 0)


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
        # within reach a stroke of the word (why ''); past it a lone mark, an element and a unit of its own
        for gap, want in ((.5, ''), (4., 'alone')):
            mk = np.zeros((H, W), np.float32)
            x = int(xs.max() + gap * h)
            cv2.circle(mk, (x + int(h / 2), int((ys.min() + ys.max()) / 2)), int(h / 2), 1., -1)
            it = finish((t, None, False, mk))
            self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('yes', want)], (gap, it['stats']))
            self.assertEqual(bool((it['lone_net'] > 0).any()), want == 'alone', gap)
            if not want:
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
        """No long level separator (rules, dividers, underlines) is text (owner 12-06), at several seeds. A dash or
        bar shorter than two glyph heights is text (owner 12-08, ShortDashes): the bars always, half the dividers."""
        for kind in synth2.RULE_KINDS:
            drawn = 0
            for seed in range(12 if kind == 'divider' else 6):
                plate = np.full((H, W, 3), GREY, np.float32)
                t, pl = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
                synth2._level_rules(np.random.default_rng(seed), W, H, plate, t, pl, kind=kind)
                if pl.max() < .5:
                    continue
                drawn += 1
                self.not_text(finish((t, pl, False), sep=True), t, pl, (kind, seed))
            if kind == 'bars':
                self.assertEqual(drawn, 0, kind)  # every bar is short: text
            else:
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
            synth2.LOW = 0.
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
        t[int(ys.max() + .3 * h), xs.min():xs.max()] = .7  # at .4 it is hardly seen: 'ignore' (elements.faint)
        line = (t > 0) & (t0 == 0)
        for pad in (.5, 3.):
            it = finish((t, box_around(t0, int(pad * h)), False))
            self.assertEqual(set(it['element'][line].tolist()) - {0}, set(it['element'][t0 > .5].tolist()) - {0}, pad)
            self.assertFalse(it['ignore'][line].any())

    def test_thin_part_of_a_drawing_is_not_text(self):
        # review 12-06: a large mark beside a word is not part of it (a lone mark, a unit of its own); a thin part of
        # it under the word does not join the word as a leftover
        t = word('CHANNEL', 2., at=(700, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (int(xs.min() - 3.2 * h), int(ys.mean())), int(2.6 * h), 1., -1)
        row = int(ys.max() + .3 * h)
        mk[row, xs.min():xs.max()] = .4
        it = finish((t, None, False, mk))
        self.assertNotIn('leftover', {s[6] for s in it['stats']}, it['stats'])
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('yes', 'size')], it['stats'])
        # the mark's line under the word puts both in one unit: a unit with letters is not wordless
        self.assertTrue((it['lone_net'] > 0).any() and not (it['wordless'] == 1).any())

    def test_mark_above_its_word_is_not_in_its_line(self):
        # owner 12-06: a mark is text only in a text line; an icon over a name is judged as a mark alone
        t = word('CHANNEL', 2., at=(700, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (int(xs.mean()), int(ys.min() - 1.1 * h)), int(.5 * h), 1., -1)
        it = finish((t, None, False, mk))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('yes', 'alone')], it['stats'])
        self.assertNotEqual(by_role(it, 'mark')[0][3], by_role(it, 'text')[0][3])  # a unit of its own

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
        # an icon 1.2 h wide 0.5 h before its word joins it; one wider than ICON heights is a lone mark (audit 4 D6),
        # 'yes' from LONE_MIN network pixels across and never 'no' (owner 12-06: a logo is never taught as not text)
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mid = int((ys.min() + ys.max()) / 2)
        for side, why in ((1.2, ''), (2.6, 'size'), (5., 'size')):
            mk = np.zeros((H, W), np.float32)
            x1 = int(xs.min() - .5 * h)
            r = int(side * h / 2)
            cv2.rectangle(mk, (x1 - 2 * r, mid - r), (x1, mid + r), 1., -1)
            it = finish((t, None, False, mk))
            got = [(s[0], s[6]) for s in by_role(it, 'mark')]
            want = 'yes' if not why or (2 * r + 1) * E.GH / H >= synth2.LONE_MIN + 2 else 'ignore'
            self.assertEqual(got, [(want, why)], (side, it['stats']))
            self.assertEqual(bool((it['lone_net'] > 0).any()), bool(why) and want == 'yes', side)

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
            self.assertFalse((it['deco_net'] > 0).any() or (it['deco_ignore'] > 0).any())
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
        # protected), a line beside the text is a line, letters and marks are 'ignore' on a box or off
        # it (the text output owns them), the picture's own background is 'no'
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        pl[ys.min() - 20:ys.max() + 20, xs.min() - 30:xs.max() + 30] = 1.
        it = finish((t, pl, False))
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        letters = it['stroke_net'] >= E.CUT
        self.assertFalse(g.any())
        self.assertTrue(ig[letters].all())
        self.assertLess(ig[E.to_net(pl) > .99].mean(), .5)  # the box itself is 'no'
        self.assertFalse(ig[ys.min() // 2 - 8, xs.min() // 2 - 12])
        # a rule under the text, and the lines of a frame around it, carry no letters: graphics
        rule = np.zeros((H, W), np.float32)
        rule[ys.max() + 14:ys.max() + 20, xs.min():xs.max()] = 1.
        it = finish((t, rule, False))
        g = it['deco_net'] >= synth2.GRAPHIC
        want = rule.sum() * it['deco_net'].size / rule.size
        self.assertTrue(.5 * want < g.sum() < 1.5 * want, (int(g.sum()), want))
        # a box and a rule in one drawing: only the rule
        it = finish((t, np.maximum(pl, np.roll(rule, 40, 0)), False))
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        self.assertTrue(.5 * want < g.sum() < 1.5 * want, (int(g.sum()), want))
        self.assertFalse(g[:20, :20].any() or ig[:20, :20].any())
        it = finish((t, None, False))
        self.assertFalse((it['deco_net'] > 0).any())
        self.assertTrue((it['deco_ignore'] > 0)[it['stroke_net'] >= E.CUT].all())
        # a lone mark, in a corner or in the middle, is the text output's: no line, 'ignore' on its ink alone
        for at in ((200, 150), (W // 2, H // 2)):
            mk = np.zeros((H, W), np.float32)
            cv2.circle(mk, at, 60, 1., -1)
            it = finish((np.zeros((H, W), np.float32), None, False, mk))
            ink = cv2.dilate((E.to_net(mk) > 0).astype(np.uint8), np.ones((7, 7), np.uint8)) > 0
            self.assertFalse((it['deco_net'] > 0).any(), at)
            self.assertTrue((it['deco_ignore'] > 0)[E.to_net(mk) > .99].all(), at)
            self.assertFalse((it['deco_ignore'] > 0)[~ink].any(), at)
        # a logo without a word on a pill of its own: the pill is its background, 'no' (owner 12-07)
        mk, pill = np.zeros((H, W), np.float32), np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 60, 1., -1)
        pill[70:230, 100:500] = 1.
        it = finish((np.zeros((H, W), np.float32), pill, False, mk))
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        self.assertTrue(not g.any() and ig[75, 100] and not ig[75, 200], 'the mark ignore, the pill beside it no')

    def test_graphics_size_rule_is_the_logos(self):
        # audit 12-06: a separator of text is a graphic however short (the size rule is the logos'); only a stub
        # under LINE_MIN network pixels is left, and it is 'ignore', never 'no'
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        for long, want in ((int(24 * H / E.GH), True), (int(8 * H / E.GH), False)):
            pl = np.zeros((H, W), np.float32)
            pl[ys.max() + 12:ys.max() + 18, xs.min():xs.min() + long] = 1.
            it = finish((t, pl, False), sep=True)
            g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
            self.assertEqual(bool(g.any()), want, long)
            line = E.to_net(pl) > .5
            self.assertTrue((g | ig)[line].all(), long)

    def test_letters_on_a_see_through_plate_are_not_graphics(self):
        # audit 12-06: a plate that barely shows is 'ignore', and neither are the letters on it (their ink moved
        # the picture, the plate did not)
        t = word('CHANNEL', 2., at=(400, 500))
        it = finish((t, .05 * box_around(t, 20), False))
        self.assertFalse((it['deco_net'] > 0).any())
        self.assertTrue((it['deco_ignore'] > 0)[it['stroke_net'] >= E.CUT].all())

    def test_a_small_logo_on_a_faint_plate_is_ignore_and_its_plate_no(self):
        # a small lone mark is 'ignore' for the text output; for the lines it is the text output's ('ignore'), and
        # the plate under it is its background, 'no' (owner 12-07)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 5, 1., -1)
        pl = np.zeros((H, W), np.float32)
        pl[100:200, 120:280] = .05
        it = finish((np.zeros((H, W), np.float32), pl, False, mk))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('ignore', 'alone')], it['stats'])
        self.assertFalse((it['deco_net'] > 0).any())
        near = cv2.dilate((E.to_net(mk) > 0).astype(np.uint8), np.ones((7, 7), np.uint8)) > 0
        self.assertFalse((it['deco_ignore'] > 0)[~near].any())

    def test_the_bright_bit_of_a_faint_logo_is_ignore(self):
        # fourth audit: a logo's size is the whole drawn logo's, so the small part of a large faint one that shows
        # is 'ignore' (measured on the part alone it would be a small logo: 'no')
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (200, 150), 80, .04, -1)
        cv2.circle(mk, (200, 150), 10, 1., -1)
        it = finish((np.zeros((H, W), np.float32), None, False, mk))
        self.assertFalse((it['deco_net'] > 0).any())
        self.assertTrue((it['deco_ignore'] > 0)[E.to_net((mk > .5).astype(np.float32)) > .99].all())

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
            g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
            self.assertTrue(g.any())
            self.assertTrue((g | ig)[E.to_net(inside) > .99].all())
            self.assertFalse(ig[:20, :20].any())
        # a lone rule across the picture and the picture's edges are not a box
        rule = np.zeros((H, W), np.float32)
        rule[int(ys.max()) + 20:int(ys.max()) + 26] = 1.
        it = finish((t, rule, False))
        self.assertLess((it['deco_ignore'] > 0).mean(), .1)
        # nor is half the picture a box because a rule from top to bottom and a stub at the left edge wall it in
        rule = np.zeros((H, W), np.float32)
        rule[:, W // 2:W // 2 + 6] = 1.
        rule[300:306, :50] = 1.
        it = finish((t, rule, False))
        self.assertLess((it['deco_ignore'] > 0).mean(), .1)

    def test_a_mark_on_a_plate_is_not_the_plate(self):
        # fifth audit: a mark's ink on a bar is not the bar's 'yes' (in the middle it is no logo either); owner
        # 12-07: the bar under a mark without a word is its background, 'no' like the plate behind text
        t = word('CHANNEL', 2., at=(W // 2, H // 2))
        pl = box_around(t, 60)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (int(xs.max()) + 35, int(ys.min()) - 30), 14, 1., -1)
        it = finish((np.zeros((H, W), np.float32), pl, False, mk))
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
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
                ds._paste_mark(np.random.default_rng(seed), plate, tx, mk, W, H, np.zeros((H, W), np.float32))
                self.assertEqual(bool(mk.any()), not typed, (stem, seed))
                if typed:
                    ys, xs = np.nonzero(tx > .5)
                    self.assertLess(len(ys), .8 * (np.ptp(ys) + 1) * (np.ptp(xs) + 1), seed)

    def test_letters_across_another_drawings_graphic_are_ignore(self):
        # fifth audit: a credit line across a logo, or over another drawing's bar: the letters are the text
        # output's, 'ignore' for the lines; the bar under them is still a line, the logo never was one
        zero = np.zeros((H, W), np.float32)
        mk = zero.copy()
        cv2.circle(mk, (220, 160), 70, 1., 8)
        pl = zero.copy()
        pl[420:580, 200:620] = 1.
        for first in ((zero, None, False, mk), (zero, pl, False)):
            at = (220, 160) if len(first) == 4 else (400, 500)
            it = finish(first, (word('ON', 1.5, at=at), None, False))
            g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
            letters = it['stroke_net'] >= E.CUT
            self.assertTrue(letters.any())
            self.assertEqual(bool(g.sum() > 1000), len(first) == 3)
            self.assertTrue(ig[letters].all() and not g[letters].any())

    def test_inside_of_a_frame_is_ignore(self):
        # audit 12-06: a frame's lines are graphics, what it encloses is 'ignore' (never 'no')
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        cv2.rectangle(pl, (int(xs.min()) - 40, int(ys.min()) - 40), (int(xs.max()) + 40, int(ys.max()) + 40), 1., 6)
        it = finish((t, pl, False))
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        self.assertTrue(g.any())
        inside = np.zeros((H, W), np.float32)
        inside[ys.min() - 30:ys.max() + 30, xs.min() - 30:xs.max() + 30] = 1.
        self.assertTrue((g | ig)[E.to_net(inside) > .99].all())
        self.assertFalse(ig[:20, :20].any())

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
                self.assertLess((ds[i]['deco_ignore'] > 0).mean(), .5, i)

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
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        rim = E.to_net(changed.astype(np.float32)) > .2
        self.assertFalse(g[rim].any())
        self.assertLess(ig[rim & (E.to_net(t) == 0)].mean(), .2)
        self.assertGreater(int(g[E.to_net(rule) > .99].sum()), 100)  # the rule is still a graphic

    def test_black_bars_are_found(self):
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

    def test_the_box_of_a_short_line_is_a_background_too(self):
        # Gemini's review 12-07: a short line's own box carries under BACK of its drawing's letters
        long_, short = word('CHANNEL NAME HERE', 2., at=(700, 400)), word('A', 2., at=(700, 600))
        t = np.maximum(long_, short)
        self.assertLess((short > .02).sum(), synth2.BACK * (t > .02).sum())
        box = box_around(short, 20)
        it = finish((t, np.maximum(box_around(long_, 20), box), False))
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        self.assertFalse(g.any())
        self.assertLess(ig[E.to_net(box) > .99].mean(), .5)
        # the same when an outline or glow joins each word into one piece (audit 12-07)
        fat = [cv2.dilate(x, np.ones((13, 13), np.uint8)) for x in (long_, short)]
        it = finish((np.maximum(*fat), np.maximum(box_around(fat[0], 20), box_around(fat[1], 20)), False))
        self.assertFalse((it['deco_net'] >= synth2.GRAPHIC).any())
        # a rule that only the foot of a letter touches stays a graphic
        ys, xs = np.nonzero(long_ > .1)
        rule = np.zeros((H, W), np.float32)
        rule[ys.max() - 2:ys.max() + 6, xs.min():xs.max()] = 1.
        it = finish((long_, rule, False))
        self.assertGreater(int((it['deco_net'] >= synth2.GRAPHIC).sum()), 100)

    def test_the_ground_off_the_graphics_is_no(self):
        # owner 12-07: the ground is 'no' for the graphics output on every kind of background (a drawn ground was
        # all 'ignore' from 12-06); a stub of a line is 'ignore' with its fringe, a line 'yes'
        t = word('CHANNEL', 2., at=(400, 500))
        ys, xs = np.nonzero(t > .1)
        pl = np.zeros((H, W), np.float32)
        pl[ys.max() + 12:ys.max() + 18, xs.min():xs.min() + int(8 * H / E.GH)] = 1.
        pl[ys.min() - 60:ys.min() - 50, xs.min():xs.max()] = 1.
        it = finish((t, pl, False), sep=True)
        g, ig = it['deco_net'] >= synth2.GRAPHIC, it['deco_ignore'] > 0
        self.assertTrue(g.any())
        self.assertLess((g | ig).mean(), .05)
        self.assertFalse((g | ig)[:100].any() or (g | ig)[400:].any())
        self.assertTrue(ig[(ys.max() + 15) * E.GH // H, (xs.min() + 8) * E.GW // W])

    def test_a_lone_mark_by_its_size(self):
        # a mark alone is 'yes' from LONE_MIN network pixels across and 'ignore' under it, never 'no' (a logo can
        # look like letters); the pill behind it is a plate, 'no'
        for r, want in ((5, ('ignore', 'alone')), (120, ('yes', 'alone'))):
            mk = np.zeros((H, W), np.float32)
            cv2.circle(mk, (400, 400), r, 1., -1)
            pl = np.zeros((H, W), np.float32)
            pl[400 - r - 20:400 + r + 20, 400 - r - 30:400 + r + 30] = 1.
            it = finish((np.zeros((H, W), np.float32), pl, False, mk))
            self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [want], it['stats'])
            self.assertEqual([(s[0], s[6]) for s in by_role(it, 'plate')], [('no', 'plate')], it['stats'])

    def test_each_icon_is_judged_on_its_own(self):
        # two icons before a word: the near one joins it, the far one is a lone mark, sized on its own (audit 4 D6,
        # item 458): the icon that joined does not count towards its size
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
        got = sorted((s[7][0], s[0], s[6]) for s in by_role(it, 'mark'))
        self.assertGreaterEqual((2 * r + 1) * E.GH / H, synth2.LONE_MIN + 2)
        self.assertEqual([v[1:] for v in got], [('yes', 'alone'), ('yes', '')], it['stats'])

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


class LoneMarks(unittest.TestCase):
    """12-07 night (owner, after Gemini's answer on logos with text): a mark that stands alone is the text output's,
    with an element and a unit of its own, the same in a corner and in the middle."""

    def lone(self, at, r, text=None):
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, at, r, 1., -1)
        return mk, finish((np.zeros((H, W), np.float32) if text is None else text, None, False, mk))

    def test_a_lone_mark_is_text_with_an_element_and_a_unit_anywhere(self):
        for at in ((200, 150), (W // 2, H // 2)):
            mk, it = self.lone(at, 60)
            self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('yes', 'alone')], at)
            # its rim is 'yes'; its solid fill deeper than MARK_RIM network pixels is 'ignore', never 'no'
            ink = (mk > .5).astype(np.uint8)
            rim = (ink > 0) & (cv2.erode(ink, np.ones((5, 5), np.uint8)) == 0)
            k = 2 * int(np.ceil(synth2.MARK_RIM * H / E.GH)) + 5
            deep = cv2.erode(ink, np.ones((k, k), np.uint8)) > 0
            self.assertTrue((it['stroke'][rim] == 255).all() and (it['element'][rim] > 0).all(), at)
            self.assertTrue(deep.any() and (it['stroke'][deep] == 0).all() and (it['ignore'][deep] > 0).all(), at)
            lone = it['lone_net'] > 0
            self.assertGreater(int(lone.sum()), 1500, at)
            self.assertTrue((it['element_net'][lone] > 0).all(), at)
            cells = lone.reshape(E.CH, E.CELL, E.CW, E.CELL).any((1, 3))
            self.assertTrue((it['in_unit'][cells] == 1).all() and (it['wordless'][cells] == 1).all(), at)
            # ignore off the units, and no line: each thing has one owner
            self.assertTrue((it['wordless'][it['in_unit'] != 1] == 255).all(), at)
            self.assertFalse((it['deco_net'] > 0).any(), at)
            self.assertTrue((it['deco_ignore'] > 0)[lone].all(), at)

    def test_a_faint_lone_mark_is_ignore(self):
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (W // 2, H // 2), 60, .07, -1)  # about 12 levels on the grey ground: under YES_C
        it = finish((np.zeros((H, W), np.float32), None, False, mk))
        # too faint to be an element: its pixels 'ignore', nothing of it 'yes' or 'no'
        self.assertFalse([s for s in by_role(it, 'mark') if s[0] != 'ignore'], it['stats'])
        self.assertTrue((it['ignore_net'][E.to_net(mk) > .06] > 0).all())
        self.assertFalse((it['stroke_net'] >= E.CUT).any())
        self.assertFalse((it['lone_net'] > 0).any() or (it['wordless'] == 1).any())

    def test_the_lone_marks_of_a_drawing_are_sized_together(self):
        # each under WORDLESS_MIN across, the two together over it: one logo of two pieces
        r = int(.3 * synth2.WORDLESS_MIN * H / E.GH)
        one = np.zeros((H, W), np.float32)
        cv2.circle(one, (600, 400), r, 1., -1)
        two = one.copy()
        cv2.circle(two, (600 + 3 * r, 400), r, 1., -1)
        self.assertLess((2 * r + 1) * E.GH / H, synth2.WORDLESS_MIN)
        self.assertGreaterEqual((5 * r + 1) * E.GH / H, synth2.WORDLESS_MIN + 2)
        for mk, want in ((one, {'ignore'}), (two, {'yes'})):
            it = finish((np.zeros((H, W), np.float32), None, False, mk))
            self.assertEqual({s[0] for s in by_role(it, 'mark')}, want, it['stats'])

    def test_a_frame_as_large_as_the_picture_is_ignore(self):
        # by size, whoever drew it (Gemini's third review): a frame around a caption is a line, 'yes'; one that
        # spans most of the picture is 'ignore'
        t = word('CHANNEL', 2., at=(700, 500))
        for box, big in (((600, 380, 1100, 560), False), ((100, 60, W - 100, H - 60), True)):
            pl = np.zeros((H, W), np.float32)
            cv2.rectangle(pl, box[:2], box[2:], 1., 4)
            it = finish((t, pl, False))
            yes = (it['deco_net'] >= synth2.GRAPHIC) & (it['deco_ignore'] == 0)
            self.assertEqual(bool(yes.sum() > 200), not big, box)
            if big:
                self.assertTrue((it['deco_ignore'] > 0)[E.to_net(pl) > .99].all())

    def test_a_small_or_faint_lone_mark_is_ignore(self):
        mk, it = self.lone((W // 2, H // 2), 5)  # under LONE_MIN network pixels across
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('ignore', 'alone')])
        self.assertFalse((it['lone_net'] > 0).any() or (it['wordless'] == 1).any())
        self.assertTrue((it['ignore'][mk > .5] > 0).all())

    def test_the_pieces_of_one_logo_are_one_unit_and_text_is_another(self):
        t = word('CHANNEL', 2., at=(400, 800))
        mk = np.zeros((H, W), np.float32)
        cv2.circle(mk, (1500, 200), 50, 1., -1)
        cv2.circle(mk, (1680, 200), 50, 1., -1)
        it = finish((t, None, False, mk))
        marks = [s for s in by_role(it, 'mark')]
        self.assertEqual([s[0] for s in marks], ['yes', 'yes'], it['stats'])
        self.assertEqual(len({s[3] for s in marks}), 1, it['stats'])
        words = [s for s in by_role(it, 'text') if s[0] == 'yes']
        self.assertTrue(words and not {s[3] for s in words} & {s[3] for s in marks}, it['stats'])
        letters = (it['stroke_net'] >= E.CUT) & (it['lone_net'] == 0)
        cells = letters.reshape(E.CH, E.CELL, E.CW, E.CELL).any((1, 3))
        self.assertTrue((it['wordless'][cells & (it['in_unit'] == 1)] == 0).all())
        self.assertTrue((it['wordless'] == 1).any())

    def test_an_icon_in_its_text_line_is_still_a_stroke_of_the_text(self):
        t = word('CHANNEL', 2., at=(400, 500))
        h = h_full(t)
        ys, xs = np.nonzero(t > .1)
        mk = np.zeros((H, W), np.float32)
        r = int(.6 * h)
        x1 = int(xs.min() - .5 * h)
        cv2.rectangle(mk, (x1 - 2 * r, int(ys.mean()) - r), (x1, int(ys.mean()) + r), 1., -1)
        it = finish((t, None, False, mk))
        self.assertEqual([(s[0], s[6]) for s in by_role(it, 'mark')], [('yes', '')], it['stats'])
        self.assertFalse((it['lone_net'] > 0).any() or (it['wordless'] == 1).any())

    def test_generated_pictures_keep_the_rule(self):
        ds = synth2.Pictures2(1, seed=900007, split='test')
        seen = 0
        for i in range(16):
            it = ds[i]
            lone = it['lone_net'] > 0
            seen += bool(lone.any())
            self.assertTrue((it['element_net'][lone] > 0).all(), i)
            self.assertTrue(set(np.unique(it['wordless'])) <= {0, 1, 255}, i)
            self.assertTrue(((it['wordless'] == 255) == (it['in_unit'] != 1)).all(), i)
            ch, cw = it['in_unit'].shape  # the picture's own grid (elements.SHAPES)
            cells = lone.reshape(ch, E.CELL, cw, E.CELL).any((1, 3))
            self.assertFalse((it['in_unit'][cells] == 0).any(), i)
            # a lone mark is never 'no', and no pixel is 'yes' in both outputs
            self.assertFalse([s for s in by_role(it, 'mark') if s[0] == 'no'], i)
            both = (it['stroke_net'] >= E.CUT) & (it['deco_net'] >= synth2.GRAPHIC) & (it['deco_ignore'] == 0)
            self.assertFalse(both.any(), i)
        self.assertGreater(seen, 0)


class Placement(unittest.TestCase):
    """Where the generator draws: logos in the corners of the picture inside its black bars, glows, tiled grounds."""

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
            self.assertTrue(model2.corner_zone(1920, 1080)[ink].all(), seed)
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
                gh, gw = it['lone_net'].shape
                inside = np.zeros((gh, gw), bool)
                inside[int(np.ceil(y0 * gh / h)):y1 * gh // h, int(np.ceil(x0 * gw / w)):x1 * gw // w] = True
                out = cv2.erode((~inside).astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
                self.assertFalse(((it['lone_net'] > 0) | (it['icon_net'] > 0))[out].any(), i)
        self.assertGreaterEqual(barred, 2)

    def test_a_glows_faint_surround_is_no(self):
        # opacity under LETTER around the letters: asked, 'no' (from .02 a blurred title's whole halo was 'ignore')
        t = word('TITLE', 3., at=(500, 500))
        glow = np.maximum(t, .15 * (cv2.GaussianBlur(t, (0, 0), 25) > .02))
        it = finish((glow, None, False))
        halo = (E.to_net(((glow > .1) & (glow < .2)).astype(np.float32)) > .99)
        far = cv2.erode(halo.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0
        self.assertGreater(int(far.sum()), 500)
        self.assertFalse((it['deco_ignore'] > 0)[far].any() or (it['deco_net'] > 0)[far].any())
        self.assertTrue((it['deco_ignore'] > 0)[E.to_net((t > .9).astype(np.float32)) > .99].all())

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
