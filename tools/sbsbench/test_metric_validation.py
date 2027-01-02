"""Adversarial qualification tests for evaluator metrics used as model labels.

These tests deliberately construct geometry that image matching can miss.  They exercise the
harness-only exact inverse-warp contract and the fail-closed/no-evidence behavior of supporting
detectors.  Keep this module independent of the large repository contract suite so it can be run
quickly while changing a metric implementation.
"""

import ast
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import numpy as np
from PIL import Image


SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
import harness_contract  # noqa: E402
import harness_test_support as harness_run  # noqa: E402
import sbsbench  # noqa: E402
import run_eval  # noqa: E402
from sbs_mapping_shape import with_straight_rows  # noqa: E402
from sbsbench_exact_metrics import SCENE_MIN_RANGE, scene_order  # noqa: E402


def mapping_shape(eye_width=64, height=32):
    """These hand-built maps sample only the centre. They are not a harness run."""
    return harness_run.warp_map_shape((eye_width, height), (eye_width, height), live_sample="centre")


def identity_mapping(shape):
    """The map of two eyes that show every place of the source where it is."""
    eye_width = shape["eye_width"]
    source_x = (np.arange(eye_width, dtype=np.float32) + 0.5) / eye_width
    return with_straight_rows(np.tile(source_x, (shape["height"], 2)))


def aspect_fitted_identity_mapping(shape):
    """The same for a picture with bars: they show no place, 0, 0."""
    eye_width = shape["eye_width"]
    scale_x = float(shape["content_scale_x"])
    lo_x = 0.5 * (1.0 - scale_x)
    output_u = (np.arange(eye_width, dtype=np.float32) + 0.5) / eye_width
    content = (output_u >= lo_x) & (output_u <= lo_x + scale_x)
    source_x = np.zeros(eye_width, dtype=np.float32)
    source_x[content] = (output_u[content] - lo_x) / scale_x
    mapping = with_straight_rows(np.tile(source_x, (shape["height"], 2)), shape["content_scale_y"])
    bars = np.tile(~content, (shape["height"], 2)) | (mapping[..., 1] < 0.0) | (mapping[..., 1] > 1.0)
    mapping[bars] = 0.0
    return mapping


def shift_eye_output(mapping, shape, eye_index, pixels):
    """Translate one eye's recovered output position while preserving the source contract."""
    eye_width = shape["eye_width"]
    scale_x = float(shape["content_scale_x"])
    eye = mapping[:, eye_index * eye_width:(eye_index + 1) * eye_width, 0]
    eye -= float(pixels) / (scale_x * eye_width)


def set_signed_disparity(mapping, disparity, mask=None):
    """Encode signed disparity by offsetting the exact sampled-source-U coordinate."""
    height, packed_width = mapping.shape[:2]
    eye_width = packed_width // 2
    disparity = np.broadcast_to(np.asarray(disparity, dtype=np.float32),
                                (height, eye_width))
    if mask is None:
        mask = np.ones((height, eye_width), dtype=bool)
    for eye_index, eye_sign in ((0, -1.0), (1, 1.0)):
        sampled_u = mapping[:, eye_index * eye_width:(eye_index + 1) * eye_width, 0]
        sampled_u[mask] += disparity[mask] / (2.0 * eye_sign * eye_width)


def textured_source(width, height):
    yy, xx = np.mgrid[:height, :width].astype(np.float32)
    return np.clip(
        0.45 + 0.16 * np.sin(xx * 0.19) + 0.12 * np.cos(yy * 0.27)
        + 0.08 * np.sin((xx + 1.7 * yy) * 0.11), 0.02, 0.98).astype(np.float32)


def render_exact_eyes(source, mapping, shape):
    width = shape["eye_width"]
    places = np.clip(mapping, 0.0, 1.0)
    return [sbsbench._sample_scalar_uv(source, eye[..., 0], eye[..., 1])
            for eye in (places[:, :width], places[:, width:])]


def shift_y(image, pixels):
    result = np.empty_like(image)
    if pixels == 0:
        return image.copy()
    if pixels > 0:
        result[pixels:] = image[:-pixels]
        result[:pixels] = image[:1]
    else:
        pixels = -pixels
        result[:-pixels] = image[pixels:]
        result[-pixels:] = image[-1:]
    return result


def exact_metrics(mapping, shape, **more):
    """Evaluate with a fully covered companion warp mask."""
    warp_mask = np.zeros(mapping.shape[:2], dtype=np.float32)
    return sbsbench.exact_warp_mapping_metrics(mapping, shape, warp_mask=warp_mask, **more)


class SceneSampleTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "warp_taps_00009.bin"
        self.shape = harness_run.warp_map_shape((4, 2), (4, 2))

    def write(self, *groups):
        groups += ((),) * (10 - len(groups))
        self.path.write_bytes(struct.pack("<4sIIQ10I", b"TAP2", self.shape["width"], self.shape["height"],
                                          9, *map(len, groups)) +
                              b"".join(struct.pack("<I3f", *tap) for group in groups for tap in group))

    def test_both_sides_use_the_same_centre_before_soft_blending_in_either_eye(self):
        # Left pixel 9 and right pixel 13 are both local pixel 5.
        self.write([(9, .125, .75, .25)], [(9, .625, .75, .5)],
                   [(9, .875, .75, .25), (13, .875, .75, .75)])
        left, right = sbsbench.load_scene_taps(self.path, self.shape, 9)
        source = np.array([[0, 0, 0, 0], [0, .4, .8, 1]], np.float32)
        rgb = np.repeat(source[..., None], 3, axis=2)
        mapping = identity_mapping(self.shape)[:, :4]
        for taps, value in ((left, .625), (right, .85)):
            expected = source.copy()
            expected[1, 1] = value
            for colour in (None, rgb):
                actual, full, valid = sbsbench._exact_expected_source_luma(
                    source.shape, source, mapping, self.shape, src_rgb=colour, taps=taps)
                np.testing.assert_allclose(actual, expected, atol=1e-6)
                self.assertTrue(valid.all())
                if colour is not None:
                    np.testing.assert_allclose(full[..., 1], expected, atol=1e-6)

    def test_upper_lower_and_centre_rows_use_final_linear_weights_before_soft_edge(self):
        # Six footprint samples, one centre-row side and 1/8 left at the centre.
        a = [(9, .125, .75, .125)]
        b = [(9, .875, .75, .125)]
        self.write(a, [], [(9, .875, .75, .25)], b, a, b, a, b, a)
        left, _ = sbsbench.load_scene_taps(self.path, self.shape, 9)
        source = np.array([[0, 0, 0, 0], [0, .4, .8, 1]], np.float32)
        expected = source.copy()
        sbsbench._compose_scene_samples(expected, source, None, left)
        self.assertAlmostEqual(expected[1, 1], ((3 + .4) / 8) * .75 + .25, places=6)

    def test_cubic_uses_both_axes_clamps_each_colour_and_preserves_soft_blend_order(self):
        self.shape = harness_run.warp_map_shape((4, 4), (4, 4))
        # The right eye's (1,1) is packed index 13. At half a cell the two
        # central weights are both 9/16. An impulse exercises both axes.
        mapping = identity_mapping(self.shape)
        mapping[1, 5] = (.5, .5)
        self.write([], [], [(13, .125, .125, .25)], *([[]] * 6), [(13, .5, .5, .5)])
        left, right = sbsbench.load_scene_taps(self.path, self.shape, 9, centre_map=mapping)
        self.assertEqual(left[9].size, 0)
        source = np.zeros((4, 4, 3), np.float32)
        source[2, 2, 0] = 1
        source[:, (0, 3), 1] = 1
        source[:, (1, 2), 2] = 1
        _, full, _ = sbsbench._exact_expected_source_luma(
            (4, 4), sbsbench.rgb_luma(source), mapping[:, 4:], self.shape, src_rgb=source, taps=right)
        np.testing.assert_allclose(full[1, 1], [(.25 + (9/16)**2) * .5 * .75, .25, .75])
        with self.assertRaisesRegex(ValueError, "centre map"):
            sbsbench.load_scene_taps(self.path, self.shape, 9, centre_map=identity_mapping(self.shape))

    def test_cubic_and_footprint_replace_only_their_shares_of_the_original_centre(self):
        self.shape = harness_run.warp_map_shape((4, 4), (4, 4))
        mapping = identity_mapping(self.shape)
        mapping[1, 5] = (.5, .5)
        # Packed 13 has centre .25, cubic (9/16)^2 and footprint samples
        # 1 and 0. The soft tap replaces a quarter of the final colour.
        dark = [(13, .125, .125, .25)]
        self.write([], [], dark, [(13, .625, .625, .25)], [], [], dark, [], [], [(13, .5, .5, .5)])
        _, right = sbsbench.load_scene_taps(self.path, self.shape, 9, centre_map=mapping)
        source = np.zeros((4, 4), np.float32)
        source[2, 2] = 1
        for colour in (None, np.repeat(source[..., None], 3, axis=2)):
            actual, _, _ = sbsbench._exact_expected_source_luma(
                source.shape, source, mapping[:, 4:], self.shape, src_rgb=colour, taps=right)
            self.assertAlmostEqual(actual[1, 1], (.25 + .5 * (9/16)**2) * .75, places=6)

    def test_rejects_old_layout_overweight_rows_and_impossible_cubic_samples(self):
        self.path.write_bytes(struct.pack("<4sIIQ3I", b"TAP1", 8, 2, 9, 0, 0, 0))
        with self.assertRaises(ValueError):
            sbsbench.load_scene_taps(self.path, self.shape, 9)
        self.shape = harness_run.warp_map_shape((4, 4), (4, 4))
        for kinds in ({0: (.5, .5, .3), 3: (.5, .5, .8)}, {7: (.5, .5, .6)},
                      {4: (.5, .5, .3), 9: (.5, .5, .8)}, {9: (.1, .5, .5)},
                      {9: (.5, .5, 1.01)}, {9: (.5, .5, float("nan"))}):
            groups = [[] for _ in range(10)]
            for kind, sample in kinds.items():
                groups[kind].append((9, *sample))
            self.write(*groups)
            with self.subTest(kinds=kinds), self.assertRaises(ValueError):
                sbsbench.load_scene_taps(self.path, self.shape, 9)

    def test_evidence_is_bound_to_one_frame_per_eye_and_rejects_malformed_weights(self):
        self.write([], [], [])
        with self.assertRaises(ValueError):
            sbsbench.load_scene_taps(self.path, self.shape, 8)
        with self.assertRaises(ValueError):
            sbsbench.load_scene_taps(self.path, {**self.shape, "height": 1}, 9)
        self.path.write_bytes(self.path.read_bytes()[:-1])
        with self.assertRaises(ValueError):
            sbsbench.load_scene_taps(self.path, self.shape, 9)
        tap = (2, .25, .5, .2)
        for bad in ([tap, tap], [(16, .5, 0, .2)], [(2, float("nan"), 0, .5)],
                    [(2, 0, 0, 0)], [(2, 0, 0, .6)], [(2, 0, 1.1, .3)]):
            self.write(bad, [], [])
            with self.assertRaises(ValueError):
                sbsbench.load_scene_taps(self.path, self.shape, 9)

    def test_composition_changes_both_numeric_and_scored_run_digests(self):
        self.write([], [], [])
        before = run_eval.scored_artifact_digests(self.path.parent)
        self.write([], [], [(2, .25, .5, .6)])
        after = run_eval.scored_artifact_digests(self.path.parent)
        self.assertNotEqual(before[0], after[0])
        self.assertNotEqual(before[1], after[1])


