"""evaluate2.py's host grouping and unit metrics: the true cells and links, fed back as a prediction, are found
exactly; a link cut splits a unit; a link across two units merges them."""
import unittest

import cv2
import numpy as np

import elements as E
import evaluate2 as V
from test_elements import text, yes_units


def truth(alpha):
    ids, area = yes_units(alpha)
    in_unit, links = E.cell_targets(area)
    return area, in_unit.astype(np.float32), np.where(links == 1, 1., 0.).astype(np.float32)


class Units(unittest.TestCase):
    def setUp(self):
        a = np.maximum(text(['first caption line'], scale=.8, at=(40, 60)),
                       text(['HP 100'], scale=.8, at=(600, 400)))
        self.area, self.cells, self.links = truth(a)

    def test_perfect(self):
        comp = V.components(self.cells, self.links)
        self.assertEqual(V.unit_scores(self.area, comp), (2, 2, 0, 0, 0))

    def test_units_are_judged_on_their_ink_cells(self):
        # groups that cover the glyphs and round off the empty corners of the units' boxes are found (owner 12-04)
        a = np.maximum(text(['first caption line'], scale=.8, at=(40, 60)), text(['HP 100'], scale=.8, at=(600, 400)))
        ink = a * 255 >= E.CUT
        held = ink.reshape(E.CH, E.CELL, E.CW, E.CELL).any((1, 3)).astype(np.uint8)
        near = cv2.dilate(held, np.ones((3, 3), np.uint8)) > 0
        cells = np.where(near, self.cells, 0).astype(np.float32)
        self.assertLess(int((cells > 0).sum()), int((self.cells > 0).sum()))  # corners dropped
        self.assertEqual(V.unit_scores(self.area, V.components(cells, self.links), None, ink), (2, 2, 0, 0, 0))

    def test_split(self):
        links = self.links.copy()
        ys, xs = np.nonzero(self.cells > 0)
        cut = int(np.median(xs[ys < 40]))  # the caption's cells
        links[:, :40, cut] = 0
        links[:, :40, cut - 1] = 0
        n, found, merged, split, harmful = V.unit_scores(self.area, V.components(self.cells, links))
        self.assertEqual((n, split), (2, 1))
        self.assertEqual(found, 1)

    def test_merge(self):
        cells = self.cells.copy()
        links = self.links.copy()
        # a path of linked cells from a caption cell right, then down to a readout cell
        cap = np.argwhere((self.area[::E.CELL, ::E.CELL] == 1) & (self.cells > 0))[0]
        hp = np.argwhere((self.area[::E.CELL, ::E.CELL] == 2) & (self.cells > 0))[0]
        (ya, xa), (yb, xb) = cap, hp
        cells[ya, xa:xb + 1] = 1
        links[0, ya, xa:xb] = 1
        cells[ya:yb + 1, xb] = 1
        links[1, ya:yb, xb] = 1
        n, found, merged, split, harmful = V.unit_scores(self.area, V.components(cells, links))
        self.assertEqual((n, found, merged, harmful), (2, 0, 2, 2))  # no drawings known: every merge harmful
        # the caption and the readout of two drawings: harmful; of one drawing (rows of a menu): harmless (owner 12-04)
        comp = V.components(cells, links)
        self.assertEqual(V.unit_scores(self.area, comp, drawing=[0, 1])[2:], (2, 0, 2))
        self.assertEqual(V.unit_scores(self.area, comp, drawing=[3, 3])[1:], (2, 2, 0, 0))  # harmless: both found
        # the same two units one in the reading with lines up to APART joined (audit 3 D1): not a merge
        joined = (self.area > 0).astype(np.int16)
        n, found, merged, split, harmful = V.unit_scores(self.area, V.components(cells, links), joined)
        self.assertEqual((n, merged), (2, 0))

    def test_unit_lookup_takes_the_nearest_neighbour_cell(self):
        comp = np.zeros((E.CH, E.CW), np.int32)
        comp[10, 10] = 3
        comp[10, 12] = 5
        H, W = 1080, 1920  # 1080p: a cell is about 8x8 pixels
        y = int((10.5) * H / E.CH)  # the middle row of cell row 10
        x_left = int(11.1 * W / E.CW)  # in cell 11, near its left edge: cell 10 (3) is nearer than cell 12 (5)
        x_right = int(11.9 * W / E.CW)  # near its right edge: cell 12 (5) is nearer (audit F8: not raster order)
        u = V.unit_lookup(comp, np.array([y, y]), np.array([x_left, x_right]), H, W)
        self.assertEqual(u.tolist(), [3, 5])
        self.assertEqual(V.unit_lookup(comp, np.array([y]), np.array([int(14.5 * W / E.CW)]), H, W).tolist(), [0])

    def test_a_perfect_thin_stroke_is_found_at_the_network_size(self):
        # the native opacity is brought to the network's grid by the labels' own rule (owner 12-05; audit 6: 'over
        # half the window protected' found none of a 1 px stroke at 1080p, a cut before the mean lost 2-3% of soft
        # anti-aliased edges)
        for H, W, w in ((1080, 1920, 1), (1080, 1920, 2), (2160, 3840, 3), (720, 1280, 1)):
            for soft in (False, True):
                a = np.zeros((H, W), np.float32)
                a[400:440, 301:301 + w] = 1
                cv2.line(a, (600, 300), (700, 380), 1., w)
                if soft:
                    a = cv2.GaussianBlur(a, (0, 0), .8)
                label = np.rint(E.area_mean(a) * 255) >= E.CUT  # as synth2 makes the labels
                op = np.rint(a * 255).astype(np.uint8)  # a perfect native pass
                net = V._to_net(op > 0, op)
                self.assertTrue(label.any(), (H, w, soft))
                self.assertEqual(int((label & ~net).sum()), 0, (H, w, soft))
                self.assertEqual(int((net & ~label).sum()), 0, (H, w, soft))
        # blurred shapes of every size: the host rounds each native pixel before the mean, the labels after it, so a
        # perfect pass may differ from the labels on a few edge pixels (final audit 12-05: 0.1%)
        rng = np.random.default_rng(5)
        a = np.zeros((1080, 1920), np.float32)
        for _ in range(300):
            cv2.circle(a, (int(rng.integers(0, 1920)), int(rng.integers(0, 1080))), int(rng.integers(1, 12)), 1., -1)
        a = cv2.GaussianBlur(a, (0, 0), 1.5)
        label = np.rint(E.area_mean(a) * 255) >= E.CUT
        op = np.rint(a * 255).astype(np.uint8)
        net = V._to_net(op > 0, op)
        self.assertLess(int((label ^ net).sum()), .005 * int(label.sum()))
        # the old rule, a cut before the mean, misses soft edges: the test sees the difference
        op = np.rint(cv2.GaussianBlur(a, (0, 0), 1.) * 255).astype(np.uint8)
        label = np.rint(E.area_mean(op.astype(np.float32))) >= E.CUT
        self.assertGreater(int((label & ~V._to_net(op >= E.CUT, op)).sum()), 0)

    def test_separator_counts(self):
        stroke = np.zeros((E.GH, E.GW), np.uint8)
        sep = np.zeros_like(stroke)
        stroke[100:140, 100:130] = 255  # a glyph block
        stroke[100:140, 140:142] = sep[100:140, 140:142] = 200  # a line beside it
        stroke[200:202, 100:300] = sep[200:202, 100:300] = 200  # a rule under it
        stroke[300:340, 400:402] = 200  # a line the labels hold but no separator drew: counted as neither
        sep[300:340, 400:402] = 10
        prot = np.zeros(stroke.shape, bool)
        prot[100:140, 100:142] = True  # the glyphs and the line beside them
        prot[200:202, 100:150] = True  # a quarter of the rule
        self.assertEqual(V.sep_counts(prot, stroke, sep), (2, 1, 80 + 400, 80 + 100, 1200, 1200))

    def test_units_past_the_plane_table_protect_nothing(self):
        cells = np.zeros((E.CH, E.CW), np.float32)
        cells[0, 0:2 * (V.MAX_UNITS + 1):2] = 1  # MAX_UNITS + 1 separate one-cell units along the first row
        comp = V.components(cells, np.zeros((4, E.CH, E.CW), np.float32))
        self.assertEqual(int(comp.max()), V.MAX_UNITS + 1)
        prot = np.zeros((E.GH, E.GW), bool)
        prot[1, 1] = prot[1, 2 * V.MAX_UNITS * E.CELL + 1] = True  # in the first unit, in the last
        out, dropped = V.grouped(prot, comp)
        self.assertTrue(out[1, 1])
        self.assertFalse(out[1, 2 * V.MAX_UNITS * E.CELL + 1])
        self.assertEqual(dropped, 1)


