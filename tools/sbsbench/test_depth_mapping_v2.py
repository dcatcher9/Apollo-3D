#!/usr/bin/env python3
"""Focused unit tests for the simplified depth-coordinate-v2 NumPy oracle."""

from dataclasses import fields
import sys
import unittest
from pathlib import Path

import numpy as np


SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

from depth_coordinate_v2_contract import CALIBRATED_DEFAULTS  # noqa: E402
from depth_mapping_v2 import (  # noqa: E402
    MappingV2Config,
    calibrate_coordinate,
    decode_direct_parallax,
    encode_direct_parallax,
    generate_depth_mapping_v2,
    horizontal_lipschitz_majorant,
    pointwise_hard_bound,
    observe_raw_coordinate,
    vertical_lipschitz_majorant,
    vertical_lipschitz_minorant,
)


class DepthMappingV2Test(unittest.TestCase):
    def test_strength_changes_only_the_floor_for_shallow_scenes(self):
        for strength, floor in ((1.5, 2.25), (2.0, 2.0), (2.5, 1.75), (3.0, 1.5), (3.5, 1.25)):
            config = MappingV2Config(pop_strength=strength)
            for half_span in (0.5, 1.75, 4.0):
                raw = np.asarray([[0., 2. * half_span]])
                self.assertAlmostEqual(calibrate_coordinate(raw, config).scale, max(floor, half_span))

    def test_rejects_invalid_raw_input(self):
        for raw in (
                np.asarray([]), np.empty((0, 2)), np.zeros((1, 1, 1)),
                np.asarray([[np.nan]]), np.asarray([[np.inf]]),
                np.asarray([[1.0 + 2.0j]]), np.asarray([["not-depth"]])):
            with self.subTest(raw=raw):
                with self.assertRaises(ValueError):
                    generate_depth_mapping_v2(raw)

    def test_calibration_observes_mean_and_robust_divisor_with_floor(self):
        raw = np.asarray([[1.0, 2.0], [3.0, 8.0]], dtype=np.float64)
        expected_mean = float(np.mean(raw))
        expected_std = float(np.std(raw))
        calibration = calibrate_coordinate(
            raw, MappingV2Config(raw_coordinate_scale=0.5))
        self.assertAlmostEqual(calibration.center, expected_mean)
        self.assertAlmostEqual(calibration.observed_std, expected_std)
        self.assertGreater(calibration.scale, 0.5)
        self.assertLessEqual(calibration.scale, 3.5)

    def test_background_dominated_field_keeps_mean_zero(self):
        raw = np.asarray([[-1.0, 0.0, 1.0, 8.0]], dtype=np.float64)
        selection = observe_raw_coordinate(raw)
        self.assertEqual(selection.selected_center, float(np.mean(raw)))
        self.assertEqual(selection.convergence_curve, 0.0)

        result = generate_depth_mapping_v2(raw)
        self.assertAlmostEqual(result.diagnostics.center_mean, selection.observed_mean)
        self.assertAlmostEqual(result.diagnostics.selected_center, selection.selected_center)
        self.assertEqual(result.diagnostics.coordinate_observation, selection)

    def test_foreground_correction_is_bounded_by_observed_span_even_below_floor(self):
        for span in (1.0, 8.0):
            for count, target in ((4, 0.5), (5, 0.5625), (6, 0.625), (7, 0.75)):
                with self.subTest(span=span, count=count):
                    raw = np.array([[0.0] * (8 - count) + [span] * count]) - 3.0
                    result = generate_depth_mapping_v2(raw, MappingV2Config(pop_strength=2.0))
                    self.assertAlmostEqual(result.diagnostics.center_mean, float(raw.mean()))
                    self.assertAlmostEqual(result.diagnostics.selected_center, span * target - 3.0)
                    self.assertAlmostEqual(float(np.ptp(result.canonical)),
                                           span / max(span / 2, MappingV2Config().raw_coordinate_scale),
                                           places=6)

    def test_collapse_is_absolute_and_keeps_requested_gain_diagnostic(self):
        config = MappingV2Config(
            raw_coordinate_scale=0.25, collapse_abs_epsilon=1.0e-3,
            pop_strength=2.5, gain_per_pop=0.007)
        # A huge DC offset must not alter the absolute population-standard-deviation test.
        raw = 1.0e6 + np.asarray([[0.0, 2.0e-4], [-2.0e-4, 0.0]])
        result = generate_depth_mapping_v2(raw, config)
        self.assertTrue(result.diagnostics.collapsed)
        self.assertAlmostEqual(result.diagnostics.requested_gain, config.parallax_gain)
        self.assertEqual(result.diagnostics.effective_gain, 0.0)
        self.assertEqual(result.diagnostics.container_scale, 1.0)
        self.assertEqual(result.diagnostics.convergence_curve, 0.0)
        np.testing.assert_array_equal(result.parallax, np.zeros(raw.shape, np.float32))

    def test_contract_surface_has_no_depth_curve_configuration(self):
        self.assertEqual(
            tuple(field.name for field in fields(MappingV2Config)),
            ("raw_coordinate_scale", "collapse_abs_epsilon",
             "pop_strength", "gain_per_pop", "max_horizontal_slope",
             "max_vertical_shear", "vertical_majorant_share",
             "direct_container_limit"))
        result = generate_depth_mapping_v2(np.asarray([[-1.0, 0.0, 1.0]]))
        names = set(result.diagnostics.to_dict())
        for removed in (
                "upper_l4_semideviation", "spatial_support_ratio",
                "spatial_support_neighbors", "source_u_budget",
                "source_u_safety_scale", "collapse_relative_epsilon"):
            self.assertNotIn(removed, names)




    def test_additive_raw_offset_preserves_mapping_with_fixed_scale(self):
        raw = np.asarray([[-2.0, -0.5, 0.0], [0.5, 1.0, 4.0]])
        config = MappingV2Config(raw_coordinate_scale=0.5)
        original = generate_depth_mapping_v2(raw, config)
        transformed = generate_depth_mapping_v2(raw + 1234.0, config)
        np.testing.assert_allclose(
            original.canonical, transformed.canonical, rtol=2.0e-5, atol=2.0e-5)
        np.testing.assert_allclose(
            original.parallax, transformed.parallax, rtol=2.0e-5, atol=2.0e-5)

    def test_pointwise_container_bounds_without_mutating_requested_gain(self):
        raw = np.asarray([[-100.0, 0.0, 100.0]], dtype=np.float64)
        config = MappingV2Config(
            raw_coordinate_scale=0.5, pop_strength=20.0, gain_per_pop=0.01,
            max_horizontal_slope=0.99, direct_container_limit=0.04)
        result = generate_depth_mapping_v2(raw, config)
        self.assertEqual(result.diagnostics.requested_gain, config.parallax_gain)
        self.assertEqual(result.diagnostics.container_scale, 1.0)
        self.assertEqual(result.diagnostics.effective_gain, config.parallax_gain)
        self.assertLessEqual(
            float(np.max(np.abs(result.pre_limiter_parallax))), 0.04000001)
        self.assertLessEqual(float(np.max(np.abs(result.parallax))), 0.04000001)

    def test_pointwise_container_is_odd_monotone_and_does_not_scale_other_values(self):
        values = np.asarray([-1000.0, -0.01, 0.0, 0.01, 1000.0])
        contained = pointwise_hard_bound(values, 0.04)
        self.assertTrue(np.all(np.diff(contained) > 0.0))
        self.assertLessEqual(float(np.max(np.abs(contained))), 0.04)
        self.assertEqual(float(contained[2]), 0.0)
        self.assertAlmostEqual(float(contained[1]), -float(contained[3]))
        unchanged = pointwise_hard_bound(np.asarray([0.01]), 0.04)
        with_outlier = pointwise_hard_bound(np.asarray([0.01, 1.0e6]), 0.04)
        self.assertEqual(float(unchanged[0]), float(with_outlier[0]))

    def test_linear_displacement_retains_pairwise_relief_when_zero_changes(self):
        from depth_mapping_v2 import linear_relative_coordinate
        raw = np.asarray([[1.0, 2.0, 4.0]])
        a = linear_relative_coordinate(raw, 2.0, 2.25)
        b = linear_relative_coordinate(raw, 3.0, 2.25)
        np.testing.assert_allclose(np.diff(a), np.diff(b))
        self.assertGreater(float(b[0, 2]), 0.0)

    def test_hard_bound_preserves_unsaturated_values_and_only_clips_outliers(self):
        values = np.asarray([-100.0, -0.01, 0.0, 0.01, 100.0])
        np.testing.assert_array_equal(pointwise_hard_bound(values),
                                      [-0.04, -0.01, 0.0, 0.01, 0.04])

    def test_extreme_five_percent_tail_does_not_force_full_divisor_span(self):
        raw = np.arange(1000, dtype=np.float64).reshape(20, 50) / 1000
        raw[0, 0] = -100.0
        raw[-1, -1] = 100.0
        observed = calibrate_coordinate(raw, MappingV2Config(pop_strength=2.0))
        self.assertAlmostEqual(observed.scale, MappingV2Config().raw_coordinate_scale)

    def test_horizontal_majorant_never_lowers_and_honors_step(self):
        field = np.asarray([[0.0, -1.0, -1.0, 0.5], [-0.2, 0.7, -0.8, -0.9]])
        limited = horizontal_lipschitz_majorant(field, 0.1)
        self.assertTrue(np.all(limited >= field))
        self.assertLessEqual(float(np.max(np.abs(np.diff(limited, axis=1)))), 0.10000001)
        # High/near samples are preserved exactly; only the low/background side is raised to form
        # the bounded no-fill collar.
        self.assertEqual(float(limited[0, 3]), 0.5)
        self.assertEqual(float(limited[1, 1]), 0.7)
        self.assertGreater(float(limited[0, 1]), -1.0)

    def test_vertical_majorant_never_lowers_and_honors_aspect_matched_step(self):
        field = np.asarray([
            [-1.0, -0.2, -1.0],
            [-1.0, 0.8, -1.0],
            [-1.0, -0.4, -1.0],
        ])
        limited = vertical_lipschitz_majorant(field, 0.1)
        self.assertTrue(np.all(limited >= field))
        self.assertLessEqual(
            float(np.max(np.abs(np.diff(limited, axis=0)))), 0.10000001)
        self.assertEqual(float(limited[1, 1]), 0.8)
        self.assertGreater(float(limited[0, 1]), -0.2)

    def test_vertical_minorant_never_raises_and_honors_aspect_matched_step(self):
        field = np.asarray([
            [-1.0, -0.2, -1.0],
            [-1.0, 0.8, -1.0],
            [-1.0, -0.4, -1.0],
        ])
        limited = vertical_lipschitz_minorant(field, 0.1)
        self.assertTrue(np.all(limited <= field))
        self.assertLessEqual(
            float(np.max(np.abs(np.diff(limited, axis=0)))), 0.10000001)
        self.assertAlmostEqual(float(limited[0, 1]), -0.2)
        self.assertLess(float(limited[1, 1]), 0.8)

    def test_mapping_composes_vertical_share_then_horizontal_majorant(self):
        raw = np.zeros((7, 9), dtype=np.float64)
        raw[3, 4] = 8.0
        config = MappingV2Config(
            raw_coordinate_scale=0.5,
            max_horizontal_slope=0.5,
            max_vertical_shear=0.01,
        )
        result = generate_depth_mapping_v2(raw, config)
        candidate = result.pre_limiter_parallax.astype(np.float64)
        vertical = result.post_vertical_parallax.astype(np.float64)
        final = result.parallax.astype(np.float64)
        vertical_step = config.max_vertical_shear / raw.shape[1]
        upper = vertical_lipschitz_majorant(candidate, vertical_step)
        lower = vertical_lipschitz_minorant(candidate, vertical_step)
        expected_vertical = (
            config.vertical_majorant_share * upper +
            (1.0 - config.vertical_majorant_share) * lower)
        np.testing.assert_allclose(vertical, expected_vertical, atol=1.0e-8)
        self.assertTrue(np.all(vertical <= upper + 1.0e-8))
        self.assertTrue(np.all(vertical >= lower - 1.0e-8))
        self.assertTrue(np.any(vertical < candidate - 1.0e-8))
        self.assertTrue(np.all(final >= vertical - 1.0e-8))
        self.assertLessEqual(
            float(np.max(np.abs(np.diff(vertical, axis=0)))) * raw.shape[1],
            config.max_vertical_shear + 1.0e-6)
        self.assertLessEqual(
            float(np.max(np.abs(np.diff(final, axis=0)))) * raw.shape[1],
            config.max_vertical_shear + 1.0e-6)
        self.assertLessEqual(
            float(np.max(np.abs(np.diff(final, axis=1)))) * raw.shape[1],
            config.max_horizontal_slope + 1.0e-6)
        self.assertEqual(result.diagnostics.horizontal_limiter_illegal_lower_count, 0)
        self.assertGreater(result.diagnostics.conditioner_lowered_fraction, 0.0)

    def test_direct_parallax_interchange_round_trips_without_clipping(self):
        field = np.asarray([[-0.04, -0.01, 0.0, 0.02, 0.04]], dtype=np.float32)
        encoded = encode_direct_parallax(field)
        self.assertTrue(np.all((encoded >= 0.0) & (encoded <= 1.0)))
        np.testing.assert_allclose(decode_direct_parallax(encoded), field, atol=1.0e-8)
        with self.assertRaisesRegex(ValueError, "exceeds"):
            encode_direct_parallax(np.asarray([[0.041]]))

    def test_invalid_configuration_fails_closed(self):
        invalid = (
            MappingV2Config(raw_coordinate_scale=-1.0),
            MappingV2Config(collapse_abs_epsilon=0.0),
            MappingV2Config(pop_strength=0.0),
            MappingV2Config(gain_per_pop=-1.0),
            MappingV2Config(max_horizontal_slope=0.0),
            MappingV2Config(max_horizontal_slope=1.0),
            MappingV2Config(max_vertical_shear=0.0),
            MappingV2Config(max_vertical_shear=float("inf")),
            MappingV2Config(vertical_majorant_share=0.0),
            MappingV2Config(vertical_majorant_share=1.0),
            MappingV2Config(vertical_majorant_share=1.0e-50),
            MappingV2Config(vertical_majorant_share=1.0 - 1.0e-12),
            MappingV2Config(vertical_majorant_share=float("nan")),
            MappingV2Config(direct_container_limit=0.0),
        )
        for config in invalid:
            with self.subTest(config=config):
                with self.assertRaises(ValueError):
                    generate_depth_mapping_v2(np.asarray([[0.0, 1.0]]), config)

    def test_decimal_share_uses_shader_float32_coefficients(self):
        config = MappingV2Config(vertical_majorant_share=0.7)
        raw = np.asarray([
            [-1.0, 0.2, 0.9],
            [0.8, -0.4, 0.1],
            [-0.2, 1.0, -0.7],
        ])
        result = generate_depth_mapping_v2(raw, config)
        candidate = result.pre_limiter_parallax.astype(np.float64)
        step = config.max_vertical_shear / raw.shape[1]
        upper = vertical_lipschitz_majorant(candidate, step)
        lower = vertical_lipschitz_minorant(candidate, step)
        majorant_share = np.float32(0.7)
        minorant_share = np.float32(np.float32(1.0) - majorant_share)
        expected = float(majorant_share) * upper + float(minorant_share) * lower
        np.testing.assert_allclose(
            result.post_vertical_parallax.astype(np.float64), expected, atol=1.0e-8)

    def test_zero_raw_coordinate_scale_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "raw_coordinate_scale"):
            generate_depth_mapping_v2(
                np.asarray([[-1.0, 1.0]]),
                MappingV2Config(raw_coordinate_scale=0.0))


if __name__ == "__main__":
    unittest.main()