class ExactWarpMapLoaderTests(unittest.TestCase):
    def write_mapping(self, directory, values):
        path = os.path.join(directory, "warp_map_0.f32")
        np.asarray(values, dtype="<f4").tofile(path)
        return path

    def test_loader_rejects_wrong_size(self):
        shape = mapping_shape(8, 4)
        with tempfile.TemporaryDirectory() as directory:
            expected_values = shape["width"] * shape["height"] * 2
            path = self.write_mapping(directory, np.zeros(expected_values - 1))
            with self.assertRaisesRegex(ValueError, "size mismatch"):
                sbsbench.load_warp_mapping(path, shape)

    def test_loader_rejects_nonfinite_values(self):
        shape = mapping_shape(8, 4)
        mapping = identity_mapping(shape)
        for channel in range(2):
            with self.subTest(channel=channel), tempfile.TemporaryDirectory() as directory:
                broken = mapping.copy()
                broken[0, 0, channel] = np.nan
                path = self.write_mapping(directory, broken)
                with self.assertRaisesRegex(ValueError, "non-finite"):
                    sbsbench.load_warp_mapping(path, shape)

    def test_loader_rejects_unknown_contract(self):
        with tempfile.TemporaryDirectory() as directory:
            path = self.write_mapping(directory, identity_mapping(mapping_shape(8, 4)))
            for change in ({"schema": 1}, {"channels": 1}, {"channel_names": ["source_y", "source_x"]},
                           {"format": "R32_FLOAT"}, {"dtype": "float16-le"}, {"eye_width": 4},
                           {"content_scale_x": 0.0}):
                with self.subTest(change=change), self.assertRaisesRegex(ValueError, "shape contract"):
                    sbsbench.load_warp_mapping(path, {**mapping_shape(8, 4), **change})

    def test_loader_preserves_finite_raw_coordinates_outside_image(self):
        shape = mapping_shape(8, 4)
        mapping = identity_mapping(shape)
        mapping[0, 0, 0] = -0.125
        mapping[0, -1, 0] = 1.25
        with tempfile.TemporaryDirectory() as directory:
            path = self.write_mapping(directory, mapping)
            loaded = sbsbench.load_warp_mapping(path, shape)
        np.testing.assert_array_equal(loaded, mapping)


class SceneFieldTests(unittest.TestCase):
    CONTENT = (1, 2, 7, 5)

    def test_the_padding_is_left_out(self):
        layout = sbsbench.scene_field_layout(harness_run.contract_document(8, 6, content=self.CONTENT))
        self.assertEqual(layout, (8, 6, self.CONTENT))
        values = np.arange(48, dtype="<f4").reshape(6, 8) / 1000.0
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "base_parallax_00001.f32")
            values.tofile(path)
            np.testing.assert_array_equal(sbsbench.load_scene_field(path, layout), values[2:5, 1:7])
            values[:-1].tofile(path)
            with self.assertRaisesRegex(ValueError, "size mismatch"):
                sbsbench.load_scene_field(path, layout)
            values[3, 3] = np.inf
            values.tofile(path)
            with self.assertRaisesRegex(ValueError, "non-finite"):
                sbsbench.load_scene_field(path, layout)

    def test_the_contract_has_to_describe_the_field(self):
        contract = harness_run.contract_document(8, 6, content=self.CONTENT)
        fields = contract["depth_fields"]
        base = fields["base_parallax"]
        for change in (
                {"content": [1, 2, 9, 5]}, {"content": [7, 2, 7, 5]}, {"content": [1, 2, 7]},
                {"base_parallax": {**base, "size": [6, 4]}}, {"base_parallax": {**base, "size": [8.0, 6]}},
                {"base_parallax": {**base, "file_pattern": "other_<frame-id>.f32"}},
                {"dtype": "float16-le"}, {"layout": "column-major"}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "does not describe base_parallax"):
                sbsbench.scene_field_layout({**contract, "depth_fields": {**fields, **change}})
        with self.assertRaisesRegex(ValueError, "does not describe base_parallax"):
            sbsbench.scene_field_layout({})

    def test_the_order_is_a_share_of_the_pictures_own_range(self):
        field = np.linspace(-0.004, 0.02, 32, dtype=np.float32).reshape(4, 8)
        order = scene_order(field)
        self.assertEqual((float(order.min()), float(order.max())), (0.0, 1.0))
        # Another setting makes the field larger or moves it, and the order stays.
        np.testing.assert_allclose(scene_order(1.6 * field - 0.01), order, rtol=0.0, atol=2.0e-6)

    def test_a_flat_scene_has_no_order(self):
        for height in (0.0, 0.9 * SCENE_MIN_RANGE):
            field = np.linspace(0.01, 0.01 + height, 32, dtype=np.float32).reshape(4, 8)
            np.testing.assert_array_equal(scene_order(field), np.zeros((4, 8), np.float32))

    def test_measures_of_order_do_not_depend_on_the_setting(self):
        shape = mapping_shape(160, 80)
        mapping = identity_mapping(shape)
        field = np.broadcast_to(
            np.linspace(-0.01, 0.02, shape["eye_width"], dtype=np.float32),
            (shape["height"], shape["eye_width"]))
        set_signed_disparity(mapping, 300.0 * (field - np.median(field)))
        metrics = exact_metrics(mapping, shape, scene=scene_order(field))
        self.assertEqual(metrics["exact_polarity_ok"], 100.0)
        self.assertGreater(metrics["exact_local_polarity_support_count"], 0)
        other = exact_metrics(mapping, shape, scene=scene_order(0.5 * field + 0.001))
        for key in ("exact_polarity_ok", "exact_polarity_support_pct", "exact_local_polarity_support_count",
                    "exact_local_polarity_support_pct", "exact_local_polarity_component_pct"):
            self.assertAlmostEqual(metrics[key], other[key], places=6)