class Bins(unittest.TestCase):
    """The recall by bin and the real frames' counts (P2, owner 12-05)."""

    def test_binned(self):
        rows = [(18, True), (20, False), (36, True), (300, True)]
        self.assertEqual(V.binned(rows, ((18, 36), (36, 60), (60, 256))),
                         {'18-36': [50., 2], '36-60': [100., 1], '60-256': [None, 0]})

    def test_real_counts(self):
        lab = np.zeros((E.CH, E.CW), np.uint8)
        lab[10, 20:30] = 1   # a row of ten overlay cells
        lab[40:44, 5] = 2    # a column of four
        lab[60, 60] = 3      # a corner logo: not an overlay cell
        boxes = np.zeros((3, E.CH, E.CW), bool)
        boxes[0, 9:12, 19:31] = True
        boxes[1, 39:45, 4:7] = True
        prot = np.zeros((E.GH, E.GW), bool)
        prot[10 * E.CELL + 1, 20 * E.CELL:25 * E.CELL] = True  # one pixel row over five of the row's cells
        pos, hit, lines = V.real_counts(prot, lab, boxes)
        self.assertEqual((pos, hit), (14, 5))
        self.assertEqual(lines, [.5, 0.])  # the empty third box asks nothing


if __name__ == '__main__':
    unittest.main()
