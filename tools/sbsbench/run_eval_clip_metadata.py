"""Readers and validators of a benchmark clip's metadata: preprocess identity, whole-clip model artifacts and
subtitle ground truth.
"""

from __future__ import annotations

import glob
import json
import os
import re
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

import sbsbench
import direct_geometry_contract as direct_geometry
import whole_clip_raw_contract
import prod_zipdepth_convex2x_diagnostics_contract as convex2x_diagnostics
from depth_coordinate_v2_contract import MODEL_CALIBRATIONS
from run_eval_schema import CONTENT_TYPES, EVAL_SCHEMA


def validate_preprocess_identity_meta(meta: Any) -> None:
    """Fail closed on preprocessing identity, including valid abstention.

    Every run records the source closure actually consumed by the runtime shader compiler.  A
    profile/calibration pair is present only when that closure and the complete model identity
    match one generated V2 calibration; otherwise both fields must explicitly be null.
    """
    if not isinstance(meta, dict):
        raise ValueError("results.meta must be an object")
    required_keys = {
        "preprocess_profile", "preprocess_source_closure_sha256",
        "depth_coordinate_v2_calibration_id",
    }
    if not required_keys.issubset(meta):
        raise ValueError(f"schema-{EVAL_SCHEMA} results omit preprocessing identity fields")
    source_digest = meta["preprocess_source_closure_sha256"]
    if (not isinstance(source_digest, str) or
            re.fullmatch(r"[0-9a-f]{64}", source_digest) is None):
        raise ValueError("preprocess source closure must be lowercase SHA-256")
    profile = meta["preprocess_profile"]
    calibration_id = meta["depth_coordinate_v2_calibration_id"]
    if profile is None or calibration_id is None:
        if profile is not None or calibration_id is not None:
            raise ValueError("preprocess profile and V2 calibration ID must abstain together")
        return
    if (not isinstance(profile, str) or not profile or
            not isinstance(calibration_id, str) or not calibration_id):
        raise ValueError("authenticated preprocessing identity strings must be non-empty")
    matches = [
        calibration for calibration in MODEL_CALIBRATIONS
        if calibration.calibration_id == calibration_id and
        calibration.depth_model == meta.get("model") and
        calibration.depth_model_url == meta.get("depth_model_url") and
        calibration.onnx_sha256 == meta.get("onnx_sha256") and
        calibration.preprocess.profile == profile and
        calibration.preprocess.source_closure_sha256 == source_digest
    ]
    if len(matches) != 1:
        raise ValueError(
            "preprocessing identity does not resolve to one generated V2 calibration")


def finalize_whole_clip_raw_identity(meta: dict[str, Any], manifests: Any) -> dict[str, dict[str, Any]]:
    """Publish a run-level calibration only when every clip has one identical identity/shape."""

    if not isinstance(manifests, dict) or not manifests:
        raise ValueError("whole-clip run has no per-clip raw artifact identities")
    identities = []
    summaries = {}
    for clip, manifest in manifests.items():
        whole_clip_raw_contract.validate_manifest(manifest)
        identity = manifest["producer_model_identity"]
        identities.append(identity)
        summaries[clip] = {
            "calibration_status": manifest["calibration_status"],
            "calibration_id": manifest["calibration_id"],
            "preprocess_profile": identity["preprocess_profile"],
            "raw_shape": manifest["raw_shape"],
        }
    invariant_keys = (
        "model", "depth_model_url", "onnx_sha256", "preprocess_profile",
        "preprocess_source_closure_sha256",
    )
    first = identities[0]
    if (any(any(identity[key] != first[key] for key in invariant_keys)
            for identity in identities[1:]) or
            first["model"] != meta.get("model") or
            first["onnx_sha256"] != meta.get("onnx_sha256") or
            first["preprocess_source_closure_sha256"] !=
            meta.get("preprocess_source_closure_sha256")):
        raise ValueError("whole-clip harnesses disagree on their runtime model identity")
    meta["depth_model_url"] = first["depth_model_url"]
    calibrations = [
        calibration for calibration in MODEL_CALIBRATIONS
        if (calibration.depth_model == first["model"] and
            calibration.depth_model_url == first["depth_model_url"] and
            calibration.onnx_sha256 == first["onnx_sha256"] and
            calibration.preprocess.profile == first["preprocess_profile"] and
            calibration.preprocess.source_closure_sha256 ==
            first["preprocess_source_closure_sha256"])
    ]
    if len(calibrations) == 1:
        meta["depth_coordinate_v2_calibration_id"] = calibrations[0].calibration_id
        meta["preprocess_profile"] = calibrations[0].preprocess.profile
    else:
        meta["depth_coordinate_v2_calibration_id"] = None
        meta["preprocess_profile"] = None
    shapes = {
        (manifest["raw_shape"]["width"], manifest["raw_shape"]["height"])
        for manifest in manifests.values()
        if manifest["calibration_status"] == "calibrated"
    }
    if (len(shapes) == 1 and
            all(manifest["calibration_status"] == "calibrated"
                for manifest in manifests.values())):
        width, height = next(iter(shapes))
        meta["depth_coordinate_v2_raw_shape"] = {"height": height, "width": width}
    else:
        meta["depth_coordinate_v2_raw_shape"] = None
    return summaries