class ExactGeometryMetricTests(unittest.TestCase):
    def test_raw_offscreen_demand_is_excluded_from_actual_binocular_disparity(self):
        shape = mapping_shape(100, 24)
        clean = identity_mapping(shape)
        offscreen = clean.copy()
        boundary_subject = np.zeros((shape["height"], shape["eye_width"]), dtype=bool)
        boundary_subject[:, 80:] = True
        set_signed_disparity(offscreen, 8.0, boundary_subject)

        clean_metrics = exact_metrics(clean, shape)
        metrics = exact_metrics(offscreen, shape)

        # Comfort measures only the part of the shifted subject that remains mutually visible;
        # it does not double either eye's raw off-image request.
        self.assertAlmostEqual(metrics["exact_positive_disparity_pct"], 0.0, places=6)
        pixel_pct = sbsbench.perceived_disparity_pct(1.0, 100, 24)
        self.assertAlmostEqual(
            metrics["exact_negative_disparity_pct"] / pixel_pct, 8.0, delta=0.02)
        # Consumed-map topology exposes the boundary collapse without a redundant clamp alias.
        self.assertGreater(metrics["exact_mapping_stretch_pct"],
                           clean_metrics["exact_mapping_stretch_pct"])
        self.assertNotIn("exact_source_clamp_pct", metrics)
        self.assertNotIn("exact_forward_coverage_pct", metrics)

    def test_extreme_tail_catches_small_local_three_percent_disparity(self):
        shape = mapping_shape(100, 100)
        mapping = identity_mapping(shape)
        # One percent of the eye violates the 3% comfort boundary.  It is intentionally too
        # small to move the p5/p95 stereo-volume statistic, but must move the p99.9 hard tail.
        local_subject = np.zeros((100, 100), dtype=bool)
        local_subject[20:30, 20:30] = True
        disparity_px = 3.1 * shape["height"] * sbsbench.REFERENCE_STREAM_ASPECT / 100.0
        set_signed_disparity(mapping, disparity_px, local_subject)

        metrics = exact_metrics(mapping, shape)

        # Apollo near disparity is negative in the standard xR-xL convention.
        self.assertGreater(metrics["exact_negative_disparity_pct"], 3.0)
        self.assertGreater(metrics["exact_over_3pct_area_pct"], 0.1)

    def test_common_translation_is_not_binocular_disparity(self):
        shape = mapping_shape(120, 60)
        mapping = identity_mapping(shape)
        shift_eye_output(mapping, shape, 0, 5.0)
        shift_eye_output(mapping, shape, 1, 5.0)

        metrics = exact_metrics(mapping, shape)

        self.assertAlmostEqual(metrics["exact_positive_disparity_pct"], 0.0, places=6)
        self.assertAlmostEqual(metrics["exact_negative_disparity_pct"], 0.0, places=6)
        self.assertAlmostEqual(metrics["exact_common_shift_p95_px"], 5.0, delta=0.02)
        self.assertGreater(metrics["exact_binocular_support_count"], 16)

    def test_one_eye_ten_pixel_shift_measures_ten_not_twenty(self):
        shape = mapping_shape(160, 80)
        mapping = identity_mapping(shape)
        shift_eye_output(mapping, shape, 1, 10.0)

        metrics = exact_metrics(mapping, shape)
        pixel_pct = sbsbench.perceived_disparity_pct(1.0, 160, 80)

        self.assertAlmostEqual(
            metrics["exact_positive_disparity_pct"] / pixel_pct, 10.0, delta=0.03)
        self.assertAlmostEqual(metrics["exact_negative_disparity_pct"], 0.0, places=6)
        self.assertAlmostEqual(metrics["exact_common_shift_p95_px"], 5.0, delta=0.02)

    def test_symmetric_near_geometry_uses_xright_minus_xleft_sign(self):
        shape = mapping_shape(160, 80)
        mapping = identity_mapping(shape)
        depth = np.broadcast_to(
            np.linspace(0.0, 1.0, shape["eye_width"], dtype=np.float32),
            (shape["height"], shape["eye_width"])).copy()
        set_signed_disparity(mapping, 8.0 * (depth - 0.5))

        metrics = exact_metrics(mapping, shape, scene=depth)

        self.assertGreater(metrics["exact_negative_disparity_pct"], 0.0)
        self.assertEqual(metrics["exact_polarity_ok"], 100.0)
        self.assertLess(metrics["exact_common_shift_p95_px"], 0.1)

    def test_fold_overlap_and_map_gap_are_not_mutual_visibility(self):
        shape = mapping_shape(160, 60)
        clean = identity_mapping(shape)
        corrupt = clean.copy()
        right = corrupt[:, shape["eye_width"]:, 0]
        # This extra increasing run overlaps the later identity run in source U, then releases
        # through a fold. The shared inversion must reject the ambiguous source interval.
        right[:, 48:80] = np.linspace(0.55, 0.75, 32, dtype=np.float32)

        clean_metrics = exact_metrics(clean, shape)
        corrupt_metrics = exact_metrics(corrupt, shape)

        self.assertGreater(corrupt_metrics["exact_mapping_fold_pct"], 0.0)
        self.assertLess(corrupt_metrics["exact_binocular_support_pct"],
                        clean_metrics["exact_binocular_support_pct"] - 5.0)

    def test_forward_holes_are_excluded_from_mutual_visibility(self):
        shape = mapping_shape(120, 60)
        mapping = identity_mapping(shape)
        clean = exact_metrics(mapping, shape)
        mask = np.zeros(mapping.shape[:2], dtype=np.float32)
        mask[:, 30:50] = 1.0

        holed = sbsbench.exact_warp_mapping_metrics(
            mapping, shape, warp_mask=mask)

        self.assertLess(holed["exact_binocular_support_pct"],
                        clean["exact_binocular_support_pct"] - 10.0)

    def test_binocular_support_measures_common_output_area_not_only_source_samples(self):
        shape = mapping_shape(160, 60)
        clean = exact_metrics(identity_mapping(shape), shape)
        collapsed = identity_mapping(shape)
        output_u = ((np.arange(shape["eye_width"], dtype=np.float32) + 0.5)
                    / shape["eye_width"])
        narrow = np.clip(output_u * 2.0, 0.0, 1.0)
        collapsed[..., 0] = np.tile(narrow, 2)

        measured = exact_metrics(collapsed, shape)

        # The first half still spans nearly every source-grid sample, but it represents only half
        # an eye of rendered support. A source-count percentage would incorrectly stay near 100%.
        self.assertGreater(measured["exact_binocular_support_count"],
                           clean["exact_binocular_support_count"] * 0.8)
        self.assertLess(measured["exact_binocular_support_pct"], 60.0)

    def test_actual_geometry_is_aspect_fit_robust(self):
        for scale_x, scale_y in ((0.75, 1.0), (1.0, 0.75)):
            with self.subTest(scale_x=scale_x, scale_y=scale_y):
                shape = mapping_shape(160, 80)
                shape["content_scale_x"] = scale_x
                shape["content_scale_y"] = scale_y
                mapping = aspect_fitted_identity_mapping(shape)
                shift_eye_output(mapping, shape, 1, 10.0)

                metrics = exact_metrics(mapping, shape)
                pixel_pct = sbsbench.perceived_disparity_pct(1.0, 160, 80)

                self.assertAlmostEqual(
                    metrics["exact_positive_disparity_pct"] / pixel_pct, 10.0, delta=0.05)
                self.assertAlmostEqual(
                    metrics["exact_common_shift_p95_px"], 5.0, delta=0.03)

    @staticmethod
    def beyond_setting(nearer_pct, ends, scale_x=1.0):
        """What the measure says of a whole picture that stands so far in front of the screen (below 0: behind it)."""
        shape = mapping_shape(160, 80)
        shape["content_scale_x"] = scale_x
        mapping = aspect_fitted_identity_mapping(shape)
        shift_eye_output(mapping, shape, 1, -nearer_pct / 100.0 * 160 * scale_x)
        return exact_metrics(mapping, shape, depth_ends=ends)["exact_beyond_setting_pct"]

    def test_only_near_things_have_room_beyond_their_setting(self):
        # Half of what is allowed in front at each setting, and half of 0.02 pixels where nothing is.
        for scale_x in (1.0, 0.75):
            half = 0.01 / (160 * scale_x) * 100.0
            for nearer_pct, ends, share in (
                    (4.9, (5.0, 0.0), 0.0), (5.675, (5.0, 0.0), 50.0), (1.235, (1.0, 0.0), 50.0),
                    (0.6175, (0.5, 0.0), 50.0), (13.445, (12.0, 0.0), 50.0), (10.345, (8.9, 3.1), 50.0),
                    (0.312, (0.0, 1.7), 50.0), (-1.7, (0.0, 1.7), 0.0), (-3.1 - half, (8.9, 3.1), 50.0),
                    (-half, (12.0, 0.0), 50.0), (half, (0.0, 0.0), 50.0), (-half, (0.0, 0.0), 50.0)):
                with self.subTest(scale_x=scale_x, nearer_pct=nearer_pct, ends=ends):
                    self.assertAlmostEqual(self.beyond_setting(nearer_pct, ends, scale_x), share, delta=0.5)
        # A flat picture of full size is flat enough.
        shape = mapping_shape(3840, 8)
        self.assertLess(exact_metrics(
            identity_mapping(shape), shape, depth_ends=(0.0, 0.0))["exact_beyond_setting_pct"], 5.0)
        self.assertNotIn("exact_beyond_setting_pct", exact_metrics(identity_mapping(shape), shape))

    def test_depth_on_the_wrong_side_of_the_screen_fails_the_gate(self):
        with open(os.path.join(SCRIPT_DIR, "thresholds.json"), encoding="utf-8") as stream:
            spec = json.load(stream)["metrics"]["exact_beyond_setting_pct"]
        for nearer_pct, ends in ((-4.0, (12.0, 0.0)), (0.3, (0.0, 0.0)), (-0.3, (0.0, 0.0)), (-7.0, (8.9, 3.1))):
            with self.subTest(nearer_pct=nearer_pct, ends=ends):
                self.assertTrue(sbsbench.metric_gate_failed(0.0, self.beyond_setting(nearer_pct, ends), spec))
        self.assertFalse(sbsbench.metric_gate_failed(0.0, self.beyond_setting(6.2, (5.0, 0.0)), spec))

    def test_a_single_spot_fails_where_there_is_only_rounding_to_allow_for(self):
        # Two pixels at its top and 171 of 230400 points: too few for any share of the area to show.
        # In front it passes for that reason, even where it goes farther than the allowance.
        with open(os.path.join(SCRIPT_DIR, "thresholds.json"), encoding="utf-8") as stream:
            spec = json.load(stream)["metrics"]["exact_beyond_setting_pct"]
        shape = mapping_shape(640, 360)
        x, y = np.arange(640), np.arange(360)[:, None]
        spot = np.maximum(0.0, 1.0 - np.abs(x - 320) / 10.0) * np.maximum(0.0, 1.0 - np.abs(y - 180) / 5.0)
        for farther_px, ends, fails in (
                (2.0, (0.0, 0.0), True), (-2.0, (0.0, 0.0), True), (2.0, (5.0, 0.0), True),
                (0.03, (12.0, 0.0), True), (0.01, (12.0, 0.0), False), (2.0, (5.0, 0.3), True),
                (2.0, (5.0, 1.0), False), (-2.0, (0.1, 0.0), False), (-2.0, (0.0, 1.0), False)):
            with self.subTest(farther_px=farther_px, ends=ends):
                mapping = identity_mapping(shape)
                mapping[:, 640:, 0] -= farther_px * spot / 640.0
                beyond = exact_metrics(mapping, shape, depth_ends=ends)["exact_beyond_setting_pct"]
                self.assertEqual(sbsbench.metric_gate_failed(0.0, beyond, spec), fails)

    def test_the_asked_depth_is_the_setting(self):
        def contract(**setting):
            return {"depth_setting": {"in_front": 4.0, "behind": 1.0, **setting}}

        self.assertEqual(sbsbench.depth_ends(contract()), (4.0, 1.0))
        for wrong in ({}, {"depth_setting": None}, contract(behind=None), contract(in_front=-1.0),
                      contract(in_front=True), contract(behind=float("nan")), contract(behind="1")):
            with self.subTest(wrong=wrong), self.assertRaisesRegex(ValueError, "depth setting"):
                sbsbench.depth_ends(wrong)

    def test_depth_polarity_inversion_fails(self):
        shape = mapping_shape(64, 32)
        mapping = identity_mapping(shape)
        depth = np.broadcast_to(np.linspace(0.0, 1.0, shape["eye_width"], dtype=np.float32),
                                (shape["height"], shape["eye_width"])).copy()
        # High-is-near depth is deliberately assigned decreasing signed disparity.
        set_signed_disparity(mapping, -4.0 * (depth - 0.5))

        metrics = exact_metrics(mapping, shape, scene=depth)

        self.assertEqual(metrics["exact_polarity_ok"], 0.0)
        self.assertGreater(metrics["exact_polarity_support_pct"], 0.0)

    def test_local_polarity_detects_small_inversion_hidden_from_global_medians(self):
        shape = mapping_shape(96, 48)
        mapping = identity_mapping(shape)
        depth = np.broadcast_to(
            np.linspace(0.0, 1.0, shape["eye_width"], dtype=np.float32),
            (shape["height"], shape["eye_width"])).copy()
        disparity = 5.0 * (depth - 0.5)
        local = np.zeros(depth.shape, dtype=bool)
        local[16:32, 42:54] = True
        disparity[local] *= -1.0
        set_signed_disparity(mapping, disparity)

        metrics = exact_metrics(mapping, shape, scene=depth)

        self.assertEqual(metrics["exact_polarity_ok"], 100.0)
        self.assertGreater(metrics["exact_local_polarity_support_pct"], 0.0)
        self.assertGreater(metrics["exact_local_polarity_component_pct"], 0.0)

    def test_local_polarity_is_clean_for_order_preserving_geometry(self):
        shape = mapping_shape(96, 48)
        mapping = identity_mapping(shape)
        depth = np.broadcast_to(
            np.linspace(0.0, 1.0, shape["eye_width"], dtype=np.float32),
            (shape["height"], shape["eye_width"])).copy()
        set_signed_disparity(mapping, 5.0 * (depth - 0.5))

        metrics = exact_metrics(mapping, shape, scene=depth)

        self.assertEqual(metrics["exact_polarity_ok"], 100.0)
        self.assertAlmostEqual(
            metrics["exact_local_polarity_component_pct"], 0.0, places=6)

    def test_identity_mapping_has_no_stretch_or_fold(self):
        shape = mapping_shape(100, 24)
        metrics = exact_metrics(identity_mapping(shape), shape)

        self.assertAlmostEqual(metrics["exact_mapping_stretch_pct"], 0.0, places=5)
        self.assertAlmostEqual(metrics["exact_mapping_fold_pct"], 0.0, places=5)

    def test_repeated_and_folded_columns_increase_topology_metrics(self):
        shape = mapping_shape(100, 24)
        clean = identity_mapping(shape)
        repeated = clean.copy()
        folded = clean.copy()

        # A repeated block has zero source-coordinate Jacobian.  The stronger corruption repeats
        # a wider block and then steps backward, representing a fold at its release boundary.
        for eye_index in range(2):
            offset = eye_index * shape["eye_width"]
            repeated[:, offset + 20:offset + 31] = repeated[:, offset + 20:offset + 21]
            folded[:, offset + 15:offset + 41] = folded[:, offset + 15:offset + 16]
            folded[:, offset + 41] = folded[:, offset + 14]

        clean_metrics = exact_metrics(clean, shape)
        repeated_metrics = exact_metrics(repeated, shape)
        folded_metrics = exact_metrics(folded, shape)

        self.assertLess(clean_metrics["exact_mapping_stretch_pct"],
                        repeated_metrics["exact_mapping_stretch_pct"])
        self.assertLess(repeated_metrics["exact_mapping_stretch_pct"],
                        folded_metrics["exact_mapping_stretch_pct"])
        self.assertLessEqual(clean_metrics["exact_mapping_fold_pct"],
                             repeated_metrics["exact_mapping_fold_pct"])
        self.assertLess(repeated_metrics["exact_mapping_fold_pct"],
                        folded_metrics["exact_mapping_fold_pct"])


