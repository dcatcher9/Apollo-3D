"""Evidence states, gates and the A/B decision that the SBS metric rows feed."""

from __future__ import annotations

from typing import Any, Collection, Iterable

import numpy as np

import sbs_subtitle_metrics
from sbs_near_mid_metrics import MIN_PAIRS
from sbs_near_mid_motion import MIN_TRACKS

TEMPORAL_MIN_SUPPORT = 0.1
# Minimum GT boundary support (percent of valid pixels) for depth_gt_edge_f1 to gate.
GT_EDGE_MIN_SUPPORT_PCT = 1.0
# Minimum independently measured support for a detector to become applicable.  A positive count
# is not automatically enough. Percentage/fraction supports use a strict positive threshold because
# their producing metric already enforces its own statistical minimum.
EVIDENCE_SUPPORT_REQUIREMENTS = {
    "near_mid_pair_count": float(MIN_PAIRS),
    "near_mid_motion_count": float(MIN_TRACKS),
    "near_mid_stop_count": float(MIN_TRACKS),
    "source_fidelity_support_pct": 1e-12,
    "image_integrity_support": 0.1,
    "exact_mapping_support_pct": 1e-12,
    "exact_binocular_support_count": 1024.0,
    "exact_polarity_support_pct": 1e-12,
    "exact_local_polarity_support_pct": 1e-12,
    "exact_visible_support_pct": 1e-12,
    "exact_local_polarity_support_count": 256.0,
    "exact_visible_support_count": 256.0,
    "vmisalign_support_pct": 2.0,
    "warp_cross_row_shear_support_count": 512.0,
    "experimental_stereo_window_support_count": 128.0,
    "interocular_phase_orientation_evidence_sufficient": 100.0,
    "interocular_exposure_rivalry_evidence_sufficient": 100.0,
    "interocular_color_gain_rivalry_evidence_sufficient": 100.0,
    "subtitle_region_support_count": float(
        sbs_subtitle_metrics.MIN_SUBTITLE_REGION_SAMPLES),
    # Authored pixels, unlike surviving binocular samples, establish applicability.  This lets a
    # non-empty mask with zero valid warp support publish a measured 0% support gate, while a
    # genuinely empty no-subtitle frame remains an authenticated abstention.
    "subtitle_region_authored_count": 1.0,
    "subtitle_glyph_support_count": float(
        sbs_subtitle_metrics.MIN_SUBTITLE_REGION_SAMPLES),
    "subtitle_glyph_authored_count": 1.0,
}
HARD_MAX_AGG = {
    "near_mid_pair_count", "near_mid_motion_count", "near_mid_stop_count",
    # A single eligible transition makes the clip's measured temporal percentile applicable.
    "static_support",
    "exact_beyond_setting_pct",
    "exact_positive_disparity_pct", "exact_negative_disparity_pct",
    "vmisalign_p99_pct",
    "exact_common_shift_p95_pct",
    "exact_mapping_stretch_pct", "exact_mapping_fold_pct",
    "warp_cross_row_shear_severity_pct",
    "experimental_stereo_window_crossed_burden_pct",
    "interocular_phase_orientation_burden_pct",
    "interocular_exposure_rivalry_burden_pct",
    "interocular_color_gain_rivalry_burden_pct",
    "interocular_phase_orientation_evidence_sufficient",
    "interocular_exposure_rivalry_evidence_sufficient",
    "interocular_color_gain_rivalry_evidence_sufficient",
    "exact_local_polarity_component_pct",
    "source_coverage_worst_patch_bad_pct", "image_integrity_worst_patch_bad_pct",
    "subtitle_disparity_variance_pct2",
    "subtitle_constant_plane_rms_error_pct",
    "subtitle_plane_abs_disparity_pct",
}
HARD_MIN_AGG = {
    "exact_binocular_support_pct", "source_coverage_pct", "image_integrity_pct",
    "exact_polarity_ok", "depth_gt_polarity_ok",
    "subtitle_sharpness_preservation_pct",
    "subtitle_region_binocular_support_pct",
    "subtitle_glyph_sample_visibility_pct",
    "subtitle_glyph_soft_plane_inlier_pct",
}
SUM_AGG = {
    "near_mid_reset_count",
    # Region support is clip evidence: empty no-subtitle frames legitimately contribute zero.
    "subtitle_region_support_count",
    "subtitle_region_authored_count",
    "subtitle_glyph_support_count",
    "subtitle_glyph_authored_count",
}


