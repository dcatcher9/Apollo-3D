"""Run from this directory with python -m unittest test_inspect_groups."""

import unittest

import numpy as np

from inspect_groups import members, summarize


class Groups(unittest.TestCase):
    def test_every_group_has_its_own_counts_and_box(self):
        grid = np.array([[1, 0, 3]], dtype=np.uint32)
        bits = np.array([[0xffff, 0, 0x0033]], dtype=np.uint32)
        matte = np.zeros((4, 12), dtype=np.uint32)
        matte[:, :4] = 1
        matte[:2, 8:10] = 2
        pixels = members(matte, grid, bits, (12, 4), (0, 0, 12, 4))
        self.assertEqual(summarize(*pixels, grid, bits, 4), [
            {"id": 1, "pixels": 16, "depth_cells": 16, "box": [0, 0, 4, 4]},
            {"id": 3, "pixels": 4, "depth_cells": 4, "box": [8, 0, 10, 2]},
        ])

    def test_two_pixels_in_one_depth_cell(self):
        grid = bits = np.array([[1]], dtype=np.uint32)
        matte = np.array([[0, 1, 0, 1, 0, 0, 0, 0]], dtype=np.uint32)
        pixels = members(matte, grid, bits, (2, 1), (0, 0, 2, 1))
        self.assertEqual(summarize(*pixels, grid, bits, 1),
                         [{"id": 1, "pixels": 2, "depth_cells": 1, "box": [1, 0, 4, 1]}])

    def test_removed_blocks(self):
        grid = np.array([[1, 0]], dtype=np.uint32)
        bits = np.array([[3, 0]], dtype=np.uint32)
        matte = np.array([[1, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0]], dtype=np.uint32)
        pixels = members(matte, grid, bits, (6, 1), (0, 0, 6, 1))
        np.testing.assert_array_equal(pixels[0], [0, 1, 2])
        with self.assertRaises(ValueError):
            summarize(*pixels, grid, bits, 3)

    def test_a_picture_without_text(self):
        nothing = np.zeros((1, 1), dtype=np.uint32)
        pixels = members(np.zeros((4, 4), dtype=np.uint32), nothing, nothing, (4, 4), (0, 0, 4, 4))
        self.assertEqual(summarize(*pixels, nothing, nothing, 1), [])

    def test_a_label_that_does_not_fit_the_mask(self):
        matte = np.zeros((4, 8), dtype=np.uint32)
        matte[0, 0] = matte[0, 4] = 1
        bits = np.array([[1, 1]], dtype=np.uint32)
        for grid, seen in (([[2, 1]], bits), ([[1, 1]], bits & 0xfffe), ([[1, 9]], bits)):
            with self.assertRaises(ValueError):
                members(matte, np.array(grid, dtype=np.uint32), seen, (8, 4), (0, 0, 8, 4))


if __name__ == "__main__":
    unittest.main()
