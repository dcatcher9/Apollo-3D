"""Run from this directory with python -m unittest test_inspect_groups."""

import unittest

import numpy as np

from inspect_groups import group_stats, members, pixel_depth, plane


class GroupPlanes(unittest.TestCase):
    def test_continuous_response_without_previous_state(self):
        # The whole scene can be far from the screen without distorting text.
        self.assertEqual(plane(np.full(128, -0.02), 1920)["weight"], 0)
        for spread in (0, .1, .9999, 1, 1.0001, 10, 60):
            values = np.repeat([0., spread / 1920], 64)
            result = plane(values, 1920)
            self.assertAlmostEqual(result["plane_q"], spread / 1920)
            self.assertAlmostEqual(result["weight"], spread ** 2 / (1 + spread ** 2))
            self.assertLessEqual(spread * (1 - result["weight"]), .5000001)
        self.assertEqual(plane(np.array([np.nan]), 1920)["weight"], 0)

    def test_signed_near_target_excludes_sparse_outliers(self):
        values = np.repeat([-0.03, -0.02, -0.01, 0.04], [5, 90, 95, 10])
        result = plane(values, 1000)
        self.assertAlmostEqual(result["p05_px"], -20)
        self.assertAlmostEqual(result["plane_q"], -0.01)

    def test_independent_groups_and_untouched_background(self):
        grid = np.array([[1, 0, 3]], dtype=np.uint32)
        bits = np.array([[0xffff, 0, 0xffff]], dtype=np.uint32)
        base = np.full((4, 12), -0.01)
        base[:, 4:8] = .03
        base[:, 8:] = [0., 0., .001, .001]
        target = base.copy()
        items = [{"id": 1}, {"id": 3}]
        pixels = members(np.repeat(grid != 0, 4, axis=1).repeat(4, axis=0), grid, bits,
                         (12, 4), (0, 0, 12, 4))
        group_stats(items, grid, bits, 16, base, (12, 4), (0, 0, 12, 4), pixels, target)
        np.testing.assert_array_equal(target[:, :8], base[:, :8])
        np.testing.assert_array_equal(base[:, 8], 0.)
        np.testing.assert_allclose(target[:, 8:10], .001 * (.012 ** 2 / (1 + .012 ** 2)))
        np.testing.assert_allclose(target[:, 10:], .001)
        self.assertAlmostEqual(items[1]["weight"], .012 ** 2 / (1 + .012 ** 2))

    def test_two_ink_pixels_in_one_cell_skip_the_background_between_them(self):
        grid = bits = np.array([[1]], dtype=np.uint32)
        matte = np.array([[0, 1, 0, 1, 0, 0, 0, 0]], dtype=np.uint32)
        base = np.array([[0., .02]], dtype=np.float32)
        size, content = (8, 1), (0, 0, 2, 1)
        pixels = members(matte, grid, bits, (2, 1), content)
        before = pixel_depth(base, np.arange(8), np.zeros(8), size, content)[None, :]
        target = before.copy()
        items = [{"id": 1}]
        group_stats(items, grid, bits, 1, base, size, content, pixels, target)
        self.assertEqual(items[0]["depth_cells"], 1)
        self.assertEqual(items[0]["pixels"], 2)
        self.assertAlmostEqual(items[0]["plane_q"], .0075)
        self.assertGreater(target[0, 1], before[0, 1])
        np.testing.assert_array_equal(target[matte == 0], before[matte == 0])

    def test_removed_blocks_and_repeated_source_pixels(self):
        grid = np.array([[1, 0]], dtype=np.uint32)
        bits = np.array([[3, 0]], dtype=np.uint32)
        matte = np.array([[1, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0]], dtype=np.uint32)
        x, _, _ = members(matte, grid, bits, (6, 1), (0, 0, 6, 1), 2)
        np.testing.assert_array_equal(x, [0, 1, 2])
        with self.assertRaises(ValueError):
            group_stats([{"id": 1}], grid, bits, 3, None, (12, 1), (0, 0, 6, 1), (x, np.zeros_like(x), np.ones_like(x)))
        with self.assertRaises(ValueError):
            members(matte, grid, bits, (6, 1), (0, 0, 6, 1), 1)
