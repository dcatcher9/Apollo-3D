"""The report must preserve matched disparity scale and distinguish gaps in evidence."""

import os
import sys
import unittest
from unittest.mock import Mock, patch

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_report as report  # noqa: E402


class NearMidReportTests(unittest.TestCase):
    def test_motion_uses_predecessor_and_shared_scale_across_runs_and_frames(self):
        fields = Mock(side_effect=[
            np.array([[0., np.nan]]), np.array([[1., 0.]]),
            np.array([[1., 2.]]), np.array([[2., 1.]]),
        ])
        metadata = {}
        with patch.multiple(
                report, create=True, ctrl_dir="a", treat_dir="b", EVIDENCE_METADATA=metadata,
                source_files=lambda _: {3: "frame3", 8: "frame8"},
                gt_depth_path=lambda *_: "reference", load_depth=lambda _: np.empty((1, 2)),
                _matched_disparity=fields, durl=lambda image, w: np.asarray(image)), \
                patch.object(Image, "open", side_effect=lambda _: Image.new("RGB", (4, 2))):
            source, control, treatment = report.visual_evidence_images(
                "clip", 8, "near_mid_stop_p95")
        self.assertEqual(source.shape, (2, 2, 3))
        self.assertEqual([call.args for call in fields.call_args_list], [
            (run, "clip", idx, 2, 1) for idx in (3, 8) for run in ("a", "b")])
        self.assertEqual(metadata[("clip", 8, "near_mid_stop_p95")],
                         {"low": 0., "high": 2., "frames": [3, 8]})
        np.testing.assert_array_equal(control[1, 0], treatment[0, 0])
        self.assertLess(control[0, 0, 0], control[1, 0, 0])
        self.assertLess(control[1, 0, 0], treatment[1, 0, 0])
        self.assertGreater(control[0, 1, 2], control[0, 1, 0])

    def test_heatmap_distinguishes_missing_unsupported_and_valid_zero(self):
        key = "near_mid_order_pct"
        count = "near_mid_pair_count"
        metrics = report._read_json(os.path.join(report.SCRIPT_DIR, "thresholds.json"))["metrics"]
        record = {"meta": {"required_gt_depth": True}, "aggregate": {key: 0.0}}
        run = {"clips": {"clip": record}}
        with patch.multiple(report, create=True, THR=metrics, CTRL=run, TREAT=run,
                            CTRL_TAG="control", TREAT_TAG="treatment", SHORT={}, name=str):
            self.assertIn("heat-missing", report._heatmap_cell("clip", key))
            record["aggregate"][count] = 0
            self.assertIn("heat-unsupported", report._heatmap_cell("clip", key))
            record["aggregate"][count] = 1024
            cell = report._heatmap_cell("clip", key)
            self.assertIn("heat-noise", cell)
            self.assertIn("1024 → 1024", cell)
            unsupported = {"meta": record["meta"], "aggregate": {count: 0}}
            with patch.object(report, "TREAT", {"clips": {"clip": unsupported}}):
                self.assertIn("heat-missing", report._heatmap_cell("clip", key))
                self.assertEqual(report._metric_missing_clips(key, ["clip"]), ["clip"])

    def test_motion_precision_and_reset_units(self):
        self.assertEqual(report._metric_text("near_mid_motion_p95", .0025), "0.0025")
        self.assertEqual(report._metric_text("near_mid_stop_p95", .0001), "0.0001")
        self.assertEqual(report._metric_text("near_mid_reset_count", 3.), "3")

    def test_no_visual_win_from_strength_alone_or_from_missing_transitions(self):
        key = "near_mid_relief_pct"
        metrics = report._read_json(os.path.join(report.SCRIPT_DIR, "thresholds.json"))["metrics"]
        def run(frame_id):
            aggregate = {key: 0.1, "near_mid_pair_count": 500, "_near_mid_pair_count_frames": [frame_id]}
            return {"clips": {"c": {"meta": {"required_gt_depth": True}, "aggregate": aggregate}}}
        with patch.multiple(report, create=True, THR=metrics, CTRL=run(3), TREAT=run(4)):
            self.assertEqual(report._paired_aggregate(key, ["c"]), [])
            self.assertEqual(report._metric_missing_clips(key, ["c"]), ["c"])
            self.assertEqual(report._change_kind((1, 0.1, key, "c", 0.1, 0.2)), "no_loss")
