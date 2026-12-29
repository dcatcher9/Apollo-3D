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

    def test_half_pixel_pan_preserves_one_to_one_tracks(self):
        self.flow[..., 0] = 1.5
        result, _ = measure_transition(
            self.field, np.roll(self.field, 2, axis=1), self.gt,
            np.roll(self.gt, 2, axis=1), self.flow, None, None)
        self.assertEqual(result["near_mid_motion_count"], 1920)
        self.assertEqual(result["near_mid_motion"], 0)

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
