"""The scorers' reading of what the host protects (simple.Simple.shown_native) against the exported model's two
planes as export_simple.py enlarges them for the host's fixture. Run: python -m unittest test_simple"""
import unittest

import numpy as np
import torch
from torch.nn import functional as F

from elements import net_size
from export_simple import Answers
from simple import Simple


class ShownNative(unittest.TestCase):
    def test_is_the_greater_of_the_exported_planes(self):
        torch.manual_seed(5)
        m = Simple().eval()
        net = Answers(m).eval()
        rng = np.random.default_rng(5)
        for H, W in ((270, 480), (480, 270)):
            im = rng.integers(0, 256, (H, W, 3), dtype=np.uint8)
            gh, gw = net_size(H, W)
            rgb = torch.from_numpy(im).float()[None].permute(0, 3, 1, 2) / 255
            with torch.no_grad():
                maps = net(F.interpolate(rgb, (gh, gw), mode='area'))
                planes = (F.interpolate(maps, (H, W), mode='bilinear', align_corners=False)[0] * 255).round().byte()
            want = planes.max(0).values.numpy()
            got = m.shown_native(torch.from_numpy(im))
            self.assertEqual(got.shape, (H, W))
            self.assertEqual(int(np.abs(got.astype(int) - want.astype(int)).max()), 0)


if __name__ == '__main__':
    unittest.main()