def metric_delta_class(base: float, new: float, spec: dict[str, Any]) -> str:
    """Classify an A/B movement using the same tolerance contract as the baseline gate."""
    tolerance = max(spec.get("abs_floor", 0.0), abs(base) * spec.get("rel_tol", 0.0))
    improvement = new - base if spec.get("better") == "higher" else base - new
    if improvement > tolerance:
        return "noise" if spec.get("regression_only") else "improved"
    if improvement < -tolerance:
        return "regressed"
    return "noise"


def metric_gate_failed(base: float, new: float, spec: dict[str, Any]) -> bool:
    """Whether a committed-baseline gate should fail for this metric role."""
    role = spec.get("role", "diagnostic")
    if role == "diagnostic":
        return False
    if role == "hard":
        if "hard_min" in spec and new < spec["hard_min"]:
            return True
        if "hard_max" in spec and new > spec["hard_max"]:
            return True
        return False
    return metric_delta_class(base, new, spec) == "regressed"


def metric_evidence_state(
        metric: str,
        spec: dict[str, Any],
        observed: dict[str, Any],
        clip_meta: dict[str, Any] | None = None) -> str:
    """Resolve a metric's independent evidence contract.

    Returns ``applicable``, ``unsupported``, or ``missing``.  Crucially, the metric's own numeric
    value never makes its evidence applicable: doing so would let an unauthenticated GT value opt
    itself into a gate, or let a detector value bypass its missing support measurement.
    """
    clip_meta = clip_meta or {}
    requirement = spec.get("requires", "always")
    # Either registered depth or the joint depth/flow geometry of a rendered fixture.
    # Do not promote opportunistic or reference-only sidecars into a primary measurement.
    if requirement in {"near_mid_pair_count", "near_mid_motion_count", "near_mid_stop_count"}:
        if requirement != "near_mid_pair_count" and clip_meta.get("source_frame_count") == 1:
            return "unsupported"
        tracking = (clip_meta.get("required_gt_flow") is True and
                    bool(clip_meta.get("gt_depth_kind")))
        if not tracking and (requirement != "near_mid_pair_count" or
                             clip_meta.get("required_gt_depth") is not True):
            return "unsupported"
    # A synthetic sidecar can be useful for temporal boundary lag without being a fair monocular
    # depth-accuracy target. Only clips that explicitly authenticate required GT depth may make
    # global accuracy/polarity metrics applicable. Resolve this from provenance before looking at
    # an opportunistically emitted numeric value, otherwise the value would opt itself into a
    # hard gate.
    if requirement == "gt_depth_accuracy":
        return "applicable" if clip_meta.get("required_gt_depth") is True else "unsupported"
    # depth_gt_edge_f1 additionally needs enough GT boundary to be stable. It scores THRESHOLDED
    # binary edge sets, so where gradients sit near the 0.04 cutoff a small depth change flips
    # membership wholesale. Measured against the depth-resolution ladder, clips under 1% GT edge
    # support swung +5.3% to -49.8% while every clip at/above 1.99% moved at most 5.5% and three of
    # four moved under 0.1% -- and the swings did not track actual depth change (house_motion
    # changed MORE by affine NRMSE and scored flat; house_easy changed LESS and scored -49.8%).
    # The value is still reported; this only stops it GATING on clips with no boundary evidence.
    # Calibrated on the eight extended clips carrying authenticated GT depth.
    if requirement == "gt_depth_edge":
        if clip_meta.get("required_gt_depth") is not True:
            return "unsupported"
        support = observed.get("depth_gt_edge_support_pct")
        if (not np.isscalar(support) or isinstance(support, (bool, np.bool_)) or
                not np.issubdtype(np.asarray(support).dtype, np.number) or
                not np.isfinite(support)):
            return "missing"
        return "applicable" if float(support) >= GT_EDGE_MIN_SUPPORT_PCT else "unsupported"
    if (requirement in {
            "subtitle_region_support_count", "subtitle_region_authored_count"} and
            clip_meta.get("required_gt_subtitle_region") is not True):
        # A mask file is not self-authenticating. Only an explicit source-metadata declaration
        # may opt a clip into subtitle-region scoring; otherwise even a numeric support value is
        # diagnostic residue and the policy must report N/A.
        return "unsupported"
    if requirement in {
            "subtitle_glyph_support_count", "subtitle_glyph_authored_count"}:
        tight_authenticated = (
            clip_meta.get("required_gt_subtitle_tight_mask") is True or
            clip_meta.get("required_gt_subtitle_sanitizer_oracle") is True)
        if not tight_authenticated:
            return "unsupported"
    if requirement in EVIDENCE_SUPPORT_REQUIREMENTS:
        support = observed.get(requirement)
        # Missing/invalid support is not proof of exemption.  Only a measured value below the
        # detector's declared evidence minimum is N/A; enough support requires the metric on that
        # same evidence.
        if (isinstance(support, (bool, np.bool_)) or not np.isscalar(support) or
                not np.issubdtype(np.asarray(support).dtype, np.number) or
                not np.isfinite(support) or float(support) < 0.0):
            return "missing"
        return ("applicable" if float(support) >= EVIDENCE_SUPPORT_REQUIREMENTS[requirement]
                else "unsupported")
    if requirement == "gt_depth":
        return ("applicable" if
                bool(clip_meta.get("gt_depth_kind") or clip_meta.get("required_gt_depth"))
                else "unsupported")
    if requirement == "gt_depth_temporal":
        has_gt = bool(clip_meta.get("gt_depth_kind") or clip_meta.get("required_gt_depth"))
        count = clip_meta.get("source_frame_count")
        return ("applicable" if has_gt and (count is None or count > 1) else "unsupported")
    if requirement == "multi_frame":
        count = clip_meta.get("source_frame_count")
        return "applicable" if count is None or count > 1 else "unsupported"
    if requirement in ("static_support", "flow_support"):
        count = clip_meta.get("source_frame_count")
        if count is not None and count <= 1:
            return "unsupported"
        support = observed.get(requirement)
        # A missing/invalid support measurement on a multi-frame clip is not proof of exemption.
        # Fail closed; only a measured lack of reliable pixels makes the temporal metric N/A.
        if (isinstance(support, (bool, np.bool_)) or not np.isscalar(support) or
                not np.issubdtype(np.asarray(support).dtype, np.number) or
                not np.isfinite(support)):
            return "missing"
        return "applicable" if float(support) >= TEMPORAL_MIN_SUPPORT else "unsupported"
    if requirement == "always":
        return "applicable"
    raise ValueError(f"unknown metric evidence requirement {requirement!r} for {metric}")