class ExactVerticalMisalignmentTests(unittest.TestCase):
    def evaluate(self, source, mapping, shape, eyes):
        width = shape["eye_width"]
        return sbsbench.exact_vertical_misalignment(
            eyes[0], eyes[1], source,
            mapping[:, :width], mapping[:, width:], shape)

    def test_full_frame_vertical_fault_is_accurate_and_resolution_normalized(self):
        measured = []
        for width, height in ((192, 96), (384, 192)):
            shape = mapping_shape(width, height)
            source = textured_source(width, height)
            mapping = identity_mapping(shape)
            # Exercise real horizontal parallax at the same time. The exact map must cancel it.
            disparity = 5.0 * np.sin(
                np.linspace(0.0, 2.0 * np.pi, width, dtype=np.float32))[None, :]
            set_signed_disparity(mapping, disparity)
            eyes = render_exact_eyes(source, mapping, shape)
            fault = max(2, round(height * 0.0208))
            eyes[1] = shift_y(eyes[1], fault)

            result = self.evaluate(source, mapping, shape, eyes)

            self.assertIsNotNone(result)
            native_px, normalized_pct, support = result
            self.assertAlmostEqual(native_px, fault, delta=0.25)
            self.assertGreater(support, 20.0)
            measured.append(normalized_pct)
        self.assertAlmostEqual(measured[0], measured[1], delta=0.15)

    def test_small_salient_patch_is_not_diluted_by_whole_frame_matching(self):
        width, height = 256, 128
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        mapping = identity_mapping(shape)
        eyes = render_exact_eyes(source, mapping, shape)
        shifted = shift_y(eyes[1], 4)
        # Only 8% of the frame is corrupt, but it covers a high-contrast central subject-sized
        # region. A single whole-frame/tile median misses this failure.
        y0, y1 = 42, 84
        x0, x1 = 88, 152
        eyes[1][y0:y1, x0:x1] = shifted[y0:y1, x0:x1]

        result = self.evaluate(source, mapping, shape, eyes)

        self.assertIsNotNone(result)
        self.assertGreater(result[0], 2.0)
        self.assertGreater(result[1], 1.5)

    def test_one_percent_vertical_fault_reaches_the_localized_tail(self):
        width, height = 256, 128
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        mapping = identity_mapping(shape)
        eyes = render_exact_eyes(source, mapping, shape)
        shifted = shift_y(eyes[1], 4)
        # 16x20 / 256x128 = 0.977%.  A p95 tile statistic is structurally blind to this
        # footprint; the retained p99 statistic must cross the candidate 0.10% hard limit.
        eyes[1][50:66, 104:124] = shifted[50:66, 104:124]

        _, normalized_pct, support = self.evaluate(source, mapping, shape, eyes)

        self.assertGreaterEqual(normalized_pct, 0.10)
        self.assertGreater(support, 20.0)

    def test_horizontal_parallax_does_not_become_vertical_fault(self):
        width, height = 256, 128
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        mapping = identity_mapping(shape)
        yy, xx = np.mgrid[:height, :width].astype(np.float32)
        set_signed_disparity(mapping, 7.0 * np.sin(xx * 0.035) * np.cos(yy * 0.021))
        eyes = render_exact_eyes(source, mapping, shape)

        result = self.evaluate(source, mapping, shape, eyes)

        self.assertIsNotNone(result)
        self.assertLess(result[0], 0.10)
        self.assertLess(result[1], 0.10)

    def test_quantization_near_texture_floor_abstains_after_ranking_best_reference(self):
        # A low-contrast horizontal pattern survives native-style UNORM rounding with slightly
        # more contrast. The true zero-offset reference is below the frozen texture floor;
        # shifting into the higher-contrast preceding row raises texture but worsens the match.
        # Such a row must never replace the actual winner and become a one-row vertical fault.
        row = np.tile(np.asarray([0.099] * 3 + [0.129] * 13, dtype=np.float32), 2)
        expected = np.repeat(row[None, :], 32, axis=0)
        expected[:7] = 0.03
        expected[7] = 0.114 + 2.0 * (row - 0.114)
        expected[24:] = 0.4
        output = np.round(expected * 255.0).astype(np.float32) / 255.0
        texture_floor = 3.0 / 255.0
        self.assertLess(float(expected[8:24, :16].std()), texture_floor)
        self.assertGreater(float(output[8:24, :16].std()), texture_floor)

        offsets, attempted = sbsbench._local_vertical_offsets(
            output, expected, np.ones(expected.shape, dtype=bool))

        self.assertEqual(attempted, 3)
        self.assertEqual(offsets, {})

    def test_quantized_one_percent_vertical_fault_remains_detectable(self):
        width, height = 256, 128
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        mapping = identity_mapping(shape)
        eyes = [np.round(eye * 255.0).astype(np.float32) / 255.0
                for eye in render_exact_eyes(source, mapping, shape)]
        shifted = shift_y(eyes[1], 4)
        eyes[1][50:66, 104:124] = shifted[50:66, 104:124]

        _, normalized_pct, support = self.evaluate(source, mapping, shape, eyes)

        self.assertGreaterEqual(normalized_pct, 0.10)
        self.assertGreater(support, 20.0)

    def test_maps_that_name_different_rows_are_a_vertical_fault(self):
        width, height = 192, 96
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        for left_rows, right_rows, expected in ((0.0, 2.0, 2.0), (1.0, -1.0, 2.0), (2.0, 2.0, 0.0)):
            with self.subTest(left=left_rows, right=right_rows):
                mapping = identity_mapping(shape)
                mapping[:, :width, 1] += left_rows / height
                mapping[:, width:, 1] += right_rows / height
                # Each eye shows exactly what its own map says, so only the maps can tell. The
                # look at the pictures adds a little, because the eyes show different texture.
                eyes = render_exact_eyes(source, mapping, shape)
                native_px, normalized_pct, support_pct = self.evaluate(source, mapping, shape, eyes)
                self.assertAlmostEqual(native_px, expected, delta=0.15)
                self.assertAlmostEqual(normalized_pct, 100.0 * native_px / height, places=6)
                self.assertGreater(support_pct, 20.0)

    def test_common_vertical_motion_cancels(self):
        width, height = 192, 96
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        mapping = identity_mapping(shape)
        eyes = [shift_y(eye, 3) for eye in render_exact_eyes(source, mapping, shape)]

        result = self.evaluate(source, mapping, shape, eyes)

        self.assertIsNotNone(result)
        self.assertLess(result[0], 0.10)

    def test_low_texture_abstains(self):
        shape = mapping_shape(192, 96)
        source = np.full((96, 192), 0.4, np.float32)
        mapping = identity_mapping(shape)
        eyes = render_exact_eyes(source, mapping, shape)

        severity_px, severity_pct, support = self.evaluate(source, mapping, shape, eyes)
        self.assertIsNone(severity_px)
        self.assertIsNone(severity_pct)
        self.assertLess(support, 2.0)

    def test_sequence_frame_uses_exact_estimator_instead_of_cross_eye_fallback(self):
        width, height = 192, 96
        shape = mapping_shape(width, height)
        source = textured_source(width, height)
        mapping = identity_mapping(shape)
        eyes = render_exact_eyes(source, mapping, shape)
        eyes[1] = shift_y(eyes[1], 2)
        rgb = np.repeat(np.concatenate(eyes, axis=1)[..., None], 3, axis=2)
        depth = np.broadcast_to(
            np.linspace(0.1, 0.9, width, dtype=np.float32), (height, width)).copy()
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "sbs_00000.png")
            Image.fromarray(np.clip(rgb * 255.0, 0, 255).astype(np.uint8)).save(path)
            with mock.patch.object(
                    sbsbench, "disparity_field",
                    side_effect=AssertionError("legacy fallback must not run")):
                metrics, _, _ = sbsbench.measure_seq_frame(
                    path, depth=depth, src_gray=source,
                    warp_mapping=mapping, warp_mapping_shape=shape)

        self.assertAlmostEqual(metrics["vmisalign_p99_px"], 2.0, delta=0.35)
        self.assertGreater(metrics["vmisalign_support_pct"], 20.0)
        self.assertNotIn("source_residual_p50", metrics)
        self.assertNotIn("source_residual_p95", metrics)


class VisibleDisparityMetricTests(unittest.TestCase):
    def test_nonfinite_exact_map_is_a_structural_error(self):
        shape = mapping_shape(100, 48)
        mapping = identity_mapping(shape)
        mapping[0, 0, 0] = np.inf
        source = np.full((shape["height"], shape["eye_width"]), 0.5, np.float32)

        with self.assertRaisesRegex(ValueError, "non-finite"):
            sbsbench.exact_warp_mapping_metrics(mapping, shape)
        with self.assertRaisesRegex(ValueError, "non-finite"):
            sbsbench.exact_visible_disparity_metrics(mapping, shape, source)
        with self.assertRaisesRegex(ValueError, "non-finite"):
            sbsbench.exact_source_relative_metrics(
                source, source, mapping[:, :shape["eye_width"]], shape)

    def test_uniform_source_abstains_instead_of_claiming_invisible_pop(self):
        shape = mapping_shape(100, 48)
        mapping = identity_mapping(shape)
        set_signed_disparity(mapping, 6.0)
        source = np.full((shape["height"], shape["eye_width"]), 0.5, np.float32)

        metrics = sbsbench.exact_visible_disparity_metrics(mapping, shape, source)

        self.assertEqual(metrics["exact_visible_support_pct"], 0.0)
        self.assertNotIn("exact_visible_pop_spread_pct", metrics)

    def test_horizontal_line_does_not_masquerade_as_horizontal_correspondence(self):
        shape = mapping_shape(100, 48)
        mapping = identity_mapping(shape)
        source = np.full((shape["height"], shape["eye_width"]), 0.5, np.float32)
        source[23:25, :] = 0.1
        set_signed_disparity(mapping, 6.0)

        metrics = sbsbench.exact_visible_disparity_metrics(mapping, shape, source)

        self.assertEqual(metrics["exact_visible_support_pct"], 0.0)
        self.assertNotIn("exact_visible_pop_spread_pct", metrics)

    def test_small_vertical_subject_contributes_visible_spread(self):
        shape = mapping_shape(100, 100)
        mapping = identity_mapping(shape)
        source = np.full((100, 100), 0.25, np.float32)
        subject = np.zeros((100, 100), dtype=bool)
        subject[20:40, 20:30] = True
        source[subject] = 0.8
        source[20:40, 24:26] = 0.6
        # Independent background structure at zero disparity supplies the second visible plane;
        # a single constant-disparity contour alone is not a disparity *spread*.
        source[:, 70:72] = 0.45
        disparity_px = 3.1 * shape["height"] * sbsbench.REFERENCE_STREAM_ASPECT / 100.0
        set_signed_disparity(mapping, disparity_px, subject)

        metrics = sbsbench.exact_visible_disparity_metrics(mapping, shape, source)

        self.assertGreater(metrics["exact_visible_support_pct"], 0.0)
        self.assertGreater(metrics["exact_visible_pop_spread_pct"], 3.0)


