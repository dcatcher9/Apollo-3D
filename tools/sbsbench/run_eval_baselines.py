"""Checks of the committed baseline manifests and snapshot that run_eval compares a run against."""

from __future__ import annotations

import json
import os
import re
from typing import Any, Collection, Iterable, Mapping

from run_eval_schema import BASELINE_SNAPSHOT_SCHEMA, RETIRED_BASELINE_META_KEYS, sha256_json


def _validate_baseline_manifest(
        baseline: Any,
        clip: str,
        source: str,
        required_common: dict[str, Any],
        clip_hashes: dict[str, str]) -> None:
    """Validate one baseline manifest against the exact candidate evaluation contract."""
    if not isinstance(baseline, dict):
        raise ValueError(f"committed baseline {source} must be an object")
    meta = baseline.get("meta")
    if not isinstance(meta, dict):
        raise ValueError(f"committed baseline {source} has no metadata object")
    if not isinstance(baseline.get("aggregate"), dict):
        raise ValueError(f"committed baseline {source} has no aggregate object")
    if not isinstance(baseline.get("perf_ms"), dict):
        raise ValueError(f"committed baseline {source} has no perf_ms object")
    if meta.get("extra_args") != []:
        raise ValueError(
            f"{clip}: committed baseline is non-canonical: "
            f"extra_args={meta.get('extra_args')!r}; regenerate without --extra")
    if meta.get("git_dirty") is not False:
        raise ValueError(
            f"{clip}: committed baseline was produced from a dirty or unauthenticated worktree")
    retired = sorted(RETIRED_BASELINE_META_KEYS.intersection(meta))
    if retired:
        raise ValueError(
            f"{clip}: committed baseline still claims retired Host SBS V1 controls {retired}; "
            "regenerate it with the canonical V2 evaluator")
    required = {**required_common, "clip_sha1": clip_hashes[clip]}
    mismatches = {}
    for key, value in required.items():
        actual = meta.get(key)
        if key == "observation_timeline_artifacts":
            # A canonical baseline may contain additional clips. Only this clip's clock
            # qualifies its pixels; unrelated corpus clocks must not invalidate a subset run.
            actual = actual.get(clip) if isinstance(actual, dict) else None
            value = value.get(clip) if isinstance(value, dict) else None
        if actual != value:
            mismatches[key] = (actual, value)
    if mismatches:
        raise ValueError(
            f"{clip}: baseline context is stale/incompatible: {mismatches}. "
            "Re-run with --update-baselines only after verifying the new eval contract.")


def preflight_baselines(
        base_dir: str | os.PathLike[str],
        clips: Iterable[str],
        required_common: dict[str, Any],
        clip_hashes: dict[str, str]) -> dict[str, Any]:
    """Validate every committed baseline before starting a harness subprocess."""
    baselines = {}
    for clip in clips:
        path = os.path.join(base_dir, clip + ".json")
        try:
            with open(path, encoding="utf-8") as baseline_file:
                baseline = json.load(baseline_file)
        except (OSError, ValueError) as exc:
            raise ValueError(f"cannot load committed baseline {path}: {exc}") from exc
        _validate_baseline_manifest(
            baseline, clip, path, required_common, clip_hashes)
        baselines[clip] = baseline
    return baselines


def clips_requiring_committed_baselines(clips: Collection[str], clip_metadata: Mapping[str, Any]) -> list[str]:
    """Return the scored clips whose decision authority includes a numeric baseline.

    Every scored clip requires one, and every scored clip must carry source metadata: no
    evaluation role waives its committed baseline.
    """
    missing_metadata = [clip for clip in clips if clip not in clip_metadata]
    if missing_metadata:
        raise ValueError(
            f"missing source metadata for scored clip(s): {missing_metadata}")
    return list(clips)