def metric_evidence_applicable(
        metric: str,
        spec: dict[str, Any],
        observed: dict[str, Any],
        clip_meta: dict[str, Any] | None = None) -> bool:
    """Whether a metric must be present; missing evidence deliberately fails closed."""
    return metric_evidence_state(metric, spec, observed, clip_meta) != "unsupported"


def metric_value_valid(metrics: dict[str, Any], metric: str) -> bool:
    """True only for finite numeric evidence (booleans are not metric samples)."""
    value = metrics.get(metric)
    return (not isinstance(value, (bool, np.bool_)) and np.isscalar(value)
            and np.issubdtype(np.asarray(value).dtype, np.number)
            and bool(np.isfinite(value)))


def frame_label_evidence(
        row: dict[str, Any],
        metric_specs: dict[str, dict[str, Any]],
        clip_meta: dict[str, Any] | None = None) -> dict[str, Any]:
    """Return a per-frame label vector with explicit validity/support and abstention.

    A model must never learn an invented zero from a detector that had no evidence. Only metrics
    explicitly tagged `label` in thresholds.json are exported. Unsupported evidence is a valid
    N/A state; missing/invalid required evidence makes the frame ineligible for label selection.
    """
    evidence = {}
    missing_required = []
    for metric, spec in metric_specs.items():
        label_role = spec.get("label")
        if label_role is None:
            continue
        requirement = spec.get("requires", "always")
        support = row.get(requirement) if requirement in EVIDENCE_SUPPORT_REQUIREMENTS else None
        requires_support = requirement in EVIDENCE_SUPPORT_REQUIREMENTS
        evidence_state = metric_evidence_state(metric, spec, row, clip_meta)
        support_valid = (not requires_support or
                         (metric_value_valid(row, requirement) and float(support) >= 0.0))
        if evidence_state == "missing":
            state = "missing"
        elif evidence_state == "unsupported":
            state = "unsupported"
        elif metric_value_valid(row, metric):
            state = "valid"
        else:
            state = "missing"
        item = {"role": label_role, "state": state}
        if state == "valid":
            item["value"] = float(row[metric])
        if requirement in EVIDENCE_SUPPORT_REQUIREMENTS:
            item["support_metric"] = requirement
            item["support"] = float(support) if support_valid else None
        evidence[metric] = item
        if state == "missing" and label_role in {"reward", "hard", "risk"}:
            missing_required.append(metric)
    return {"eligible": not missing_required, "missing_required": missing_required,
            "metrics": evidence}


