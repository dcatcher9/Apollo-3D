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
from elements import CH, CW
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
        maps = torch.randn(1, 8, GH, GW)
        H, W = pts['native']
        ys = torch.from_numpy(np.rint((pts['gy'] + .5) * H / GH - .5).astype(np.int64))[None]
        xs = torch.from_numpy(np.rint((pts['gx'] + .5) * W / GW - .5).astype(np.int64))[None]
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
                 point_element=torch.ones(B, N, dtype=torch.int16), weight=torch.ones(B, N))
        b['in_unit'][:, 12:18, 25:113] = 1
        return b

    def test_finite(self):
        torch.manual_seed(0)
        m = model2.Net()
        maps, unit = m(torch.rand(2, 3, GH, GW))
        b = self.batch()
        out = train2.losses(m, maps, unit, b)
        self.assertEqual(set(out), {'lo', 'hi', 'native', 'element', 'margin', 'blob', 'cells', 'links'})
        for k, v in out.items():
            self.assertTrue(torch.isfinite(v), k)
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
        _, unit = m(torch.rand(2, 3, GH, GW))
        got = {}
        for name, lo in (('crossed', cut + 2), ('under', cut - 3)):
            maps = torch.zeros(2, 8, GH, GW)
            maps[:, 0], maps[:, 1] = lo, cut - 6
            got[name] = train2.losses(m, maps, unit, b)
        self.assertGreater(float(got['crossed']['margin']), 2.)
        self.assertLess(float(got['under']['margin']), .2)
        self.assertGreater(float(got['crossed']['blob']), .5)
        self.assertLess(float(got['under']['blob']), .05)

    def test_every_thin_line_fills_a_window(self):
        """A 1 px false line of a blob's length (125 pixels) fills .19 of some band at every angle and every
        position on the windows' grid (final audit 12-05: four bands left lines at 15-40 degrees at .09, under the
        cut .15; audit 6: bands every 4 pixels missed every fourth line), and a third at a level row, the last row
        included."""
        lines = []
        for deg in range(0, 180, 3):
            t = math.radians(deg)
            half = 62 / max(abs(math.cos(t)), abs(math.sin(t)))
            for oy, ox in ((0, 0), (1, 1), (2, 3), (3, 2)):
                im = np.zeros((220, 220), np.float32)
                c = 110
                cv2.line(im, (round(c + ox - half * math.cos(t)), round(c + oy - half * math.sin(t))),
                         (round(c + ox + half * math.cos(t)), round(c + oy + half * math.sin(t))), 1., 1, cv2.LINE_8)
                lines.append(im)
        best = train2.window_means(torch.from_numpy(np.stack(lines))[:, None]).max(1).values
        self.assertGreater(float(best.min()), .19)
        for at in list(range(200, 204)) + [GH - 1]:
            q = torch.zeros(1, 1, GH, GW)
            q[0, 0, at, 300:425] = 1
            self.assertGreater(float(train2.window_means(q).max()), .33 - 1e-3, at)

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
        """At 0 and 1 the logit, the native term's cross-entropy and the blob term keep a gradient (audit F4: a clamp
        gave a confidently wrong point none)."""
        for f in (train2.logit, lambda p: train2.bce(p, torch.tensor(.5)), train2.blob_term):
            for v in (0., 1.):
                p = torch.tensor(v, requires_grad=True)
                f(p).backward()
                self.assertNotEqual(float(p.grad), 0., v)


