"""bank.py and model2.Net: the bank's stored points give the native pass exactly what Net.points computes from the
native picture; the element share spreads points evenly over elements; train2's losses run and are finite."""
import math
import unittest

import cv2
import numpy as np
import torch

import bank
import model2
import train2
from elements import CH, CW, net_size
from model import GH, GW


def picture(H=1080, W=1920, seed=0):
    rng = np.random.default_rng(seed)
    rgb = rng.integers(0, 255, (H, W, 3), dtype=np.uint8)
    stroke = np.zeros((H, W), np.uint8)
    element = np.zeros((H, W), np.int16)
    stroke[100:140, 200:900] = 255  # a large element
    element[100:140, 200:900] = 1
    stroke[700:706, 1500:1510] = 200  # a speck
    element[700:706, 1500:1510] = 2
    return rgb, stroke, element


class Points(unittest.TestCase):
    def test_bank_points_match_native_pass(self):
        torch.manual_seed(0)
        m = model2.Net().eval()
        rgb, stroke, element = picture(1080, 3840)
        pts = bank.native_points(rgb, stroke, np.zeros_like(stroke, bool), element, 512, 1)
        H, W = pts['native']
        gh, gw = net_size(H, W)  # 32:9: the network's picture is 384 rows of 1344
        self.assertEqual((gh, gw), (384, 1344))
        maps = torch.randn(1, 8, gh, gw)
        ys = torch.from_numpy(np.rint((pts['gy'] + .5) * H / gh - .5).astype(np.int64))[None]
        xs = torch.from_numpy(np.rint((pts['gx'] + .5) * W / gw - .5).astype(np.int64))[None]
        with torch.no_grad():
            a = m.points(torch.from_numpy(rgb).float()[None] / 255, maps, ys, xs)
            b = m.bank_points(maps, torch.from_numpy(pts['gy'])[None], torch.from_numpy(pts['gx'])[None],
                              torch.from_numpy(pts['colour'])[None])
        for u, v in zip(a, b):
            torch.testing.assert_close(u, v, atol=1e-4, rtol=1e-4)

    def test_element_share(self):
        rgb, stroke, element = picture()
        rng = np.random.default_rng(3)
        ys, xs, _ = bank.sample(stroke.astype(np.float32) / 255, 20000, 4, rng, element)
        speck = (element[ys, xs] == 2).mean()
        self.assertGreater(speck, bank.ELEMENT_SHARE / 2 * .8)  # half the element share, though 60 of 1.3M pixels


