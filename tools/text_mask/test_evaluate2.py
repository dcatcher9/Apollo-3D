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

    def test_pixel_units_reach_neighbour_cells(self):
        comp = np.zeros((E.CH, E.CW), np.int32)
        comp[10, 10] = 3
        px = V.pixel_units(comp)
        self.assertEqual(px[10 * E.CELL + 1, 11 * E.CELL + 2], 3)  # the cell to the right takes it
        self.assertEqual(px[10 * E.CELL, 13 * E.CELL], 0)


if __name__ == '__main__':
    unittest.main()
