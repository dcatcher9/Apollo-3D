"""backbone_check.py's section 5 losses: a false blob costs more than the same pixels scattered; a missed speck
counts less than a missed title but not thousands of times less; a right prediction costs least."""
import unittest

import torch

import backbone_check as B

H, W = 64, 96


def batch():
    stroke = torch.zeros(1, H, W, dtype=torch.uint8)
    element = torch.zeros(1, H, W, dtype=torch.int16)
    stroke[0, 10:20, 10:60] = 255  # a title, 500 pixels
    element[0, 10:20, 10:60] = 1
    stroke[0, 40:42, 80:85] = 255  # a speck, 10 pixels
    element[0, 40:42, 80:85] = 2
    return stroke, torch.zeros(1, H, W, dtype=torch.uint8), element


def right(stroke):
    return torch.where(stroke[:, None] > 0, 6., -6.)


class Losses(unittest.TestCase):
    def test_blob_costs_more_than_scattered(self):
        s, i, e = batch()
        blob, scattered = right(s), right(s)
        blob[0, 0, 45:57, 20:32] = 6.  # 144 pixels in one blob, far from the ink
        ys, xs = torch.arange(30, 64, 3), torch.arange(0, 48, 4)
        for y in ys[:12]:
            for x in xs[:12]:
                scattered[0, 0, y, x] = 6.  # 144 lone pixels
        lb = B.losses(blob, s, i, e)['blob']
        ls = B.losses(scattered, s, i, e)['blob']
        self.assertGreater(float(lb), 5 * float(ls))

    def test_speck_counts_less_but_not_vanishing(self):
        s, i, e = batch()
        miss_title, miss_speck = right(s), right(s)
        miss_title[0, 0, 10:20, 10:60] = -6.
        miss_speck[0, 0, 40:42, 80:85] = -6.
        lt = float(B.losses(miss_title, s, i, e)['element'])
        lsp = float(B.losses(miss_speck, s, i, e)['element'])
        self.assertGreater(lt, lsp)
        self.assertLess(lt / lsp, 10)  # 500 vs max(10, A_MIN) = 64 pixels: ~8x, not 50x

    def test_right_prediction_costs_least(self):
        s, i, e = batch()
        good = B.losses(right(s), s, i, e)
        bad = B.losses(torch.zeros(1, 1, H, W), s, i, e)
        for k in good:
            self.assertLess(float(good[k]), float(bad[k]), k)

    def test_ignored_pixels_cost_nothing(self):
        s, i, e = batch()
        i[0, 45:57, 20:32] = 1
        x = right(s)
        x[0, 0, 45:57, 20:32] = 6.
        self.assertAlmostEqual(float(B.losses(x, s, i, e)['blob']), float(B.losses(right(s), s, i, e)['blob']), 5)


if __name__ == '__main__':
    unittest.main()