def authenticate_whole_clip_model_artifacts(
        meta: Any,
        clip_frame_ids: Any,
        run_dir: str | os.PathLike[str]) -> dict[str, Any]:
    """Authenticate raw fields first, then require fused evidence from their actual grid.

    Top-level composite metadata is not allowed to decide whether diagnostics are required: it is
    editable results metadata and could simply be removed alongside the diagnostic manifests.  An
    exact single-high grid, recomputed while authenticating each raw manifest, instead makes the
    active schema-2 model-boundary evidence mandatory.
    """

    if not isinstance(meta, dict):
        raise ValueError("results.meta must be an object")
    if (not isinstance(clip_frame_ids, dict) or not clip_frame_ids or
            any(not isinstance(clip, str) or not clip for clip in clip_frame_ids)):
        raise ValueError("whole-clip authentication requires a non-empty clip/frame mapping")
    clips = set(clip_frame_ids)
    raw_manifests = meta.get(whole_clip_raw_contract.RESULTS_META_KEY)
    diagnostic_manifests = meta.get(convex2x_diagnostics.RESULTS_META_KEY)
    ordinary_run = meta.get("warp_input") != direct_geometry.WARP_INPUT
    if not ordinary_run:
        if raw_manifests is not None or diagnostic_manifests is not None:
            raise ValueError(
                "whole-clip raw/fused manifests are invalid for direct-geometry runs")
        return {}
    if not isinstance(raw_manifests, dict) or set(raw_manifests) != clips:
        raise ValueError(
            f"meta.{whole_clip_raw_contract.RESULTS_META_KEY} must exactly cover "
            "the ordinary scored clip set")

    capture_grids = {}
    for clip in clip_frame_ids:
        try:
            capture_grids[clip] = (
                whole_clip_raw_contract.authenticate_manifest_capture_grid(
                    Path(run_dir) / clip, raw_manifests[clip], clip_frame_ids[clip]))
        except (OSError, ValueError) as exc:
            raise ValueError(
                f"clips.{clip}: cannot authenticate whole-clip raw artifacts: {exc}") from exc

    high_clips = {
        clip for clip, grid in capture_grids.items()
        if grid == whole_clip_raw_contract.SINGLE_HIGH_CAPTURE_GRID
    }
    if high_clips and high_clips != clips:
        raise ValueError(
            "single-high raw manifests must cover the exact ordinary scored clip set")

    diagnostic_required = bool(high_clips)
    if diagnostic_required and not isinstance(meta.get("composite_runtime_provenance"), dict):
        raise ValueError(
            "authenticated single-high raw artifacts require composite runtime provenance")
    if diagnostic_required and (
            not isinstance(diagnostic_manifests, dict) or
            set(diagnostic_manifests) != clips):
        raise ValueError(
            f"meta.{convex2x_diagnostics.RESULTS_META_KEY} must exactly cover "
            "the authenticated single-high clip set")
    if diagnostic_manifests is None:
        return capture_grids
    if (not isinstance(diagnostic_manifests, dict) or
            set(diagnostic_manifests) != clips or
            not isinstance(meta.get("composite_runtime_provenance"), dict)):
        raise ValueError("fused diagnostic metadata is incomplete or malformed")

    composite_runtime = meta["composite_runtime_provenance"]
    for clip in clip_frame_ids:
        diagnostic_manifest = diagnostic_manifests[clip]
        if (diagnostic_required and
                (not isinstance(diagnostic_manifest, dict) or
                 diagnostic_manifest.get("schema") != convex2x_diagnostics.MANIFEST_SCHEMA)):
            raise ValueError(
                f"clips.{clip}: authenticated single-high raw artifacts require "
                "schema-2 fused diagnostics")
        try:
            convex2x_diagnostics.authenticate_manifest_files(
                Path(run_dir) / clip, diagnostic_manifest, clip_frame_ids[clip],
                composite_runtime)
        except (OSError, ValueError) as exc:
            raise ValueError(
                f"clips.{clip}: cannot authenticate fused diagnostics: {exc}") from exc
        if diagnostic_required:
            raw_manifest = raw_manifests[clip]
            producer = raw_manifest["producer_model_identity"]
            expected_embedded = {
                key: producer[key]
                for key in (
                    "model", "depth_model_url", "onnx_sha256", "preprocess_profile",
                    "preprocess_source_closure_sha256")
            }
            expected_output = {
                "width": raw_manifest["raw_shape"]["width"],
                "height": raw_manifest["raw_shape"]["height"],
                "channels": 1,
            }
            if (diagnostic_manifest.get("tensor_shapes", {}).get("output") !=
                    expected_output or
                    diagnostic_manifest.get("embedded_dav2_provenance") !=
                    expected_embedded):
                raise ValueError(
                    f"clips.{clip}: schema-2 fused diagnostics do not bind the "
                    "authenticated high raw field")
    return capture_grids


