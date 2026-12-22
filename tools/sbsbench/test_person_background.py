"""Portrait preview invariants, independent of the optional model and native harness."""

import hashlib
import importlib.util
import unittest
from unittest.mock import Mock, patch

import numpy as np
from PIL import Image

import person_background as portrait
from foreground_warp import project_strips, source_shift


class ForegroundWarpTest(unittest.TestCase):
    def test_recover_signed_disparity_at_clipped_edges(self):
        x = np.arange(12, dtype=np.float32) + 0.5
        mapping = np.stack([np.r_[x - d, x + d] / len(x) for d in (1.25, -2.5)])
        shift = source_shift(mapping, np.ones((2, 12), bool))
        np.testing.assert_allclose(shift, np.repeat([[1.25], [-2.5]], 12, axis=1), atol=1e-5)

    def test_fractional_translation_of_single_pixel_and_empty_row(self):
        alpha = np.zeros((2, 5))
        alpha[0, 2] = 0.8
        color = np.ones((2, 5, 3))
        color[0, 2] = (1, 0, 0)
        out = project_strips(color, alpha, np.full_like(alpha, 0.25), 4)
        np.testing.assert_allclose(out[0, :, 3], [0, 0, 0.6, 0.2, 0, 0, 0.2, 0.6, 0, 0])
        np.testing.assert_array_equal(out[..., 0], out[..., 3])
        np.testing.assert_array_equal(out[..., 1:3], 0)
        np.testing.assert_array_equal(out[1], 0)

    def test_expanding_run_has_no_point_splat_holes(self):
        alpha = np.array([[0, 1, 1, 1, 1, 0, 0, 0]])
        shift = np.array([[0, 0, 0.75, 1.5, 2.25, 0, 0, 0]])
        out = project_strips(np.ones((1, 8, 3)), alpha, shift, 0)
        np.testing.assert_allclose(out[0, :8, 3], [0, 1, 1, 1, 1, 1, 1, 0.25])
        np.testing.assert_allclose(out[0, 8:, 3], [0, 1, 0.75, 0, 0, 0, 0, 0])

    def test_near_fragment_wins_overlap_and_reveals_far_through_alpha(self):
        alpha = np.array([[0, 0.75, 0, 1, 0]], np.float32)
        color = np.zeros((1, 5, 3))
        color[0, 1], color[0, 3] = (1, 0, 0), (0, 0, 1)
        out = project_strips(color, alpha, np.array([[0, 2, 0, 0, 0]]), 4)
        np.testing.assert_allclose(out[0, 3], [0.75, 0, 0.25, 1])
        np.testing.assert_allclose(out[0, 8], [0, 0, 1, 1])
        self.assertEqual(out[..., 3].sum(), 2)

    def test_adjacent_partial_footprints_cover_the_whole_pixel(self):
        alpha = np.array([[0, 1, 0, 1, 0]])
        shift = np.array([[0, 0.5, 0, -0.5, 0]])
        color = np.zeros((1, 5, 3))
        color[0, 1], color[0, 3] = (1, 0, 0), (0, 0, 1)
        out = project_strips(color, alpha, shift, 4)
        np.testing.assert_allclose(out[0, 2], [0.5, 0, 0.5, 1])

    def test_edge_inset_preserves_interior_relief_and_thin_width(self):
        alpha = np.zeros((2, 32))
        alpha[0, 4:28] = alpha[1, 10:16] = 1
        color = np.zeros((2, 32, 3))
        color[0, 16] = 1
        shift = np.zeros_like(alpha)
        shift[0, 8:24] = 1
        shift[0, 15:18] = [1.5, 2, 1.5]
        shift[1, 10:16] = np.linspace(0, 2, 6)
        out = project_strips(color, alpha, shift, 4)
        np.testing.assert_array_equal(out[0, [18, 32 + 14], 0], 1)
        for eye in np.split(out, 2, axis=1):
            np.testing.assert_allclose(eye[..., 3].sum(axis=1), [24, 6])


@unittest.skipUnless(importlib.util.find_spec("scipy"), "optional connected-depth preview needs SciPy")
class SurfaceTest(unittest.TestCase):
    def test_grow_down_slope_stop_at_cliff_in_both_directions(self):
        depth = np.zeros((25, 60), np.float32)
        depth[5:20, 8:18] = 0.9
        depth[5:20, 18:30] = np.linspace(0.88, 0.60, 12)
        depth[5:20, 30:39] = 0.48
        depth[20:, 8:18] = 0.55
        alpha = portrait.connected_foreground(depth, 0.75)
        np.testing.assert_array_equal(alpha[5:20, 8:30], 1)
        np.testing.assert_array_equal(alpha[:, 30:], 0)
        np.testing.assert_array_equal(alpha[20:], 0)

    def test_wide_subject_and_disconnected_spike(self):
        depth = np.zeros((16, 60), np.float32)
        depth[:, 2:36] = 0.85
        depth[3:13, 45:53] = 0.6
        depth[7, 49] = 1
        alpha = portrait.connected_foreground(depth, 0.75)
        np.testing.assert_array_equal(alpha[:, 2:36], 1)
        np.testing.assert_array_equal(alpha[:, 36:], 0)

    def test_sloping_floor_and_padding_do_not_supply_seeds(self):
        depth = np.zeros((40, 60), np.float32)
        depth[:, 8:52] = np.linspace(0, 1, 40)[:, None]
        depth[:, :8] = 10
        rect = (8, 0, 52, 40)
        np.testing.assert_array_equal(portrait.depth_matte(depth, (60, 40), rect, 0.75), 0)
        depth[5:20, 16:28] = 1
        alpha = portrait.depth_matte(depth, (60, 40), rect, 0.75)
        np.testing.assert_array_equal(alpha[:, :8], 0)
        np.testing.assert_array_equal(alpha[6:19, 17:27], 1)


