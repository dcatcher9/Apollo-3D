"""Check the authored stop/return sequence independently of the renderer being scored."""

import json
from pathlib import Path
import unittest

import numpy as np
from PIL import Image


CLIP = Path(__file__).parent / "clips" / "near_mid_stop_return"


class NearMidFixtureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        metadata = json.loads((CLIP / "meta.json").read_text(encoding="utf-8"))
        cls.contract = metadata["near_mid_motion_contract"]
        cls.steps = cls.contract["steps_by_frame"]

    def test_equal_poses_are_identical_on_arrival_hold_and_return(self):
        # Frames 1-4 settle. Frames 10 and 20 arrive, each followed by four stationary transitions.
        self.assertEqual(self.steps, [0] * 4 + list(range(1, 7)) + [6] * 4 +
                         list(range(5, -1, -1)) + [0] * 4)
        poses = {}
        for frame, step in enumerate(self.steps, 1):
            source = (CLIP / f"frame_{frame:05d}.jpg").read_bytes()
            depth = (CLIP / "gt_depth" / f"frame_{frame:05d}.png").read_bytes()
            if step in poses:
                self.assertTrue(poses[step] == (source, depth), f"mismatched pose on frame {frame}")
            else:
                poses[step] = (source, depth)
        self.assertEqual(len({source for source, _ in poses.values()}), 7)
        self.assertEqual(len({depth for _, depth in poses.values()}), 7)

    def test_round_interiors_move_with_previous_to_current_flow(self):
        self.assertEqual(self.contract["near_dx_per_step_px"], 12)
        self.assertEqual(self.contract["mid_dx_per_step_px"], -8)
        previous = None
        for frame, step in enumerate(self.steps, 1):
            with Image.open(CLIP / "gt_depth" / f"frame_{frame:05d}.png") as image:
                depth = np.asarray(image)
            if previous is not None:
                with np.load(CLIP / "gt_flow" / f"frame_{frame:05d}.npz") as motion:
                    flow, valid = motion["flow"], motion["valid"]
                if step == self.steps[frame - 2]:
                    self.assertFalse(flow.any(), frame)
                    self.assertTrue(valid.all(), frame)
            for start, y, radius, speed in ((200, 320, 105, 12), (650, 280, 70, -8)):
                x = start + speed * step
                # At the same offset, depth must fall equally in all four directions.
                d = radius * 4 // 5
                self.assertGreater(depth[y, x], depth[y, x + d])
                self.assertEqual(depth[y, x + d], depth[y, x - d])
                self.assertEqual(depth[y, x + d], depth[y + d, x])
                self.assertEqual(depth[y, x + d], depth[y - d, x])
                if previous is not None:
                    dx = speed * (step - self.steps[frame - 2])
                    src = np.s_[y - d:y + d, x - dx]
                    self.assertTrue(valid[src].all(), frame)
                    self.assertTrue((flow[src] == (dx, 0)).all(), frame)
                    np.testing.assert_array_equal(previous[src], depth[y - d:y + d, x])
            previous = depth


if __name__ == "__main__":
    unittest.main()