class Logo(unittest.TestCase):
    """The logo plane (an arm, owner 12-05): one more output; the text outputs and their losses are as without it."""

    def test_plane_and_text_outputs(self):
        torch.manual_seed(0)
        x = torch.rand(1, 3, GH, GW)
        for kind in (True, 'plain'):
            m = model2.Net(logo=kind)
            maps, unit, logo = m(x, with_logo=True)
            self.assertEqual(tuple(logo.shape), (1, GH, GW))
            two = m(x)
            self.assertEqual(len(two), 2)
            self.assertTrue(torch.equal(two[0], maps))
        self.assertIsNone(model2.Net()(x, with_logo=True)[2])
        # the edge input: the same outputs' shapes, and the checkpoint's args rebuild it with or without
        m = model2.Net(edge=True)
        maps, unit = m(x)
        self.assertEqual(maps.shape, model2.Net()(x)[0].shape)
        back = model2.load(dict(model=m.state_dict(), args=dict(edge=True)), torch.device('cpu'))
        self.assertTrue(back.edge)
        old = model2.Net()
        self.assertFalse(model2.load(dict(model=old.state_dict(), args={}), torch.device('cpu')).edge)
        # the graphics plane: a gradient into the shared features only when it is 'graphic-shared'
        for kind, shared in (('graphic', False), ('graphic-shared', True)):
            m = model2.Net(logo=kind, edge=True)
            plane = m(x, with_logo=True)[2]
            self.assertEqual(tuple(plane.shape), (1, GH, GW))
            m.zero_grad()
            plane.sum().backward()
            g = next(m.fine.parameters()).grad
            self.assertEqual(bool(g is not None and g.abs().sum() > 0), shared, kind)
        # 'graphic-half': made at half size from the features before the fine blocks, which stay the text's
        m = model2.Net(logo='graphic-half', edge=True)
        plane = m(x, with_logo=True)[2]
        self.assertEqual(tuple(plane.shape), (1, GH, GW))
        plane.sum().backward()
        self.assertIsNone(next(m.fine.parameters()).grad)
        self.assertGreater(float(next(m.mid.parameters()).grad.abs().sum()), 0)
        args = dict(edge=True, graphic='graphic-half')
        back = model2.load(dict(model=m.state_dict(), args=args), torch.device('cpu'))
        self.assertEqual(back.logo_kind, 'graphic-half')
        # 'graphic-two': two planes at half size (decorations, marks), no edge-distance input anywhere
        m = model2.Net(logo='graphic-two', edge=False)
        planes = m(x, with_logo=True)[2]
        self.assertEqual(tuple(planes.shape), (1, 2, GH, GW))
        planes[:, 1].sum().backward()
        self.assertIsNone(next(m.fine.parameters()).grad)
        self.assertGreater(float(next(m.mid.parameters()).grad.abs().sum()), 0)
        self.assertEqual(m.logo[0].in_channels, 32)  # the half-size features alone
        back = model2.load(dict(model=m.state_dict(), args=dict(edge=False, graphic='graphic-two')),
                           torch.device('cpu'))
        self.assertEqual((back.logo_kind, back.edge), ('graphic-two', False))
        # the text output without the edge input beside a graphics head that keeps its own (train2 --no-text-edge)
        m = model2.Net(logo='graphic-half', edge=False)
        self.assertEqual(m.logo[0].in_channels, 34)
        self.assertEqual(tuple(m(x, with_logo=True)[2].shape), (1, GH, GW))

    def test_count_blob_counts_the_pixels_over_the_cut(self):
        # a thin false curve at twice the cut costs as a blob does; a clean ground and a short stroke do not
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
        cv2.line(short, (300, 250), (340, 250), 1, 1)
        self.assertLess(cost(None, .3), .01)
        self.assertLess(cost(short, .6), .1)
        self.assertGreater(cost(curve, .3), 1.)
        self.assertLess(cost(curve, .02), .05)  # well under the cut: not counted
        ignored = torch.ones(1, 1, GH, GW)
        ignored[0, 0][torch.from_numpy(curve > 0)] = 0  # not asked: not counted
        b = torch.full((1, 1, GH, GW), -7.)
        b[0, 0][torch.from_numpy(curve > 0)] = 0.
        self.assertLess(float(train2.count_blob(b, ignored, cut)), .01)

    def test_hardest_is_each_pictures_own_share(self):
        x = torch.zeros(2, 10, 10)
        x[0, 0, :5] = 4.
        x[1, 0, 0] = 9.
        mask = torch.ones(2, 10, 10)
        mask[1, 0, 0] = 0  # not asked: not counted
        h = train2.hardest(x, mask, .05)
        self.assertAlmostEqual(float(h[0]), 4.)
        self.assertEqual(float(h[1]), 0.)
        self.assertEqual(float(train2.hardest(x, torch.zeros(2, 10, 10), .05).sum()), 0.)

    def test_a_rendered_item_holds_every_map_a_graphics_kind_trains_on(self):
        import tempfile
        from pathlib import Path
        import evaluate2
        with tempfile.TemporaryDirectory() as d:
            bank.render((Path(d), 900007, 0))
            with np.load(Path(d) / '000000.npz') as z:
                for kind in ('graphic', 'graphic-shared', 'graphic-half', 'graphic-two'):
                    for key in train2.graphic_keys(kind):
                        self.assertEqual(z[key].shape, (GH, GW), (kind, key))
        self.assertEqual(train2.graphic_keys(''), ())
        # a two-plane net's corner-logo figures read its marks plane
        two = np.zeros((2, GH, GW), np.float32)
        two[1] = 1.
        self.assertTrue(np.array_equal(evaluate2.logo_plane(two), two[1]))
        self.assertIsNone(evaluate2.logo_plane(None))
        self.assertEqual(evaluate2.logo_plane(two[0]).shape, (GH, GW))

    def test_graphic_deco_is_one_plane_and_leaves_the_marks_out(self):
        m = model2.Net(logo='graphic-deco', edge=False)
        x = torch.rand(1, 3, GH, GW)
        plane = m(x, with_logo=True)[2]
        self.assertEqual(tuple(plane.shape), (1, GH, GW))
        self.assertEqual(m.logo[0].in_channels, 32)
        back = model2.load(dict(model=m.state_dict(), args=dict(edge=False, graphic='graphic-deco')),
                           torch.device('cpu'))
        self.assertEqual((back.logo_kind, back.edge), ('graphic-deco', False))
        self.assertEqual(train2.graphic_keys('graphic-deco'), ('deco', 'deco_ignore', 'mark', 'mark_ignore'))
        z = torch.zeros(1, GH, GW, dtype=torch.uint8)
        deco, mark, mark_ig = z.clone(), z.clone(), z.clone()
        deco[0, 100:104, 100:300] = 255   # a line
        mark[0, 20:60, 20:60] = 255       # a logo's ink
        mark_ig[0, 60:62, 20:60] = 1      # its faint part
        mark[0, 100:104, 100:120] = 255   # (never so in the bank) a mark across the line: the line stays 'yes'
        b = train2.deco_only(dict(deco=deco, deco_ignore=z.clone(), mark=mark, mark_ignore=mark_ig))
        self.assertTrue((b['deco_ignore'][0, 20:62, 20:60] == 1).all())
        self.assertFalse(b['deco_ignore'][0, 100:104, 100:300].any())
        self.assertEqual(int(b['deco_ignore'].sum()), 42 * 40)
        # firing on the logo costs nothing, missing the line does
        right = torch.where(deco > 0, 8., -8.)
        on_logo = right.clone()
        on_logo[0, 20:60, 20:60] = 8.
        self.assertAlmostEqual(float(train2.graphic_loss(on_logo, b, 'deco')), float(train2.graphic_loss(right, b, 'deco')),
                               places=4)

    def test_graphic_loss_reads_the_named_map(self):
        g = torch.zeros(1, GH, GW, dtype=torch.uint8)
        g[0, 100:110, 100:300] = 255
        none = torch.zeros(1, GH, GW, dtype=torch.uint8)
        b = dict(deco=g, deco_ignore=none, mark=none, mark_ignore=none)
        right = torch.where(g > 0, 8., -8.)
        self.assertLess(float(train2.graphic_loss(right, b, 'deco')), .01)
        self.assertGreater(float(train2.graphic_loss(right, b, 'mark')), 1.)

    def test_edge_distance(self):
        d = model2.edge_distance(4, 8, torch.zeros(1))
        self.assertEqual(tuple(d.shape), (1, 2, 4, 8))
        self.assertAlmostEqual(float(d[0, 0, 0, 0]), 1 / 16)
        self.assertAlmostEqual(float(d[0, 0, 0, 7]), 1 / 16)
        self.assertAlmostEqual(float(d[0, 1, 3, 0]), 1 / 8)
        self.assertAlmostEqual(float(d[0, 0, 2, 3]), 7 / 16)

    def test_loss_asks_the_corners_icons_and_background(self):
        z = torch.zeros(1, GH, GW, dtype=torch.uint8)
        b = dict(stroke=z.clone(), ignore=z.clone(), icon=z.clone())
        b['icon'][0, 10:20, 10:20] = 1
        b['ignore'][0, 10:20, 10:20] = 1      # an icon is ignored by the stroke output, asked here
        b['ignore'][0, 100:110, 100:110] = 1  # other ignored pixels: 'ignore'
        b['stroke'][0, 50:60, 200:210] = 255  # text: 'ignore'
        b['icon'][0, 260:270, 470:480] = 1    # an icon in the picture's middle: 'ignore'
        right = torch.full((1, GH, GW), -20.)
        right[0, 10:20, 10:20] = 20.
        self.assertLess(float(train2.logo_loss(right, b)), 1e-6)
        for box in (np.s_[0, 100:110, 100:110], np.s_[0, 50:60, 200:210], np.s_[0, 260:270, 470:480],
                    np.s_[0, 250:260, 400:410]):  # the last: background in the middle
            wrong = right.clone()
            wrong[box] = 20.
            self.assertLess(float(train2.logo_loss(wrong, b)), 1e-6, box)
        missed = right.clone()
        missed[0, 10:20, 10:20] = -20.
        self.assertGreater(float(train2.logo_loss(missed, b)), 10.)  # a missed icon costs its full mean
        false = right.clone()
        false[0, 30:36, 30:36] = 20.  # a small false patch in a corner is not averaged away
        self.assertGreater(float(train2.logo_loss(false, b)), .2)
        none = dict(stroke=z.clone(), ignore=z.clone(), icon=z.clone())
        self.assertLess(float(train2.logo_loss(torch.full((1, GH, GW), -20.), none)), 1e-6)

    def test_a_strokes_soft_edge_takes_half_the_margin(self):
        share = torch.tensor([.05, .3])
        full = train2.element_target(share)
        half = train2.element_target(share, torch.tensor([True, False]))
        self.assertAlmostEqual(float(full[0] - half[0]), .5 * train2.MARGIN, places=5)
        self.assertEqual(float(full[1]), float(half[1]))

    def test_graphic_loss_asks_everywhere_but_on_ignore(self):
        g = torch.zeros(2, GH, GW, dtype=torch.uint8)
        ig = torch.zeros(2, GH, GW, dtype=torch.uint8)
        g[0, 100:110, 100:300] = 255  # a line in the middle of the first picture; the second has no graphic
        ig[0, 200:260, 200:260] = 1
        ig[1] = 1  # a picture all 'ignore' (a real frame) adds nothing and breaks nothing
        b = dict(graphic=g, graphic_ignore=ig)
        right = torch.full((2, GH, GW), -20.)
        right[0, 100:110, 100:300] = 20.
        floor = 2e-4  # the blob term of an empty plane: -log(1 - EPS)
        self.assertLess(float(train2.graphic_loss(right, b)), floor)
        free = right.clone()
        free[0, 200:260, 200:260] = 20.  # anything on 'ignore'
        free[1] = 20.
        self.assertLess(float(train2.graphic_loss(free, b)), floor)
        # a small line counts as much as a large logo beside it: missing either costs about the same
        two = g.clone()
        two[0, 300:340, 600:640] = 255
        b2 = dict(graphic=two, graphic_ignore=ig)
        both = right.clone()
        both[0, 300:340, 600:640] = 20.
        no_line, no_logo = both.clone(), both.clone()
        no_line[0, 100:110, 100:300] = -20.
        no_logo[0, 300:340, 600:640] = -20.
        a, c = float(train2.graphic_loss(no_line, b2)), float(train2.graphic_loss(no_logo, b2))
        self.assertTrue(.8 < a / c < 1.25, (a, c))
        # a false piece far from any graphic costs through the blob term too
        blob = right.clone()
        blob[0, 400:420, 400:420] = 20.
        speck = right.clone()
        speck[0, 400:402, 400:402] = 20.
        self.assertGreater(float(train2.graphic_loss(blob, b)), 3 * float(train2.graphic_loss(speck, b)))
        missed = right.clone()
        missed[0, 100:110, 100:300] = -20.
        self.assertGreater(float(train2.graphic_loss(missed, b)), 5.)  # a missed graphic costs its full mean
        false = right.clone()
        false[0, 400:406, 400:406] = 20.  # a small false patch anywhere is not averaged away
        self.assertGreater(float(train2.graphic_loss(false, b)), .05)  # its plain mean would be .0003
        ring = right.clone()
        ring[0, 99, 100:300] = ring[0, 110, 100:300] = 20.  # the ring a found line adds: in the mean, not the hardest
        self.assertLess(float(train2.graphic_loss(ring, b)), .01)
        half = g.clone()
        half[0, 100:110, 100:300] = train2.GRAPHIC - 1  # under the 'yes' level: 'no'
        self.assertGreater(float(train2.graphic_loss(right, dict(graphic=half, graphic_ignore=ig))), .01)

    def test_corner_zone(self):
        zone = model2.corner_zone(GH, GW)
        self.assertTrue(zone[0, 0] and zone[-1, -1] and zone[0, -1] and zone[-1, 0])
        self.assertFalse(zone[GH // 2].any() or zone[:, GW // 2].any())


if __name__ == '__main__':
    unittest.main()