def worst_hard_metric(
        aggregates: dict[str, dict[str, Any]],
        metric: str,
        spec: dict[str, Any],
        clip_ids: Iterable[str]) -> tuple[float, str] | tuple[None, None]:
    """Return the safety-worst finite value and clip; hard constraints are never averaged."""
    values = [(float(aggregates[clip][metric]), clip) for clip in clip_ids
              if clip in aggregates and metric_value_valid(aggregates[clip], metric)]
    if not values:
        return None, None
    choose = min if "hard_min" in spec else max
    return choose(values, key=lambda item: item[0])


def canonical_run_gate(results: dict[str, Any]) -> dict[str, Any]:
    """Return the authoritative run gate represented by ``results.json``.

    Reports are secondary views over a completed evaluator run.  They must not turn an A/B metric
    win into an exportable candidate when the runner rejected missing evidence, a performance or
    quality regression, or a hard constraint.  Validate both the verdict and its supporting lists
    so a malformed/partially-written result fails closed as well.
    """
    meta = results.get("meta")
    run_kind = meta.get("run_kind") if isinstance(meta, dict) else None
    expected_verdict = {
        "baseline-gated": "pass",
        "baseline-update": "pass",
        "comparison-only": "comparison_only",
    }.get(run_kind)
    blockers = []
    for key, kind in (("hard_failures", "hard"),
                      ("evidence_failures", "evidence"),
                      ("regressions", "baseline_or_perf")):
        values = results.get(key)
        if not isinstance(values, list):
            blockers.append({"kind": "invalid_results", "field": key})
        else:
            blockers.extend({"kind": kind, "detail": value} for value in values)
    verdict = results.get("verdict")
    if expected_verdict is None:
        blockers.append({"kind": "invalid_results", "field": "meta.run_kind",
                         "value": run_kind})
    elif verdict != expected_verdict:
        blockers.append({"kind": "verdict", "expected": expected_verdict,
                         "value": verdict})
    return {"passed": not blockers, "run_kind": run_kind, "verdict": verdict,
            "blockers": blockers}


def gate_ab_decision(
        decision: dict[str, Any],
        control_results: dict[str, Any],
        treatment_results: dict[str, Any]) -> dict[str, Any]:
    """Bind an A/B decision to both inputs' canonical evaluator gates."""
    control_gate = canonical_run_gate(control_results)
    treatment_gate = canonical_run_gate(treatment_results)
    gate = {"passed": control_gate["passed"] and treatment_gate["passed"],
            "control": control_gate, "treatment": treatment_gate}
    result = dict(decision)
    result["ab_verdict"] = decision.get("verdict")
    result["canonical_gate"] = gate
    result["screen_candidate"] = (
        decision.get("verdict") == "screen_candidate" and gate["passed"])
    result["perceptual_qualified_candidate"] = (
        result["screen_candidate"]
        and decision.get("perceptual_qualification") == "qualified")
    if not gate["passed"]:
        result["verdict"] = "reject_run_gate"
    return result


def near_mid_frame_mismatch(spec, control, treatment):
    """Check the exact supported frame IDs, including clips with equal support counts."""
    key = spec.get("requires")
    if key not in {"near_mid_pair_count", "near_mid_motion_count", "near_mid_stop_count"}:
        return False
    field = "_" + key + "_frames"
    return control.get(field) != treatment.get(field)