def validate_baseline_snapshot(
        snapshot: Any,
        clips: Collection[str],
        required_common: dict[str, Any],
        clip_hashes: dict[str, str]) -> dict[str, Any]:
    """Authenticate and validate a frozen baseline snapshot, returning its manifests."""
    if not isinstance(snapshot, dict) or snapshot.get("schema") != BASELINE_SNAPSHOT_SCHEMA:
        raise ValueError(
            f"baseline snapshot schema must be {BASELINE_SNAPSHOT_SCHEMA}")
    entries = snapshot.get("clips")
    if not isinstance(entries, dict) or set(entries) != set(clips):
        raise ValueError(
            "baseline snapshot clips must exactly cover the baseline-required clip set")
    baselines = {}
    for clip in clips:
        entry = entries[clip]
        if not isinstance(entry, dict):
            raise ValueError(f"baseline snapshot clips.{clip} must be an object")
        manifest = entry.get("manifest")
        digest = entry.get("manifest_sha256")
        if not isinstance(digest, str) or digest != sha256_json(manifest):
            raise ValueError(f"baseline snapshot clips.{clip} manifest digest mismatch")
        source_digest = entry.get("source_file_sha256")
        if (not isinstance(source_digest, str) or
                not re.fullmatch(r"[0-9a-f]{64}", source_digest)):
            raise ValueError(
                f"baseline snapshot clips.{clip} has invalid source-file provenance")
        _validate_baseline_manifest(
            manifest, clip, f"snapshot:{clip}", required_common, clip_hashes)
        baselines[clip] = manifest
    return baselines


def baseline_required_context(candidate_meta: dict[str, Any]) -> dict[str, Any]:
    """Project candidate metadata onto the contract required of its canonical baseline."""
    return {
        "mode": "canonical-v2",
        "run_kind": "baseline-update",
        "suite": candidate_meta.get("suite"),
        "model": candidate_meta.get("model"),
        "depth_model_url": candidate_meta.get("depth_model_url"),
        "preprocess_source_closure_sha256":
            candidate_meta.get("preprocess_source_closure_sha256"),
        "parallax_v2_source_closure_sha256":
            candidate_meta.get("parallax_v2_source_closure_sha256"),
        "parallax_v2_renderer_source_closure_sha256":
            candidate_meta.get("parallax_v2_renderer_source_closure_sha256"),
        "eval_schema": candidate_meta.get("eval_schema"),
        "depth_step": candidate_meta.get("depth_step"),
        "depth_compensation": candidate_meta.get("depth_compensation"),
        # Inference-producing runs require the joined CUDA wrapper. Reference replays that run no
        # TensorRT inference record false; those two provenance classes are not interchangeable.
        "cuda_graph": candidate_meta.get("cuda_graph"),
        "parallax_v2_render": candidate_meta.get("parallax_v2_render"),
        "parallax_v2_live": candidate_meta.get("parallax_v2_live"),
        "conf_sha256": candidate_meta.get("conf_sha256"),
        "metric_sha256": candidate_meta.get("metric_sha256"),
        "metric_runtime": candidate_meta.get("metric_runtime"),
        "observation_timeline_artifacts": candidate_meta.get("observation_timeline_artifacts"),
    }


_NO_CUDA_GRAPH_BASELINE = object()


def validate_cuda_graph_execution_mode(
        requested: Any,
        captured: Any,
        baseline_captured: Any = _NO_CUDA_GRAPH_BASELINE) -> bool:
    """Fail closed when requested, observed, or baseline TensorRT launch modes differ."""
    if not isinstance(requested, bool):
        raise ValueError("cuda_graph request must be boolean")
    if not isinstance(captured, bool):
        raise ValueError("cuda_graph_captured must be a boolean harness result")
    if captured != requested:
        raise ValueError(
            "CUDA graph execution did not match the requested mode "
            f"(requested={requested}, captured={captured}); refusing to mix "
            "joined-wrapper and no-inference/invalid execution provenance")
    if baseline_captured is not _NO_CUDA_GRAPH_BASELINE:
        if not isinstance(baseline_captured, bool):
            raise ValueError(
                "committed baseline cuda_graph_captured must be boolean")
        if baseline_captured != captured:
            raise ValueError(
                "committed baseline CUDA graph execution mode differs from the "
                f"candidate (baseline={baseline_captured}, candidate={captured})")
    return captured
