"""Controlled changes of shape, including faults that retain the foreground silhouette."""

import os
import sys
import unittest
from unittest.mock import patch

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sbsbench  # noqa: E402
from sbs_near_mid_metrics import MIN_PAIRS, near_mid_shape, reference_nearness  # noqa: E402


class RegisteredSourceTest(unittest.TestCase):
    def score_input(self, uv, shape, truth, mask=None):
        with patch.object(sbsbench, "load_rgb", return_value=np.zeros((*uv.shape[:2], 3), np.float32)), \
                patch.object(sbsbench.sbs_near_mid_metrics, "near_mid_shape", return_value={}) as score:
            sbsbench.measure_seq_frame("plane.png", gt_depth=truth, warp_mapping=uv,
                                       warp_mapping_shape=shape, warp_mask=mask)
        return score.call_args.args[0]

    def test_scored_plane_has_no_false_curvature_or_common_shift(self):
        w, h = 90, 60
        shape = dict(width=2 * w, height=h, eye_width=w, eye_height=h, source_width=w,
                     source_height=h, content_scale_x=1., content_scale_y=1.)
        y, x = np.mgrid[:h, :w].astype(np.float32) + .5

        def eye(dy, slope):
            v = y * .84 + dy
            return np.stack(((x - 1.3 - slope * v) / w, v / h), axis=-1)

        for right_shift in (3.6, 5.1):
            uv = np.hstack((eye(3.6, .16), eye(right_shift, -.05)))
            field = self.score_input(uv, shape, y)
            self.assertEqual(field.dtype, np.float32)
            roi = np.s_[8:50, 15:80]
            shown = field[roi] * w / 100.
            np.testing.assert_allclose(shown, .21 * y[roi], rtol=0, atol=2e-5)
            self.assertLess(np.abs(np.diff(shown, n=2, axis=0)).max(), 4e-5)
            self.assertTrue(np.isnan(field[:3]).all())

    def test_scoring_on_reference_grid_abstains_across_one_eye_coverage_gaps(self):
        w, h = 128, 32
        shape = dict(width=2 * w, height=h, eye_width=w, eye_height=h, source_width=w,
                     source_height=h, content_scale_x=1., content_scale_y=1.)
        y, x = np.mgrid[:h, :w].astype(np.float32) + .5
        left = np.stack(((x - 5) / w, y / h), axis=-1)
        right = np.stack(((x - 3) / w, y / h), axis=-1)
        mask = np.zeros((h, 2 * w, 3), np.float32)
        mask[10, w:, 0] = 1
        mask[:, 25, 0] = 1
        d = self.score_input(np.hstack((left, right)), shape, y[::2, ::2], mask)
        self.assertEqual(d.shape, (h // 2, w // 2))
        np.testing.assert_allclose(d[7:, 12:-8], 2 * 100 / w, atol=1e-5)
        self.assertTrue(np.isnan(d[5]).all())
        self.assertTrue(np.isnan(d[:, 10]).all())
        self.assertTrue(np.isnan(d[:, -2:]).all())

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