def _comparison_values(
        metric: str,
        spec: dict[str, Any],
        clip: str,
        control: dict[str, dict[str, Any]],
        treatment: dict[str, dict[str, Any]],
        clip_meta: dict[str, dict[str, Any]] | None,
        missing_evidence: list[dict[str, Any]]) -> tuple[float, float] | None:
    """Return the two comparable measurements, recording incomplete evidence once."""
    ca, ta = control.get(clip, {}), treatment.get(clip, {})
    metadata = (clip_meta or {}).get(clip, {})
    control_state = metric_evidence_state(metric, spec, ca, metadata)
    treatment_state = metric_evidence_state(metric, spec, ta, metadata)
    if control_state == treatment_state == "unsupported":
        return None
    invalid_sides = []
    for side, state, values in (("control", control_state, ca),
                                ("treatment", treatment_state, ta)):
        if state != "applicable":
            invalid_sides.append(f"{side}_{state}")
        elif not metric_value_valid(values, metric):
            invalid_sides.append(side)
    if invalid_sides:
        missing_evidence.append({"clip": clip, "metric": metric,
                                 "missing": "+".join(invalid_sides)})
        return None
    if near_mid_frame_mismatch(spec, ca, ta):
        missing_evidence.append({"clip": clip, "metric": metric, "missing": "unmatched_frames"})
        return None
    return ca.get(metric), ta.get(metric)


# Source identity (including GT) of the 24-frame planar speed probe. A different or
# regenerated stimulus must be reviewed again before it can receive this treatment.
FAST_MOTION_SOURCE = "502edfd9695d"


def _planar_speed_probe(
        clip: str, metadata: dict[str, Any], source_digests: dict[str, str] | None,
        control: dict[str, Any], treatment: dict[str, Any]) -> bool:
    """The tiny tail of a nearly flat drawing cannot establish depth direction."""
    peak = "_max_visible_pop_spread_pct"
    return (clip == "fast_motion" and metadata.get("name") == clip
            and metadata.get("content_type") == "synthetic"
            and metadata.get("gt_depth_kind") == "disparity"
            and metadata.get("source_frame_count") == 24
            and (source_digests or {}).get(clip) == FAST_MOTION_SOURCE
            and all(metric_value_valid(side, peak)
                    and metric_value_valid(side, "exact_visible_pop_spread_pct")
                    and 0 <= side["exact_visible_pop_spread_pct"] <= side[peak] <= 0.01
                    for side in (control, treatment)))