def validate_subtitle_transition_contract(path: str | os.PathLike[str], contract: Any) -> dict[str, Any]:
    """Validate the authored high-resolution subtitle transition schedule exactly."""
    expected_keys = {
        "kind", "source_size_px", "detector_target_size_px",
        "authored_glyph_stroke_width_px", "authored_outline_radius_px",
        "outside_overlay_rgb_delta_threshold",
        "subtitle_only_outside_overlay_max_changed_fraction",
        "broad_scene_cut_outside_overlay_min_changed_fraction",
        "empty_frame_ranges", "appear_frames", "subtitle_only_replacement_frames",
        "disappear_frames", "broad_scene_cut_frames",
        "overlay_replacement_at_scene_cut_frames", "subtitle_state_by_frame",
        "scene_state_by_frame",
    }
    if not isinstance(contract, dict) or set(contract) != expected_keys:
        raise ValueError(
            "subtitle_transition_contract must be an exact object with keys "
            f"{sorted(expected_keys)!r}")
    if contract.get("kind") != "highres-empty-appear-replace-disappear-hard-cut":
        raise ValueError("unsupported subtitle_transition_contract kind")

    def positive_pair(name):
        value = contract.get(name)
        if (not isinstance(value, list) or len(value) != 2 or
                any(not isinstance(item, int) or isinstance(item, bool) or item <= 0
                    for item in value)):
            raise ValueError(f"subtitle_transition_contract {name} must be two positive integers")
        return value

    source_size = positive_pair("source_size_px")
    detector_size = positive_pair("detector_target_size_px")
    if any(target > source for target, source in zip(detector_size, source_size)):
        raise ValueError(
            "subtitle_transition_contract detector target cannot exceed source size")
    for name in ("authored_glyph_stroke_width_px", "authored_outline_radius_px"):
        value = contract.get(name)
        if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
            raise ValueError(f"subtitle_transition_contract {name} must be a positive integer")
    rgb_delta_threshold = contract.get("outside_overlay_rgb_delta_threshold")
    if (not isinstance(rgb_delta_threshold, int) or isinstance(rgb_delta_threshold, bool) or
            not 1 <= rgb_delta_threshold <= 255):
        raise ValueError(
            "subtitle_transition_contract outside_overlay_rgb_delta_threshold must be an "
            "integer in [1, 255]")

    fractions = {}
    for name in (
            "subtitle_only_outside_overlay_max_changed_fraction",
            "broad_scene_cut_outside_overlay_min_changed_fraction"):
        value = contract.get(name)
        if (not isinstance(value, (int, float)) or isinstance(value, bool) or
                not np.isfinite(value) or not 0.0 <= float(value) <= 1.0):
            raise ValueError(
                f"subtitle_transition_contract {name} must be finite and within [0, 1]")
        fractions[name] = float(value)
    if (fractions["subtitle_only_outside_overlay_max_changed_fraction"] >=
            fractions["broad_scene_cut_outside_overlay_min_changed_fraction"]):
        raise ValueError(
            "subtitle_transition_contract subtitle-only maximum must be below broad-cut minimum")

    source_by_id = sbsbench.indexed_files(os.path.join(path, "frame_*.*"), "frame_")
    source_by_id = {
        frame_id: frame_path for frame_id, frame_path in source_by_id.items()
        if frame_path.lower().endswith((".png", ".jpg", ".jpeg"))
    }
    frame_count = len(source_by_id)
    if set(source_by_id) != set(range(1, frame_count + 1)):
        raise ValueError(
            "subtitle_transition_contract requires contiguous one-based source frame IDs")
    subtitle_states = contract.get("subtitle_state_by_frame")
    scene_states = contract.get("scene_state_by_frame")
    for name, states in (
            ("subtitle_state_by_frame", subtitle_states),
            ("scene_state_by_frame", scene_states)):
        if (not isinstance(states, list) or len(states) != frame_count or
                any(not isinstance(state, str) or not state for state in states)):
            raise ValueError(
                f"subtitle_transition_contract {name} must contain one non-empty string per "
                "source frame")

    def event_frames(name):
        frames = contract.get(name)
        if (not isinstance(frames, list) or
                any(not isinstance(frame, int) or isinstance(frame, bool) or
                    not 1 <= frame <= frame_count for frame in frames) or
                len(set(frames)) != len(frames)):
            raise ValueError(
                f"subtitle_transition_contract {name} must contain unique in-range integers")
        return frames

    appear = event_frames("appear_frames")
    replacements = event_frames("subtitle_only_replacement_frames")
    disappear = event_frames("disappear_frames")
    scene_cuts = event_frames("broad_scene_cut_frames")
    cut_replacements = event_frames("overlay_replacement_at_scene_cut_frames")
    if not set(cut_replacements).issubset(scene_cuts):
        raise ValueError(
            "subtitle_transition_contract overlay replacements at cuts must be scene cuts")

    ranges = contract.get("empty_frame_ranges")
    if (not isinstance(ranges, list) or
            any(not isinstance(pair, list) or len(pair) != 2 or
                any(not isinstance(frame, int) or isinstance(frame, bool)
                    for frame in pair) or not 1 <= pair[0] <= pair[1] <= frame_count
                for pair in ranges)):
        raise ValueError(
            "subtitle_transition_contract empty_frame_ranges must contain in-range pairs")
    authored_empty = {
        frame for start, end in ranges for frame in range(start, end + 1)
    }
    state_empty = {
        frame for frame, state in enumerate(subtitle_states, 1) if state == "empty"
    }
    if authored_empty != state_empty:
        raise ValueError(
            "subtitle_transition_contract empty ranges disagree with subtitle states")

    expected_appear = [
        frame for frame in range(2, frame_count + 1)
        if subtitle_states[frame - 2] == "empty" and subtitle_states[frame - 1] != "empty"
    ]
    expected_disappear = [
        frame for frame in range(2, frame_count + 1)
        if subtitle_states[frame - 2] != "empty" and subtitle_states[frame - 1] == "empty"
    ]
    expected_scene_cuts = [
        frame for frame in range(2, frame_count + 1)
        if scene_states[frame - 2] != scene_states[frame - 1]
    ]
    expected_replacements = [
        frame for frame in range(2, frame_count + 1)
        if (subtitle_states[frame - 2] != "empty" and
            subtitle_states[frame - 1] != "empty" and
            subtitle_states[frame - 2] != subtitle_states[frame - 1] and
            scene_states[frame - 2] == scene_states[frame - 1])
    ]
    expected_cut_replacements = [
        frame for frame in expected_scene_cuts
        if subtitle_states[frame - 2] != subtitle_states[frame - 1]
    ]
    if (appear != expected_appear or disappear != expected_disappear or
            replacements != expected_replacements or scene_cuts != expected_scene_cuts or
            cut_replacements != expected_cut_replacements):
        raise ValueError(
            "subtitle_transition_contract event lists disagree with per-frame states")

    expected_size = tuple(source_size)
    for frame_path in source_by_id.values():
        with Image.open(frame_path) as image:
            if image.size != expected_size:
                raise ValueError(
                    "subtitle_transition_contract source_size_px disagrees with source frames")
    return contract


