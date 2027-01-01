"""Cross-boundary checks for the evaluator's paired inputs and temporal evidence."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

import numpy as np
from PIL import Image

import eval_support
import run_eval
import sbsbench
from sbs_mapping_shape import with_straight_rows


class PairedOutputTests(unittest.TestCase):
    def test_control_alias_fails_before_build_or_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            control = Path(tmp) / "sbs_eval" / "control"
            clip = control / "scene_cut"
            clip.mkdir(parents=True)
            (control / "results.json").write_text("{}")
            sentinel = clip / "original"
            sentinel.write_bytes(b"original")
            for reference in (control, control / ".." / "control", control.parent, clip,
                              control.parent / "absent"):
                with self.subTest(reference=reference), mock.patch.object(sys, "argv", [
                        "run_eval.py", "--build-dir", tmp, "--comparison-only",
                        "--label", "control", "--report-control", str(reference)]), \
                        mock.patch.object(run_eval, "require_current_build") as build, \
                        mock.patch.object(run_eval.shutil, "rmtree") as cleanup, \
                        contextlib.redirect_stderr(io.StringIO()) as errors, \
                        self.assertRaises(SystemExit) as caught:
                    run_eval.main()
                self.assertEqual(caught.exception.code, 2)
                self.assertIn("control", errors.getvalue())
                build.assert_not_called()
                cleanup.assert_not_called()
                self.assertEqual(sentinel.read_bytes(), b"original")
                self.assertEqual((control / "results.json").read_text(), "{}")

    def test_aliases_are_checked_by_file_identity_not_contents(self):
        with tempfile.TemporaryDirectory() as tmp:
            control, treatment = Path(tmp) / "control", Path(tmp) / "treatment"
            for folder in (control, treatment):
                folder.mkdir()
                (folder / "results.json").write_text("{}")
            report = treatment / "report.html"
            eval_support.validate_report_paths(control, treatment, report)
            for output in (control / "report.html", treatment / "results.json",
                           treatment / "decision.json"):
                with self.subTest(output=output), self.assertRaises(ValueError):
                    eval_support.validate_report_paths(control, treatment, output)
            if os.name == "nt":
                with self.assertRaises(ValueError):
                    eval_support.validate_report_paths(control, Path(tmp) / "CONTROL", report)
            # A linked output may have a different canonical name. Exercise the file-ID
            # check on systems that do not grant hard-link creation to test processes.
            report.write_text("{}")
            real_samefile = os.path.samefile

            def linked(left, right):
                return ((Path(left), Path(right)) == (control / "results.json", report)
                        or real_samefile(left, right))

            with mock.patch.object(os.path, "samefile", side_effect=linked), \
                    self.assertRaises(ValueError):
                eval_support.validate_report_paths(control, treatment, report)


class TemporalEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.h, self.w = 48, 96
        self.shape = {
            "schema": sbsbench.WARP_MAP_SHAPE_SCHEMA, **sbsbench.WARP_MAP_FORMAT,
            "width": self.w * 2, "height": self.h, "eye_width": self.w, "eye_height": self.h,
            "source_width": self.w, "source_height": self.h,
            "content_scale_x": 1.0, "content_scale_y": 1.0,
        }
        self.geometry = {
            "schema": 1, "method": "center-pad-black-no-resize",
            "source_shape": {"width": 32, "height": 32},
            "canvas_shape": {"width": self.w, "height": self.h},
            "content_offset": {"x": 32, "y": 8},
            "padding": {"left": 32, "right": 32, "top": 8, "bottom": 8},
        }
        self.source = np.full((self.h, self.w), 128, np.uint8)

    def eyes(self, source, shift):
        columns = np.arange(self.w)
        indices = np.clip(np.concatenate((columns + shift, columns - shift)), 0, self.w - 1)
        mapping = np.broadcast_to((indices + 0.5) / self.w, (self.h, 2 * self.w))
        return source[:, indices], with_straight_rows(mapping)

    def test_exact_sequence_rejects_false_noise_and_detects_real_warp_jump(self):
        source = self.source.copy()
        source[:, 1::2] = 64
        changed = source.copy()
        changed[:, 1::2] += 2
        changed[:, ::2] -= 2
        with tempfile.TemporaryDirectory() as tmp:
            seq, frames = Path(tmp) / "seq", Path(tmp) / "frames"
            seq.mkdir()
            frames.mkdir()
            (frames / "meta.json").write_text("{}")
            (seq / "warp_map_shape.json").write_text(json.dumps(self.shape))
            for i, (pixels, shift) in enumerate(((source, 1), (changed, 1), (changed, 2))):
                Image.fromarray(pixels).save(frames / f"frame_{i:05d}.png")
                eyes, mapping = self.eyes(pixels, shift)
                Image.fromarray(eyes).save(seq / f"sbs_{i:05d}.png")
                mapping.tofile(seq / f"warp_map_{i:05d}.f32")
            rows, agg = sbsbench.measure_sequence(str(seq), str(frames), compact=True)
            self.assertLess(rows[1]["static_jitter"], 1e-3)
            self.assertGreater(rows[2]["static_jitter"], 50)
            self.assertEqual(agg["static_measured_transition_count"], 2)

    def test_motion_residual_keeps_the_previous_colour_footprint(self):
        before = np.full((self.h, self.w), 0.5, np.float32)
        # Opposite, sub-threshold lighting changes in the two halves.
        now = before + np.float32(2 / 255)
        now[:, self.w // 2:] -= np.float32(4 / 255)
        mapping = self.eyes(before, 0)[1]
        group = np.zeros(before.size, dtype=[
            ("pixel", "<u4"), ("u", "<f4"), ("v", "<f4"), ("weight", "<f4")])
        group["pixel"] = np.arange(before.size)
        group["u"] = np.tile(1 - mapping[0, :self.w, 0], self.h)
        group["v"] = 0.5
        group["weight"] = 0.5
        sides = (group,) + (group[:0],) * 9
        soft = (group[:0], group[:0], group) + (group[:0],) * 7
        args = dict(prev_mapping=mapping, mapping=mapping,
                    mapping_shape={**self.shape, "live_sample": sbsbench.SCENE_SAMPLE_POLICY})
        with self.assertRaisesRegex(ValueError, "previous scene samples"):
            sbsbench.static_region_jitter(before, before, before, before, now, before, **args)
        # Both composites cancel the lighting change. Dropping one of them is visible.
        args["prev_taps"] = (sides, soft)
        for eye, expected in ((before, 0.0), (now, 2.0)):
            jitter, support = sbsbench.static_region_jitter(
                before, eye, before, before, now, before, **args)
            self.assertEqual(support, 1.0)
            self.assertAlmostEqual(jitter, expected, places=4)

    def test_static_source_change_clamps_each_cubic_image_before_subtraction(self):
        before = np.ones((4, 4), np.float32)
        before[:, 1:3] = .4
        now = before.copy()
        now[:, 2] = .406
        # The cubic output hits the same lower clamp in both images. Filtering
        # the source difference directly would introduce a false lighting change.
        group = np.array([(0, .5, .5, 1.)], dtype=[
            ("pixel", "<u4"), ("u", "<f4"), ("v", "<f4"), ("weight", "<f4")])
        taps = (group[:0],) * 9 + (group,)
        for pair in ((now, before), tuple(np.repeat(a[..., None], 3, axis=2) for a in (now, before))):
            estimate = np.array([[.003]], np.float32)
            sbsbench._compose_scene_samples(estimate, now - before, None, taps, source_pair=pair)
            self.assertAlmostEqual(estimate[0, 0], 0)

    def test_source_change_is_looked_up_in_the_row_that_is_shown(self):
        # Rows with opposite noise: one row off, and the noise would count twice.
        before = np.full((self.h, self.w), 0.5, np.float32)
        noise = np.where(np.arange(self.h) % 2, 2.0, -2.0)[:, None] / 255.0
        now = before + noise.astype(np.float32)
        shown = np.clip(np.arange(self.h) + 1, 0, self.h - 1)
        mapping = self.eyes(before, 0)[1]
        mapping[..., 1] = ((shown + 0.5) / self.h)[:, None]
        jitter, support = sbsbench.static_region_jitter(
            now[shown], now[shown], before[shown], before[shown], now, before,
            mapping_shape=self.shape, mapping=mapping, prev_mapping=mapping)
        self.assertEqual(support, 1.0)
        self.assertLess(jitter, 1e-3)

    def test_prepared_borders_cannot_supply_support_or_dilute_residuals(self):
        dark = np.zeros_like(self.source, dtype=np.float32)
        image = dark.copy()
        image[8:40, 32:64] = 0.5
        _, identity = self.eyes(dark, 0)
        kwargs = dict(geometry=self.geometry, mapping_shape=self.shape,
                      mapping=identity, prev_mapping=identity)
        self.assertEqual(sbsbench.static_region_jitter(
            image, image, dark, dark, image, dark, **kwargs), (None, 0.0))
        corrupt = image.copy()
        corrupt[8:12, 32:64] += 0.2
        jitter, support = sbsbench.static_region_jitter(
            image, corrupt, image, image, image, image, **kwargs)
        self.assertEqual(support, 1.0)
        self.assertAlmostEqual(jitter, 51, places=3)
        border = dark.copy()
        border[:, :32] = 1
        self.assertEqual(sbsbench.static_region_jitter(
            border, dark, dark, dark, dark, dark, **kwargs), (0, 1))

    def test_source_rect_is_bound_to_evidence_and_canvas(self):
        with tempfile.TemporaryDirectory() as tmp:
            meta = Path(tmp) / "meta.json"
            meta.write_text("{}")
            full = run_eval.source_evidence_digests(tmp)
            meta.write_text(json.dumps({"preparation_geometry": self.geometry}))
            padded = run_eval.source_evidence_digests(tmp)
            self.assertTrue(all(a != b for a, b in zip(full, padded)))
            with self.assertRaisesRegex(ValueError, "preparation_geometry"):
                sbsbench.prepared_content_rect(self.geometry, (self.h, self.w + 1))
            self.geometry["content_offset"]["x"] += 1
            meta.write_text(json.dumps({"preparation_geometry": self.geometry}))
            with self.assertRaisesRegex(ValueError, "preparation_geometry"):
                run_eval.source_evidence_digests(tmp)

    def test_only_measured_transitions_decide_applicability(self):
        agg = sbsbench.aggregate([{"static_support": 0.11}, {"static_support": 0.0}])
        self.assertEqual(sbsbench.metric_evidence_state(
            "static_jitter_p95", {"requires": "static_support"}, agg), "applicable")


if __name__ == "__main__":
    unittest.main()