def evaluate_ab_decision(
        control: dict[str, dict[str, Any]],
        treatment: dict[str, dict[str, Any]],
        clip_ids: Collection[str],
        metric_specs: dict[str, dict[str, Any]],
        hard_clip_ids: Iterable[str] | None = None,
        clip_meta: dict[str, dict[str, Any]] | None = None, *,
        source_digests: dict[str, str] | None = None) -> dict[str, Any]:
    """Evaluate a feature A/B without collapsing perceptual axes into one score.

    `control` and `treatment` map clip id -> aggregate metrics. Metric specs declare one of:
      hard        absolute safety/integrity constraint; `hard_min` and/or `hard_max` bounds it
      primary     user-visible quality axis; improvements and regressions remain explicit
      diagnostic  reported only; cannot accept or reject a feature

    A primary-axis tradeoff is deliberately not auto-resolved. It needs the configured/user
    priority plus visual or headset evidence rather than cancellation inside a scalar score.
    Passing this function is only an automated screen: perceptual metrics explicitly marked
    experimental may vote conservatively, but they can never produce a perceptually qualified
    candidate or a reusable training label.
    """
    hard_failures = []
    missing_evidence = []
    diagnostic_abstentions = []
    axes = {}
    for clip in hard_clip_ids if hard_clip_ids is not None else clip_ids:
        for metric, spec in metric_specs.items():
            if spec.get("role", "diagnostic") != "hard":
                continue
            metadata = (clip_meta or {}).get(clip, {})
            ca, ta = control.get(clip, {}), treatment.get(clip, {})
            if metric == "exact_polarity_ok" and _planar_speed_probe(
                    clip, metadata, source_digests, ca, ta):
                # Only measured lack of support is diagnostic. A supported treatment
                # still has to pass the absolute hard bound even if the control abstains.
                for side, row in (("control", ca), ("treatment", ta)):
                    state = metric_evidence_state(metric, spec, row, metadata)
                    if state == "unsupported":
                        diagnostic_abstentions.append({
                            "clip": clip, "metric": metric, "missing": side + "_unsupported"})
                    elif state == "missing" or not metric_value_valid(row, metric):
                        missing_evidence.append({"clip": clip, "metric": metric, "missing": side})
                if metric_evidence_state(metric, spec, ta, metadata) != "applicable" or not metric_value_valid(ta, metric):
                    continue
                after = ta[metric]
            else:
                values = _comparison_values(metric, spec, clip, control, treatment, clip_meta, missing_evidence)
                if values is None:
                    continue
                _, after = values
            hard_min = spec.get("hard_min")
            hard_max = spec.get("hard_max")
            if ((hard_min is not None and after < hard_min)
                    or (hard_max is not None and after > hard_max)):
                bounds = {k: v for k, v in (("min", hard_min), ("max", hard_max)) if v is not None}
                hard_failures.append({"clip": clip, "metric": metric,
                                      "value": after, "bounds": bounds,
                                      "scope": spec.get("scope", "perceptual")})
    for clip in clip_ids:
        for metric, spec in metric_specs.items():
            role = spec.get("role", "diagnostic")
            scope = spec.get("scope", "perceptual")
            if role == "hard":
                continue
            if role != "primary" or scope == "conformance":
                continue
            values = _comparison_values(metric, spec, clip, control, treatment, clip_meta, missing_evidence)
            if values is None:
                continue
            before, after = values
            movement = metric_delta_class(before, after, spec)
            if movement == "noise":
                continue
            axis = spec.get("axis", "uncategorized")
            bucket = axes.setdefault(axis, {"improved": [], "regressed": []})
            bucket[movement].append({"clip": clip, "metric": metric,
                                     "before": before, "after": after})

    improved = sum(len(v["improved"]) for v in axes.values())
    regressed = sum(len(v["regressed"]) for v in axes.values())
    if missing_evidence:
        verdict = "reject_evidence"
    elif hard_failures:
        verdict = "reject_hard"
    elif improved and regressed:
        verdict = "tradeoff"
    elif regressed:
        verdict = "reject_primary"
    elif improved:
        verdict = "screen_candidate"
    else:
        verdict = "screen_neutral"
    perceptual_specs = {
        metric: spec for metric, spec in metric_specs.items()
        if spec.get("scope") == "perceptual" and spec.get("label") is not None
    }
    experimental_perceptual = sorted(
        metric for metric, spec in perceptual_specs.items()
        if spec.get("label_status") != "qualified")
    perceptual_qualification = (
        "qualified" if perceptual_specs and not experimental_perceptual else "experimental")
    return {"verdict": verdict, "hard_failures": hard_failures,
            "conformance_failures": [item for item in hard_failures
                                     if item.get("scope") == "conformance"],
            "perceptual_bound_failures": [item for item in hard_failures
                                          if item.get("scope") != "conformance"],
            "missing_evidence": missing_evidence, "axes": axes,
            "diagnostic_abstentions": diagnostic_abstentions,
            "improved": improved, "regressed": regressed,
            "perceptual_qualification": perceptual_qualification,
            "experimental_perceptual_metrics": experimental_perceptual}


def aggregate(rows: list[dict[str, Any]]) -> dict[str, Any]:
    # Union of keys across ALL rows: a metric missing from frame 0 (e.g. its depth file failed)
    # must not silently vanish from every aggregate.
    keys = sorted({k for r in rows for k in r if not k.startswith("_")})
    agg = {}
    for k in keys:
        vals = [r[k] for r in rows if k in r]
        if vals:
            # A one-frame comfort/integrity failure cannot be averaged away by a clean clip.
            agg[k] = float(max(vals) if k in HARD_MAX_AGG else
                           min(vals) if k in HARD_MIN_AGG else
                           sum(vals) if k in SUM_AGG else np.mean(vals))
    agg["_n"] = len(rows)
    agg["_models"] = sorted({r.get("_model", "") for r in rows})
    return agg