def validate_subtitle_tight_mask(path: str | os.PathLike[str], meta: dict[str, Any]) -> None:
    """Validate exact authored glyph-plus-outline support without requiring an RGB oracle."""
    if meta.get("required_gt_subtitle_region") is not True:
        raise ValueError(
            "required_gt_subtitle_tight_mask requires required_gt_subtitle_region=true")

    source_by_id = sbsbench.indexed_files(os.path.join(path, "frame_*.*"), "frame_")
    source_by_id = {
        frame_id: frame_path for frame_id, frame_path in source_by_id.items()
        if frame_path.lower().endswith((".png", ".jpg", ".jpeg"))
    }
    loose_by_id = sbsbench.indexed_files(
        os.path.join(path, "gt_subtitle_region", "frame_*.png"), "frame_")
    tight_by_id = sbsbench.indexed_files(
        os.path.join(path, "gt_subtitle_overlay_mask", "frame_*.png"), "frame_")
    expected_ids = set(source_by_id)
    for label, indexed in (
            ("loose subtitle region", loose_by_id),
            ("tight subtitle overlay mask", tight_by_id)):
        if set(indexed) != expected_ids:
            missing = sorted(expected_ids - set(indexed))
            extra = sorted(set(indexed) - expected_ids)
            raise ValueError(
                f"subtitle tight-mask {label}/source frame-id mismatch: "
                f"missing={missing}, extra={extra}")

    for frame_id in sorted(source_by_id):
        with Image.open(source_by_id[frame_id]) as source_image:
            source_shape = (source_image.height, source_image.width)
        loose = sbsbench.load_binary_source_mask(loose_by_id[frame_id], source_shape)
        tight = sbsbench.load_binary_source_mask(tight_by_id[frame_id], source_shape)
        if np.any(tight & ~loose):
            raise ValueError(
                f"tight subtitle overlay mask escapes loose subtitle region at frame {frame_id}")
        if bool(np.any(tight)) != bool(np.any(loose)):
            raise ValueError(
                "tight subtitle overlay mask and loose subtitle region must have matching "
                f"empty/non-empty state at frame {frame_id}")


