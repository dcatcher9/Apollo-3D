"""Per-clip metric gates, frame labels and evidence failures of an evaluation run."""

from __future__ import annotations

import json
import os
from typing import Any, Iterable

import sbsbench
import direct_geometry_contract as direct_geometry
from run_eval_schema import TRAINING_LABEL_ROLES, TRAINING_LABEL_STATUS


def metric_exempt_for_clip(spec: dict[str, Any], clip_meta: dict[str, Any]) -> bool:
    """Expected-flat clips diagnose false stereo instead of gating the stereo-volume axis."""
    return bool(clip_meta.get("expected_flat")) and spec.get("axis") == "stereo"


def score_clip_gates(
        rows: list[dict[str, Any]],
        agg: dict[str, Any],
        thresholds: dict[str, Any],
        clip_meta: dict[str, Any]) -> tuple[dict[str, dict[str, Any]], list[dict[str, Any]], list[dict[str, Any]]]:
    """Return worst-frame evidence, absolute issues, and hard failures for one clip."""
    worst, issues, hard_failures = {}, [], []
    for metric, spec in thresholds["metrics"].items():
        if metric_exempt_for_clip(spec, clip_meta):
            continue
        row_states = [(row, sbsbench.metric_evidence_state(
            metric, spec, row, clip_meta)) for row in rows]
        applicable_rows = [row for row, state in row_states if state == "applicable"]
        clip_state = sbsbench.metric_evidence_state(metric, spec, agg, clip_meta)
        if not applicable_rows and clip_state == "unsupported":
            continue
        if spec.get("role") == "hard":
            missing_rows = [row.get("_frame_id", index)
                            for index, (row, state) in enumerate(row_states)
                            if state == "missing" or
                            (state == "applicable" and
                             not sbsbench.metric_value_valid(row, metric))]
            if (missing_rows or clip_state == "missing" or
                    (clip_state == "applicable" and
                     not sbsbench.metric_value_valid(agg, metric))):
                hard_failures.append({
                    "metric": metric, "value": None, "missing": True,
                    "missing_frames": missing_rows,
                    "hard_min": spec.get("hard_min"), "hard_max": spec.get("hard_max")})
                continue
        frame_key = metric if any(metric in row for row in rows) else (
            metric[:-4] if metric.endswith(("_p50", "_p95")) else metric)
        values = [(row.get(frame_key), row.get("_frame_id", i))
                  for i, row in enumerate(applicable_rows)
                  if sbsbench.metric_value_valid(row, frame_key)]
        if values:
            choose = min if spec.get("better") == "higher" else max
            value, frame = choose(values)
            worst[metric] = {"frame": frame, "worst_value": round(value, 3)}
        if ("trigger" in spec and sbsbench.metric_value_valid(agg, metric)
                and agg[metric] > spec["trigger"]):
            issues.append({"metric": metric, "trigger": spec["trigger"],
                           **worst.get(metric, {}), "value": round(agg[metric], 3)})
        if ("trigger_min" in spec and sbsbench.metric_value_valid(agg, metric)
                and agg[metric] < spec["trigger_min"]):
            issues.append({"metric": metric, "trigger_min": spec["trigger_min"],
                           **worst.get(metric, {}), "value": round(agg[metric], 3)})
        if spec.get("role") == "hard" and sbsbench.metric_value_valid(agg, metric):
            if sbsbench.metric_gate_failed(agg[metric], agg[metric], spec):
                hard_failures.append({"metric": metric, **worst.get(metric, {}),
                                      "value": round(agg[metric], 3),
                                      "hard_min": spec.get("hard_min"),
                                      "hard_max": spec.get("hard_max")})
    return worst, issues, hard_failures


def training_label_manifest(thresholds: dict[str, Any]) -> dict[str, Any]:
    """Describe label candidates without allowing an omitted/typoed status to opt in.

    Evaluation roles are intentionally independent from model-label qualification. A metric may
    remain a hard/primary run gate while its label is experimental or while it has no label role
    at all. Only the exact literal status ``qualified`` crosses this boundary.
    """
    qualified, excluded = [], []
    for metric, spec in thresholds["metrics"].items():
        label_role = spec.get("label")
        if label_role is None:
            continue
        item = {
            "metric": metric,
            "role": label_role,
            "status": spec.get("label_status", "unqualified"),
        }
        if item["status"] == TRAINING_LABEL_STATUS:
            if spec.get("scope") != "perceptual":
                raise ValueError(
                    f"qualified training metric {metric!r} must have perceptual scope")
            if label_role not in TRAINING_LABEL_ROLES:
                raise ValueError(
                    f"qualified training metric {metric!r} has invalid label role {label_role!r}")
            if spec.get("role") not in {"hard", "primary", "diagnostic"}:
                raise ValueError(
                    f"qualified training metric {metric!r} has invalid evaluator role")
            # Validate the requirement name without allowing the metric's value to authenticate it.
            sbsbench.metric_evidence_state(metric, spec, {}, {})
            qualified.append(item)
        else:
            excluded.append(item)
    return {
        "required_status": TRAINING_LABEL_STATUS,
        "qualified_metrics": qualified,
        "excluded_metrics": excluded,
    }


