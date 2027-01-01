"""The report must preserve matched disparity scale and distinguish gaps in evidence."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_report as report  # noqa: E402
from sbsbench_io import WARP_MAP_FORMAT, WARP_MAP_SHAPE_SCHEMA  # noqa: E402


class NearMidReportTests(unittest.TestCase):
    def test_report_inverts_recorded_uv_at_source_centres_and_respects_mask(self):
        w, h = 60, 48
        y, x = np.mgrid[:h, :w].astype(np.float32) + .5
        eye = np.stack((x / w, y / h), axis=-1)
        v = .8 * y + 3.
        other = np.stack(((x + .1 * v) / w, v / h), axis=-1)
        mask = np.zeros((h, 2 * w, 3), np.uint8)
        mask[:, 15, 0] = 255
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "clip"
            path.mkdir()
            shape = dict(WARP_MAP_FORMAT, schema=WARP_MAP_SHAPE_SCHEMA, width=2*w, height=h,
                         eye_width=w, eye_height=h, source_width=w, source_height=h,
                         content_scale_x=1., content_scale_y=1.)
            (path / "warp_map_shape.json").write_text(json.dumps(shape), encoding="utf-8")
            np.hstack((eye, other)).astype("<f4").tofile(path / "warp_map_00001.f32")
            Image.fromarray(mask).save(path / "warp_mask_00001.png")
            with patch.object(report, "artifact_path", side_effect=[
                    path / "warp_map_00001.f32", path / "warp_mask_00001.png"]):
                d = report._matched_disparity(tmp, "clip", 1, w, h)
        self.assertTrue(np.isnan(d[:, 15]).all())
        np.testing.assert_allclose(d[6:38, 20:40], y[6:38, 20:40] * (10.0 / w), atol=2e-5)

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
            source, control, treatment, relief_a, relief_b = report.visual_evidence_images(
                "clip", 8, "near_mid_stop_p95")
        # Neither single-row frame can supply its own vertical derivatives.
        np.testing.assert_array_equal(relief_a, relief_b)
        self.assertTrue((relief_a == (22, 38, 52)).all())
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