class EvidenceSemanticsTests(unittest.TestCase):
    def test_conservative_resize_preserves_one_pixel_silhouette(self):
        depth = np.zeros((512, 512), dtype=np.float32)
        depth[:, 257:] = 1.0

        edge = sbsbench.silhouette_edges(depth, 32, 32)

        self.assertTrue(edge.any())
        self.assertGreater(np.count_nonzero(edge), 0)

    def test_image_integrity_rejects_excess_edge_energy(self):
        shape = mapping_shape(96, 48)
        source = np.broadcast_to(
            np.where(np.arange(96) % 2, 0.6, 0.4).astype(np.float32), (48, 96)).copy()
        mapping = identity_mapping(shape)[:, :shape["eye_width"]]
        clean = sbsbench.exact_source_relative_metrics(source, source, mapping, shape)
        sharpened = np.where(source > 0.5, 1.0, 0.0).astype(np.float32)
        excessive = sbsbench.exact_source_relative_metrics(
            sharpened, source, mapping, shape)
        self.assertGreater(clean["image_integrity_pct"], 99.0)
        self.assertLess(excessive["image_integrity_pct"], clean["image_integrity_pct"])

    def test_exact_coverage_catches_missing_dark_content(self):
        shape = mapping_shape(96, 48)
        source = np.full((48, 96), 0.04, np.float32)
        mapping = identity_mapping(shape)[:, :shape["eye_width"]]
        clean = sbsbench.exact_source_relative_metrics(source, source, mapping, shape)
        damaged = source.copy()
        damaged[:, 30:50] = 0.0
        missing = sbsbench.exact_source_relative_metrics(damaged, source, mapping, shape)

        self.assertEqual(clean["source_coverage_pct"], 100.0)
        self.assertLess(missing["source_coverage_pct"], 85.0)

    def test_image_integrity_rejects_wrong_gradient_orientation(self):
        shape = mapping_shape(96, 48)
        x = np.arange(96, dtype=np.float32)[None, :]
        source = np.broadcast_to(0.5 + 0.2 * np.sin(x * 0.5), (48, 96)).copy()
        # Construct equal-energy horizontal bands at the same raster size.
        wrong = np.broadcast_to(
            (0.5 + 0.2 * np.sin(np.arange(48, dtype=np.float32)[:, None] * 0.5)),
            source.shape).copy()
        mapping = identity_mapping(shape)[:, :shape["eye_width"]]
        metrics = sbsbench.exact_source_relative_metrics(wrong, source, mapping, shape)
        self.assertLess(metrics["image_integrity_pct"], 25.0)

    def test_image_integrity_ignores_sub_code_quantization_residuals(self):
        shape = mapping_shape(96, 48)
        x = np.arange(96, dtype=np.float32)[None, :]
        y = np.arange(48, dtype=np.float32)[:, None]
        source = 0.5 + 0.08 * np.sin(x * 0.43) + 0.05 * np.sin(y * 0.31)
        source = np.clip(source, 0.0, 1.0).astype(np.float32)
        quantized = np.round(source * 255.0) / 255.0
        mapping = identity_mapping(shape)[:, :shape["eye_width"]]

        metrics = sbsbench.exact_source_relative_metrics(
            quantized, source, mapping, shape)

        self.assertGreater(metrics["image_integrity_support"], 20.0)
        self.assertEqual(metrics["image_integrity_pct"], 100.0)
        self.assertEqual(metrics["image_integrity_worst_patch_bad_pct"], 0.0)

    def test_flow_temporal_subtracts_legitimate_source_change(self):
        previous = np.full((48, 80), 0.4, np.float32)
        current = previous + 4.0 / 255.0
        with mock.patch.object(
                sbsbench, "dense_source_flow",
                return_value=(np.zeros_like(current), np.zeros_like(current),
                              np.ones_like(current, dtype=bool))):
            temporal, _, support = sbsbench.flow_temporal_metrics(
                current, current, previous, previous, current, previous)
        self.assertGreater(support, 0.9)
        self.assertLess(temporal, 1e-4)

    def test_compact_exact_source_skips_only_discarded_residual_diagnostics(self):
        shape = mapping_shape(96, 48)
        rng = np.random.default_rng(41)
        source_rgb = rng.random((48, 96, 3), dtype=np.float32)
        eye_rgb = source_rgb.copy()
        eye_rgb[12:28, 34:58] *= 0.75
        sampled_u = identity_mapping(shape)[:, :shape["eye_width"]]
        arguments = (
            sbsbench.rgb_luma(eye_rgb), sbsbench.rgb_luma(source_rgb),
            sampled_u, shape,
        )
        keywords = {"eye_rgb": eye_rgb, "src_rgb": source_rgb}

        full = sbsbench.exact_source_relative_metrics(*arguments, **keywords)
        compact = sbsbench.exact_source_relative_metrics(
            *arguments, **keywords, compact=True)

        discarded = {
            "source_residual_p50", "source_residual_p95", "source_color_residual_p95",
        }
        self.assertTrue(discarded.issubset(full))
        self.assertTrue(discarded.isdisjoint(compact))
        self.assertEqual(
            {key: value for key, value in full.items() if key not in discarded},
            compact)


class FrameLabelContractTests(unittest.TestCase):
    SPECS = {
        "volume": {"label": "reward", "requires": "always"},
        "polarity": {
            "label": "hard", "requires": "exact_polarity_support_pct",
        },
        "warp_risk": {
            "label": "risk", "requires": "warp_cross_row_shear_support_count",
        },
        "diagnostic": {"requires": "always"},
    }

    def test_supported_frame_is_eligible_and_exports_only_label_metrics(self):
        row = {
            "volume": 1.5,
            "polarity": 100.0,
            "exact_polarity_support_pct": 40.0,
            "warp_risk": 2.0,
            "warp_cross_row_shear_support_count": 512.0,
            "diagnostic": 123.0,
        }

        labels = sbsbench.frame_label_evidence(row, self.SPECS)

        self.assertTrue(labels["eligible"])
        self.assertEqual(labels["missing_required"], [])
        self.assertEqual(set(labels["metrics"]), {"volume", "polarity", "warp_risk"})
        self.assertTrue(all(item["state"] == "valid"
                            for item in labels["metrics"].values()))

    def test_measured_zero_support_is_explicit_unsupported_not_invented_zero(self):
        row = {
            "volume": 1.5,
            "exact_polarity_support_pct": 0.0,
            "warp_cross_row_shear_support_count": 0.0,
        }

        labels = sbsbench.frame_label_evidence(row, self.SPECS)

        self.assertTrue(labels["eligible"])
        self.assertEqual(labels["metrics"]["polarity"]["state"], "unsupported")
        self.assertEqual(labels["metrics"]["warp_risk"]["state"], "unsupported")
        self.assertNotIn("value", labels["metrics"]["polarity"])
        self.assertNotIn("value", labels["metrics"]["warp_risk"])

    def test_warp_support_below_detector_minimum_is_unsupported(self):
        row = {
            "volume": 1.5,
            "polarity": 100.0,
            "exact_polarity_support_pct": 40.0,
            "warp_cross_row_shear_support_count": 511.0,
        }

        labels = sbsbench.frame_label_evidence(row, self.SPECS)

        self.assertTrue(labels["eligible"])
        self.assertEqual(labels["metrics"]["warp_risk"]["state"], "unsupported")
        self.assertFalse(sbsbench.metric_evidence_applicable(
            "warp_risk", self.SPECS["warp_risk"], row))

    def test_metric_specific_support_minima_match_detector_contracts(self):
        cases = (
            ("binocular", "exact_binocular_support_count", 1023.0, 1024.0),
            ("visible", "exact_visible_support_count", 255.0, 256.0),
            ("local_polarity", "exact_local_polarity_support_count", 255.0, 256.0),
            ("row_shear", "warp_cross_row_shear_support_count", 511.0, 512.0),
            ("integrity", "image_integrity_support", 0.099, 0.1),
        )
        for metric, support_name, below, enough in cases:
            spec = {"requires": support_name}
            with self.subTest(metric=metric):
                self.assertFalse(sbsbench.metric_evidence_applicable(
                    metric, spec, {support_name: below}))
                self.assertTrue(sbsbench.metric_evidence_applicable(
                    metric, spec, {support_name: enough}))

    def test_missing_or_invalid_required_support_abstains_even_if_metric_exists(self):
        for support in (None, np.nan, -1.0):
            with self.subTest(support=support):
                row = {"volume": 1.5, "polarity": 100.0, "warp_risk": 1.0,
                       "warp_cross_row_shear_support_count": 512.0}
                if support is not None:
                    row["exact_polarity_support_pct"] = support

                labels = sbsbench.frame_label_evidence(row, self.SPECS)

                self.assertFalse(labels["eligible"])
                self.assertIn("polarity", labels["missing_required"])
                self.assertEqual(labels["metrics"]["polarity"]["state"], "missing")
                self.assertIsNone(labels["metrics"]["polarity"]["support"])

    def test_positive_support_without_metric_abstains(self):
        row = {
            "volume": 1.5,
            "exact_polarity_support_pct": 20.0,
            "warp_risk": 1.0,
            "warp_cross_row_shear_support_count": 512.0,
        }

        labels = sbsbench.frame_label_evidence(row, self.SPECS)

        self.assertFalse(labels["eligible"])
        self.assertEqual(labels["missing_required"], ["polarity"])

    def test_hard_gate_fails_closed_on_missing_support_or_supported_metric(self):
        spec = {
            "role": "hard", "requires": "exact_polarity_support_pct",
            "better": "higher", "hard_min": 100.0,
        }
        thresholds = {"metrics": {"exact_polarity_ok": spec}}
        cases = (
            ({"_frame_id": 7}, {}, [7]),
            ({"_frame_id": 8, "exact_polarity_support_pct": 10.0},
             {"exact_polarity_support_pct": 10.0}, [8]),
        )
        for row, aggregate, missing_frames in cases:
            with self.subTest(row=row):
                _, _, failures = run_eval.score_clip_gates(
                    [row], aggregate, thresholds, {})
                self.assertEqual(len(failures), 1)
                self.assertTrue(failures[0]["missing"])
                self.assertEqual(failures[0]["missing_frames"], missing_frames)

        _, _, unsupported = run_eval.score_clip_gates(
            [{"_frame_id": 9, "exact_polarity_support_pct": 0.0}],
            {"exact_polarity_support_pct": 0.0}, thresholds, {})
        self.assertEqual(unsupported, [])

    def test_low_soft_plane_score_raises_no_issue_or_hard_failure(self):
        with open(os.path.join(SCRIPT_DIR, "thresholds.json"),
                  encoding="utf-8") as stream:
            spec = json.load(stream)["metrics"][
                "subtitle_glyph_soft_plane_inlier_pct"]
        metric = "subtitle_glyph_soft_plane_inlier_pct"
        row = {
            "_frame_id": 17,
            "subtitle_glyph_support_count": 128.0,
            metric: 97.0,
        }
        thresholds = {"metrics": {metric: spec}}
        metadata = {
            "required_gt_subtitle_region": True,
            "required_gt_subtitle_tight_mask": True,
        }

        worst, issues, hard_failures = run_eval.score_clip_gates(
            [row], dict(row), thresholds, metadata)

        self.assertEqual(spec["role"], "diagnostic")
        self.assertEqual(worst[metric]["worst_value"], 97.0)
        self.assertEqual(issues, [])
        self.assertEqual(hard_failures, [])

    def test_temporal_primary_evidence_checks_transitions_not_aggregate_keys(self):
        thresholds = {"metrics": {
            "static_jitter_p95": {
                "role": "primary", "requires": "static_support", "better": "lower"},
            "depth_gt_lag_f1_p95": {
                "role": "primary", "requires": "gt_depth_temporal", "better": "lower"},
        }}
        meta = {"source_frame_count": 3, "required_gt_depth": True}
        aggregate = {
            "static_support": 0.5, "static_jitter_p95": 1.2,
            "depth_gt_lag_f1_p95": 0.0,
        }
        rows = [
            {"_frame_id": 1},
            {"_frame_id": 2, "static_support": 0.5, "static_jitter": 1.0,
             "depth_gt_lag_f1": 0.0},
            {"_frame_id": 3, "static_support": 0.5, "static_jitter": 1.4,
             "depth_gt_lag_f1": 0.0},
        ]

        self.assertEqual(run_eval.primary_evidence_failures(
            aggregate, thresholds, "clip", meta, rows=rows), [])

        del rows[-1]["static_jitter"]
        failures = run_eval.primary_evidence_failures(
            aggregate, thresholds, "clip", meta, rows=rows)
        self.assertEqual([item["metric"] for item in failures], ["static_jitter_p95"])
        self.assertEqual(failures[0]["missing_frames"], [3])

    def test_synthetic_temporal_gt_does_not_opt_itself_into_depth_accuracy_gate(self):
        spec = {
            "role": "hard", "requires": "gt_depth_accuracy",
            "better": "higher", "hard_min": 100.0,
        }
        thresholds = {"metrics": {"depth_gt_polarity_ok": spec}}
        row = {"_frame_id": 3, "depth_gt_polarity_ok": 0.0}
        aggregate = {"depth_gt_polarity_ok": 0.0}

        _, _, synthetic_failures = run_eval.score_clip_gates(
            [row], aggregate, thresholds,
            {"gt_depth_kind": "disparity", "required_gt_depth": False})
        _, _, authenticated_failures = run_eval.score_clip_gates(
            [row], aggregate, thresholds,
            {"gt_depth_kind": "disparity", "required_gt_depth": True})

        self.assertEqual(synthetic_failures, [])
        self.assertEqual(len(authenticated_failures), 1)
        self.assertEqual(authenticated_failures[0]["metric"], "depth_gt_polarity_ok")

    def test_numeric_metric_cannot_self_authenticate_temporal_gt_evidence(self):
        self.assertEqual(
            sbsbench.metric_evidence_state(
                "depth_gt_lag_f1_p95", {"requires": "gt_depth_temporal"},
                {"depth_gt_lag_f1_p95": 1.0}, {}),
            "unsupported")

    def test_numeric_but_unsupported_primary_metric_cannot_vote(self):
        spec = {"role": "primary", "axis": "warp", "better": "lower",
                "rel_tol": 0.0, "abs_floor": 0.1,
                "requires": "warp_cross_row_shear_support_count"}
        control = {"clip": {
            "quality": 1.0, "warp_cross_row_shear_support_count": 100.0}}
        treatment = {"clip": {
            "quality": 9.0, "warp_cross_row_shear_support_count": 100.0}}

        decision = sbsbench.evaluate_ab_decision(
            control, treatment, ["clip"], {"quality": spec})

        self.assertEqual(decision["verdict"], "screen_neutral")
        self.assertEqual(decision["improved"], 0)
        self.assertEqual(decision["regressed"], 0)

    def test_policy_aggregate_excludes_subthreshold_numeric_rows(self):
        spec = {"requires": "exact_visible_support_count"}
        rows = [
            {"visible": 99.0, "exact_visible_support_count": 16.0},
            {"visible": 2.0, "exact_visible_support_count": 512.0},
        ]
        raw = sbsbench.aggregate(rows)

        filtered = sbsbench.filter_aggregate_by_evidence(
            rows, raw, {"visible": spec}, {})

        self.assertEqual(raw["visible"], 50.5)
        self.assertEqual(filtered["visible"], 2.0)

    def test_binocular_support_floor_cannot_be_abstained_away(self):
        thresholds = {"metrics": {"exact_binocular_support_pct": {
            "role": "hard", "better": "higher", "hard_min": 80.0,
        }}}
        row = {"_frame_id": 2, "exact_binocular_support_pct": 79.9}

        _, _, failures = run_eval.score_clip_gates(
            [row], {"exact_binocular_support_pct": 0.2}, thresholds, {})

        self.assertEqual(len(failures), 1)
        self.assertEqual(failures[0]["metric"], "exact_binocular_support_pct")


