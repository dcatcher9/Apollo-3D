"""Known translations, occlusions and stops on an authored near surface."""

import unittest

import numpy as np

from sbs_near_mid_motion import measure_transition


class MotionTests(unittest.TestCase):
    def setUp(self):
        h, w = 96, 128
        self.flow = np.zeros((h, w, 2), np.float32)
        self.flow[28:68, 24:72, 0] = 6
        self.still = np.zeros_like(self.flow)
        self.gt = np.full((h, w), 0.1, np.float32)
        self.gt[28:68, 24:72] = 0.8
        self.after = np.roll(self.gt, 6, axis=1)
        self.valid = np.ones_like(self.gt, bool)
        self.valid[28:68, 72:78] = False
        self.field = self.gt.copy()
        self.field[28:68, 24:72] += np.arange(48) / 60
        self.moved = np.roll(self.field, 6, axis=1)

    def move(self, current):
        return measure_transition(self.field, current, self.gt, self.after,
                                  self.flow, self.valid, None)

    def test_moving_texture_and_lag(self):
        correct, _ = self.move(self.moved)
        late, _ = self.move(self.field)
        self.assertEqual(correct["near_mid_motion_count"], 1920)
        self.assertEqual(correct["near_mid_motion"], 0)
        self.assertGreater(late["near_mid_motion"], 0.09)
        self.assertNotIn("near_mid_stop", correct)

    def test_half_pixel_pan_distinguishes_lag_from_faithful_motion(self):
        self.flow[..., 0] = 1.5
        result, _ = measure_transition(
            self.field, np.roll(self.field, 2, axis=1), self.gt,
            np.roll(self.gt, 2, axis=1), self.flow, None, None)
        # The ramp moved a full two pixels. One column straddles two surfaces.
        self.assertEqual(result["near_mid_motion_count"], 47 * 40)
        self.assertAlmostEqual(result["near_mid_motion"], .5 / 60, places=6)

    def test_subpixel_lateral_and_diagonal_translation_then_true_stop(self):
        y, x = np.indices((48, 300), dtype=np.float32)
        truth = (x + y) / 348
        for dx, dy in ((.25, 0), (.5, 0), (1.5, 0), (2., 0), (-.5, -.25), (.25, .75)):
            with self.subTest(dx=dx, dy=dy):
                flow = np.broadcast_to(np.array([dx, dy], np.float32), x.shape + (2,))
                after = ((x - dx) + (y - dy)) / 348
                out, remaining = measure_transition(
                    4 * truth, 4 * after, truth, after, flow, None, np.ones_like(x, np.uint8))
                self.assertGreater(out["near_mid_motion_count"], 8000)
                self.assertLess(out["near_mid_motion"], 1e-6)
                self.assertEqual(out["near_mid_stop_count"], 0)
                settled, _ = measure_transition(
                    4 * after, 4 * after, after, after, np.zeros_like(flow), None, remaining)
                self.assertGreater(settled["near_mid_stop_count"], 8000)
                self.assertEqual(settled["near_mid_stop"], 0)

    def test_fractional_taps_reject_holes_collisions_and_depth_mixtures(self):
        self.flow[..., 0] = .5
        missing = self.gt.copy()
        missing[:, ::2] = np.nan
        split = self.gt.copy()
        split[:, ::2] += .1
        split[:, 1::2] -= .1  # Both sides interpolate to the correct depth.
        collision = self.flow.copy()
        collision[:, ::2, 0] += 1
        for field, gt, flow in ((missing, self.gt, self.flow), (self.gt, missing, self.flow),
                                (self.gt, split, self.flow), (self.gt, self.gt, collision)):
            result, _ = measure_transition(self.gt, field, self.gt, gt, flow, None, None)
            self.assertEqual(result["near_mid_motion_count"], 0)
            self.assertNotIn("near_mid_motion", result)

    def test_mixed_integer_and_fractional_flow_ignores_zero_weight_holes(self):
        self.flow[28:48, 24:72, 0] += .25
        self.moved[:, 31:78:2] = np.nan
        result, _ = self.move(self.moved)
        # Fractional tracks touch holes. The integer tracks on even columns
        # keep full evidence despite a missing pixel immediately to the right.
        self.assertEqual(result["near_mid_motion_count"], 20 * 24)
        self.assertEqual(result["near_mid_motion"], 0)

    def test_fractional_conflict_on_secondary_tap_abstains(self):
        self.flow[..., 0] = .25
        self.flow[:, 27, 0] = -.75
        result, _ = measure_transition(self.gt, self.gt, self.gt, self.gt, self.flow, None, None)
        # The two owners of column 26 also invalidate column 25's second tap.
        # Column 71 spans the visible depth step.
        self.assertEqual(result["near_mid_motion_count"], 44 * 40)

    def test_stopping_tracks_only_recent_movers(self):
        _, remaining = self.move(self.moved)
        for step in range(4):
            settling = self.moved + 3  # large unrelated change everywhere else
            settling[28:68, 30:78] = self.moved[28:68, 30:78] + 0.125
            row, remaining = measure_transition(
                self.moved, settling, self.after, self.after, self.still, None, remaining)
            self.assertNotIn("near_mid_motion", row)
            if step < 3:
                self.assertEqual(row["near_mid_stop_count"], 1920)
                self.assertAlmostEqual(row["near_mid_stop"], 0.125, places=6)
            else:
                self.assertNotIn("near_mid_stop", row)
                self.assertEqual(row["near_mid_stop_count"], 0)

    def test_still_start_and_reversal_are_not_stops(self):
        first, _ = measure_transition(
            self.field, self.field, self.gt, self.gt, self.still, None, None)
        self.assertNotIn("near_mid_stop", first)
        _, remaining = self.move(self.moved)
        back, _ = measure_transition(
            self.moved, self.field, self.after, self.gt, -np.roll(self.flow, 6, axis=1),
            np.roll(self.valid, 6, axis=1), remaining)
        self.assertNotIn("near_mid_stop", back)
        self.assertEqual(back["near_mid_motion"], 0)

    def test_moving_background_does_not_vote(self):
        self.flow[:20, :, 0] = 3
        self.moved[:20] += 4
        row, _ = self.move(self.moved)
        self.assertEqual(row["near_mid_motion"], 0)
        self.assertEqual(row["near_mid_motion_count"], 1920)

    def test_collision_holes_and_true_depth_changes_abstain(self):
        self.valid[:] = True  # collide with static right strip
        row, _ = self.move(self.moved)
        self.assertEqual(row["near_mid_motion_count"], 42 * 40)
        self.after[28:68, 30:78] += 0.1
        row, _ = self.move(self.moved)
        self.assertEqual(row["near_mid_motion_count"], 0)
        self.assertNotIn("near_mid_motion", row)

    def test_insufficient_visible_support_is_not_perfect_stability(self):
        self.moved[:, 33:] = np.nan
        row, _ = self.move(self.moved)
        self.assertEqual(row["near_mid_motion_count"], 120)
        self.assertNotIn("near_mid_motion", row)
        with self.assertRaisesRegex(ValueError, "registered"):
            self.move(self.moved[:-1])
