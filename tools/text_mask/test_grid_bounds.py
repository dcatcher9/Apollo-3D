"""Native and precomputed coordinates must use identical bounds and gradients."""
import unittest

import torch

from model import bounds_and_features
from model2 import grid_bounds


class GridBoundsTests(unittest.TestCase):
    def test_native_and_stored_points_agree_at_boundaries_and_inside(self):
        torch.manual_seed(137)
        maps = torch.randn(2, 5, 3, 5, requires_grad=True)
        xs = torch.tensor([[0, 1, 8, 18, 19], [19, 0, 4, 16, 12]])
        ys = torch.tensor([[0, 8, 11, 0, 11], [11, 4, 6, 7, 8]])
        native = bounds_and_features(maps, ys, xs, 12, 20)
        stored = grid_bounds(maps, (ys.float() + .5) / 4 - .5, (xs.float() + .5) / 4 - .5)
        for actual, expected in zip(native, stored):
            torch.testing.assert_close(actual, expected, rtol=0, atol=0)
        first = torch.autograd.grad(sum(t.sum() for t in native), maps)[0]
        second = torch.autograd.grad(sum(t.sum() for t in stored), maps)[0]
        torch.testing.assert_close(first, second, rtol=0, atol=0)

    def test_single_cell_and_outside_coordinates_clamp_without_inverting_bounds(self):
        maps = torch.tensor([[[[2.]], [[-2.]], [[.75]]]])
        lo, hi, sampled = grid_bounds(maps, torch.tensor([[-1., 0., 2.]]),
                                      torch.tensor([[0., 0., 2.]]))
        torch.testing.assert_close(hi, lo)
        torch.testing.assert_close(lo, torch.full((1, 3), 2.).sigmoid())
        torch.testing.assert_close(sampled, maps.flatten(2).transpose(1, 2).expand(-1, 3, -1))