class PersonBackgroundTest(unittest.TestCase):
    def test_depth_uses_eye_coordinates_and_reserves_zero_for_outside(self):
        # At the same output x the two eyes can select different objects.
        raw = np.array([[10, 20, 30]], np.float32)
        mapping = np.array([[1/6, 0.5, 5/6, 0.5, 5/6, 1.1]], np.float32)
        codes = portrait.project_depth(raw, mapping, 10, 30)
        np.testing.assert_array_equal(codes, [[1, 128, 255, 128, 255, 0]])
        # Same raw value retains its meaning when the other depths change.
        np.testing.assert_array_equal(
            portrait.project_depth(np.array([[18, 20, 22]], np.float32), mapping, 10, 30)[0, [1, 3]],
            [128, 128])

    def test_flat_depth_cannot_supply_a_foreground(self):
        raw = np.ones((2, 2), np.float32)
        mapping = np.full((2, 4), 0.5, np.float32)
        np.testing.assert_array_equal(portrait.project_depth(raw, mapping, 0, 1), 0)
        np.testing.assert_array_equal(portrait.project_depth(np.eye(2), mapping, 1, 1), 0)

    def test_two_eyes_reveal_different_parts_of_complete_plate(self):
        color = np.array([[[0, 1, 0], [1, 0, 0]]], np.float32)
        alpha = np.array([[0, 1]], np.float32)
        mapping = np.array([[0.25, 0.75, 0.75, 1.2]], np.float32)
        rgb, coverage = portrait.project_person(color, alpha, mapping)
        plate = np.array([[[0, 0, 1], [1, 1, 1], [1, 1, 0], [0, 1, 1]]], np.float32)
        composite = rgb + (1 - coverage) * plate
        np.testing.assert_array_equal(composite, [[[0, 0, 1], [1, 0, 0], [1, 0, 0], [0, 1, 1]]])

    def test_subpixel_silhouette_does_not_import_transparent_texel_color(self):
        color = np.array([[[1, 0, 0], [0, 1, 0]]], np.float32)
        alpha = np.array([[0.5, 0]], np.float32)
        rgb, coverage = portrait.project_person(color, alpha, np.full((1, 4), 0.5))
        np.testing.assert_allclose(coverage, 0.25)
        np.testing.assert_allclose(rgb[..., 0], 0.25)
        np.testing.assert_array_equal(rgb[..., 1:], 0)

    def test_screen_plane_and_recessed_plate(self):
        source = np.zeros((2, 5, 3), np.uint8)
        source[:, 2] = 255
        plate = Image.fromarray(source)
        flat = portrait.background_pair(plate, (5, 2), 0)
        np.testing.assert_array_equal(flat[:, :5], flat[:, 5:])
        recessed = portrait.background_pair(plate, (4, 2), 1)
        np.testing.assert_array_equal(recessed[:, :3], recessed[:, 5:])
        np.testing.assert_array_equal(recessed[:, [1, 6]], 1)
        with self.assertRaises(ValueError):
            portrait.background_pair(plate, (4, 2), 4)

    def test_mismatched_map_rejected(self):
        with self.assertRaises(ValueError):
            portrait.project_person(np.zeros((2, 2, 3)), np.ones((2, 2)), np.zeros((2, 2)))

    def test_recurrent_outputs_become_next_inputs_only_within_clip(self):
        source = np.zeros((2, 3, 3), np.float32)
        session = Mock()
        states = [np.full((1, 1, 1, 1), i + 1, np.float32) for i in range(4)]
        session.run.return_value = [np.zeros((1, 3, 2, 3)), np.ones((1, 1, 2, 3)), *states]
        model = Mock()
        model.read_bytes.return_value = b"fixture"
        with patch.dict("sys.modules", onnxruntime=Mock(InferenceSession=Mock(return_value=session))), \
                patch.object(portrait, "MODEL_SHA256", hashlib.sha256(b"fixture").hexdigest()):
            matte = portrait.PersonMatte(model, 1)
            matte(source)
            matte(source)
            portrait.PersonMatte(model, 1)(source)
        first, second, reset = [call.args[1] for call in session.run.call_args_list]
        for i, state in enumerate(states, 1):
            name = f"r{i}i"
            np.testing.assert_array_equal(first[name], 0)
            self.assertIs(second[name], state)
            np.testing.assert_array_equal(reset[name], 0)
