"""Controlled changes of shape, including faults that retain the foreground silhouette."""

import os
import sys
import unittest

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sbs_near_mid_metrics import (  # noqa: E402
    MIN_PAIRS, near_mid_shape, reference_nearness, source_disparity,
)
from sbsbench_exact_metrics import _exact_binocular_geometry  # noqa: E402


class RegisteredSourceTest(unittest.TestCase):
    def test_both_eyes_determine_nearness_despite_common_shift(self):
        w, h = 128, 16
        shape = {"eye_width": w, "height": h, "content_scale_x": 1, "content_scale_y": 1}
        y, x = np.mgrid[:h, :w].astype(np.float32) + 0.5
        # The two draws move the point right by 5 and 3 pixels, respectively.
        left = np.stack(((x - 5) / w, y / h), axis=-1)
        right = np.stack(((x - 3) / w, y / h), axis=-1)
        match = _exact_binocular_geometry(np.concatenate((left, right), axis=1), shape)
        d = source_disparity(match, w, h)
        self.assertEqual(d.dtype, np.float32)
        np.testing.assert_allclose(d[:, 8:-8], 2 * 100 / w, atol=1e-5)
        self.assertTrue(np.isnan(d[:, -4:]).all())

    def test_actual_source_row_padding_and_collisions(self):
        match = {
            "target_u": np.array([0.25, 0.75]), "eye_width": 4,
            "source_v": np.array([[0.5, 0.5], [0.5, 0.1], [0.9, 0.9]]),
            "valid": np.array([[1, 1], [1, 0], [1, 1]], bool),
            "disparity": np.array([[1, -2], [-3, 1], [0, 2]]),
        }
        # Two disconnected samples at row 1, column 0 must not average together.
        np.testing.assert_allclose(source_disparity(match, 2, 3),
                                   [[np.nan, np.nan], [np.nan, 50], [0, -50]])

    def test_reference_nearness_preserves_missing_and_valid_zero(self):
        gt = np.array([[4, 2, 0, np.nan, 1]], np.float32)
        valid = np.array([[1, 1, 1, 1, 0]], bool)
        for kind in ("metric", "depth"):
            np.testing.assert_allclose(reference_nearness(gt, kind, valid),
                                       [[0.25, 0.5, np.nan, np.nan, np.nan]])
        np.testing.assert_allclose(reference_nearness(gt, "disparity", valid),
                                   [[4, 2, 0, np.nan, np.nan]])
        self.assertEqual(gt[0, 0], 4)
        with self.assertRaises(ValueError):
            reference_nearness(gt, "metric", valid.T)
        with self.assertRaises(ValueError):
            near_mid_shape(gt, gt.T)

    def test_enlargement_keeps_nearest_row_but_folds_and_disjoint_runs_abstain(self):
        match = {
            "target_u": (np.arange(4) + 0.5) / 4, "eye_width": 100,
            "source_v": [[0.51, 0.72, 0.86, 0.54], [0.78, 0.95, 0.58, 0.23],
                         [0.30, 0.35, 0.15, 0.85]],
            "valid": [[1, 1, 1, 1], [1, 1, 1, 0], [0, 0, 0, 1]],
            "disparity": [[-1, -2, -3, -4], [-5, -6, -7, -8], [-9, -10, -11, -12]],
        }
        np.testing.assert_allclose(source_disparity(match, 4, 2)[1],
                                   [5, 2, np.nan, np.nan])


class NearMidShapeTest(unittest.TestCase):
    def setUp(self):
        y, x = np.mgrid[-80:80, -160:160]
        self.truth = np.full(x.shape, 0.1)
        self.flat = self.truth.copy()
        for center, height in ((-75, 0.82), (75, 0.46)):
            r2 = ((x - center) ** 2 + y ** 2) / 50 ** 2
            self.flat[r2 < 1] = height
            self.truth[r2 < 1] = height + 0.16 * (1.0 - r2[r2 < 1])

    def test_positive_scale_and_convergence_do_not_affect_shape(self):
        result = near_mid_shape(3.2 * self.truth - 1.4, self.truth)
        self.assertGreaterEqual(result["near_mid_pair_count"], MIN_PAIRS)
        self.assertEqual(result["near_mid_order_pct"], 100.0)
        self.assertLess(result["near_mid_relief_error_pct"], 0.001)
        half = near_mid_shape(1.6 * self.truth, self.truth)
        self.assertGreater(half["near_mid_relief_pct"], 0)
        self.assertAlmostEqual(half["near_mid_relief_pct"] * 2, result["near_mid_relief_pct"])

    def test_flattening_at_either_distance_with_outline_intact(self):
        for columns in (slice(None, 160), slice(160, None)):
            shown = self.truth.copy()
            shown[:, columns] = self.flat[:, columns]
            result = near_mid_shape(shown, self.truth)
            self.assertLess(result["near_mid_order_pct"], 90)
            self.assertGreater(result["near_mid_relief_error_pct"], 30)

    def test_compression_with_perfect_order_and_excessive_relief(self):
        for strength in (0.2, 2.0):
            shown = self.flat + strength * (self.truth - self.flat)
            result = near_mid_shape(shown, self.truth)
            self.assertEqual(result["near_mid_order_pct"], 100.0)
            self.assertGreater(result["near_mid_relief_error_pct"], 40.0)

    def test_constant_output_and_reversal_are_measurable(self):
        for shown in (self.flat, np.zeros_like(self.truth)):
            result = near_mid_shape(shown, self.truth)
            self.assertEqual(result["near_mid_order_pct"], 50.0)
            self.assertEqual(result["near_mid_relief_error_pct"], 100.0)
        reversed_result = near_mid_shape(-self.truth, self.truth)
        self.assertEqual(reversed_result["near_mid_order_pct"], 0.0)
        self.assertGreater(reversed_result["near_mid_relief_error_pct"], 199)

    def test_noisy_relief_is_not_rewarded(self):
        noise = np.random.default_rng(41).normal(0, 0.06, self.truth.shape)
        weak = near_mid_shape(self.truth + 0.25 * noise, self.truth)
        strong = near_mid_shape(self.truth + noise, self.truth)
        self.assertLess(weak["near_mid_relief_error_pct"], strong["near_mid_relief_error_pct"])
        # Independent noise without any underlying rise carries no shape information.
        random = near_mid_shape(self.flat + noise, self.truth)
        self.assertAlmostEqual(random["near_mid_order_pct"], 50, delta=2)
        self.assertAlmostEqual(random["near_mid_relief_error_pct"], 100, delta=2)

    def test_flat_ramp_edges_and_far_detail_supply_no_votes(self):
        y, x = np.indices(self.flat.shape)
        far = np.where(self.flat < 0.2, 0.1 + 0.05 * np.sin(x / 4.0), self.flat)
        for reference in (x + 2 * y, np.ones_like(x), self.flat, far):
            self.assertEqual(near_mid_shape(reference, reference), {"near_mid_pair_count": 0.0})

    def test_missing_paths_and_tiny_regions_abstain(self):
        # Holes every other pixel in both directions leave the endpoints at even
        # radii but no continuously observed surface between them.
        shown = self.truth.copy()
        shown[::2, :] = np.nan
        shown[:, ::2] = np.nan
        for pred, gt in ((shown, self.truth), (self.truth, shown), (shown[:8], self.truth[:8])):
            self.assertEqual(near_mid_shape(pred, gt), {"near_mid_pair_count": 0.0})


if __name__ == "__main__":
    unittest.main()