class Manifest(unittest.TestCase):
    def test_missing_manifest_stops(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(SystemExit):
                bank.read_manifest(d)


class Neighbours(unittest.TestCase):
    def test_each_link_reads_its_neighbour(self):
        from elements import LINKS
        a = torch.zeros(1, 6, 7, dtype=torch.bool)
        a[0, 3, 3] = True
        for dy, dx in LINKS:  # the cell whose neighbour (y + dy, x + dx) is (3, 3) sees True
            n = train2._neighbour(a, dy, dx)
            self.assertEqual(torch.nonzero(n[0]).tolist(), [[3 - dy, 3 - dx]], (dy, dx))
        edge = torch.ones(1, 6, 7, dtype=torch.bool)
        self.assertFalse(train2._neighbour(edge, 1, 1)[0, -1].any() or train2._neighbour(edge, 1, -1)[0, :, 0].any())


class Losses(unittest.TestCase):
    @staticmethod
    def batch(B=2, N=64):
        net = torch.zeros(B, GH, GW, dtype=torch.uint8)
        net[:, 50:70, 100:450] = 255
        el = (net > 0).to(torch.int16)
        b = dict(stroke=net, ignore=torch.zeros_like(net), element=el, lo=net, hi=net,
                 in_unit=torch.zeros(B, CH, CW, dtype=torch.uint8),
                 links=torch.full((B, 4, CH, CW), 255, dtype=torch.uint8),
                 gy=torch.full((B, N), 60.), gx=torch.linspace(90, 460, N)[None].repeat(B, 1),
                 colour=torch.randint(0, 255, (B, N, 17, 3), dtype=torch.uint8),
                 alpha=torch.full((B, N), 255, dtype=torch.uint8), ignored=torch.zeros(B, N, dtype=torch.bool),
                 point_element=torch.ones(B, N, dtype=torch.int16), weight=torch.ones(B, N),
                 wordless=torch.full((B, CH, CW), 255, dtype=torch.uint8), deco=torch.zeros_like(net),
                 lone=torch.zeros_like(net),
                 deco_ignore=torch.zeros_like(net), deco_piece=torch.zeros(B, GH, GW, dtype=torch.int16))
        b['in_unit'][:, 12:18, 25:113] = 1
        b['wordless'][:, 12:18, 25:113] = 0
        b['deco'][:, 80:84, 100:450] = 255
        b['deco_piece'][:, 80:84, 100:450] = 1
        return b

    def test_finite(self):
        torch.manual_seed(0)
        m = model2.Net()
        maps, unit, lines = m(torch.rand(2, 3, GH, GW), with_lines=True)
        self.assertEqual((tuple(unit.shape), tuple(lines.shape)), ((2, model2.UNIT_PLANES, CH, CW), (2, GH, GW)))
        b = self.batch()
        out = train2.losses(m, maps, unit, lines, b)
        self.assertEqual(set(out), {'lo', 'hi', 'native', 'element', 'margin', 'blob', 'cells', 'links', 'wordless',
                                    'lines'})
        for k, v in out.items():
            self.assertTrue(torch.isfinite(v), k)
        sum(out.values()).backward()

    def test_every_shape_trains(self):
        """The losses of a batch of each network shape: finite, and the same for the same labels in a picture of
        another shape (no term takes its size from the level picture's)."""
        import elements
        for rows, cols in elements.SHAPES:
            torch.manual_seed(0)
            m = model2.Net()
            b = self.batch()
            for k, v in b.items():  # the level batch's maps cut or padded to this shape
                if v.ndim >= 3 and v.shape[-2:] in ((GH, GW), (CH, CW)):
                    r, c = (rows, cols) if v.shape[-2:] == (GH, GW) else (rows // 4, cols // 4)
                    out = torch.full(v.shape[:-2] + (r, c), 255 if k in ('links', 'wordless') else 0, dtype=v.dtype)
                    out[..., :min(r, v.shape[-2]), :min(c, v.shape[-1])] = v[..., :r, :c]
                    b[k] = out
            maps, unit, lines = m(torch.rand(2, 3, rows, cols), with_lines=True)
            self.assertEqual((tuple(maps.shape[-2:]), tuple(unit.shape[-2:]), tuple(lines.shape[-2:])),
                             ((rows, cols), (rows // 4, cols // 4), (rows, cols)))
            out = train2.losses(m, maps, unit, lines, b)
            for k, v in out.items():
                self.assertTrue(torch.isfinite(v), (rows, cols, k))
            sum(out.values()).backward()

    def test_margin_bound_holds_the_native_pass(self):
        """The margin and blob terms hold max(lo, hi) of each map cell under the cut; that must keep every native
        pixel under it, also where lo lies above hi (12-05: held on hi alone, false blobs came from lo)."""
        from elements import CUT
        torch.manual_seed(1)
        m = model2.Net().eval()
        cut = float(torch.logit(torch.tensor(CUT / 255)))
        maps = torch.randn(1, 8, GH, GW) * 3
        lo = cut - train2.MARGIN - torch.rand(1, GH, GW) * 2
        maps[:, 0], maps[:, 1] = lo, lo - 6  # crossed: lo above hi everywhere, both under the cut
        rgb, _, _ = picture()
        ys = torch.randint(0, 1080, (1, 4096))
        xs = torch.randint(0, 1920, (1, 4096))
        with torch.no_grad():
            lo_p, hi_p, s = m.points(torch.from_numpy(rgb).float()[None] / 255, maps, ys, xs)
        self.assertLess(float((lo_p + (hi_p - lo_p) * torch.sigmoid(s)).max()), CUT / 255)
        maps[:, 0] = cut + 2  # lo over the cut with hi far under it: the native pass follows lo
        with torch.no_grad():
            lo_p, hi_p, s = m.points(torch.from_numpy(rgb).float()[None] / 255, maps, ys, xs)
        self.assertGreater(float((lo_p + (hi_p - lo_p) * torch.sigmoid(s)).min()), CUT / 255)

    def test_margin_and_blob_hold_lo_above_hi(self):
        """A crossed lo map over the cut on the background is punished by the margin and blob terms, though hi lies
        far under it (audit 6: holding hi alone gave both terms nothing to push)."""
        from elements import CUT
        torch.manual_seed(0)
        m = model2.Net()
        b = self.batch()
        cut = float(torch.logit(torch.tensor(CUT / 255)))
        _, unit, lines = m(torch.rand(2, 3, GH, GW), with_lines=True)
        got = {}
        for name, lo in (('crossed', cut + 2), ('under', cut - 3)):
            maps = torch.zeros(2, 8, GH, GW)
            maps[:, 0], maps[:, 1] = lo, cut - 6
            got[name] = train2.losses(m, maps, unit, lines, b)
        self.assertGreater(float(got['crossed']['margin']), 2.)
        self.assertLess(float(got['under']['margin']), .2)
        self.assertGreater(float(got['crossed']['blob']), 50 * train2.BLOB_WEIGHT)
        self.assertLess(float(got['under']['blob']), .05 * train2.BLOB_WEIGHT)

    def test_count_blob_counts_the_pixels_over_the_cut(self):
        """A thin false curve at twice the cut costs as a blob does; a clean ground, a short stroke and pixels well
        under the cut or ignored do not (Gemini's second review 12-07: the term before read a window's mean
        opacity and gave such a curve next to nothing)."""
        cut = math.log(train2.CUT / (255 - train2.CUT))
        far = torch.ones(1, 1, GH, GW)

        def cost(mask, p):
            b = torch.full((1, 1, GH, GW), -7.)
            if mask is not None:
                b[0, 0][torch.from_numpy(mask > 0)] = math.log(p / (1 - p))
            return float(train2.count_blob(b, far, cut))
        curve = np.zeros((GH, GW), np.uint8)
        cv2.ellipse(curve, (400, 250), (40, 30), 0, 0, 200, 1, 2)
        short = np.zeros((GH, GW), np.uint8)
        cv2.line(short, (300, 250), (320, 250), 1, 1)
        self.assertAlmostEqual(cost(None, .3), 0., places=6)
        # a whole ground at a third of the cut counts nothing (Gemini's third review: centred under the cut with
        # no floor, it summed to 89 "pixels" in a window of 41x41 and the term pushed the whole picture down)
        third = torch.full((1, 1, GH, GW), math.log(.05 / .95))
        self.assertAlmostEqual(float(train2.count_blob(third, far, cut)), 0., places=6)
        self.assertLess(cost(short, .6), .1)  # 20 pixels: under a band's margin
        self.assertGreater(cost(curve, .3), 1.)
        self.assertLess(cost(curve, .02), .05)  # well under the cut: not counted
        ignored = torch.ones(1, 1, GH, GW)
        ignored[0, 0][torch.from_numpy(curve > 0)] = 0  # ignored: not counted
        b = torch.full((1, 1, GH, GW), -7.)
        b[0, 0][torch.from_numpy(curve > 0)] = 0.
        self.assertLess(float(train2.count_blob(b, ignored, cut)), .02)
        # a rule 3 px thick and a blob's length along a row or a column fills a strip
        for box in (np.s_[200:203, 300:342], np.s_[200:242, 300:303]):
            rule = np.zeros((GH, GW), np.uint8)
            rule[box] = 1
            self.assertGreater(cost(rule, .6), 2.5, box)
        # a 1 px line of 125 pixels at any angle is counted: a turned band holds more of it than the margin
        for deg in range(0, 180, 15):
            t = math.radians(deg)
            half = 62 / max(abs(math.cos(t)), abs(math.sin(t)))
            im = np.zeros((GH, GW), np.uint8)
            cv2.line(im, (round(400 - half * math.cos(t)), round(250 - half * math.sin(t))),
                     (round(400 + half * math.cos(t)), round(250 + half * math.sin(t))), 1, 1, cv2.LINE_8)
            self.assertGreater(cost(im, .6), .3, deg)
        # a straight line of 40 pixels and a disc of 49 are not yet a blob (Gemini's fourth review: a band 7 wide
        # at a margin of 36 held the whole disc and cost the line .76)
        for deg in range(0, 180, 15):
            t = math.radians(deg)
            im = np.zeros((GH, GW), np.uint8)
            cv2.line(im, (round(400 - 20 * math.cos(t)), round(250 - 20 * math.sin(t))),
                     (round(400 + 20 * math.cos(t)), round(250 + 20 * math.sin(t))), 1, 1, cv2.LINE_8)
            self.assertLess(cost(im, .6), .35, deg)
        y, x = np.mgrid[:GH, :GW]
        self.assertLess(cost(((x - 400) ** 2 + (y - 250) ** 2 <= 49 / math.pi).astype(np.uint8), .6), .35)

    def test_a_large_element_weighs_more(self):
        """An element under A_MIN weighs by its size, one over A_LARGE by the root of its size over it, at most
        A_TOP (Gemini's fifth answer: a title of 15,000 pixels weighed as a word of 64)."""
        torch.manual_seed(0)
        m = model2.Net()
        maps, unit, lines = m(torch.rand(2, 3, GH, GW), with_lines=True)

        def term(h):
            b = Losses.batch()
            b['stroke'][:] = 0
            b['element'][:] = 0
            b['stroke'][:, 100:100 + h, 100:228] = 255
            b['element'][:, 100:100 + h, 100:228] = 1
            b['lo'], b['hi'] = b['stroke'], b['stroke']
            b['gy'][:] = 101.
            b['gx'] = torch.linspace(104, 224, b['gx'].shape[1])[None].repeat(2, 1)
            return float(train2.losses(m, maps, unit, lines, b)['element'])
        small, large, huge = term(4), term(16), term(128)   # 512, 2,048 and 16,384 pixels
        self.assertAlmostEqual(large / small, 2., delta=.05)
        self.assertAlmostEqual(huge / small, train2.A_TOP, delta=.1)

    def test_the_background_beside_a_large_element_weighs_as_it_does(self):
        """Half the margin term is the background within RING pixels of an element, weighed as the element: a
        glyph's counters and rim are a few thousandths of the background (round c18: with the size weight alone
        the false blobs beside large text doubled)."""
        torch.manual_seed(0)
        m = model2.Net()
        maps, unit, lines = m(torch.rand(2, 3, GH, GW), with_lines=True)
        b = Losses.batch()
        b['stroke'][:] = 0
        b['element'][:] = 0
        b['ignore'][:] = 0
        b['stroke'][:, 100:116, 100:228] = 255
        b['element'][:, 100:116, 100:228] = 1
        b['lo'], b['hi'] = b['stroke'], b['stroke']

        def term(y, x):
            mp = maps.detach().clone()
            mp[:, :2] = -12.
            if y is not None:
                mp[:, :2, y, x] = 8.
            return float(train2.losses(m, mp, unit, lines, b)['margin'])
        quiet = term(None, None)
        beside, away = term(116 + train2.RING - 2, 150) - quiet, term(400, 700) - quiet
        self.assertGreater(away, 0.)
        self.assertGreater(beside, 50 * away)
        self.assertAlmostEqual(term(116 + train2.RING + 2, 150) - quiet, away, delta=.01 * away)  # past the ring

    def test_element_points_bring_each_network_pixel_to_the_cut(self):
        """Every native point of an element at its share of the cut plus the margin brings each network pixel with a
        stroke target at the cut to it, by the host's rule (per-pixel 8 bits, area mean); thin strokes of a 4K
        picture too (final audit 12-05: a fixed level of the cut plus the margin left a 1 px stroke at .08)."""
        from elements import CUT, area_mean
        H, W = 4 * GH, 4 * GW
        a = np.zeros((H, W), np.float32)
        a[1001, 1000:1600] = 1                     # 1 px, a quarter of its network pixels
        a[1201:1203, 1000:1600] = .5               # 2 px at half opacity
        a[1400:1440, 1000:1600] = 1                # a solid bar
        a[1600:1640, 1000:1600] = cv2.GaussianBlur(np.pad(np.ones((20, 600), np.float32), 10), (0, 0), 2.)[:, 10:-10]
        net = np.rint(area_mean(a) * 255).astype(np.uint8)
        ys, xs = np.nonzero(a[990:1650, 990:1610] >= 0)
        ys, xs = ys + 990, xs + 990
        alpha = np.rint(a[ys, xs] * 255).astype(np.uint8)
        b = dict(stroke=torch.from_numpy(net)[None], gy=torch.from_numpy((ys + .5) * (GH / H) - .5).float()[None],
                 gx=torch.from_numpy((xs + .5) * (GW / W) - .5).float()[None], alpha=torch.from_numpy(alpha)[None],
                 ignored=torch.zeros(1, len(ys), dtype=torch.bool),
                 point_element=torch.from_numpy((alpha > 0).astype(np.int16))[None])
        on, share = train2.element_points(b)
        cut = math.log(CUT / (255 - CUT))

        def protected(p):
            op = np.zeros((H, W), np.uint8)
            op[ys, xs] = np.rint(p * 255).astype(np.uint8)
            return np.rint(area_mean(op.astype(np.float32))) >= CUT

        p = torch.where(on, torch.sigmoid(train2.element_target(share)), torch.zeros(())).numpy()[0]
        want = net >= CUT
        self.assertGreater(int(want.sum()), 1000)
        self.assertEqual(int((want & ~protected(p)).sum()), 0)
        old = np.where(alpha >= CUT, 1 / (1 + math.exp(-(cut + train2.MARGIN))), 0.)  # the fixed level
        self.assertGreater(int((want & ~protected(old)).sum()), 100)

    def test_element_target_is_reachable(self):
        """A point that must reach share 1 (full opacity in a network pixel at the cut) has a target a prediction
        reaches, and at a prediction of 1 its hinge is small (audit 12-05: logit(1) + MARGIN lay past every
        prediction, a floor of 1.31 and a push without end); shares well under 1 keep the margin."""
        t = train2.element_target(torch.tensor([1., .5]))
        top = train2.logit(torch.tensor(1.))
        self.assertLess(float(t[0]), float(top) - 1)
        self.assertLess(float(torch.nn.functional.softplus(t[0] - top)), .15)
        self.assertAlmostEqual(float(t[1]), float(train2.logit(torch.tensor(.5))) + train2.MARGIN, places=5)

    def test_squeeze_keeps_the_gradient(self):
        """At 0 and 1 the logit and the native term's cross-entropy keep a gradient (audit F4: a clamp
        gave a confidently wrong point none)."""
        for f in (train2.logit, lambda p: train2.bce(p, torch.tensor(.5))):
            for v in (0., 1.):
                p = torch.tensor(v, requires_grad=True)
                f(p).backward()
                self.assertNotEqual(float(p.grad), 0., v)


class Outputs(unittest.TestCase):
    """The other outputs: the wordless plane on the unit head and the lines' plane (REDESIGN.md section 4)."""

    @staticmethod
    def lines_batch(g, ig):
        pieces = np.stack([bank.deco_pieces(a, b) for a, b in zip(g.numpy(), ig.numpy())])
        return dict(deco=g, deco_ignore=ig, deco_piece=torch.from_numpy(pieces))

    def test_the_planes_and_a_checkpoint(self):
        torch.manual_seed(0)
        x = torch.rand(1, 3, GH, GW)
        m = model2.Net()
        maps, unit, lines = m(x, with_lines=True)
        self.assertEqual((tuple(unit.shape), tuple(lines.shape)), ((1, 6, CH, CW), (1, GH, GW)))
        two = m(x)
        self.assertTrue(len(two) == 2 and torch.equal(two[0], maps))
        # the lines are made at half size from the features before the fine blocks, which stay the text's
        m.zero_grad()
        lines.sum().backward()
        self.assertIsNone(next(m.fine.parameters()).grad)
        self.assertGreater(float(next(m.mid.parameters()).grad.abs().sum()), 0)
        # the context's levels are made by strided convolutions, each from the one above
        n = torch.rand(1, 48, CH, CW)
        self.assertEqual(tuple(m.down16(m.down8(n)).shape), (1, 48, CH // 4, CW // 4))
        self.assertEqual(tuple(m.context(n).shape), (1, 48, CH, CW))
        back = model2.load(dict(model=m.state_dict()), torch.device('cpu'))
        with torch.no_grad():
            self.assertTrue(torch.equal(back(x)[1], m.eval()(x)[1]))

    def test_no_output_knows_where_in_the_picture_a_pixel_is(self):
        # the same content moved by a whole number of cells gives the same answer (but for the far edges' padding)
        torch.manual_seed(0)
        m = model2.Net().eval()
        x = torch.zeros(1, 3, GH, GW)
        patch = torch.rand(3, 64, 64)
        y = x.clone()
        x[0, :, 96:160, 160:224] = patch
        y[0, :, 352:416, 672:736] = patch  # 256 down, 512 right: multiples of every stride
        with torch.no_grad():
            a, b = m(x, with_lines=True), m(y, with_lines=True)
        torch.testing.assert_close(a[0][0, :, 112:144, 176:208], b[0][0, :, 368:400, 688:720], atol=.02, rtol=0)
        torch.testing.assert_close(a[2][0, 112:144, 176:208], b[2][0, 368:400, 688:720], atol=.02, rtol=0)
        torch.testing.assert_close(a[1][0, :, 28:36, 44:52], b[1][0, :, 92:100, 172:180], atol=.1, rtol=0)

    def test_the_wordless_term_asks_every_asked_cell(self):
        """'yes' in a unit without letters and on the asked cells outside the units, 'no' in a unit with letters;
        ignored cells cost nothing. Each kind of unit counts by its share whatever its cells' number, and a cell
        outside the units counts by how sure the cells plane is that it is in one (Gemini's sixth answer: one mean
        over all cells left the units a fiftieth of it, lettered cells 12 to 1), but not within 2 cells of a unit
        (round c21: a lettered unit's fringe answered 'wordless' beside cells answering 'letters')."""
        torch.manual_seed(0)
        m = model2.Net()
        b = Losses.batch()
        maps, _, lines = m(torch.rand(2, 3, GH, GW), with_lines=True)
        b['wordless'][:] = 255
        b['in_unit'][:] = 255

        def term(plane, cells=None):
            u = torch.zeros(2, 6, CH, CW)
            u[:, 5] = plane
            if cells is not None:
                u[:, 0] = cells
            return float(train2.losses(m, maps, u, lines, b)['wordless'])
        self.assertEqual(term(torch.zeros(2, CH, CW)), 0.)  # nothing asked
        b['wordless'][0, :4, :4], b['in_unit'][0, :4, :4] = 1, 1
        b['wordless'][0, 4:8, :40], b['in_unit'][0, 4:8, :40] = 0, 1  # ten lettered cells to one wordless
        b['in_unit'][0, 8:, :] = 0  # the ground: no letters there
        right = torch.full((2, CH, CW), 8.)
        right[0, 4:8, :40] = -8.
        self.assertLess(term(right), .01)
        self.assertGreater(term(-right), 5.)
        lone, letters = right.clone(), right.clone()
        lone[0, :4, :4] = -8.  # "letters" on the wordless unit
        letters[0, 4:8, :40] = 8.  # "no letters" on the lettered unit
        self.assertAlmostEqual(term(lone), train2.WORDLESS_PARTS[0] * 8., delta=.05)
        self.assertAlmostEqual(term(letters), train2.WORDLESS_PARTS[1] * 8., delta=.05)
        fringe = right.clone()
        fringe[0, 8:10, :42] = -8.  # "letters" on the ground within 2 cells of the lettered unit: not asked
        self.assertAlmostEqual(term(fringe, right), term(right, right), delta=1e-4)
        ground = right.clone()
        ground[0, 20:24, 20:24] = -8.  # "letters" on 16 cells of the ground
        calm = torch.full((2, CH, CW), -8.)
        tempted = calm.clone()
        tempted[0, 20:24, 20:24] = 8.  # where the cells plane sees a unit
        self.assertGreater(term(ground, tempted), .2)
        self.assertGreater(term(ground, tempted), 20 * term(ground, calm))
        other = right.clone()
        other[1] = -8.  # a picture with nothing asked, and the cells ignored, cost nothing
        self.assertEqual(term(other), term(right))

    def test_a_lone_mark_weighs_more(self):
        """An element that is a mark standing alone weighs LONE_UP times what it would as letters."""
        torch.manual_seed(0)
        m = model2.Net()
        maps, unit, lines = m(torch.rand(2, 3, GH, GW), with_lines=True)
        b = Losses.batch()
        plain = float(train2.losses(m, maps, unit, lines, b)['element'])
        b['lone'] = (b['stroke'] >= train2.CUT).to(torch.uint8)
        self.assertAlmostEqual(float(train2.losses(m, maps, unit, lines, b)['element']), train2.LONE_UP * plain,
                               delta=1e-4 * plain)

    def test_batches_hold_one_shape_in_the_streams_order(self):
        shapes = [4, 0, 4, 6, 0, 0, 4, 4, 6, 0]  # of a bank of 10
        got = train2.batches(shapes, 10, 3, 6)
        self.assertEqual(len(got), 6)
        seen = {}
        for b in got:
            self.assertEqual(len(b), 3)
            kinds = {shapes[k % 10] for k in b}
            self.assertEqual(len(kinds), 1)  # one shape a batch
            seen.setdefault(kinds.pop(), []).extend(b)
        self.assertGreaterEqual(len(seen), 2)
        for want, line in seen.items():  # each line is the stream's own order, nothing skipped
            stream = [k for k in range(max(line) + 1) if shapes[k % 10] == want]
            self.assertEqual(line, stream[:len(line)])
        self.assertEqual(train2.batches(shapes, 10, 3, 9)[:6], got)  # a longer run starts as a shorter one
        # real frames (owner 12-08): the last item of a batch is a real frame of the batch's shape, where there is
        # one; the other items are the run's without real frames; each shape's frames come in turn, all of them
        real = [0, 5, 0, 0]
        mix = train2.batches(shapes, 10, 3, 9, real, 1, 27, least=1)
        self.assertEqual(train2.batches(shapes, 10, 3, 9, real, 1, 27), train2.batches(shapes, 10, 3, 9))  # too few
        seen = []
        for b, c in zip(mix, train2.batches(shapes, 10, 3, 9)):
            self.assertEqual(b[:2], c[:2])
            if shapes[c[0] % 10] == 0:
                self.assertLess(b[2], 0)
                self.assertEqual(real[(-b[2] - 1) % 4], 0)
                self.assertEqual((-b[2] - 1) // 4, len(seen) // 3)  # the count of its readings
                seen.append((-b[2] - 1) % 4)
            else:
                self.assertEqual(b, c)
        self.assertEqual(sorted(seen[:3]), [0, 2, 3])
        self.assertEqual(seen[3:], seen[:len(seen) - 3])
        self.assertEqual(train2.batches(shapes, 10, 3, 6, real, 1, 27, least=1), mix[:6])

    def test_real_frames_are_read_from_a_bank_of_no_length(self):
        """train2.main opens the real bank with n = 0 (read by item, never by length): it is still mixed in, and a
        negative item is the real bank's frame, not the drawn bank's."""
        class Frames(torch.utils.data.Dataset):
            keys = ('colour',)

            def __init__(self, value, size, n):
                self.value, self.size, self.n = value, size, n

            def __len__(self):
                return self.n

            def __getitem__(self, k):
                return torch.full((2, 2, 3), self.value + k % self.size), torch.full((3, 4), self.value + k % self.size)

        bank, real = Frames(10, 5, 5), Frames(100, 3, 0)
        self.assertFalse(real)  # the trap
        self.assertIs(train2.mixed_source(bank, None), bank)
        source = train2.mixed_source(bank, real)
        self.assertIsInstance(source, train2.Mixed)
        self.assertEqual(int(source[3][0][0, 0, 0]), 13)
        for k, r in ((-1, 0), (-3, 2), (-4, 0), (-6, 2)):  # frame r, read again past the bank's end
            got = float(source[k][0].float().mean())
            self.assertLess(abs(got - (100 + r)), (100 + r) * train2.REAL_GAIN + train2.REAL_OFFSET + 1)
            self.assertGreater(got, 50)

    def test_the_alike_planes_leave_the_start_as_it_was(self):
        """A network with the alike planes starts as the one without them, at both shapes, and reads a checkpoint of
        before them."""
        torch.manual_seed(0)
        old, new = model2.Net(sim=False).eval(), model2.Net().eval()
        own = new.state_dict()
        for k, v in old.state_dict().items():
            if k == 'join.0.weight':
                own[k][:, :v.shape[1]] = v
            else:
                own[k] = v
        new.load_state_dict(own)
        for size in ((GH, GW), (GW, GH)):
            x = torch.rand(1, 3, *size)
            with torch.no_grad():
                for p, q in zip(old(x, with_lines=True), new(x, with_lines=True)):
                    self.assertTrue(torch.equal(p, q))
                planes = new.alike(torch.rand(1, 48, size[0] // 16, size[1] // 16))
            self.assertEqual(planes.shape, (1, 2, size[0] // 16, size[1] // 16))
        self.assertFalse(model2.load(dict(model=old.state_dict()), torch.device('cpu')).sim)
        self.assertTrue(model2.load(dict(model=new.state_dict()), torch.device('cpu')).sim)

    def test_a_copy_far_off_is_seen_and_a_neighbour_is_not(self):
        """The alike planes compare a cell with those more than SIM_NEAR away: two cells of the same features far
        apart see each other, two side by side do not."""
        m = model2.Net().eval()
        f = torch.zeros(1, 48, 34, 60)
        with torch.no_grad():
            m.sim_proj.weight.zero_()
            m.sim_proj.weight[:, :24, 0, 0] = torch.eye(24)
            f[0, 0] = 1.  # every cell alike but for these
            f[0, 0, 5, 5], f[0, 1, 5, 5] = 0., 1.
            f[0, 0, 5, 6], f[0, 1, 5, 6] = 0., 1.  # its neighbour
            near = m.alike(f)[0, 0, 5, 5]
            f[0, 0, 20, 40], f[0, 1, 20, 40] = 0., 1.  # and one far off
            far = m.alike(f)[0, 0, 5, 5]
        self.assertLess(float(near), .01)
        self.assertGreater(float(far), .99)

    def test_hardest_is_each_pictures_own_share(self):
        x = torch.zeros(2, 10, 10)
        x[0, 0, :5] = 4.
        x[1, 0, 0] = 9.
        mask = torch.ones(2, 10, 10)
        mask[1, 0, 0] = 0  # ignored: not counted
        h = train2.hardest(x, mask, .05)
        self.assertAlmostEqual(float(h[0]), 4.)
        self.assertEqual(float(h[1]), 0.)
        self.assertEqual(float(train2.hardest(x, torch.zeros(2, 10, 10), .05).sum()), 0.)

    def test_a_rendered_item_holds_every_map_training_reads(self):
        import tempfile
        from pathlib import Path
        with tempfile.TemporaryDirectory() as d:
            bank.render((Path(d), 900007, 0))
            with np.load(Path(d) / '000000.npz') as z:
                for key in train2.KEYS:
                    self.assertIn(key, z.files)
                size = z['stroke'].shape  # item 0 of this seed is upright: every map is, the cells too
                self.assertEqual(size, (GW, GH))
                for key in ('ignore', 'element', 'hi', 'deco'):
                    self.assertEqual(z[key].shape, size, key)
                self.assertEqual(z['deco_piece'].shape, size)
                self.assertEqual(z['lone'].shape, size)
                self.assertEqual(z['lo'].shape, size)
                self.assertEqual(z['wordless'].shape, (size[0] // 4, size[1] // 4))
                self.assertEqual(z['links'].shape, (4, size[0] // 4, size[1] // 4))
                self.assertLess(float(z['gy'].max()), size[0])
                self.assertGreater(float(z['gy'].max()), GH)  # the points reach down the upright picture
                yes = (z['deco'] >= train2.GRAPHIC) & (z['deco_ignore'] == 0)
                self.assertTrue(np.array_equal(z['deco_piece'] > 0, yes))

    def test_the_lines_pieces_are_numbered_apart(self):
        g = np.zeros((GH, GW), np.uint8)
        g[100:104, 100:300] = 255
        g[200:204, 100:300] = 255
        g[300:304, 100:300] = 200
        ig = np.zeros((GH, GW), np.uint8)
        ig[300:304, 100:300] = 1  # 'ignore': no piece
        pieces = bank.deco_pieces(g, ig)
        self.assertEqual(sorted(np.unique(pieces).tolist()), [0, 1, 2])
        self.assertNotEqual(int(pieces[101, 200]), int(pieces[201, 200]))
        self.assertEqual(int(pieces[301, 200]), 0)

    def test_a_strokes_soft_edge_takes_half_the_margin(self):
        share = torch.tensor([.05, .3])
        full = train2.element_target(share)
        half = train2.element_target(share, torch.tensor([True, False]))
        self.assertAlmostEqual(float(full[0] - half[0]), .5 * train2.MARGIN, places=5)
        self.assertEqual(float(full[1]), float(half[1]))

    def test_lines_loss_asks_everywhere_but_on_ignore(self):
        g = torch.zeros(2, GH, GW, dtype=torch.uint8)
        ig = torch.zeros(2, GH, GW, dtype=torch.uint8)
        g[0, 100:110, 100:300] = 255  # a line in the middle of the first picture; the second has none
        ig[0, 200:260, 200:260] = 1   # a logo, letters: the text output's
        ig[1] = 1  # a picture all 'ignore' (a real frame) adds nothing and breaks nothing
        b = self.lines_batch(g, ig)
        right = torch.full((2, GH, GW), -20.)
        right[0, 100:110, 100:300] = 20.
        floor = 3e-4  # the blob term of an empty plane
        self.assertLess(float(train2.lines_loss(right, b)), floor)
        free = right.clone()
        free[0, 200:260, 200:260] = 20.  # anything on 'ignore'
        free[1] = 20.
        self.assertLess(float(train2.lines_loss(free, b)), floor)
        # a small line counts as much as a large frame beside it: missing either costs about the same
        two = g.clone()
        two[0, 300:340, 600:640] = 255
        b2 = self.lines_batch(two, ig)
        both = right.clone()
        both[0, 300:340, 600:640] = 20.
        no_line, no_frame = both.clone(), both.clone()
        no_line[0, 100:110, 100:300] = -20.
        no_frame[0, 300:340, 600:640] = -20.
        a, c = float(train2.lines_loss(no_line, b2)), float(train2.lines_loss(no_frame, b2))
        self.assertTrue(.8 < a / c < 1.25, (a, c))
        # a false piece far from any line costs through the blob term too
        blob = right.clone()
        blob[0, 400:420, 400:420] = 20.
        speck = right.clone()
        speck[0, 400:402, 400:402] = 20.
        self.assertGreater(float(train2.lines_loss(blob, b)), 3 * float(train2.lines_loss(speck, b)))
        self.assertGreater(float(train2.lines_loss(blob, b, 1.)) - float(train2.lines_loss(blob, b, 0.)), 10.)
        missed = right.clone()
        missed[0, 100:110, 100:300] = -20.
        self.assertGreater(float(train2.lines_loss(missed, b)), 5.)  # a missed line costs its full mean
        false = right.clone()
        false[0, 400:406, 400:406] = 20.  # a small false patch anywhere is not averaged away
        self.assertGreater(float(train2.lines_loss(false, b)), .05)  # its plain mean would be .0003
        ring = right.clone()
        ring[0, 98:100, 100:300] = ring[0, 110:112, 100:300] = 20.  # the 2 px ring a found line adds, enlarged from
        self.assertLess(float(train2.lines_loss(ring, b)), .02)     # half size: in the mean, not the hardest
        half = g.clone()
        half[0, 100:110, 100:300] = train2.GRAPHIC - 1  # under the 'yes' level: 'no'
        self.assertGreater(float(train2.lines_loss(right, self.lines_batch(half, ig))), .01)

    def test_corner_zone(self):
        zone = model2.corner_zone(GH, GW)
        self.assertTrue(zone[0, 0] and zone[-1, -1] and zone[0, -1] and zone[-1, 0])
        self.assertFalse(zone[GH // 2].any() or zone[:, GW // 2].any())


if __name__ == '__main__':
    unittest.main()