def build_frame_records(
        rows: list[dict[str, Any]],
        thresholds: dict[str, Any],
        clip_meta: dict[str, Any]) -> list[dict[str, Any]]:
    """Serialize only policy metrics/evidence; export only explicitly qualified labels.

    Detector debug scalars (sub-components, legacy aliases, raw residuals) remain available to
    their standalone validators but must not silently become DA-V2 training features merely
    because they happened to be emitted by a measurement helper.
    """
    metric_specs = thresholds["metrics"]
    policy_names = set(metric_specs)
    evidence_names = {
        spec.get("requires") for spec in metric_specs.values()
        if isinstance(spec.get("requires"), str)
    }
    serialized_names = policy_names | evidence_names
    records = []
    for position, row in enumerate(rows):
        numeric = {key: float(value) for key, value in row.items()
                   if key in serialized_names and sbsbench.metric_value_valid(row, key)}
        labels = canonical_frame_labels(numeric, thresholds, clip_meta)
        records.append({
            "frame_id": row.get("_frame_id", position),
            "metrics": numeric,
            "labels": labels,
        })
    return records


def canonical_frame_labels(
        numeric: dict[str, float],
        thresholds: dict[str, Any],
        clip_meta: dict[str, Any]) -> dict[str, Any]:
    """Rebuild the only reusable label object from serialized metric evidence.

    Keeping this derivation shared by the writer and the verifier prevents an edited/stale
    ``labels`` object from becoming training truth merely because its JSON shape looks valid.
    """
    manifest = training_label_manifest(thresholds)
    qualified_names = {item["metric"] for item in manifest["qualified_metrics"]}
    qualified_specs = {
        metric: spec for metric, spec in thresholds["metrics"].items()
        if metric in qualified_names
    }
    labels = sbsbench.frame_label_evidence(numeric, qualified_specs, clip_meta)
    valid_count = sum(item.get("state") == "valid"
                      for item in labels["metrics"].values())
    labels["required_status"] = TRAINING_LABEL_STATUS
    labels["qualified_metric_count"] = len(qualified_specs)
    labels["valid_metric_count"] = valid_count
    if not qualified_specs:
        labels["eligible"] = False
        labels["reason"] = "no_qualified_training_labels"
    elif valid_count == 0:
        labels["eligible"] = False
        labels["reason"] = "no_valid_qualified_training_labels"
    return labels


def summarize_frame_labels(frame_records: list[dict[str, Any]], thresholds: dict[str, Any]) -> dict[str, Any]:
    """Return backward-compatible counts plus the run's qualification manifest."""
    manifest = training_label_manifest(thresholds)
    return {
        "eligible_frames": sum(record["labels"]["eligible"] for record in frame_records),
        "abstained_frames": sum(not record["labels"]["eligible"]
                                for record in frame_records),
        "total_frames": len(frame_records),
        **manifest,
    }


_TEMPORAL_AGGREGATE_FRAME_METRICS = {
    "static_jitter_p95": "static_jitter",
    "flow_temporal_p95": "flow_temporal",
    "depth_gt_lag_f1_p95": "depth_gt_lag_f1",
}


def primary_evidence_failures(
        current: dict[str, Any],
        thresholds: dict[str, Any],
        clip: str,
        clip_meta: dict[str, Any],
        baseline: dict[str, Any] | None = None,
        worst: dict[str, dict[str, Any]] | None = None,
        rows: list[dict[str, Any]] | None = None) -> list[dict[str, Any]]:
    """Fail closed when an applicable primary metric is unavailable for a decision.

    `requires` in thresholds.json makes conditional evidence explicit.  A baseline comparison
    requires the metric on both sides; a fresh comparison/baseline update requires it in the
    current run.  This prevents a metric implementation failure from becoming a neutral result.
    """
    worst = worst or {}
    failures = []
    for metric, spec in thresholds["metrics"].items():
        if spec.get("role") != "primary" or metric_exempt_for_clip(spec, clip_meta):
            continue
        current_state = sbsbench.metric_evidence_state(metric, spec, current, clip_meta)
        baseline_state = (sbsbench.metric_evidence_state(
            metric, spec, baseline, clip_meta) if baseline is not None else None)
        if current_state == "unsupported" and (
                baseline is None or baseline_state == "unsupported"):
            continue
        missing = []
        if baseline is not None:
            if baseline_state != "applicable":
                missing.append(f"baseline_{baseline_state}")
            elif not sbsbench.metric_value_valid(baseline, metric):
                missing.append("baseline")
        if current_state != "applicable":
            missing.append(f"current_{current_state}")
        elif not sbsbench.metric_value_valid(current, metric):
            missing.append("current")
        missing_frames = []
        if rows:
            frame_metric = _TEMPORAL_AGGREGATE_FRAME_METRICS.get(metric, metric)
            # Temporal p95 metrics summarize transitions, not frames. Frame zero has no previous
            # image and is structurally inapplicable even though the clip itself is multi-frame.
            # Validate the underlying transition value on subsequent rows instead of looking for
            # an aggregate ``*_p95`` key that can never exist on an individual frame.
            frame_rows = rows[1:] if frame_metric != metric else rows
            missing_frames = [
                row.get("_frame_id", index + (1 if frame_metric != metric else 0))
                for index, row in enumerate(frame_rows)
                if (sbsbench.metric_evidence_state(metric, spec, row, clip_meta) == "missing"
                    or (sbsbench.metric_evidence_state(metric, spec, row, clip_meta)
                        == "applicable"
                        and not sbsbench.metric_value_valid(row, frame_metric)))]
            if missing_frames and "current" not in missing:
                missing.append("current_frames")
        if not missing:
            continue
        item = {"clip": clip, "metric": metric, "missing": True,
                "source": "+".join(missing), **worst.get(metric, {})}
        if missing_frames:
            item["missing_frames"] = missing_frames
        if baseline is not None and sbsbench.metric_value_valid(baseline, metric):
            item["baseline"] = round(baseline[metric], 3)
        failures.append(item)
    return failures


