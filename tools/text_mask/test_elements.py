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
    def test_area_mean_is_the_hosts_cell_mean(self):
        import torch
        from torch.nn import functional as F
        rng = np.random.default_rng(0)
        for H, W in ((1080, 1920), (720, 1280), (1081, 1919)):
            x = rng.random((H, W), dtype=np.float32)
            want = F.adaptive_avg_pool2d(torch.from_numpy(x)[None, None], (E.GH, E.GW))[0, 0].numpy()
            np.testing.assert_allclose(E.area_mean(x), want, atol=1e-6)
            y0, x0 = E._windows(H, E.GH)[0], E._windows(W, E.GW)[0]
            ry, rx, v = E.area_mean_inside(x[300:500, 400:900], 300, 400, H, W)
            self.assertTrue(ry.start * H // E.GH >= 300 and rx.start * W // E.GW >= 400)
            np.testing.assert_allclose(v, want[ry, rx], atol=1e-5)
            self.assertTrue(y0[ry.start] >= 300 and x0[rx.start] >= 400)

    def test_level_height(self):
        d, h = E.measure(text(['HELLO WORLD'], scale=1.))
        self.assertLess(abs(d), 1.)
        self.assertTrue(18 <= h <= 26, h)

    def test_stroke_only_glyph_height(self):
        # '二 十' drawn with bars, 40 px tall and spaced wide: 二's two strokes are not two lines (audit 12-04)
        a = np.zeros((E.GH, E.GW), np.float32)
        a[100:105, 100:140] = 1  # 二's top stroke
        a[135:140, 96:144] = 1  # 二's bottom stroke
        a[118:123, 200:240] = 1  # 十's bar
        a[100:140, 218:223] = 1  # 十's stem
        d, h = E.measure(a)
        self.assertTrue(36 <= h <= 44, h)
        two = np.zeros_like(a)  # two lines of glyph-sized blocks 20 px apart stay two lines
        for x in range(100, 400, 30):
            two[100:140, x:x + 20] = 1
            two[160:200, x:x + 20] = 1
        self.assertTrue(36 <= E.measure(two)[1] <= 44, E.measure(two))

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
        verdicts = {E.verdict(E.measure(e)[1], 100., whole) for e in E.split(a) if E.measure(e)}
        self.assertNotIn('yes', verdicts)
        self.assertEqual(len(verdicts), 1, verdicts)

    def test_table(self):
        self.assertEqual(E.verdict(12, 60), 'yes')
        self.assertEqual(E.verdict(6, 60), 'ignore')
        self.assertEqual(E.verdict(12, 40), 'ignore')
        self.assertEqual(E.verdict(12, 25), 'no')  # not read clearly: not protected (owner 12-08, round c24)
        self.assertEqual(E.verdict(3, 60), 'no')
        self.assertEqual(E.verdict(3, 60, 6), 'ignore')
        self.assertEqual(E.verdict(12, 4), 'no')

    def test_cells_beside_ignore_are_not_asked(self):
        ids, area = yes_units(text(['first line'], scale=.8, at=(40, 60)))
        u, _ = E._cells(area)
        ys, xs = np.nonzero(u > 0)
        ignore = np.zeros((E.GH, E.GW), bool)
        x1 = (xs.max() + 1) * E.CELL
        ignore[ys.min() * E.CELL:(ys.max() + 1) * E.CELL, x1:x1 + 3 * E.CELL] = True  # a bar just right of the text
        in_unit = E.cell_targets(area, ignore)
        right = xs == xs.max()
        self.assertTrue((in_unit[ys[right], xs[right] + 1] == 255).all())
        left = xs == xs.min()
        self.assertTrue((in_unit[ys[left], xs[left] - 1] == 0).all())  # empty, not ignored: asked

    def test_cells(self):
        ids, area = yes_units(text(['first line'], scale=.8))
        in_unit = E.cell_targets(area)
        self.assertGreater((in_unit == 1).sum(), 10)
        self.assertTrue(((in_unit == 1) | (in_unit == 0)).all())

    def test_ring_contrast_reads_the_texts_own_background(self):
        # text on its own dark pill on a light scene: measured against the pill around it (audit 4 D7)
        pic = np.full((E.GH, E.GW, 3), 230., np.float32)
        pic[40:90, 30:300] = 25.
        a = text(['PILL TEXT'], scale=.8, at=(40, 75))
        pic = pic * (1 - a[..., None]) + 240 * a[..., None]
        self.assertGreater(E.ring_contrast(a, pic), 150.)
        self.assertEqual(E.ring_contrast(np.zeros_like(a), pic), 0.)

    def test_contrast_reads_what_the_picture_moves_by(self):
        ground = np.full((E.GH, E.GW, 3), 120., np.float32)
        ground[:, ::7] = 200.  # a patterned ground: some of every line lies far from its colour
        for scale in (.5, 1.2):  # a thin face and a heavy one read the same
            a = text(['plain line'], scale=scale, at=(40, 80))
            pic = ground + 40. * a[..., None]
            self.assertAlmostEqual(E.contrast(a, pic, ground), 40., delta=8.)  # a thin stroke is soft all over
        # white letters in a dark outline on a white ground read by the outline (owner 12-08)
        a = text(['OUTLINED'], scale=1.2, at=(40, 80))
        wide = cv2.dilate(a, np.ones((3, 3), np.uint8))
        white = np.full((E.GH, E.GW, 3), 245., np.float32)
        pic = white * (1 - wide[..., None]) + 20. * wide[..., None]
        pic = pic * (1 - a[..., None]) + 255. * a[..., None]
        self.assertGreater(E.contrast(wide, pic, white), 150.)
        # a line partly on its own colour and partly on a bright patch is neither 'yes' nor 'no' (owner 12-09)
        a = text(['half seen'], scale=1.2, at=(40, 80))
        patchy = np.full((E.GH, E.GW, 3), 30., np.float32)
        xs = np.nonzero(a.max(0) >= .5)[0]
        patchy[:, xs[int(.75 * len(xs))]:] = 220.
        self.assertEqual(E.verdict(12, E.contrast(a, patchy * (1 - a[..., None]) + 20. * a[..., None], patchy)),
                         'ignore')
        # a see-through mark reads what it moves the picture by, not its own colour
        self.assertAlmostEqual(E.contrast(.15 * a, ground + .15 * a[..., None] * 135., ground), 20., delta=4.)

    def test_faint_stroke_past_the_dilation_stays_in_its_unit(self):
        # a stroke under INK but over the host's cut lies past the bridged piece: it is in its unit's area (audit 4 F7)
        a = text(['first line'], scale=.8, at=(40, 60))
        _, h = E.measure(a)[:2]
        a[60:62, 40 + 260:40 + 262] = .2  # CUT/255 < .2 < INK, far past ALONG * h along the line
        self.assertLess(E.CUT / 255, .2)
        ids, area = E.units([(a, 0., h)])
        self.assertTrue((area[a >= E.CUT / 255] > 0).all())
        u, _ = E._cells(area)
        self.assertEqual(cv2.connectedComponents((u == 1).astype(np.uint8), connectivity=8)[0] - 1, 1)


if __name__ == '__main__':
    unittest.main()
