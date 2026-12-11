"""The scorers' reading of what the host protects (simple.Simple.shown_native) against the exported model's two
planes as export_simple.py enlarges them for the host's fixture. Run: python -m unittest test_simple"""
import unittest
from unittest.mock import Mock

import numpy as np
import torch
from torch.nn import functional as F

from elements import net_size
from export_simple import Answers
from simple import Simple


class ShownNative(unittest.TestCase):
    def test_line_diagnostic_and_opacity_use_one_forward_pass(self):
        # A line just below half is the largest class but must not be enlarged.
        # A strong line next to a text cell must be enlarged separately from text.
        logits = torch.tensor([[[[.41, .25, .10]], [[.10, .25, .80]], [[.49, .50, .10]]]]).log()
        net = Mock(return_value=(logits, None))
        rgb = torch.zeros(1, 5, 3, dtype=torch.uint8)
        band = torch.zeros(1, 3, 3, dtype=torch.uint8)
        shown, lines = Simple.shown_native(net, rgb, band, return_lines=True)
        net.assert_called_once()
        np.testing.assert_array_equal(lines, [[False, True, False]])
        # At x=3, text is .58, line is .20. Enlarging the maximum would give .68.
        self.assertEqual(shown[0, 3], round(.58 * 255))
        self.assertLess(shown[0, 0], 38)
        self.assertEqual(shown[0, 2], 128)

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