def validate_subtitle_sanitizer_oracle(path: str | os.PathLike[str], meta: dict[str, Any]) -> bool:
    """Validate exact tight-overlay support and the authored subtitle-free RGB plate."""
    if meta.get("required_gt_subtitle_region") is not True:
        raise ValueError(
            "required_gt_subtitle_sanitizer_oracle requires "
            "required_gt_subtitle_region=true")
    transition = meta.get("subtitle_transition_contract")
    if transition is None:
        raise ValueError(
            "required_gt_subtitle_sanitizer_oracle requires subtitle_transition_contract")

    source_by_id = sbsbench.indexed_files(os.path.join(path, "frame_*.*"), "frame_")
    source_by_id = {
        frame_id: frame_path for frame_id, frame_path in source_by_id.items()
        if frame_path.lower().endswith((".png", ".jpg", ".jpeg"))
    }
    loose_by_id = sbsbench.indexed_files(
        os.path.join(path, "gt_subtitle_region", "frame_*.png"), "frame_")
    tight_by_id = sbsbench.indexed_files(
        os.path.join(path, "gt_subtitle_overlay_mask", "frame_*.png"), "frame_")
    oracle_by_id = sbsbench.indexed_files(
        os.path.join(path, "gt_subtitle_free", "frame_*.png"), "frame_")
    expected_ids = set(source_by_id)
    for label, indexed in (
            ("loose subtitle region", loose_by_id),
            ("tight subtitle overlay mask", tight_by_id),
            ("subtitle-free RGB oracle", oracle_by_id)):
        if set(indexed) != expected_ids:
            missing = sorted(expected_ids - set(indexed))
            extra = sorted(set(indexed) - expected_ids)
            raise ValueError(
                f"subtitle sanitizer {label}/source frame-id mismatch: "
                f"missing={missing}, extra={extra}")

    for frame_id in sorted(source_by_id):
        with Image.open(source_by_id[frame_id]) as source_image:
            source_shape = (source_image.height, source_image.width)
            source_rgb = np.asarray(source_image.convert("RGB"), dtype=np.uint8)
        tight = sbsbench.load_binary_source_mask(tight_by_id[frame_id], source_shape)
        loose = sbsbench.load_binary_source_mask(loose_by_id[frame_id], source_shape)
        with Image.open(oracle_by_id[frame_id]) as oracle_image:
            if oracle_image.format != "PNG" or oracle_image.mode != "RGB":
                raise ValueError(
                    "subtitle-free oracle must be an RGB PNG, got "
                    f"format={oracle_image.format!r}, mode={oracle_image.mode!r}: "
                    f"{oracle_by_id[frame_id]}")
            if (oracle_image.height, oracle_image.width) != source_shape:
                raise ValueError(
                    "subtitle-free oracle dimensions do not match source: "
                    f"{oracle_by_id[frame_id]}")
            oracle_rgb = np.asarray(oracle_image, dtype=np.uint8)

        if np.any(tight & ~loose):
            raise ValueError(
                f"tight subtitle overlay mask escapes loose subtitle region at frame {frame_id}")
        changed = np.any(source_rgb != oracle_rgb, axis=2)
        if not np.array_equal(changed, tight):
            raise ValueError(
                "tight subtitle overlay mask must exactly equal source/oracle RGB difference "
                f"support at frame {frame_id}")
        expected_nonempty = (
            transition["subtitle_state_by_frame"][frame_id - 1] != "empty")
        if bool(np.any(tight)) != expected_nonempty:
            raise ValueError(
                "subtitle_transition_contract state disagrees with tight overlay mask")

    def outside_overlay_changed_fraction(frame_id):
        previous_id = frame_id - 1
        with Image.open(oracle_by_id[previous_id]) as image:
            previous_rgb = np.asarray(image, dtype=np.int16)
        with Image.open(oracle_by_id[frame_id]) as image:
            current_rgb = np.asarray(image, dtype=np.int16)
        source_shape = previous_rgb.shape[:2]
        previous_tight = sbsbench.load_binary_source_mask(
            tight_by_id[previous_id], source_shape)
        current_tight = sbsbench.load_binary_source_mask(
            tight_by_id[frame_id], source_shape)
        outside_overlay = ~(previous_tight | current_tight)
        if not np.any(outside_overlay):
            raise ValueError(
                f"subtitle sanitizer transition frame {frame_id} has no unmasked oracle support")
        delta = np.max(np.abs(current_rgb - previous_rgb), axis=2)
        return float(np.mean(
            delta[outside_overlay] > transition["outside_overlay_rgb_delta_threshold"]))

    # Appearance, replacement, and disappearance must remain local overlay events after the
    # previous/current tight-mask union is removed. Normal plate motion has a bounded residual.
    subtitle_only_frames = sorted(set(
        transition["appear_frames"] +
        transition["subtitle_only_replacement_frames"] +
        transition["disappear_frames"]))
    subtitle_only_max = transition[
        "subtitle_only_outside_overlay_max_changed_fraction"]
    for frame_id in subtitle_only_frames:
        changed_fraction = outside_overlay_changed_fraction(frame_id)
        if changed_fraction > subtitle_only_max:
            raise ValueError(
                f"subtitle-only transition changes too much subtitle-free oracle outside "
                f"overlay masks at frame {frame_id}: changed_fraction={changed_fraction:.6f}")

    # The authored scene oracle must retain every declared broad cut after both adjacent overlay
    # supports are excluded. This prevents a fixture from "passing" because the text itself cut.
    broad_cut_min = transition[
        "broad_scene_cut_outside_overlay_min_changed_fraction"]
    for frame_id in transition["broad_scene_cut_frames"]:
        broad_fraction = outside_overlay_changed_fraction(frame_id)
        if broad_fraction < broad_cut_min:
            raise ValueError(
                f"subtitle-free oracle does not retain a broad scene cut at frame {frame_id}: "
                f"changed_fraction={broad_fraction:.6f}")
    return True