class LabelProvenanceTests(unittest.TestCase):
    def test_label_contract_hash_changes_with_metrics_thresholds_or_runner(self):
        with tempfile.TemporaryDirectory() as directory:
            paths = {
                "sbsbench.py": "metric-v1\n",
                "sbsbench_io.py": "metric-io-v1\n",
                "sbsbench_image_ops.py": "metric-image-ops-v1\n",
                "sbsbench_exact_metrics.py": "metric-exact-v1\n",
                "sbs_near_mid_metrics.py": "metric-local-shape-v1\n",
                "sbs_near_mid_motion.py": "metric-local-motion-v1\n",
                "sbs_relief.py": "metric-subpixel-disparity-v1\n",
                "sbsbench_depth_ground_truth.py": "metric-depth-gt-v1\n",
                "sbsbench_decision.py": "metric-decision-v1\n",
                "sbs_interocular_metrics.py": "registration-v1\n",
                "sbs_interocular_phase_chroma.py": "phase-chroma-v1\n",
                "sbs_interocular_photometric_rivalry.py": "photometric-v1\n",
                "sbs_stereo_window_metrics.py": "window-v1\n",
                "sbs_subtitle_metrics.py": "subtitle-v1\n",
                "sbs_warp_shear_metrics.py": "shear-v1\n",
                "sbs_mapping_shape.py": "shape-v1\n",
                "thresholds.json": "{}\n",
                "run_eval.py": "runner-v1\n",
                "run_eval_schema.py": "runner-schema-v1\n",
                "run_eval_clip_metadata.py": "runner-clip-metadata-v1\n",
                "run_eval_baselines.py": "runner-baselines-v1\n",
                "run_eval_gates.py": "runner-gates-v1\n",
                "harness_contract.py": "harness-v1\n",
                "rescore_run.py": "rescorer-v1\n",
                "eval_parallel.py": "clip-association-v1\n",
                "eval_support.py": "paths-and-limits-v1\n",
                "source_observation_timeline.py": "source-time-v1\n",
            }
            for name, contents in paths.items():
                with open(os.path.join(directory, name), "w", encoding="utf-8") as stream:
                    stream.write(contents)
            with mock.patch.object(run_eval, "SCRIPT_DIR", directory):
                hashes = [run_eval.label_contract_sha()]
                for name in paths:
                    with open(os.path.join(directory, name), "a", encoding="utf-8") as stream:
                        stream.write("semantic-change\n")
                    hashes.append(run_eval.label_contract_sha())

        self.assertEqual(len(hashes), len(set(hashes)))

    def test_label_context_hash_changes_for_renderer_model_source_and_candidate(self):
        base = {
            "label_contract_sha256": "labels",
            "clip_set_sha1": {"clip": "source-and-gt"},
            "conf_sha256": "conf",
            "executable_sha256": "exe",
            "runtime_shader_sha256": "shader",
            "model": "dav2-small",
            "engine_name": "engine",
            "engine_sha256": "engine-sha",
            "onnx_sha256": "onnx-sha",
            "preprocess_source_closure_sha256": "preprocess-sha",
            "extra_args": ["--depth-front", "4.0"],
            "depth_step": "current-once",
            "depth_setting": {"in_front": 4.0, "behind": 0.0},
            "parallax_v2_live": {"contract_schema": 1},
            "metric_runtime": {"python": "3.x", "numpy": "2.x", "pillow": "11.x"},
            "scored_artifact_sha256": {"clip": "artifacts"},
            "training_label_gate": {"passed": True},
        }
        original = run_eval.label_context_sha(base)
        for key, changed in (
                ("clip_set_sha1", {"clip": "different-source-or-gt"}),
                ("conf_sha256", "different-conf"),
                ("executable_sha256", "different-exe"),
                ("runtime_shader_sha256", "different-shader"),
                ("metric_runtime", {"python": "3.x", "numpy": "different", "pillow": "11.x"}),
                ("scored_artifact_sha256", {"clip": "changed-artifacts"}),
                ("training_label_gate", {"passed": False}),
                ("model", "different-model"),
                ("preprocess_source_closure_sha256", "different-preprocess-sha"),
                ("depth_setting", {"in_front": 4.5, "behind": 0.0}),
                ("parallax_v2_live", {"contract_schema": 2}),
                ("extra_args", ["--depth-front", "4.5"])):
            with self.subTest(key=key):
                candidate = dict(base)
                candidate[key] = changed
                self.assertNotEqual(original, run_eval.label_context_sha(candidate))
        irrelevant = dict(base)
        irrelevant["report_sha256"] = "presentation-only"
        self.assertEqual(original, run_eval.label_context_sha(irrelevant))

    def test_preprocess_identity_is_exact_or_explicitly_unclaimed(self):
        calibration = run_eval.MODEL_CALIBRATIONS[0]
        authenticated = {
            "model": calibration.depth_model,
            "depth_model_url": calibration.depth_model_url,
            "onnx_sha256": calibration.onnx_sha256,
            "preprocess_profile": calibration.preprocess.profile,
            "preprocess_source_closure_sha256":
                calibration.preprocess.source_closure_sha256,
            "depth_coordinate_v2_calibration_id": calibration.calibration_id,
        }
        run_eval.validate_preprocess_identity_meta(authenticated)
        run_eval.validate_preprocess_identity_meta({
            "preprocess_profile": None,
            "preprocess_source_closure_sha256": "0" * 64,
            "depth_coordinate_v2_calibration_id": None,
        })
        for key, value in (
                ("preprocess_source_closure_sha256", "1" * 64),
                ("preprocess_profile", None),
                ("depth_coordinate_v2_calibration_id", None),
                ("onnx_sha256", "2" * 64)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                candidate = dict(authenticated)
                candidate[key] = value
                run_eval.validate_preprocess_identity_meta(candidate)
        missing = dict(authenticated)
        missing.pop("preprocess_source_closure_sha256")
        with self.assertRaises(ValueError):
            run_eval.validate_preprocess_identity_meta(missing)


class PerformanceEvidenceContractTests(unittest.TestCase):
    def setUp(self):
        with open(os.path.join(SCRIPT_DIR, "thresholds.json"), encoding="utf-8") as stream:
            self.thresholds = json.load(stream)

    def test_current_transaction_samples_satisfy_required_evidence_without_aliasing(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "sbs_perf.json")
            with open(path, "w", encoding="utf-8") as stream:
                json.dump({"stages": {
                    "depth_conditional_transaction": {"p50_ms": 2.5},
                    "warp_infer": {"p50_ms": 0.2},
                }}, stream)
            current = run_eval.load_perf_metrics(path)
        self.assertNotIn("depth_infer", current)
        self.assertEqual(run_eval.perf_evidence_failures(
            None, current, self.thresholds, "demo"), [])
        # A legacy pure-inference sample does not prove the broader joined root's duration.
        failures = run_eval.perf_evidence_failures(
            None, {"depth_infer": 2.5, "warp_infer": 0.2}, self.thresholds, "demo")
        self.assertEqual(failures, [{
            "clip": "demo", "metric": "perf:depth_conditional_transaction",
            "missing": True, "source": "current",
        }])

    def test_transaction_regression_preserves_absolute_and_relative_tolerances(self):
        thresholds = {"metrics": {}, "perf_ms": self.thresholds["perf_ms"]}
        for baseline_ms, allowed_ms in ((2.0, 3.0), (10.0, 13.0)):
            baseline = {"aggregate": {}, "perf_ms": {
                "depth_conditional_transaction": baseline_ms, "warp_infer": 0.2,
            }}
            for current_ms, regression_expected in ((allowed_ms, False),
                                                    (allowed_ms + 0.01, True)):
                with self.subTest(baseline_ms=baseline_ms, current_ms=current_ms):
                    evidence, regressions = run_eval.score_baseline_comparison(
                        {}, {"depth_conditional_transaction": current_ms, "warp_infer": 0.2},
                        [], {}, {}, baseline, thresholds, "demo")
                    self.assertEqual(evidence, [])
                    self.assertEqual(bool(regressions), regression_expected)
                    if regression_expected:
                        self.assertEqual(regressions[0]["metric"],
                                         "perf:depth_conditional_transaction")


class ReportEvidenceContractTests(unittest.TestCase):
    def test_source_evidence_uses_exact_map_and_never_legacy_matcher(self):
        path = os.path.join(SCRIPT_DIR, "build_report.py")
        with open(path, encoding="utf-8") as stream:
            tree = ast.parse(stream.read(), filename=path)
        functions = {node.name: node for node in tree.body
                     if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef))}

        def calls(function):
            names = set()
            for node in ast.walk(function):
                if not isinstance(node, ast.Call):
                    continue
                target = node.func
                if isinstance(target, ast.Name):
                    names.add(target.id)
                elif isinstance(target, ast.Attribute):
                    names.add(target.attr)
            return names

        exact_calls = calls(functions["_exact_source_evidence_for_run"])
        residual_calls = calls(functions["source_residual_evidence"])
        self.assertIn("load_warp_mapping", exact_calls)
        self.assertIn("load_scene_taps", exact_calls)
        self.assertIn("_exact_expected_source_luma", exact_calls)
        self.assertIn("_exact_source_evidence_for_run", residual_calls)
        for legacy in ("source_match_map", "source_align_map"):
            self.assertNotIn(legacy, exact_calls)
            self.assertNotIn(legacy, residual_calls)

        stereo_literals = {
            value.value
            for function_name in ("visual_evidence_images", "visual_evidence_section")
            for value in ast.walk(functions[function_name])
            if isinstance(value, ast.Constant) and isinstance(value.value, str)
        }
        self.assertIn("exact_visible_pop_spread_pct", stereo_literals)

    def test_current_schema_report_renders_exact_topology_and_missing_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            clips_root = os.path.join(directory, "clips")
            clip_dir = os.path.join(clips_root, "demo")
            control_dir = os.path.join(directory, "control")
            treatment_dir = os.path.join(directory, "treatment")
            os.makedirs(clip_dir)
            os.makedirs(os.path.join(control_dir, "demo"))
            os.makedirs(os.path.join(treatment_dir, "demo"))

            height, eye_width = 32, 64
            x = np.linspace(0, 255, eye_width, dtype=np.uint8)
            source = np.stack((
                np.broadcast_to(x, (height, eye_width)),
                np.broadcast_to(np.flip(x), (height, eye_width)),
                np.full((height, eye_width), 96, np.uint8),
            ), axis=-1)
            source[:, eye_width // 2:] = np.clip(
                source[:, eye_width // 2:].astype(np.int16) + 32, 0, 255).astype(np.uint8)
            Image.fromarray(source, "RGB").save(os.path.join(clip_dir, "frame_00000.png"))
            with open(os.path.join(clip_dir, "meta.json"), "w", encoding="utf-8") as stream:
                json.dump({
                    "name": "current-schema report fixture",
                    "content_type": "synthetic",
                    "source_artifacts": [
                        "A baked source edge used to verify audit ordering.",
                    ],
                }, stream)

            shape = harness_run.warp_map_shape((eye_width, height), (eye_width, height))
            control_map = identity_mapping(shape)
            treatment_map = control_map.copy()
            for eye_index in range(2):
                offset = eye_index * eye_width
                treatment_map[:, offset + 20:offset + 34, 0] = treatment_map[
                    :, offset + 20:offset + 21, 0]

            control_sbs = np.concatenate((source, source), axis=1)
            treatment_sbs = control_sbs.copy()
            treatment_sbs[:, 29:31] = np.array([255, 255, 255], np.uint8)
            warp_mask = np.zeros((height, eye_width * 2, 3), np.uint8)
            warp_mask[12:20, 26:31, 0] = 255
            depth = np.full((height, eye_width), 72, np.uint8)
            depth[:, eye_width // 2:] = 208
            for run_dir, output, mapping in (
                    (control_dir, control_sbs, control_map),
                    (treatment_dir, treatment_sbs, treatment_map)):
                artifact_dir = os.path.join(run_dir, "demo")
                Image.fromarray(output, "RGB").save(
                    os.path.join(artifact_dir, "sbs_00000.png"))
                Image.fromarray(warp_mask, "RGB").save(
                    os.path.join(artifact_dir, "warp_mask_00000.png"))
                Image.fromarray(depth, "L").save(
                    os.path.join(artifact_dir, "depth_00000.png"))
                mapping.astype("<f4").tofile(
                    os.path.join(artifact_dir, "warp_map_00000.f32"))
                harness_run.write_drawn_frame(
                    Path(artifact_dir), "00000", eye_width, height, clock=1,
                    scene=np.where(depth > 100, 0.005, 0.0))
                np.zeros((height, eye_width), dtype="<f4").tofile(
                    os.path.join(artifact_dir, "raw_00000.f32"))
                with open(os.path.join(artifact_dir, "raw_shape.json"), "w",
                          encoding="utf-8") as stream:
                    json.dump({
                        "schema": run_eval.whole_clip_raw_contract.RAW_SHAPE_SCHEMA,
                        "width": eye_width,
                        "height": height,
                        "dtype": "float32-le",
                        "layout": "row-major",
                        "stage": run_eval.whole_clip_raw_contract.RAW_STAGE,
                    }, stream)
                with open(os.path.join(artifact_dir, "warp_map_shape.json"), "w",
                          encoding="utf-8") as stream:
                    json.dump(shape, stream)
                timeline = run_eval.prepare_clip_observation_timeline(
                    Path(artifact_dir), 1, {})
                contract = harness_run.contract_document(
                    eye_width, height,
                    observation_timeline={
                        "schema": 1, "timestamp_unit": "monotonic-source-us-plus-one",
                        "count": 1, "sha256": timeline["sha256"],
                    },
                    raw_model_provenance={
                        "schema": 1,
                        "model": "depth_anything_v2_fp16",
                        "depth_model_url": "https://example.invalid/depth-anything-v2.onnx",
                        "onnx_sha256": "2" * 64,
                        "preprocess_profile": "",
                        "preprocess_source_closure_sha256": "0" * 64,
                        "raw_width": eye_width,
                        "raw_height": height,
                    })
                harness_run.write_json(Path(artifact_dir) / "contract.json", contract)
                with open(os.path.join(artifact_dir, "sbs_perf.json"), "w",
                          encoding="utf-8") as stream:
                    json.dump({"stages": {
                        "depth_conditional_transaction": {"p50_ms": 1.0},
                        "warp_infer": {"p50_ms": 1.0},
                    }}, stream)

            clip_hash = run_eval.sha1_dir(clip_dir)
            with open(os.path.join(SCRIPT_DIR, "thresholds.json"),
                      encoding="utf-8") as stream:
                thresholds = json.load(stream)
            common_meta = {
                "git_sha": "fixture",
                "git_dirty": False,
                "clip_set_sha1": {"demo": clip_hash},
                "mode": "canonical-v2",
                "observation_timeline_artifacts": {"demo": timeline},
                "suite": "core",
                "clips_root": clips_root,
                "extra_args": [],
                "conf_sha256": "conf",
                "metric_sha256": run_eval.metric_contract_sha(),
                "label_contract_sha256": run_eval.label_contract_sha(),
                "metric_runtime": run_eval.metric_runtime_provenance(),
                "executable_sha256": "exe",
                "runtime_shader_sha256": "shader",
                "engine_sha256": "engine",
                "onnx_sha256": "2" * 64,
                **{key: contract[key] for key in harness_contract.RUN_IDENTITY_KEYS},
                "depth_model_url": "https://example.invalid/depth-anything-v2.onnx",
                "eval_schema": run_eval.EVAL_SCHEMA,
                "preprocess_profile": None,
                "preprocess_source_closure_sha256": "0" * 64,
                "depth_coordinate_v2_calibration_id": None,
                "training_labels": run_eval.training_label_manifest(thresholds),
                "run_kind": "comparison-only",
                "timestamp": "2026-07-17T00:00:00",
            }

            def result(run_name, run_dir):
                meta = dict(common_meta)
                meta["run_name"] = run_name
                raw_manifest = run_eval.whole_clip_raw_contract.build_manifest(
                    Path(run_dir) / "demo", [0], {
                        "model": meta["model"],
                        "depth_model_url": meta["depth_model_url"],
                        "onnx_sha256": meta["onnx_sha256"],
                        "preprocess_profile": "",
                        "preprocess_source_closure_sha256":
                            meta["preprocess_source_closure_sha256"],
                        "calibration_id": None,
                    })
                meta[run_eval.whole_clip_raw_contract.RESULTS_META_KEY] = {
                    "demo": raw_manifest,
                }
                artifact_hash = run_eval.scored_artifact_sha256(os.path.join(run_dir, "demo"))
                meta["scored_artifact_sha256"] = {"demo": artifact_hash}
                entry_meta = {
                    "name": "current-schema report fixture",
                    "model": "depth_anything_v2_fp16",
                    "source_frame_count": 1,
                    "scored_artifact_sha256": artifact_hash,
                    "content_type": "synthetic",
                    "source_artifacts": [
                        "A baked source edge used to verify audit ordering.",
                    ],
                    "raw_model_identity": {
                        "calibration_status": raw_manifest["calibration_status"],
                        "calibration_id": raw_manifest["calibration_id"],
                        "preprocess_profile": "",
                        "raw_shape": raw_manifest["raw_shape"],
                    },
                }
                rows, aggregate = sbsbench.measure_sequence(
                    os.path.join(run_dir, "demo"), clip_dir)
                aggregate = sbsbench.filter_aggregate_by_evidence(
                    rows, aggregate, thresholds["metrics"], entry_meta)
                worst, clip_issues, clip_hard = run_eval.score_clip_gates(
                    rows, aggregate, thresholds, entry_meta)
                frames = run_eval.build_frame_records(rows, thresholds, entry_meta)
                perf = run_eval.load_perf_metrics(
                    os.path.join(run_dir, "demo", "sbs_perf.json"))
                evidence = run_eval.primary_evidence_failures(
                    aggregate, thresholds, "demo", entry_meta, worst=worst, rows=rows)
                evidence.extend(run_eval.perf_evidence_failures(
                    None, perf, thresholds, "demo"))
                hard = [{"clip": "demo", **item} for item in clip_hard]
                payload = {
                    "meta": meta,
                    "clips": {
                        "demo": {
                            "aggregate": aggregate,
                            "perf_ms": perf,
                            "meta": entry_meta,
                            "worst_frame": worst,
                            "frames": frames,
                            "label_summary": run_eval.summarize_frame_labels(
                                frames, thresholds),
                        },
                    },
                    "issues": [{"clip": "demo", **item} for item in clip_issues],
                    "hard_failures": hard,
                    "evidence_failures": evidence,
                    "regressions": [],
                    "verdict": ("hard_failures" if hard else
                                "evidence_failures" if evidence else "comparison_only"),
                }
                run_eval.bind_training_labels_to_evidence_gate(payload, thresholds)
                return payload

            control_payload = result("control", control_dir)
            treatment_payload = result("treatment", treatment_dir)
            treatment_artifact_digests = run_eval.scored_artifact_digests(
                os.path.join(treatment_dir, "demo"))
            changed_artifact_digests = (
                "0" * len(treatment_artifact_digests[0]),
                treatment_artifact_digests[1],
            )
            with mock.patch.object(
                    run_eval, "scored_artifact_digests",
                    side_effect=[
                        treatment_artifact_digests,
                        changed_artifact_digests,
                    ]):
                with self.assertRaisesRegex(
                        ValueError, "scored artifacts changed during"):
                    run_eval.verify_results_against_artifacts(
                        treatment_payload, treatment_dir, clips_root, thresholds)

            seeded_session = run_eval.new_remeasurement_session()
            seeded_measurement = sbsbench.measure_sequence(
                os.path.join(treatment_dir, "demo"), clip_dir, compact=True)
            run_eval._seed_authenticated_remeasurement(
                seeded_session, "demo",
                os.path.join(treatment_dir, "demo"), clip_dir,
                seeded_measurement,
                expected_source_sha1=clip_hash,
                expected_artifact_sha256=(
                    treatment_payload["meta"]["scored_artifact_sha256"]["demo"]))
            run_eval._publish_report_remeasurement_session(seeded_session)
            self.assertIs(
                run_eval._take_report_remeasurement_session(), seeded_session)
            self.assertIsNone(run_eval._take_report_remeasurement_session())
            with mock.patch.object(
                    run_eval.eval_parallel, "measure_clip_sequences",
                    side_effect=AssertionError("seeded treatment must not be remeasured")):
                run_eval.verify_results_against_artifacts(
                    treatment_payload, treatment_dir, clips_root, thresholds,
                    remeasurement_session=seeded_session)

            treatment_session = run_eval.new_remeasurement_session()
            run_eval.verify_results_against_artifacts(
                treatment_payload, treatment_dir, clips_root, thresholds,
                remeasurement_session=treatment_session)
            with mock.patch.object(
                    sbsbench, "measure_sequence",
                    side_effect=AssertionError("identical pixels must reuse remeasurement")):
                run_eval.verify_results_against_artifacts(
                    treatment_payload, treatment_dir, clips_root, thresholds,
                    remeasurement_session=treatment_session)
            with self.assertRaisesRegex(TypeError, "remeasurement session"):
                run_eval.verify_results_against_artifacts(
                    treatment_payload, treatment_dir, clips_root, thresholds,
                    remeasurement_session={"demo": "forged rows"})
            self.assertFalse(hasattr(treatment_session, "_entries"))
            with self.assertRaises(AttributeError):
                treatment_session._entries = {"forged": "rows"}

            control_session = run_eval.new_remeasurement_session()
            run_eval.verify_results_against_artifacts(
                control_payload, control_dir, clips_root, thresholds,
                remeasurement_session=control_session)
            with mock.patch.object(
                    sbsbench, "measure_sequence", wraps=sbsbench.measure_sequence) as measured:
                run_eval.verify_results_against_artifacts(
                    treatment_payload, treatment_dir, clips_root, thresholds,
                    remeasurement_session=control_session)
                measured.assert_called_once()
            forged_labels = json.loads(json.dumps(treatment_payload))
            forged_labels["clips"]["demo"]["frames"][0]["labels"]["forged"] = True
            with self.assertRaisesRegex(ValueError, "frames"):
                run_eval.verify_results_against_artifacts(
                    forged_labels, treatment_dir, clips_root, thresholds)
            self.assertTrue(treatment_payload["hard_failures"])
            forged_hard = json.loads(json.dumps(treatment_payload))
            forged_hard["hard_failures"] = []
            with self.assertRaisesRegex(ValueError, "hard_failures"):
                run_eval.verify_results_against_artifacts(
                    forged_hard, treatment_dir, clips_root, thresholds)
            self.assertTrue(treatment_payload["issues"])
            forged_issues = json.loads(json.dumps(treatment_payload))
            forged_issues["issues"] = []
            with self.assertRaisesRegex(ValueError, "issues"):
                run_eval.verify_results_against_artifacts(
                    forged_issues, treatment_dir, clips_root, thresholds)

            # A baseline-gated result must reconstruct its decision from the authenticated
            # baseline snapshot. Cached evidence/regression lists are not authoritative merely
            # because the current candidate pixels remeasure correctly.
            baseline_dir = os.path.join(directory, "baselines")
            os.makedirs(baseline_dir)
            gated_payload = result("gated-treatment", treatment_dir)
            gated_payload["meta"]["run_kind"] = "baseline-gated"
            baseline_manifest = {
                "aggregate": control_payload["clips"]["demo"]["aggregate"],
                "perf_ms": control_payload["clips"]["demo"]["perf_ms"],
                "meta": {
                    **control_payload["meta"],
                    **control_payload["clips"]["demo"]["meta"],
                    "run_kind": "baseline-update",
                    "clip_sha1": clip_hash,
                    "extra_args": [],
                },
            }
            baseline_path = os.path.join(baseline_dir, "demo.json")
            with open(baseline_path, "w", encoding="utf-8") as stream:
                json.dump(baseline_manifest, stream)
            snapshot = run_eval.build_baseline_snapshot(
                baseline_dir, {"demo": baseline_manifest})
            with open(os.path.join(treatment_dir, run_eval.BASELINE_SNAPSHOT_FILE), "w",
                      encoding="utf-8") as stream:
                json.dump(snapshot, stream)
            gated_payload["meta"]["baseline_snapshot_sha256"] = run_eval.sha256_json(snapshot)
            gated_thresholds = json.loads(json.dumps(thresholds))
            gated_thresholds["metrics"]["exact_mapping_stretch_pct"].update({
                "role": "primary", "rel_tol": 0.0, "abs_floor": 0.0})
            gated_rows, _ = sbsbench.measure_sequence(
                os.path.join(treatment_dir, "demo"), clip_dir)
            gated_evidence, gated_regressions = run_eval.score_baseline_comparison(
                gated_payload["clips"]["demo"]["aggregate"],
                gated_payload["clips"]["demo"]["perf_ms"], gated_rows,
                gated_payload["clips"]["demo"]["worst_frame"],
                gated_payload["clips"]["demo"]["meta"], baseline_manifest,
                gated_thresholds, "demo")
            self.assertTrue(gated_regressions)
            gated_payload["evidence_failures"] = gated_evidence
            gated_payload["regressions"] = gated_regressions
            gated_payload["verdict"] = (
                "hard_failures" if gated_payload["hard_failures"] else
                "evidence_failures" if gated_evidence else
                "regressions" if gated_regressions else "pass")
            for record in gated_payload["clips"]["demo"]["frames"]:
                record["labels"] = run_eval.canonical_frame_labels(
                    record["metrics"], gated_thresholds,
                    gated_payload["clips"]["demo"]["meta"])
            gated_payload["clips"]["demo"]["label_summary"] = (
                run_eval.summarize_frame_labels(
                    gated_payload["clips"]["demo"]["frames"], gated_thresholds))
            run_eval.bind_training_labels_to_evidence_gate(gated_payload, gated_thresholds)
            run_eval.verify_results_against_artifacts(
                gated_payload, treatment_dir, clips_root, gated_thresholds)

            forged_regressions = json.loads(json.dumps(gated_payload))
            forged_regressions["regressions"] = []
            with self.assertRaisesRegex(ValueError, "regressions"):
                run_eval.verify_results_against_artifacts(
                    forged_regressions, treatment_dir, clips_root, gated_thresholds)
            forged_evidence = json.loads(json.dumps(gated_payload))
            forged_evidence["evidence_failures"] = [
                {"clip": "demo", "metric": "forged", "missing": True}]
            with self.assertRaisesRegex(ValueError, "evidence_failures"):
                run_eval.verify_results_against_artifacts(
                    forged_evidence, treatment_dir, clips_root, gated_thresholds)

            forged_snapshot = json.loads(json.dumps(snapshot))
            forged_snapshot["clips"]["demo"]["manifest"]["aggregate"] = {}
            with open(os.path.join(treatment_dir, run_eval.BASELINE_SNAPSHOT_FILE), "w",
                      encoding="utf-8") as stream:
                json.dump(forged_snapshot, stream)
            forged_snapshot_payload = json.loads(json.dumps(gated_payload))
            forged_snapshot_payload["meta"]["baseline_snapshot_sha256"] = (
                run_eval.sha256_json(forged_snapshot))
            with self.assertRaisesRegex(ValueError, "manifest digest"):
                run_eval.verify_results_against_artifacts(
                    forged_snapshot_payload, treatment_dir, clips_root, gated_thresholds)
            with open(os.path.join(treatment_dir, run_eval.BASELINE_SNAPSHOT_FILE), "w",
                      encoding="utf-8") as stream:
                json.dump(snapshot, stream)

            def write_fixture_results(root):
                for run_dir, payload in (
                        (control_dir, control_payload),
                        (treatment_dir, treatment_payload)):
                    meta = dict(payload["meta"], clips_root=root)
                    with open(os.path.join(run_dir, "results.json"), "w",
                              encoding="utf-8") as stream:
                        json.dump(dict(payload, meta=meta), stream)

            # Both reports index "demo" frame 0. Retire the first root so any stale
            # source path fails while rendering the second report's original-source audit.
            import build_report
            with mock.patch.dict(os.environ):
                with tempfile.TemporaryDirectory() as first_root:
                    shutil.copytree(clip_dir, os.path.join(first_root, "demo"))
                    write_fixture_results(first_root)
                    build_report.main([control_dir, treatment_dir, os.path.join(directory, "first.html")])
                write_fixture_results(clips_root)
                build_report.main([control_dir, treatment_dir, os.path.join(directory, "second.html")])
                self.assertEqual(build_report.source_path("demo", 0),
                                 os.path.join(clip_dir, "frame_00000.png"))

            report_path = os.path.join(directory, "report.html")
            completed = subprocess.run(
                [sys.executable, os.path.join(SCRIPT_DIR, "build_report.py"),
                 control_dir, treatment_dir, report_path],
                text=True, capture_output=True, check=False)
            self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
            with open(report_path, encoding="utf-8") as stream:
                report = stream.read()

            ordered_sections = (
                "<h2>Conclusion</h2>",
                "Metric definitions and decision roles",
                "<h2>Metrics by group</h2>",
                "<h2>Original-source artifact audit</h2>",
                "<h2>Quality-axis visual evidence</h2>",
                "<h2>Reproduce</h2>",
                "Per-clip bar comparison",
            )
            positions = [report.index(section) for section in ordered_sections]
            self.assertEqual(positions, sorted(positions))
            self.assertIn("exact production-selected source", report)
            self.assertIn("visible_pop", report)
            self.assertIn("left | right", report)
            self.assertIn("Source-structure-weighted visible relief", report)
            self.assertIn("renderer-conformance diagnostics", report)
            self.assertIn("mapping_stretch", report)
            self.assertIn("delta: red worse / blue better", report)
            self.assertIn("not applicable", report)
            self.assertNotIn("9876.54", report)
            self.assertIn("render_integrity", report)
            self.assertIn("depth conditional transaction", report)
            self.assertNotIn("__CONCLUSION__", report)
            self.assertNotIn("__GROUP_RADARS__", report)
            self.assertTrue(os.path.exists(os.path.join(directory, "decision.json")))

            # A report may never trust a hand-edited aggregate, even when all artifact hashes are
            # still valid. The full metric stack must be re-run before any conclusion is shown.
            forged = result("forged-treatment", treatment_dir)
            forged_stretch = forged["clips"]["demo"]["aggregate"][
                "exact_mapping_stretch_pct"]
            forged["clips"]["demo"]["aggregate"]["exact_mapping_stretch_pct"] = (
                forged_stretch + 7.0)
            with open(os.path.join(treatment_dir, "results.json"), "w",
                      encoding="utf-8") as stream:
                json.dump(forged, stream)
            residual_report_path = os.path.join(directory, "residual-report.html")
            residual_run = subprocess.run(
                [sys.executable, os.path.join(SCRIPT_DIR, "build_report.py"),
                 control_dir, treatment_dir, residual_report_path],
                text=True, capture_output=True, check=False)
            self.assertNotEqual(residual_run.returncode, 0)
            self.assertIn("authoritative remeasurement", residual_run.stderr)
            self.assertIn("aggregate", residual_run.stderr)


if __name__ == "__main__":
    unittest.main()
