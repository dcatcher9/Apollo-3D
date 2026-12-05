"""bank.py and model2.Net: the bank's stored points give the native pass exactly what Net.points computes from the
native picture; the element share spreads points evenly over elements; train2's losses run and are finite."""
import unittest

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
    def test_finite(self):
        torch.manual_seed(0)
        m = model2.Net()
        B, N = 2, 64
        rgb, stroke, element = picture()
        maps, unit = m(torch.rand(B, 3, GH, GW))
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
        out = train2.losses(m, maps, unit, b)
        self.assertEqual(set(out), {'lo', 'hi', 'native', 'element', 'margin', 'blob', 'cells', 'links'})
        for k, v in out.items():
            self.assertTrue(torch.isfinite(v), k)
        sum(out.values()).backward()


if __name__ == '__main__':
    unittest.main()