def load_clip_metadata(path: str | os.PathLike[str], suite: str | None = None, required: bool = True) -> dict[str, Any]:
    """Load and validate clip metadata before any GPU work starts.

    Extended-suite clips are authenticated public-data evidence, so they must declare their
    dataset and at least one required reference contract.  A missing or malformed declaration
    must never turn an extended baseline update into an unlabelled ordinary image test.
    """
    meta_path = os.path.join(path, "meta.json")
    if not os.path.exists(meta_path):
        if required:
            raise ValueError(f"missing clip metadata {meta_path}")
        return {}
    try:
        with open(meta_path, encoding="utf-8") as meta_file:
            meta = json.load(meta_file)
    except (OSError, ValueError) as exc:
        raise ValueError(f"invalid clip metadata {meta_path}: {exc}") from exc
    if not isinstance(meta, dict):
        raise ValueError(f"invalid clip metadata {meta_path}: root must be an object")

    if suite == "extended" or "preparation_geometry" in meta:
        # Public clip padding is part of the stimulus. Never allow an editable offset or
        # deleted rectangle to opt an official clip into a different stability denominator.
        import prepare_public_datasets as datasets
        clip_id = os.path.basename(os.path.normpath(path))
        with open(datasets.MANIFEST_PATH, encoding="utf-8") as stream:
            declared = json.load(stream)["clips"].get(clip_id)
        if declared is not None:
            expected = datasets.preparation_geometry_contract(clip_id, declared)
            if meta.get("preparation_geometry") != expected:
                raise ValueError(f"{meta_path}: preparation_geometry differs from public manifest")
        if "preparation_geometry" in meta:
            sbsbench.prepared_content_rect(meta["preparation_geometry"])

    if "required_gt_stereo" in meta:
        raise ValueError(
            f"invalid clip metadata {meta_path}: required_gt_stereo is retired; "
            "use reference_stereo_available")
    requirement_keys = (
        "required_gt_depth", "required_gt_flow", "required_gt_subtitle_region",
        "required_gt_subtitle_tight_mask")
    for key in requirement_keys:
        if key in meta and not isinstance(meta[key], bool):
            raise ValueError(f"invalid clip metadata {meta_path}: {key} must be boolean")
    if ("required_gt_subtitle_sanitizer_oracle" in meta and
            not isinstance(meta["required_gt_subtitle_sanitizer_oracle"], bool)):
        raise ValueError(
            f"invalid clip metadata {meta_path}: "
            "required_gt_subtitle_sanitizer_oracle must be boolean")
    if (meta.get("required_gt_subtitle_tight_mask") is True and
            meta.get("required_gt_subtitle_region") is not True):
        raise ValueError(
            f"invalid clip metadata {meta_path}: required_gt_subtitle_tight_mask "
            "requires required_gt_subtitle_region=true")
    if "subtitle_transition_contract" in meta:
        if meta.get("required_gt_subtitle_region") is not True:
            raise ValueError(
                f"invalid clip metadata {meta_path}: subtitle_transition_contract requires "
                "required_gt_subtitle_region=true")
        try:
            validate_subtitle_transition_contract(
                path, meta["subtitle_transition_contract"])
        except (OSError, ValueError) as exc:
            raise ValueError(f"invalid clip metadata {meta_path}: {exc}") from exc
    if ("reference_stereo_available" in meta and
            not isinstance(meta["reference_stereo_available"], bool)):
        raise ValueError(
            f"invalid clip metadata {meta_path}: reference_stereo_available must be boolean")
    if "evaluation_role" in meta and meta["evaluation_role"] not in {
            "ground-truth", "reference-only"}:
        raise ValueError(
            f"invalid clip metadata {meta_path}: evaluation_role must be ground-truth or "
            "reference-only")
    content_type = meta.get("content_type")
    if content_type is not None and content_type not in CONTENT_TYPES:
        raise ValueError(
            f"invalid clip metadata {meta_path}: content_type {content_type!r} is not one of "
            f"{sorted(CONTENT_TYPES)!r}")
    if suite == "extended":
        if not isinstance(meta.get("dataset"), str) or not meta["dataset"].strip():
            raise ValueError(f"invalid extended clip metadata {meta_path}: dataset is required")
        has_consumed_gt = any(meta.get(key) is True for key in requirement_keys)
        if (not has_consumed_gt and meta.get("reference_stereo_available") is True and
                "evaluation_role" not in meta):
            meta["evaluation_role"] = "reference-only"
        is_reference_only = meta.get("evaluation_role") == "reference-only"
        if not has_consumed_gt and not (
                is_reference_only and meta.get("reference_stereo_available") is True):
            raise ValueError(
                f"invalid extended clip metadata {meta_path}: declare consumed depth/flow GT "
                "or subtitle-region GT, "
                "or explicitly mark a diagnostic stereo pair evaluation_role=reference-only")
        if is_reference_only and has_consumed_gt:
            raise ValueError(
                f"invalid extended clip metadata {meta_path}: reference-only clips cannot "
                "declare consumed depth/flow GT or subtitle-region GT")
        if meta.get("required_gt_depth") and meta.get("gt_depth_kind") not in {
                "disparity", "metric", "depth"}:
            raise ValueError(
                f"invalid extended clip metadata {meta_path}: required GT depth needs "
                "gt_depth_kind=disparity, metric, or depth")
    if required and content_type is None:
        raise ValueError(
            f"invalid clip metadata {meta_path}: explicit content_type classification is required")
    reference_patterns = {
        "required_gt_depth": os.path.join(path, "gt_depth", "frame_*.*"),
        "required_gt_flow": os.path.join(path, "gt_flow", "frame_*.npz"),
        "required_gt_subtitle_region": os.path.join(
            path, "gt_subtitle_region", "frame_*.png"),
        "required_gt_subtitle_tight_mask": os.path.join(
            path, "gt_subtitle_overlay_mask", "frame_*.png"),
        "reference_stereo_available": os.path.join(path, "gt_right", "frame_*.*"),
    }
    for key, pattern in reference_patterns.items():
        if meta.get(key) and not glob.glob(pattern):
            raise ValueError(
                f"invalid clip metadata {meta_path}: {key} is true but no matching "
                "reference sidecars exist")
    if meta.get("required_gt_subtitle_region"):
        source_by_id = sbsbench.indexed_files(
            os.path.join(path, "frame_*.*"), "frame_")
        source_by_id = {
            frame_id: frame_path for frame_id, frame_path in source_by_id.items()
            if frame_path.lower().endswith((".png", ".jpg", ".jpeg"))
        }
        region_by_id = sbsbench.indexed_files(
            os.path.join(path, "gt_subtitle_region", "frame_*.png"), "frame_")
        if set(region_by_id) != set(source_by_id):
            missing = sorted(set(source_by_id) - set(region_by_id))
            extra = sorted(set(region_by_id) - set(source_by_id))
            raise ValueError(
                f"invalid clip metadata {meta_path}: GT-subtitle-region/source frame-id "
                f"mismatch: missing region={missing}, extra region={extra}")
        for frame_id in sorted(source_by_id):
            try:
                with Image.open(source_by_id[frame_id]) as source_image:
                    source_shape = (source_image.height, source_image.width)
                region = sbsbench.load_binary_source_mask(
                    region_by_id[frame_id], source_shape)
                transition_contract = meta.get("subtitle_transition_contract")
                if transition_contract is not None:
                    expected_nonempty = (
                        transition_contract["subtitle_state_by_frame"][frame_id - 1] !=
                        "empty")
                    if bool(np.any(region)) != expected_nonempty:
                        raise ValueError(
                            "subtitle_transition_contract state disagrees with authored mask")
            except (OSError, ValueError) as exc:
                raise ValueError(
                    f"invalid clip metadata {meta_path}: malformed GT subtitle region for "
                    f"frame {frame_id}: {exc}") from exc
    if meta.get("required_gt_subtitle_tight_mask"):
        try:
            validate_subtitle_tight_mask(path, meta)
        except (OSError, ValueError) as exc:
            raise ValueError(
                f"invalid clip metadata {meta_path}: malformed GT subtitle tight mask: "
                f"{exc}") from exc
    if meta.get("required_gt_subtitle_sanitizer_oracle"):
        try:
            validate_subtitle_sanitizer_oracle(path, meta)
        except (OSError, ValueError) as exc:
            raise ValueError(
                f"invalid clip metadata {meta_path}: malformed subtitle sanitizer oracle: "
                f"{exc}") from exc
    return meta


def published_clip_metadata(source_meta: dict[str, Any]) -> dict[str, Any]:
    """Select reportable source metadata without colliding with evaluator provenance."""
    keys = (
        "name", "description", "expected_flat", "gt_depth_kind", "required_gt_depth",
        "required_gt_flow", "required_gt_subtitle_region", "reference_stereo_available",
        "required_gt_subtitle_tight_mask", "required_gt_subtitle_sanitizer_oracle",
        "subtitle_transition_contract",
        "dataset", "homepage", "citation",
        "license_note", "content_type", "evaluation_role", "source_url", "source_window",
        "source_artifacts", "preparation_geometry",
    )
    published = {key: source_meta[key] for key in keys if key in source_meta}
    if "suite" in source_meta:
        published["source_suite"] = source_meta["suite"]
    return published
