"""The label rules of elements.py on drawn cases: line height, splitting, the verdict table and units."""
import unittest

import cv2
import numpy as np

import elements as E


def text(lines, scale=.6, thick=1, at=(40, 60), gap=None, spacing=0):
    """White text on black at the network's size, as alpha 0..1; lines: strings, one per line; spacing: extra pixels
    between letters."""
    a = np.zeros((E.GH, E.GW), np.uint8)
    (_, th), _ = cv2.getTextSize('Hg', cv2.FONT_HERSHEY_SIMPLEX, scale, thick)
    step = gap if gap is not None else int(th * 1.6)
    for k, line in enumerate(lines):
        x = at[0]
        for ch in line:
            cv2.putText(a, ch, (x, at[1] + k * step), cv2.FONT_HERSHEY_SIMPLEX, scale, 255, thick, cv2.LINE_AA)
            x += cv2.getTextSize(ch, cv2.FONT_HERSHEY_SIMPLEX, scale, thick)[0][0] + spacing
    return a.astype(np.float32) / 255


def yes_units(alpha):
    near = E.measure(alpha)[0]
    els = [(e, *E.measure(e, near=near)) for e in E.split(alpha)]
    return E.units([(e, d, h) for e, d, h in els])


class Elements(unittest.TestCase):
    def test_level_height(self):
        d, h = E.measure(text(['HELLO WORLD'], scale=1.))
        self.assertLess(abs(d), 1.)
        self.assertTrue(18 <= h <= 26, h)

    def test_vertical_height(self):
        crop = np.rot90(text(['HELLO WORLD'], scale=1.)[20:80, 30:400])
        a = np.zeros((E.GH, E.GW), np.float32)
        a[50:50 + crop.shape[0], 100:100 + crop.shape[1]] = crop
        d, h = E.measure(a)
        self.assertLess(abs(abs(d) - 90), 1.)
        self.assertTrue(18 <= h <= 26, h)

    def test_letter_spaced_title_is_one_element(self):
        a = text(['TITLE'], scale=.8, spacing=8)
        els = E.split(a)
        self.assertEqual(len(els), 1)
        d, h = E.measure(els[0], near=E.measure(a)[0])
        self.assertLess(abs(d), 1.)
        self.assertGreater(h, 10)

    def test_left_aligned_lines_are_level(self):
        d, h = E.measure(text(['a much longer first line', 'short'], scale=.8))
        self.assertLess(abs(d), 1.)

    def test_large_glyph_with_stroke_bands(self):
        # a 60-pixel glyph of four bars joined only at its left edge: within one stretch its right side is bands
        a = np.zeros((E.GH, E.GW), np.float32)
        for k in range(4):
            a[100 + 19 * k:103 + 19 * k, 200:260] = 1
        a[100:160, 200:203] = 1
        self.assertGreater(E.measure(a, 0.)[1], 50)

    def test_two_columns_are_vertical(self):
        crop = np.rot90(text(['A MUCH LONGER COLUMN', 'SHORT'], scale=.8, gap=60)[20:140, 30:420], -1)
        a = np.zeros((E.GH, E.GW), np.float32)
        a[50:50 + crop.shape[0], 100:100 + crop.shape[1]] = crop
        d, h = E.measure(a)
        self.assertLess(abs(abs(d) - 90), 1.)

    def test_tilted_line(self):
        a = text(['TILTED WORDS HERE'], scale=1., at=(300, 260))
        m = cv2.getRotationMatrix2D((480., 260.), 25, 1.)
        d, h = E.measure(cv2.warpAffine(a, m, (E.GW, E.GH)))
        self.assertLess(abs(d + 25), 2.)
        self.assertTrue(18 <= h <= 28, h)

    def test_lines_close_are_one_unit_far_are_two(self):
        ids, area = yes_units(text(['first line', 'second line'], scale=.8, gap=16))
        self.assertEqual(area.max(), 1)
        ids, area = yes_units(text(['first line', 'second line'], scale=.8, gap=80))
        self.assertEqual(area.max(), 2)

    def test_word_gaps(self):
        a = text(['WORD'], scale=.8)
        h = E.measure(a)[1]
        w = int((a > .5).any(0).nonzero()[0].max()) + 1
        for gap, want in ((1.2, 1), (3., 2)):
            b = a.copy()
            shift = w - 40 + int(gap * h)
            b[:, 40 + shift:] = np.maximum(b[:, 40 + shift:], a[:, 40:E.GW - shift])
            self.assertEqual(yes_units(b)[1].max(), want, gap)

    def test_small_block_one_verdict(self):
        a = text(['the use of an', 'Small Print Here', 'more is on now'], scale=.25)
        whole = E.measure(a)[1]
        verdicts = {E.verdict(E.measure(e)[1], 100., 'text', whole) for e in E.split(a) if E.measure(e)}
        self.assertNotIn('yes', verdicts)
        self.assertEqual(len(verdicts), 1, verdicts)

    def test_table(self):
        self.assertEqual(E.verdict(12, 40), 'yes')
        self.assertEqual(E.verdict(6, 40), 'ignore')
        self.assertEqual(E.verdict(12, 10), 'ignore')
        self.assertEqual(E.verdict(3, 40), 'no')
        self.assertEqual(E.verdict(3, 40, 'text', 6), 'ignore')
        self.assertEqual(E.verdict(12, 4), 'no')
        self.assertEqual(E.verdict(12, 40, 'icon'), 'ignore')

    def test_cells(self):
        ids, area = yes_units(text(['first line'], scale=.8))
        in_unit, links = E.cell_targets(area)
        self.assertGreater((in_unit == 1).sum(), 10)
        self.assertTrue(((links == 1) | (links == 0) | (links == 255)).all())


if __name__ == '__main__':
    unittest.main()