def perf_evidence_failures(
        base: dict[str, Any] | None,
        current: dict[str, Any],
        thresholds: dict[str, Any],
        clip: str) -> list[dict[str, Any]]:
    """Return missing/invalid performance evidence before comparing numeric regressions."""
    failures = []
    for metric in thresholds["perf_ms"]:
        baseline_value = base.get(metric) if base is not None else None
        baseline_valid = base is not None and sbsbench.metric_value_valid(base, metric)
        current_valid = sbsbench.metric_value_valid(current, metric)
        if base is not None and not baseline_valid:
            failures.append({"clip": clip, "metric": "perf:" + metric,
                             "missing": True, "source": "baseline"})
        if not current_valid:
            item = {"clip": clip, "metric": "perf:" + metric,
                    "missing": True, "source": "current"}
            if baseline_valid:
                item["baseline"] = round(baseline_value, 3)
            failures.append(item)
    return failures


def load_perf_metrics(path: str | os.PathLike[str]) -> dict[str, Any]:
    """Load harness medians without inventing zero-cost samples for missing evidence."""
    if not os.path.exists(path):
        return {}
    try:
        with open(path, encoding="utf-8") as perf_file:
            payload = json.load(perf_file)
    except (OSError, ValueError) as exc:
        raise ValueError(f"cannot load performance evidence {path}: {exc}") from exc
    if not isinstance(payload, dict) or not isinstance(payload.get("stages"), dict):
        raise ValueError(f"invalid performance evidence {path}: stages must be an object")
    return {name: stage.get("p50_ms") if isinstance(stage, dict) else None
            for name, stage in payload["stages"].items()}


def _first_result_mismatch(observed: Any, expected: Any, path: str = "results") -> str | None:
    """Return the first deterministic structural mismatch between JSON-compatible values."""
    if isinstance(observed, dict) and isinstance(expected, dict):
        observed_keys = set(observed)
        expected_keys = set(expected)
        if observed_keys != expected_keys:
            missing = sorted(expected_keys - observed_keys)
            extra = sorted(observed_keys - expected_keys)
            return f"{path} keys differ: missing={missing}, extra={extra}"
        for key in sorted(expected_keys):
            mismatch = _first_result_mismatch(
                observed[key], expected[key], f"{path}.{key}")
            if mismatch:
                return mismatch
        return None
    if isinstance(observed, list) and isinstance(expected, list):
        if len(observed) != len(expected):
            return f"{path} length differs: {len(observed)} != {len(expected)}"
        for index, (actual_item, expected_item) in enumerate(zip(observed, expected)):
            mismatch = _first_result_mismatch(
                actual_item, expected_item, f"{path}[{index}]")
            if mismatch:
                return mismatch
        return None
    if observed != expected:
        return f"{path} differs: recorded={observed!r}, remeasured={expected!r}"
    return None


def _require_matching_result(observed: Any, expected: Any, path: str) -> None:
    mismatch = _first_result_mismatch(observed, expected, path)
    if mismatch:
        raise ValueError(mismatch)


_DIRECT_GEOMETRY_DESCRIPTOR_V6 = direct_geometry.GEOMETRY_DESCRIPTOR
_DIRECT_GEOMETRY_MANIFEST_V6 = direct_geometry.MANIFEST_HEADER


def validate_direct_parallax_manifest(
        artifact_dir: str,
        contract: dict[str, Any],
        source_ids: Iterable[int],
        depth_files: dict[int, str] | None = None) -> dict[str, Any]:
    """Authenticate schema-25 displacement plus diagnostic canonical-depth artifacts."""

    validated = direct_geometry.validate_artifacts(artifact_dir, contract, source_ids)
    if depth_files is not None and depth_files != validated["depth_files"]:
        raise ValueError("direct-parallax canonical-depth artifact set is incomplete or ambiguous")
    return validated["manifest"]
