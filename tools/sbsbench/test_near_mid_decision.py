"""Eligibility and A/B policy for local shape, motion and the planar speed probe."""

import json
from pathlib import Path
import unittest

import run_eval
import run_eval_gates
import sbsbench
from sbsbench_decision import FAST_MOTION_SOURCE, evaluate_ab_decision, metric_evidence_state

ROOT = Path(__file__).resolve().parent
METRICS = json.loads((ROOT / "thresholds.json").read_text(encoding="utf-8"))["metrics"]


class NearMidEvidenceTests(unittest.TestCase):
    def test_transition_scores_are_inspectable_but_never_training_labels(self):
        row = {"near_mid_motion": 0.1, "near_mid_motion_count": 300,
               "near_mid_stop": 0.05, "near_mid_stop_count": 400}
        record, = run_eval_gates.build_frame_records(
            [dict(row, _frame_id=11, raw_residual=1)], {"metrics": METRICS},
            {"required_gt_flow": True, "gt_depth_kind": "disparity"})
        self.assertEqual(record["frame_id"], 11)
        self.assertEqual(record["metrics"], row)
        self.assertFalse(record["labels"]["eligible"])

    def test_registered_gt_only_and_missing_support(self):
        spec = METRICS["near_mid_order_pct"]
        data = {"near_mid_pair_count": 256, "near_mid_order_pct": 92}
        meta = {"gt_depth_kind": "metric", "required_gt_depth": True}
        state = lambda values, info: metric_evidence_state("near_mid_order_pct", spec, values, info)
        self.assertEqual(state(data, {}), "unsupported")
        self.assertEqual(state({}, meta), "missing")
        self.assertEqual(state({"near_mid_pair_count": 0}, meta), "unsupported")
        self.assertEqual(state(data, meta), "applicable")
        self.assertEqual(state(data, {"required_gt_flow": True, "gt_depth_kind": "disparity"}),
                         "applicable")

    def test_motion_and_recovery_are_independent(self):
        metrics = {k: METRICS[k] for k in ("near_mid_motion_p95", "near_mid_stop_p95")}
        meta = {"s": {"gt_depth_kind": "disparity", "required_gt_flow": True}}
        a = {"near_mid_motion_p95": 0.04, "near_mid_motion_count": 500,
             "near_mid_stop_p95": 0.02, "near_mid_stop_count": 500}
        b = dict(a, near_mid_motion_p95=0.01, near_mid_stop_p95=0.07)
        result = evaluate_ab_decision({"s": a}, {"s": b}, ["s"], metrics, clip_meta=meta)
        self.assertEqual(result["verdict"], "tradeoff")
        self.assertEqual(set(result["axes"]), {"near-mid-motion", "near-mid-recovery"})
        b["near_mid_motion_count"] = 0
        result = evaluate_ab_decision({"s": a}, {"s": b}, ["s"], metrics, clip_meta=meta)
        self.assertEqual(result["verdict"], "reject_evidence")

    def test_unsupported_shape_frames_do_not_dilute_supported_values(self):
        rows = [{"near_mid_pair_count": 300, "near_mid_order_pct": 91},
                {"near_mid_pair_count": 0, "near_mid_order_pct": 0}]
        out = sbsbench.filter_aggregate_by_evidence(
            rows, sbsbench.aggregate(rows), {"near_mid_order_pct": METRICS["near_mid_order_pct"]},
            {"required_gt_depth": True})
        self.assertEqual(out["near_mid_pair_count"], 300)
        self.assertEqual(out["near_mid_order_pct"], 91)

    def test_shrinking_the_whole_scene_cannot_win_by_reducing_motion(self):
        metrics = {key: METRICS[key] for key in ("near_mid_relief_pct", "near_mid_motion_p95")}
        meta = {"s": {"gt_depth_kind": "disparity", "required_gt_flow": True}}
        a = {"near_mid_motion_p95": 0.08, "near_mid_motion_count": 900,
             "near_mid_relief_pct": 0.05, "near_mid_pair_count": 600}
        b = dict(a, near_mid_motion_p95=0.04, near_mid_relief_pct=0.025)
        result = evaluate_ab_decision({"s": a}, {"s": b}, ["s"], metrics, clip_meta=meta)
        self.assertEqual(result["verdict"], "tradeoff")
        b = dict(a, near_mid_relief_pct=0.1)
        result = evaluate_ab_decision({"s": a}, {"s": b}, ["s"], metrics, clip_meta=meta)
        self.assertEqual(result["verdict"], "screen_neutral")

    def test_different_transitions_cannot_win_even_with_the_same_peak_count(self):
        metric = "near_mid_motion_p95"
        metrics = {metric: METRICS[metric]}
        meta = {"gt_depth_kind": "disparity", "required_gt_flow": True}

        def side(ids, drift):
            rows = [{"_frame_id": i, "near_mid_motion_count": 400 if i in ids else 0}
                    for i in range(2, 5)]
            return sbsbench.filter_aggregate_by_evidence(
                rows, dict(sbsbench.aggregate(rows), near_mid_motion_p95=drift), metrics, meta)

        for ids in ([2], [2, 4]):
            a, b = side([2, 3], 0.4), side(ids, 0.02)
            result = evaluate_ab_decision({"s": a}, {"s": b}, ["s"], metrics, clip_meta={"s": meta})
            self.assertEqual(result["verdict"], "reject_evidence")
            self.assertEqual(result["missing_evidence"][0]["missing"], "unmatched_frames")
            failures = run_eval_gates.primary_evidence_failures(b, {"metrics": metrics}, "s", meta, a)
            self.assertEqual(failures[0]["source"], "unmatched_frames")


class PlanarSpeedTests(unittest.TestCase):
    def setUp(self):
        self.meta = {"name": "fast_motion", "gt_depth_kind": "disparity",
                     "content_type": "synthetic", "source_frame_count": 24}
        self.measured = {"exact_polarity_support_pct": 3.33, "exact_polarity_ok": 100,
                         "_max_visible_pop_spread_pct": 0.0065,
                         "exact_visible_pop_spread_pct": 0.003}
        self.unsupported = {"exact_polarity_support_pct": 0, "exact_visible_pop_spread_pct": 0.001,
                            "_max_visible_pop_spread_pct": 0.0024}

    def decide(self, control, treatment, digest=FAST_MOTION_SOURCE, clip="fast_motion"):
        return evaluate_ab_decision(
            {clip: control}, {clip: treatment}, [clip],
            {"exact_polarity_ok": METRICS["exact_polarity_ok"]},
            clip_meta={clip: self.meta}, source_digests={clip: digest})

    def test_only_verified_flat_motion_source_may_abstain(self):
        self.assertEqual(run_eval.source_evidence_digests(ROOT / "clips" / "fast_motion")[0],
                         FAST_MOTION_SOURCE)
        for a, b in [(self.measured, self.unsupported), (self.unsupported, self.measured)]:
            out = self.decide(a, b)
            self.assertEqual(out["verdict"], "screen_neutral")
            self.assertEqual(len(out["diagnostic_abstentions"]), 1)
        for kwargs in ({"digest": "unbound"}, {"clip": "other"}):
            self.assertEqual(self.decide(self.measured, self.unsupported, **kwargs)["verdict"],
                             "reject_evidence")
        shaped = dict(self.measured, exact_visible_pop_spread_pct=1.0)
        self.assertEqual(self.decide(shaped, self.unsupported)["verdict"], "reject_evidence")

    def test_one_nonflat_frame_or_unmeasured_frame_disables_abstention(self):
        spread = "exact_visible_pop_spread_pct"
        rows = [{spread: 0.001, "exact_visible_support_count": 1000} for _ in range(24)]
        for last, expected in [(0.002, "screen_neutral"), (0.2, "reject_evidence"),
                               (None, "reject_evidence")]:
            rows[-1][spread] = last
            side = sbsbench.filter_aggregate_by_evidence(
                rows, {}, {spread: METRICS[spread]}, self.meta)
            side["exact_polarity_support_pct"] = 0
            self.assertEqual(self.decide(self.measured, side)["verdict"], expected)

    def test_supported_reversal_remains_a_hard_failure(self):
        reversed_depth = dict(self.measured, exact_polarity_ok=0)
        for old in (self.unsupported, self.measured):
            self.assertEqual(self.decide(old, reversed_depth)["verdict"], "reject_hard")

    def test_missing_or_bogus_evidence_does_not_abstain(self):
        for bad in (None, False, -1, float("nan")):
            value = dict(self.unsupported, exact_polarity_support_pct=bad)
            self.assertEqual(self.decide(self.measured, value)["verdict"], "reject_evidence")
        del self.measured["exact_polarity_ok"]
        self.assertEqual(self.decide(self.unsupported, self.measured)["verdict"], "reject_evidence")
