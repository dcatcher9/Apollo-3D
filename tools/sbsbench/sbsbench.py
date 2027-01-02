#!/usr/bin/env python3
"""
sbsbench - validated visual metrics for Apollo's host SBS 3D output.

Runs on real "Dump 3D" output (the actual sbs.png the client receives) and on the pictures, fields
and maps that the evaluation harness writes, so the numbers are those of the live pipeline and not of
a replica of it (see tools/sbsbench/METRICS.md).
Each metric is a number that should move with a real quality change, so improvements can be A/B'd
against a baseline.

Metric families:
  exact visible stereo Production inverse-map disparity, weighted by independent horizontal
                        source structure. This separates requested geometry from visible relief.
  vmisalign_p99         Localized |dy| between the eyes, of their maps and of their pictures.
                        Should be ~0; nonzero = a geometry fault (eyes must differ by horizontal
                        parallax only).
  source coverage /     Hard integrity constraints after horizontally aligning each eye to the
  image integrity       source; catches missing, black, or collapsed output regions.
  warp topology         Exact-map stretch, folds, clamps, cross-row shear, and binocular geometry
                        defects. These do not infer artifacts from source texture alone.
  GT depth accuracy     Scale/shift-invariant RMSE and boundary F1 on clips with gt_depth sidecars.
  GT depth lag          Whether predicted boundaries match the previous GT frame better than the
                        current frame, directly detecting held-depth temporal registration.
  GT subtitle glyphs    Tight canonical visibility, per-band soft-plane conformance, and
                        registered glyph sharpness.
  flow temporal         Output residual after authenticated optical-flow compensation.

Usage:
  $SbsbenchPython sbsbench.py DUMP_DIR [DUMP_DIR ...]        # one or more dump_* folders
  $SbsbenchPython sbsbench.py --glob "E:/ApolloDev/sbs_dump/dump_2026070*"   # shell-free globbing
  $SbsbenchPython sbsbench.py DUMP ... --json out.json       # write the scorecard
  $SbsbenchPython sbsbench.py DUMP ... --baseline base.json  # print deltas vs a saved scorecard

Dependencies: numpy + Pillow only.
"""
from __future__ import annotations

import argparse
import atexit
import concurrent.futures
import glob
import json
import os
import sys
from typing import TYPE_CHECKING, Any, Sequence

# Scoring is parallel across frames. A BLAS team inside every worker oversubscribes the CPU, so
# spawned workers inherit a single-threaded numeric runtime and the process pool owns parallelism.
for _thread_env in ("OPENBLAS_NUM_THREADS", "OMP_NUM_THREADS", "MKL_NUM_THREADS",
                    "NUMEXPR_NUM_THREADS"):
    os.environ[_thread_env] = "1"

import numpy as np  # noqa: E402  (thread limits must precede numeric-runtime import)
from PIL import Image  # noqa: E402

if TYPE_CHECKING:
    from numpy.typing import ArrayLike

import depth_coordinate_v2_contract as coordinate_contract  # noqa: E402
import sbs_near_mid_metrics  # noqa: E402
import sbs_near_mid_motion  # noqa: E402
import sbs_relief  # noqa: E402
import sbs_interocular_metrics  # noqa: E402,F401
import sbs_interocular_phase_chroma  # noqa: E402
import sbs_interocular_photometric_rivalry  # noqa: E402
import sbs_stereo_window_metrics  # noqa: E402
import sbs_subtitle_metrics  # noqa: E402
import sbs_warp_shear_metrics  # noqa: E402
from sbsbench_io import (  # noqa: E402,F401
    CURRENT_REQUIRED_GT_KEYS, WARP_MAP_FORMAT, WARP_MAP_SHAPE_SCHEMA, depth_flow_evidence_requirements,
    depth_ends, indexed_files, load_binary_source_mask, load_depth, load_gray, load_rgb, load_scene_field,
    SCENE_SAMPLE_POLICY, load_scene_taps, load_warp_mapping, predecessor_frame_id, rgb_luma, scene_field_layout,
    split_eyes, taps_for_mapping,
)
from sbsbench_image_ops import (  # noqa: E402,F401
    MIN_DEPTH_STEP, REF_EW, _box3, _hdr_preview_rgb, _hopen, _largest_component_pct, _linear_to_srgb,
    _compose_scene_samples, _local_mean, _sample_rgb_uv, _sample_scalar_uv, _shift_x_edge, _srgb_to_linear, dilate2d, eye_scale,
    hdilate, hdist_x, resize_mask_conservative, silhouette_edges, translation_residual, weighted_pct,
    weighted_pcts,
)
from sbsbench_exact_metrics import (  # noqa: E402,F401
    REFERENCE_STREAM_ASPECT, _exact_binocular_geometry, _exact_expected_source_luma,
    _horizontal_structure_map, _inverse_position_jacobian, exact_image_integrity_maps,
    exact_source_relative_metrics, exact_visible_disparity_metrics, exact_warp_mapping_metrics,
    perceived_disparity_pct, scene_order, worst_local_bad_fraction,
)
from sbsbench_depth_ground_truth import (  # noqa: E402,F401
    _boundary_f1, _resize_valid_ground_truth, align_relative_depth, depth_ground_truth_edges,
    prepare_depth_ground_truth, resize_depth, resize_disparity_ground_truth, resize_metric_depth,
)
from sbsbench_decision import (  # noqa: E402,F401
    EVIDENCE_SUPPORT_REQUIREMENTS, GT_EDGE_MIN_SUPPORT_PCT, HARD_MAX_AGG, HARD_MIN_AGG, SUM_AGG,
    TEMPORAL_MIN_SUPPORT, _comparison_values, aggregate, canonical_run_gate, evaluate_ab_decision,
    frame_label_evidence, gate_ab_decision, metric_delta_class, metric_evidence_applicable,
    near_mid_frame_mismatch,
    metric_evidence_state, metric_gate_failed, metric_value_valid, worst_hard_metric,
)
VERTICAL_MISALIGNMENT_QUANTILE = 0.99


# ------------------------------------------------ image registration / exact stereo geometry

def phase_shift(a: np.ndarray, b: np.ndarray) -> tuple[float, float]:
    """Sub-tile (dy, dx) that best aligns b onto a, via phase correlation with sub-pixel
    parabolic refinement around the peak (wraparound-safe). Signed, in pixels. Without the
    refinement pop quantizes to integers, which is coarse on small-resolution clips."""
    fa = np.fft.rfft2(a)
    fb = np.fft.rfft2(b)
    r = fa * np.conj(fb)
    mag = np.abs(r)
    mag[mag < 1e-8] = 1e-8
    corr = np.fft.irfft2(r / mag, s=a.shape)
    h, w = a.shape
    py, px = np.unravel_index(np.argmax(corr), corr.shape)

    def refine(cm, c0, cp):
        d = cm - 2.0 * c0 + cp
        return 0.5 * (cm - cp) / d if abs(d) > 1e-12 else 0.0

    dy = py + refine(corr[(py - 1) % h, px], corr[py, px], corr[(py + 1) % h, px])
    dx = px + refine(corr[py, (px - 1) % w], corr[py, px], corr[py, (px + 1) % w])
    if dy > h / 2:
        dy -= h
    if dx > w / 2:
        dx -= w
    return float(dy), float(dx)


def disparity_field(
        left: np.ndarray,
        right: np.ndarray,
        tile: int = 192,
        stride: int = 128,
        min_var: float = 1e-3) -> tuple[np.ndarray, np.ndarray, np.ndarray] | None:
    """Per-tile horizontal/vertical disparity between the eyes, weighted by tile texture.
    Only textured tiles (variance > min_var) vote, so flat sky/UI doesn't wash out the stats."""
    h, w = left.shape
    dxs, dys, wts = [], [], []
    tile = max(8, min(tile, h, w))
    stride = max(1, min(stride, tile))
    for y in _tile_positions(h, tile, stride):
        for x in _tile_positions(w, tile, stride):
            lt = left[y:y + tile, x:x + tile]
            rt = right[y:y + tile, x:x + tile]
            v = float(lt.var())
            if v < min_var:
                continue
            dy, dx = phase_shift(lt, rt)
            # A shift near the unambiguous range edge is unreliable; drop it.
            if abs(dx) >= tile // 2 - 1 or abs(dy) >= tile // 2 - 1:
                continue
            # Repetitive texture can create a strong but false phase-correlation peak. A real
            # multi-pixel eye displacement must improve non-wrapping photometric alignment; an
            # alias that is no better than the unshifted eyes must never drive a hard comfort gate.
            if max(abs(dx), abs(dy)) >= 2.0:
                aligned = translation_residual(lt, rt, dy, dx)
                unaligned = float(np.mean(np.abs(lt - rt)))
                if aligned >= unaligned * 0.9:
                    continue
            dxs.append(dx)
            dys.append(dy)
            wts.append(v)
    if not dxs:
        return None
    dxs = np.array(dxs)
    dys = np.array(dys)
    wts = np.array(wts)
    return dxs, dys, wts


def _local_vertical_offsets(eye, expected, valid, max_height=540,
                            min_std=3.0 / 255.0):
    """Estimate vertical source-relative displacement on overlapping normalized tiles.

    Zero-mean normalized correlation makes the estimate insensitive to local exposure/contrast.
    Candidate reference patches are taken from surrounding *rows*, rather than correlating two
    cropped tiles with wraparound, so one-pixel defects remain measurable.  Ambiguous/repetitive
    or low-texture patches abstain instead of voting a random displacement.
    """
    eye = np.asarray(eye, dtype=np.float32)
    expected = np.asarray(expected, dtype=np.float32)
    valid = np.asarray(valid, dtype=bool)
    original_height, original_width = eye.shape
    scale = min(1.0, float(max_height) / max(original_height, 1))
    height = max(24, int(round(original_height * scale)))
    width = max(32, int(round(original_width * scale)))
    if (height, width) != eye.shape:
        eye = resize_to(eye, width, height)
        expected = resize_to(expected, width, height)
        valid = resize_mask_conservative(valid, width, height)
    fully_valid = bool(np.all(valid))

    tile = max(16, min(64, int(round(height * 0.10))))
    max_shift = max(2, min(12, int(np.ceil(height * 0.03))))
    if height < tile + 2 * max_shift:
        tile = max(8, height - 2 * max_shift)
    stride = max(4, tile // 2)
    y_positions = [y for y in _tile_positions(height, tile, stride)
                   if y >= max_shift and y + tile + max_shift <= height]
    x_positions = _tile_positions(width, tile, stride)
    if not y_positions:
        return {}, 0

    offsets = {}
    attempted = len(y_positions) * len(x_positions)
    min_pixels = max(32, int(round(tile * tile * 0.90)))
    candidate_offsets = range(-max_shift, max_shift + 1)
    for y in y_positions:
        for x in x_positions:
            output = eye[y:y + tile, x:x + tile]
            if fully_valid:
                output_valid = None
                output_values = output.ravel()
            else:
                output_valid = valid[y:y + tile, x:x + tile]
                if int(output_valid.sum()) < min_pixels:
                    continue
                output_values = output[output_valid]
            output_centered = output_values - float(output_values.mean())
            output_norm = float(np.linalg.norm(output_centered))
            output_std = output_norm / np.sqrt(max(output_centered.size, 1))
            if output_std < min_std:
                continue

            scores = []
            texture = []
            for shift in candidate_offsets:
                ry = y - shift
                reference = expected[ry:ry + tile, x:x + tile]
                if fully_valid:
                    joint = None
                    joint_pixels = output_values.size
                    b = reference.ravel()
                else:
                    reference_valid = valid[ry:ry + tile, x:x + tile]
                    joint = output_valid & reference_valid
                    joint_pixels = int(joint.sum())
                    if joint_pixels < min_pixels:
                        scores.append(float("-inf"))
                        texture.append(0.0)
                        continue
                    b = reference[joint]
                b = b - float(b.mean())
                # ``joint`` is a subset of ``output_valid`` by construction, so equal
                # cardinality proves the masks are identical.  The common all-valid case can
                # therefore reuse the output terms computed above instead of re-indexing,
                # re-centering, and re-normalizing the same tile for every candidate shift.
                # Keep the original calculation for clipped/invalid reference patches.
                if joint_pixels == output_values.size:
                    a = output_centered
                    na = output_norm
                else:
                    a = output[joint]
                    a = a - float(a.mean())
                    na = float(np.linalg.norm(a))
                nb = float(np.linalg.norm(b))
                reference_std = nb / np.sqrt(max(b.size, 1))
                if min(na, nb) <= 1e-8:
                    scores.append(float("-inf"))
                    texture.append(0.0)
                    continue
                scores.append(float(np.dot(a, b) / (na * nb)))
                texture.append(reference_std)

            best_index = int(np.argmax(scores))
            best_score = scores[best_index]
            if not np.isfinite(best_score) or best_score < 0.55:
                continue
            # Rank every nondegenerate reference before applying its texture floor. Native
            # output quantization can raise a nearly perfect zero-offset patch just above
            # min_std while its unquantized reference stays just below. Pruning that reference
            # before ranking lets a worse neighboring row become a false vertical match.
            # The winning reference still needs the unchanged texture qualification; otherwise
            # this tile abstains instead of substituting a more textured, lower-correlation row.
            if texture[best_index] < min_std:
                continue
            # A repeated vertical pattern can have several equally valid peaks.  Do not turn its
            # arbitrary phase into a hard stereoscopic fault.
            separated = [score for index, score in enumerate(scores)
                         if abs(index - best_index) > 1 and np.isfinite(score)]
            if separated and best_score - max(separated) < 0.004:
                continue

            shift = float(best_index - max_shift)
            if 0 < best_index < len(scores) - 1:
                before, peak, after = scores[best_index - 1:best_index + 2]
                denominator = before - 2.0 * peak + after
                if (np.isfinite(before) and np.isfinite(after)
                        and abs(denominator) > 1e-8):
                    shift += float(0.5 * (before - after) / denominator)
            # Texture is capped so one high-contrast logo cannot outweigh the rest of a frame.
            weight = min(0.10, np.sqrt(max(output_std * texture[best_index], 0.0)))
            offsets[(y, x)] = (shift, max(weight, 1e-6))
    return offsets, attempted


def exact_vertical_misalignment(
        left: ArrayLike,
        right: ArrayLike,
        src_gray: ArrayLike,
        map_left: ArrayLike,
        map_right: ArrayLike,
        shape: dict[str, Any],
        src_rgb: ArrayLike | None = None,
        expected_evidence: tuple[
            tuple[np.ndarray, np.ndarray | None, np.ndarray],
            tuple[np.ndarray, np.ndarray | None, np.ndarray]] | None = None,
        binocular_geometry: dict[str, Any] | None = None,
) -> tuple[float | None, float | None, float]:
    """Localized vertical disparity using exact production source correspondences.

    Returns ``(native_p99_px, normalized_p99_pct, support_pct)``.  The first two values are
    ``None`` when too little unambiguous texture exists, while the independently measured support
    remains available so the policy can distinguish a legitimate N/A from missing evidence.
    Intended horizontal parallax is already represented by each eye's inverse-warp map, so it
    cannot masquerade as vertical disparity. Vertical motion that both eyes share also cancels;
    only the binocular offset is scored.

    Two things can move one eye against the other, and they add up: a picture that lies above or
    below what its own map says, and maps that name different rows for the same source column.
    """
    left = np.asarray(left, dtype=np.float32)
    right = np.asarray(right, dtype=np.float32)
    if left.shape != right.shape:
        raise ValueError(f"eye geometry differs: {left.shape} != {right.shape}")
    if expected_evidence is None:
        left_evidence = _exact_expected_source_luma(
            left.shape, src_gray, map_left, shape, src_rgb=src_rgb)
        right_evidence = _exact_expected_source_luma(
            right.shape, src_gray, map_right, shape, src_rgb=src_rgb)
    else:
        left_evidence, right_evidence = expected_evidence
    left_expected, _, left_valid = left_evidence
    right_expected, _, right_valid = right_evidence
    left_offsets, left_attempted = _local_vertical_offsets(
        left, left_expected, left_valid)
    right_offsets, right_attempted = _local_vertical_offsets(
        right, right_expected, right_valid)
    common = sorted(set(left_offsets) & set(right_offsets))
    attempted = min(left_attempted, right_attempted)
    support_pct = 100.0 * len(common) / max(attempted, 1)
    if len(common) < 4 or support_pct < 2.0:
        return None, None, support_pct
    disparities = np.asarray(
        [abs(left_offsets[key][0] - right_offsets[key][0]) for key in common],
        dtype=np.float32)
    weights = np.asarray(
        [np.sqrt(left_offsets[key][1] * right_offsets[key][1]) for key in common],
        dtype=np.float32)
    # A one-percent localized fault influences fewer than five percent of the overlapping tiles,
    # so p95 is structurally blind to exactly the small, salient binocular defect this metric is
    # meant to catch.  P99 remains well below the hard limit on authenticated clean outputs while
    # responding to the controlled one-percent fault ladder.
    p99_analysis_px = weighted_pct(
        disparities, weights, VERTICAL_MISALIGNMENT_QUANTILE)
    # _local_vertical_offsets uses a fixed-height analysis raster above 540p.  Normalize there,
    # then convert back so both the percentage and native-pixel diagnostic are resolution robust.
    analysis_height = max(24, min(left.shape[0], 540))
    p99_native_px = p99_analysis_px * left.shape[0] / float(analysis_height)
    if binocular_geometry is None:
        binocular_geometry = _exact_binocular_geometry(
            np.concatenate((map_left, map_right), axis=1), shape)
    seen = binocular_geometry["valid"]
    if seen.any():
        p99_native_px += weighted_pct(
            np.abs(binocular_geometry["row_difference"][seen]), binocular_geometry["weight"][seen],
            VERTICAL_MISALIGNMENT_QUANTILE)
    return p99_native_px, p99_native_px / left.shape[0] * 100.0, support_pct


# --------------------------------------------------------- source-relative metrics


def resize_to(gray: ArrayLike, w: int, h: int) -> np.ndarray:
    """Resize a normalized scalar image without silently quantizing it to eight bits."""
    gray = np.asarray(gray, dtype=np.float32)
    if gray.shape == (h, w):
        return gray.copy()
    image = Image.fromarray(gray, mode="F")
    return np.asarray(image.resize((w, h), Image.BILINEAR), dtype=np.float32)


def source_align_map(
        eye: np.ndarray,
        src_gray: ArrayLike,
        max_shift: int | None = None,
        return_shift: bool = False,
) -> tuple[np.ndarray, np.ndarray, int] | tuple[np.ndarray, np.ndarray, np.ndarray, int]:
    """Regularized source patch error and selected source sample for every output pixel.

    A completely independent winner at every pixel can assemble an impossible output from
    unrelated source locations and hide stretch/halo artifacts. The second pass mildly penalizes
    shifts that disagree with the local five-pixel median while preserving real disparity steps.
    """
    eh, ew = eye.shape
    src = resize_to(src_gray, ew, eh)
    # Without a map any shift that the draw can use is possible.
    radius = max_shift if max_shift is not None else max(
        4, round(coordinate_contract.FIELD_LIMITS.shift_limit * ew))
    shifts = np.arange(-radius, radius + 1, dtype=np.int16)
    costs = []
    candidates = []
    for shift in shifts:
        candidate = _shift_x_edge(src, shift)
        candidates.append(candidate)
        costs.append(_box3(np.abs(eye - candidate)).astype(np.float32))
    costs = np.stack(costs)
    candidates = np.stack(candidates)
    first = np.argmin(costs, axis=0)
    first_shift = shifts[first]
    neighborhood = np.stack([_shift_x_edge(first_shift, dx) for dx in (-2, -1, 0, 1, 2)])
    local_shift = np.median(neighborhood, axis=0)
    regularized = costs + (2.0 / 255.0) * np.abs(
        shifts[:, None, None].astype(np.float32) - local_shift[None, :, :])
    selected = np.argmin(regularized, axis=0)
    best = np.take_along_axis(costs, selected[None, :, :], axis=0)[0]
    aligned = np.take_along_axis(candidates, selected[None, :, :], axis=0)[0]
    if return_shift:
        return best, aligned, shifts[selected].astype(np.float32), radius
    return best, aligned, radius


def source_relative_metrics(
        eye: np.ndarray,
        src_gray: ArrayLike,
        max_shift: int | None = None,
        coverage_error: float = 4.0 / 255.0) -> dict[str, float]:
    """Fallback source-relative renderer integrity for a picture without an exact map.

    Horizontal source search makes intended stereo displacement free. Coverage measures how much
    of the interior can still be explained by source content, while integrity measures retention
    of observed source texture. Shared placement may shift a row or change local scale to cover
    an exposed gap. The search can penalize either effect even on a correct draw. It is
    diagnostic only; ``exact_source_relative_metrics`` uses the exact production map.
    """
    original_h, original_w = eye.shape
    scale = min(1.0, 256.0 / original_w)
    if scale < 1.0:
        ew, eh = round(original_w * scale), round(original_h * scale)
        eye = resize_to(eye, ew, eh)
        if max_shift is not None:
            max_shift = max(1, round(max_shift * scale))
    else:
        eh, ew = eye.shape
    best, aligned, radius = source_align_map(eye, src_gray, max_shift)
    valid = np.ones_like(eye, dtype=bool)
    if ew > 2 * radius:
        valid[:, :radius] = False
        valid[:, ew - radius:] = False
    interior = best[valid]
    out = {
        "source_residual_p50": float(np.percentile(interior, 50) * 255.0),
        "source_residual_p95": float(np.percentile(interior, 95) * 255.0),
        "source_coverage_pct": float(np.mean(interior <= coverage_error) * 100.0),
    }

    gx_eye = np.abs(np.diff(eye, axis=1, prepend=eye[:, :1]))
    gy_eye = np.abs(np.diff(eye, axis=0, prepend=eye[:1, :]))
    gx_src = np.abs(np.diff(aligned, axis=1, prepend=aligned[:, :1]))
    gy_src = np.abs(np.diff(aligned, axis=0, prepend=aligned[:1, :]))
    texture_src = np.hypot(gx_src, gy_src)
    texture_eye = np.hypot(gx_eye, gy_eye)
    textured = valid & (texture_src >= 4.0 / 255.0)
    if textured.any():
        ratio = texture_eye[textured] / np.maximum(texture_src[textured], 1e-6)
        cosine = ((gx_eye[textured] * gx_src[textured] + gy_eye[textured] * gy_src[textured]) /
                  np.maximum(texture_eye[textured] * texture_src[textured], 1e-6))
        out["image_integrity_pct"] = float(
            np.mean((ratio >= 0.5) & (ratio <= 2.0) & (cosine >= 0.5)) * 100.0)
    else:
        out["image_integrity_pct"] = 100.0

    return out


def depth_ground_truth_metrics(
        prediction: ArrayLike,
        ground_truth: ArrayLike,
        kind: str = "disparity",
        validity: ArrayLike | None = None) -> dict[str, float] | None:
    """Positive-affine-aligned relative-depth accuracy plus boundary accuracy.

    Monocular models predict relative disparity, so comparing raw values to metric depth is not
    meaningful. Metric depth is converted to inverse depth, then prediction is affine-aligned on
    valid pixels. Constant-GT scenes use shift-only alignment so hallucinated structure cannot be
    fitted away. The RMSE is normalized by GT robust range (or full normalized range for flat GT).
    """
    prepared = prepare_depth_ground_truth(prediction, ground_truth, kind, validity)
    if prepared is None:
        return None
    aligned, target, valid, trange, norm, scale = prepared
    tv = target[valid]
    error = aligned[valid] - tv
    affine_nrmse_pct = float(
        np.sqrt(np.mean(error * error)) / max(norm, 1e-6) * 100.0)
    # Keep the strict one-pixel boundary contract as the sole compact edge score. Averaging it
    # with two/coarse three-pixel tolerances lets a broad, misplaced boundary buy back a real 1 px
    # regression—the opposite of the thin-silhouette behavior this evaluator must protect.
    pred_edge, gt_edge = depth_ground_truth_edges(
        aligned, target, valid, trange, threshold_factor=0.04)
    strict_edge_f1 = _boundary_f1(pred_edge, gt_edge, tolerance=1)
    # How much GT boundary the F1 was actually computed over. The score compares THRESHOLDED
    # binary edge sets, so on weakly-textured content -- where gradients sit near the 0.04 cutoff
    # -- a small depth change flips edge membership wholesale and the F1 swings without the depth
    # meaningfully moving. Measured on the depth-resolution ladder: tartanair_house_motion changed
    # MORE (4.12% affine-aligned depth NRMSE) and scored -0.08%, while tartanair_house_easy changed
    # LESS (3.20%) and scored -49.8%. Export the support so that instability is visible instead of
    # being read as a boundary regression.
    edge_support_pct = float(
        np.count_nonzero(gt_edge) / max(np.count_nonzero(valid), 1) * 100.0)
    return {
        "depth_gt_edge_support_pct": edge_support_pct,
        "depth_gt_affine_nrmse_pct": affine_nrmse_pct,
        "depth_gt_valid_pct": float(np.mean(valid) * 100.0),
        # A negative affine fit is a polarity inversion, not a monocular scale ambiguity.  The
        # alignment already collapses it to a constant so accuracy metrics fail too; retain this
        # explicit, non-cancellable signal for audits and hard qualification.
        "depth_gt_polarity_ok": 100.0 if scale > 0.0 else 0.0,
        "depth_gt_edge_f1": strict_edge_f1,
    }


def depth_ground_truth_lag(
        prediction: ArrayLike,
        ground_truth: ArrayLike,
        previous_ground_truth: ArrayLike,
        kind: str = "disparity",
        validity: ArrayLike | None = None,
        previous_validity: ArrayLike | None = None,
        current_edge_f1: float | None = None) -> float | None:
    """Positive boundary-F1 advantage for the previous GT frame over the current GT frame.

    Current depth should match current-frame geometry at least as well as the previous frame.
    Held depth on moving content instead matches the previous silhouette better. Clamp at zero
    so unrelated prediction noise cannot cancel real lag in other frames.
    """
    current = (depth_ground_truth_metrics(prediction, ground_truth, kind, validity)
               if current_edge_f1 is None else None)
    previous = depth_ground_truth_metrics(
        prediction, previous_ground_truth, kind, previous_validity)
    if previous is None or (current is None and current_edge_f1 is None):
        return None
    current_f1 = (current["depth_gt_edge_f1"]
                  if current_edge_f1 is None else float(current_edge_f1))
    return max(0.0, previous["depth_gt_edge_f1"] - current_f1)


def _static_region_mask_resized(now, before, ew, motion_threshold):
    """Source-static mask from source frames already resized to eye geometry."""
    moving = np.abs(now - before) >= motion_threshold
    radius = max(4, round(40 * eye_scale(ew)))
    return ~hdilate(moving, radius)


def static_region_mask(
        src: ArrayLike,
        prev_src: ArrayLike,
        ew: int,
        eh: int,
        motion_threshold: float = 3.0 / 255.0) -> np.ndarray:
    """Source-static eye-resolution mask without the places on and right beside a moving thing."""
    now = resize_to(src, ew, eh)
    before = resize_to(prev_src, ew, eh)
    return _static_region_mask_resized(now, before, ew, motion_threshold)


def prepared_content_rect(
        geometry: dict[str, Any],
        source_shape: tuple[int, int] | None = None) -> tuple[int, int, int, int]:
    """Return a verified half-open source rectangle before presentation scaling."""
    try:
        canvas = geometry["canvas_shape"]
        source = geometry["source_shape"]
        offset = geometry["content_offset"]
        cw, ch = canvas["width"], canvas["height"]
        w, h = source["width"], source["height"]
        x, y = offset["x"], offset["y"]
        if (any(type(v) is not int for v in (cw, ch, w, h, x, y))
                or not (0 < w <= cw and 0 < h <= ch)
                or (x, y) != ((cw - w) // 2, (ch - h) // 2)
                or (source_shape is not None and source_shape != (ch, cw))
                or geometry["schema"] != 1
                or geometry["method"] != ("identity" if (cw, ch) == (w, h)
                                          else "center-pad-black-no-resize")
                or geometry["padding"] != {
                    "left": x, "right": cw - x - w, "top": y, "bottom": ch - y - h}):
            raise ValueError
    except (KeyError, TypeError, ValueError) as exc:
        raise ValueError("invalid preparation_geometry for source canvas") from exc
    return x, y, x + w, y + h


def static_jitter_maps(
        left: np.ndarray,
        right: np.ndarray,
        prev_left: np.ndarray,
        prev_right: np.ndarray,
        src: np.ndarray,
        prev_src: np.ndarray,
        motion_threshold: float = 3.0 / 255.0,
        *,
        geometry: dict[str, Any] | None = None,
        prev_mapping: np.ndarray | None = None,
        prev_taps=(None, None),
        source_rgb_pair: tuple[np.ndarray, np.ndarray] | None = None,
        mapping: np.ndarray | None = None,
        mapping_shape: dict[str, Any] | None = None) -> tuple[list[np.ndarray], np.ndarray, float]:
    """Return signed-source-conditioned magnitudes, common support and eligible fraction.

    Hold the previous source coordinates and blend weights fixed while measuring source
    change. Updating either with the picture would hide changes introduced by the warp.
    """
    eh, ew = left.shape
    if src.shape != prev_src.shape or any(
            eye.shape != (eh, ew) for eye in (right, prev_left, prev_right)):
        raise ValueError("static jitter requires matching frame geometries")
    sh, sw = src.shape
    x0, y0, x1, y1 = (prepared_content_rect(geometry, src.shape)
                      if geometry is not None else (0, 0, sw, sh))
    if prev_mapping is None and mapping is None and mapping_shape is None:
        # Standalone no-map diagnostics retain the unwarped reference.
        now, before = resize_to(src, ew, eh), resize_to(prev_src, ew, eh)
        x = (np.arange(ew) + 0.5) * (sw / ew)
        y = (np.arange(eh) + 0.5) * (sh / eh)
        content = ((x >= x0) & (x < x1))[None, :] & ((y >= y0) & (y < y1))[:, None]
        stable = content & _static_region_mask_resized(
            now, before, max(1, round((x1 - x0) * ew / sw)), motion_threshold)
        source_delta = now - before
        residuals = [np.abs((eye - previous) - source_delta) * 255.0
                     for eye, previous in ((left, prev_left), (right, prev_right))]
    else:
        if (mapping_shape is None or prev_mapping is None or mapping is None
                or mapping.shape != (eh, ew * 2, 2) or prev_mapping.shape != mapping.shape
                or (mapping_shape["source_height"], mapping_shape["source_width"]) != src.shape):
            raise ValueError("static jitter requires both matching exact warp maps")
        sx, sy = mapping_shape["content_scale_x"], mapping_shape["content_scale_y"]
        u = ((np.arange(ew) + 0.5) / ew - (1 - sx) / 2) / sx
        v = ((np.arange(eh) + 0.5) / eh - (1 - sy) / 2) / sy
        content = (((u >= x0 / sw) & (u < x1 / sw))[None, :]
                   & ((v >= y0 / sh) & (v < y1 / sh))[:, None])
        # Dilation uses the real image's width. A larger prepared canvas must not expand
        # either the motion margin or the denominator of the 10% evidence test.
        stable_source = _static_region_mask_resized(
            src, prev_src, x1 - x0, motion_threshold)
        stable = content.copy()
        for field in (prev_mapping, mapping):
            for places in split_eyes(field):
                eye_u, eye_v = places[..., 0], places[..., 1]
                column = np.clip((eye_u * sw).astype(np.int32), 0, sw - 1)
                row = np.clip((eye_v * sh).astype(np.int32), 0, sh - 1)
                stable &= ((eye_u >= x0 / sw) & (eye_u < x1 / sw)
                           & (eye_v >= y0 / sh) & (eye_v < y1 / sh)
                           & stable_source[row, column])
        if (mapping_shape.get("live_sample") == SCENE_SAMPLE_POLICY
                and any(taps is None for taps in prev_taps)):
            raise ValueError("static jitter requires the previous scene samples for both eyes")
        delta = src - prev_src
        source_pair = source_rgb_pair if source_rgb_pair is not None else (src, prev_src)
        residuals = [np.zeros_like(left, dtype=np.float32) for _ in range(2)]
        # Only sample eligible locations. Bound the temporary bilinear gather arrays even
        # on high-resolution, entirely static clips.
        for start in range(0, eh, 64):
            rows, cols = np.nonzero(stable[start:start + 64])
            if not rows.size:
                continue
            rows += start
            for out, places in zip(residuals, split_eyes(prev_mapping)):
                out[rows, cols] = _sample_scalar_uv(delta, *places[rows, cols].T)
        for out, current, previous, taps in zip(
                residuals, (left, right), (prev_left, prev_right), prev_taps, strict=True):
            if taps is not None:
                _compose_scene_samples(out, delta, None, taps, source_pair=source_pair)
            # Keep the same support as the geometry check. Colour samples do not
            # create or erase correspondences at an occluding edge.
            for start in range(0, eh, 64):
                block = slice(start, start + 64)
                out[block] = np.abs((current[block] - previous[block]) - out[block]) * 255.0
            out[~stable] = 0.0
    support = np.count_nonzero(stable) / max(1, np.count_nonzero(content))
    return residuals, stable, support


def static_region_jitter(
        left: np.ndarray,
        right: np.ndarray,
        prev_left: np.ndarray,
        prev_right: np.ndarray,
        src: np.ndarray,
        prev_src: np.ndarray,
        motion_threshold: float = 3.0 / 255.0,
        min_support: float = TEMPORAL_MIN_SUPPORT,
        *,
        geometry: dict[str, Any] | None = None,
        prev_mapping: np.ndarray | None = None,
        prev_taps=(None, None),
        source_rgb_pair: tuple[np.ndarray, np.ndarray] | None = None,
        mapping: np.ndarray | None = None,
        mapping_shape: dict[str, Any] | None = None) -> tuple[float | None, float]:
    """Worst-eye temporal change over source regions that did not move.

    Moving source pixels are left out, and so is a margin of 1.3 % of the width on either side of
    them: the shifts right beside a moving thing change with it. In what is left, subtract the
    *signed* matched mono-source code-value change before taking the residual magnitude. This
    removes film grain, codec noise, and tiny exposure drift that the output reproduces, without
    allowing an equal-and-opposite output change to cancel.
    Returns (p95 luma/255, stable support fraction), or (None, support) when too little static
    evidence remains (camera motion / scene cut).
    """
    residuals, stable, support = static_jitter_maps(
        left, right, prev_left, prev_right, src, prev_src, motion_threshold,
        geometry=geometry, prev_mapping=prev_mapping, prev_taps=prev_taps,
        source_rgb_pair=source_rgb_pair,
        mapping=mapping, mapping_shape=mapping_shape)
    if support < min_support or not stable.any():
        return None, support
    return max(float(np.percentile(values[stable], 95)) for values in residuals), support


def _tile_positions(length, tile, stride):
    if length <= tile:
        return [0]
    return sorted(set(range(0, length - tile + 1, stride)) | {length - tile})


def dense_source_flow(
        prev_src: ArrayLike,
        src: ArrayLike,
        ew: int,
        eh: int,
        tile: int = 64,
        stride: int = 32,
        min_var: float = 2e-4) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Classical dense optical flow from overlapping phase-correlated source tiles.

    The returned vector maps previous -> current coordinates. Overlap/Hann accumulation produces
    a dense field while the downstream photometric mask rejects boundary tiles and ambiguous flow.
    This intentionally has no model/runtime dependency beyond NumPy.
    """
    before = resize_to(prev_src, ew, eh)
    now = resize_to(src, ew, eh)
    tile = max(16, min(tile, ew, eh))
    stride = max(8, min(stride, tile // 2))
    acc_u = np.zeros((eh, ew), np.float32)
    acc_v = np.zeros((eh, ew), np.float32)
    acc_w = np.zeros((eh, ew), np.float32)
    hann = np.outer(np.hanning(tile), np.hanning(tile)).astype(np.float32) + 0.05
    for y in _tile_positions(eh, tile, stride):
        for x in _tile_positions(ew, tile, stride):
            a = now[y:y + tile, x:x + tile]
            b = before[y:y + tile, x:x + tile]
            variance = max(float(a.var()), float(b.var()))
            if variance < min_var:
                continue
            dy, dx = phase_shift(a, b)  # shift previous tile onto current tile
            if abs(dx) > tile * 0.4 or abs(dy) > tile * 0.4:
                continue
            confidence = min(1.0, variance / 0.01)
            weight = hann * confidence
            acc_u[y:y + tile, x:x + tile] += dx * weight
            acc_v[y:y + tile, x:x + tile] += dy * weight
            acc_w[y:y + tile, x:x + tile] += weight
    valid = acc_w > 1e-5
    u = np.divide(acc_u, acc_w, out=np.zeros_like(acc_u), where=valid)
    v = np.divide(acc_v, acc_w, out=np.zeros_like(acc_v), where=valid)
    return u, v, valid


def warp_previous_with_flow(previous: np.ndarray, u: np.ndarray, v: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Bilinearly sample a previous frame into current coordinates using prev->current flow."""
    h, w = previous.shape
    yy, xx = np.mgrid[:h, :w].astype(np.float32)
    sx, sy = xx - u, yy - v
    valid = (sx >= 0) & (sx <= w - 1) & (sy >= 0) & (sy <= h - 1)
    x0 = np.floor(np.clip(sx, 0, w - 1)).astype(np.int32)
    y0 = np.floor(np.clip(sy, 0, h - 1)).astype(np.int32)
    x1 = np.minimum(x0 + 1, w - 1)
    y1 = np.minimum(y0 + 1, h - 1)
    wx, wy = sx - x0, sy - y0
    sampled = ((1 - wx) * (1 - wy) * previous[y0, x0]
               + wx * (1 - wy) * previous[y0, x1]
               + (1 - wx) * wy * previous[y1, x0]
               + wx * wy * previous[y1, x1])
    return sampled.astype(np.float32), valid


def warp_previous_nearest_with_flow(
        previous: np.ndarray,
        u: np.ndarray,
        v: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Edge-preserving nearest sample of a previous scalar field into current coordinates.

    Color/photometric validation benefits from bilinear filtering, but applying it to depth
    invents intermediate values at silhouettes and widens warp halos. A live depth-transport
    shader can implement this exact point-sampled operation cheaply.
    """
    h, w = previous.shape
    yy, xx = np.mgrid[:h, :w].astype(np.float32)
    sx, sy = xx - u, yy - v
    valid = (sx >= 0) & (sx <= w - 1) & (sy >= 0) & (sy <= h - 1)
    xi = np.rint(np.clip(sx, 0, w - 1)).astype(np.int32)
    yi = np.rint(np.clip(sy, 0, h - 1)).astype(np.int32)
    return previous[yi, xi].astype(np.float32), valid


def resize_forward_flow_to_current(
        flow: ArrayLike,
        valid: ArrayLike | None,
        width: int,
        height: int) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Resize source-grid prev->current flow and splat it onto the current-frame grid.

    Public optical-flow ground truth is conventionally indexed at previous-frame pixels, while
    ``warp_previous_with_flow`` needs a vector at each current pixel. Nearest forward splatting
    performs that coordinate conversion without pretending collisions/holes are valid evidence.
    """
    flow = np.asarray(flow, dtype=np.float32)
    if flow.ndim != 3 or flow.shape[-1] != 2:
        raise ValueError(f"optical flow must be HxWx2, got {flow.shape}")
    sh, sw = flow.shape[:2]
    valid = np.asarray(valid, dtype=bool) if valid is not None else np.isfinite(flow).all(axis=2)
    if valid.shape != (sh, sw):
        raise ValueError(f"optical-flow valid mask {valid.shape} does not match {(sh, sw)}")

    def scale_plane(plane, factor):
        image = Image.fromarray(np.nan_to_num(plane).astype(np.float32), mode="F")
        return np.asarray(image.resize((width, height), Image.BILINEAR), np.float32) * factor
    fu = scale_plane(flow[..., 0], width / float(sw))
    fv = scale_plane(flow[..., 1], height / float(sh))
    vm = np.asarray(Image.fromarray(valid.astype(np.uint8) * 255).resize(
        (width, height), Image.NEAREST)) > 127
    yy, xx = np.mgrid[:height, :width]
    tx = np.rint(xx + fu).astype(np.int32)
    ty = np.rint(yy + fv).astype(np.int32)
    keep = vm & np.isfinite(fu) & np.isfinite(fv)
    keep &= (tx >= 0) & (tx < width) & (ty >= 0) & (ty < height)
    flat = (ty[keep] * width + tx[keep]).ravel()
    sum_u = np.zeros(height * width, np.float32)
    sum_v = np.zeros(height * width, np.float32)
    weight = np.zeros(height * width, np.float32)
    np.add.at(sum_u, flat, fu[keep])
    np.add.at(sum_v, flat, fv[keep])
    np.add.at(weight, flat, 1.0)
    occupied = weight > 0
    u = np.divide(sum_u, weight, out=np.zeros_like(sum_u), where=occupied).reshape(height, width)
    v = np.divide(sum_v, weight, out=np.zeros_like(sum_v), where=occupied).reshape(height, width)
    return u, v, occupied.reshape(height, width)


def flow_temporal_metrics(
        left: np.ndarray,
        right: np.ndarray,
        prev_left: np.ndarray,
        prev_right: np.ndarray,
        src: np.ndarray,
        prev_src: np.ndarray,
        depth: np.ndarray | None = None,
        prev_depth: np.ndarray | None = None,
        min_support: float = TEMPORAL_MIN_SUPPORT,
        reference_flow: ArrayLike | None = None,
        reference_valid: ArrayLike | None = None) -> tuple[float | None, float | None, float]:
    """Motion-compensated output/depth temporal error.

    Exact public-dataset flow is used when supplied; otherwise the deterministic classical
    source-image estimator remains the fallback for ordinary clips.
    """
    eh, ew = left.shape
    # Quarter-area validation is sufficient for temporal structure and keeps the deterministic
    # evaluator fast. Values remain luma/255; flow vectors stay in validation-pixel units.
    scale = min(1.0, 256.0 / ew)
    vw, vh = max(32, round(ew * scale)), max(24, round(eh * scale))
    cur_l, cur_r = resize_to(left, vw, vh), resize_to(right, vw, vh)
    old_l, old_r = resize_to(prev_left, vw, vh), resize_to(prev_right, vw, vh)
    if reference_flow is not None:
        u, v, flow_valid = resize_forward_flow_to_current(
            reference_flow, reference_valid, vw, vh)
    else:
        u, v, flow_valid = dense_source_flow(prev_src, src, vw, vh)
    now_src = resize_to(src, vw, vh)
    before_src = resize_to(prev_src, vw, vh)
    warped_src, warp_valid = warp_previous_with_flow(before_src, u, v)
    reliable = flow_valid & warp_valid & (np.abs(now_src - warped_src) <= 10.0 / 255.0)
    # Shrink reliable regions so tile-flow boundary errors do not masquerade as output flicker.
    reliable &= ~hdilate(~reliable, 1)
    support = float(reliable.mean())
    if support < min_support:
        return None, None, support

    prev_l_warp, l_valid = warp_previous_with_flow(old_l, u, v)
    prev_r_warp, r_valid = warp_previous_with_flow(old_r, u, v)
    mask = reliable & l_valid & r_valid
    # Flow interpolation/illumination change is already visible in the registered mono source and
    # must not be labeled as a stereo-pipeline defect. Subtract that change while it is still
    # signed, then take the residual magnitude. Subtracting magnitudes would incorrectly score an
    # equal-and-opposite output change as perfect temporal agreement.
    source_delta = now_src - warped_src
    lerr = np.abs((cur_l - prev_l_warp) - source_delta)[mask] * 255.0
    rerr = np.abs((cur_r - prev_r_warp) - source_delta)[mask] * 255.0
    output_p95 = max(float(np.percentile(lerr, 95)), float(np.percentile(rerr, 95)))

    depth_p95 = None
    if depth is not None and prev_depth is not None:
        cur_d = resize_depth(depth, vw, vh)
        old_d = resize_depth(prev_depth, vw, vh)
        prev_d_warp, d_valid = warp_previous_nearest_with_flow(old_d, u, v)
        dmask = reliable & d_valid
        if float(dmask.mean()) >= min_support:
            depth_p95 = float(np.percentile(np.abs(cur_d - prev_d_warp)[dmask], 95) * 255.0)
    return output_p95, depth_p95, support


# ----------------------------------------------------------------------- per-frame

def _dumped_places(dump_dir: str | os.PathLike[str]) -> tuple[np.ndarray, dict[str, Any], np.ndarray] | None:
    """The map of a Dump 3D package, its sizes, and which pixels of ``sbs.png`` show a part of a letter.

    None for a package without a map and for a folder that is no package.
    """
    manifest_path = os.path.join(dump_dir, "dump_manifest.json")
    if not os.path.exists(manifest_path):
        return None
    # Reads the contracts of a package, which no run of the harness needs.
    from dump_contract_geometry import validate_warp_map_manifest

    with open(manifest_path, encoding="utf-8") as fh:
        manifest = json.load(fh)
    if not validate_warp_map_manifest(manifest, manifest["dimensions"], window=False):
        return None
    shape = manifest["warp_map_contract"]
    places = np.fromfile(os.path.join(dump_dir, "warp_map.f32"), dtype="<f4").reshape(
        shape["height"], shape["width"], 2)
    with Image.open(os.path.join(dump_dir, "warp_mask.png")) as mask:
        letters = np.asarray(mask.convert("RGB").getchannel("G")) > 0
    return places, shape, letters


def measure(dump_dir: str | os.PathLike[str]) -> dict[str, Any] | None:
    """Image measures of a Dump 3D package, or of another folder with a ``sbs.png``.

    The map of a package names the place of ``source.png`` that each pixel shows, and the pixel is
    compared with that place. Letters lie over the scene at places of their own, so pixels with a
    part of one are left out. Without a map each place is searched sideways, a much rougher check.
    """
    sbs_p = os.path.join(dump_dir, "sbs.png")
    source_p = os.path.join(dump_dir, "source.png")
    if not os.path.exists(sbs_p):
        return None
    left, right = split_eyes(load_gray(sbs_p))
    src = load_gray(source_p) if os.path.exists(source_p) else None
    dumped = _dumped_places(dump_dir) if src is not None else None

    out = {}
    fidelity = []
    if dumped is not None:
        places, shape, letters = dumped
        maps = split_eyes(places)
        scene, evidence = [], []
        for eye, eye_places, ink in zip((left, right), maps, split_eyes(letters)):
            expected, _, valid = _exact_expected_source_luma(eye.shape, src, eye_places, shape)
            # A pixel beside a letter is judged with its neighbours and must not see the letter.
            scene.append(np.where(ink, expected, eye))
            evidence.append((expected, None, valid & ~ink))
            fidelity.append(exact_source_relative_metrics(
                scene[-1], src, eye_places, shape, expected_evidence=evidence[-1], compact=True))
        vertical_px, vertical_pct, _ = exact_vertical_misalignment(
            *scene, src, *maps, shape, expected_evidence=tuple(evidence))
        if vertical_px is not None:
            out["vmisalign_p99_px"] = vertical_px
            out["vmisalign_p99_pct"] = vertical_pct
    else:
        field = disparity_field(left, right)
        if field is not None:
            _, dys, weights = field
            out["vmisalign_p99_px"] = weighted_pct(
                np.abs(dys), weights, VERTICAL_MISALIGNMENT_QUANTILE)
            out["vmisalign_p99_pct"] = out["vmisalign_p99_px"] / left.shape[0] * 100.0
        if src is not None:
            fidelity = [source_relative_metrics(eye, src) for eye in (left, right)]
    for key in ("source_coverage_pct", "image_integrity_pct"):
        values = [eye[key] for eye in fidelity if key in eye]
        if values:
            out[key] = min(values)

    model = ""
    meta_p = os.path.join(dump_dir, "meta.txt")
    if os.path.exists(meta_p):
        with open(meta_p) as f:
            for line in f:
                if line.startswith("depth_model="):
                    model = line.strip().split("=", 1)[1]
    out["_model"] = model
    out["_dump"] = os.path.basename(dump_dir)
    return out


def measure_seq_frame(
        path: str | os.PathLike[str],
        depth: np.ndarray | None = None,
        src_gray: np.ndarray | None = None,
        gt_depth: np.ndarray | None = None,
        gt_depth_kind: str = "disparity",
        gt_depth_valid: np.ndarray | None = None,
        warp_mask: np.ndarray | None = None,
        warp_mapping: np.ndarray | None = None,
        warp_mapping_shape: dict[str, Any] | None = None,
        src_rgb: np.ndarray | None = None,
        compact: bool = False,
        scene_field: np.ndarray | None = None,
        asked_depth: tuple[float, float] | None = None,
        subtitle_region: np.ndarray | None = None,
        subtitle_overlay_mask: np.ndarray | None = None,
        scene_taps=(None, None)) -> tuple[dict[str, Any], np.ndarray, np.ndarray]:
    """Spatial metrics for one harness SBS frame and its authenticated sidecars.

    ``depth`` is the network's depth and is compared with ground truth. ``scene_field`` is what the
    depth formula made of it, the picture's own part of ``base_parallax``, and says which places
    must look nearer than others. ``asked_depth`` is what ``depth_ends`` gives for the run.
    """
    sbs_rgb = load_rgb(path)
    sbs = rgb_luma(sbs_rgb)
    left, right = split_eyes(sbs)
    left_rgb, right_rgb = split_eyes(sbs_rgb)
    map_left = map_right = coverage_map = binocular_geometry = None
    out = {"_dump": os.path.basename(path)}
    if warp_mapping is not None:
        if warp_mapping_shape is None:
            raise ValueError("exact warp mapping is missing its shape contract")
        if warp_mapping.shape[:2] != sbs.shape:
            raise ValueError(
                f"warp map {warp_mapping.shape} does not match SBS {sbs.shape}")
        map_left, map_right = split_eyes(warp_mapping)
        if warp_mask is not None:
            hole_map = warp_mask if warp_mask.ndim == 2 else warp_mask[..., 0]
            coverage_map = hole_map < 0.5
        binocular_geometry = _exact_binocular_geometry(
            warp_mapping, warp_mapping_shape, coverage_map)
    # Ad-hoc dumps do not have a production inverse-warp sidecar, so retain the permissive
    # cross-eye matcher there. Harness eval replaces it below with exact localized evidence.
    if warp_mapping is None:
        field = disparity_field(left, right)
        if field is not None:
            _, dys, weights = field
            out["vmisalign_p99_px"] = weighted_pct(
                np.abs(dys), weights, VERTICAL_MISALIGNMENT_QUANTILE)
            out["vmisalign_p99_pct"] = (
                out["vmisalign_p99_px"] / left.shape[0] * 100.0)
    if depth is not None:
        if gt_depth is not None:
            gt_metrics = depth_ground_truth_metrics(
                depth, gt_depth, gt_depth_kind, gt_depth_valid)
            if gt_metrics:
                out.update(gt_metrics)
    if warp_mapping is not None and gt_depth is not None:
        truth = sbs_near_mid_metrics.reference_nearness(gt_depth, gt_depth_kind, gt_depth_valid)
        # Both eyes must refer to the same source row as well as the same column.
        # The output-row comparison above deliberately retains vertical misalignment.
        shown = sbs_relief.subpixel_disparity(
            warp_mapping, warp_mapping_shape, truth.shape[1], truth.shape[0], coverage_map)
        out.update(sbs_near_mid_metrics.near_mid_shape(shown, truth))
    if src_gray is not None:
        if warp_mapping is not None:
            expected_left = _exact_expected_source_luma(
                left.shape, src_gray, map_left, warp_mapping_shape, src_rgb=src_rgb, taps=scene_taps[0])
            expected_right = _exact_expected_source_luma(
                right.shape, src_gray, map_right, warp_mapping_shape, src_rgb=src_rgb, taps=scene_taps[1])
            lm = exact_source_relative_metrics(
                left, src_gray, map_left, warp_mapping_shape,
                eye_rgb=left_rgb if src_rgb is not None else None, src_rgb=src_rgb,
                expected_evidence=expected_left, compact=compact)
            rm = exact_source_relative_metrics(
                right, src_gray, map_right, warp_mapping_shape,
                eye_rgb=right_rgb if src_rgb is not None else None, src_rgb=src_rgb,
                expected_evidence=expected_right, compact=compact)
            vertical_px, vertical_pct, vertical_support = exact_vertical_misalignment(
                left, right, src_gray, map_left, map_right, warp_mapping_shape,
                src_rgb=src_rgb, expected_evidence=(expected_left, expected_right),
                binocular_geometry=binocular_geometry)
            out["vmisalign_support_pct"] = vertical_support
            if vertical_px is not None:
                out["vmisalign_p99_px"] = vertical_px
                out["vmisalign_p99_pct"] = vertical_pct
        else:
            lm = source_relative_metrics(left, src_gray)
            rm = source_relative_metrics(right, src_gray)
        for key in ("source_coverage_pct", "image_integrity_pct"):
            vals = [m[key] for m in (lm, rm) if key in m]
            if vals:
                out[key] = min(vals)
        for key in ("source_coverage_worst_patch_bad_pct",
                    "image_integrity_worst_patch_bad_pct"):
            vals = [m[key] for m in (lm, rm) if key in m]
            if vals:
                out[key] = max(vals)
        for key in ("source_fidelity_support_pct", "image_integrity_support"):
            supports = [m[key] for m in (lm, rm) if key in m]
            if supports:
                out[key] = min(supports)
    if warp_mapping is not None:
        scene = None if scene_field is None else scene_order(scene_field)
        if subtitle_region is not None:
            if src_gray is None:
                raise ValueError("subtitle-region metrics require the authenticated source frame")
            out.update(sbs_subtitle_metrics.measure_subtitle_region(
                left, right, src_gray, subtitle_region, warp_mapping_shape,
                binocular_geometry, overlay_mask=subtitle_overlay_mask))
        if src_gray is not None:
            out.update(exact_visible_disparity_metrics(
                warp_mapping, warp_mapping_shape, src_gray, warp_mask=warp_mask,
                binocular_geometry=binocular_geometry))
            shear = sbs_warp_shear_metrics.measure_cross_row_shear(
                warp_mapping, warp_mapping_shape,
                source=src_rgb if src_rgb is not None else src_gray,
                compact=compact)
            out.update({key: float(value) for key, value in shear.items()
                        if value is not None})
            if src_rgb is not None:
                interocular_evidence = (
                    sbs_interocular_phase_chroma.prepare_interocular_evidence(
                        src_rgb, left_rgb, right_rgb, map_left, map_right,
                        warp_mapping_shape, warp_mask=warp_mask, scene_taps=scene_taps))
                phase_chroma = (
                    sbs_interocular_phase_chroma
                    .measure_interocular_phase_chroma_prepared(interocular_evidence))
                retained_conflict = {
                    "interocular_phase_orientation_burden_pct",
                    "interocular_phase_orientation_support_pct",
                    "interocular_phase_orientation_support_count",
                    "interocular_phase_orientation_evidence_sufficient",
                }
                out.update({key: float(value) for key, value in phase_chroma.items()
                            if key in retained_conflict and value is not None})

                photometric = (
                    sbs_interocular_photometric_rivalry
                    .measure_interocular_photometric_rivalry_prepared(interocular_evidence))
                retained_photometric = {
                    "interocular_exposure_rivalry_burden_pct",
                    "interocular_exposure_rivalry_support_pct",
                    "interocular_exposure_rivalry_support_count",
                    "interocular_exposure_rivalry_evidence_sufficient",
                    "interocular_color_gain_rivalry_burden_pct",
                    "interocular_color_gain_rivalry_support_pct",
                    "interocular_color_gain_rivalry_support_count",
                    "interocular_color_gain_rivalry_evidence_sufficient",
                }
                out.update({key: float(value) for key, value in photometric.items()
                            if key in retained_photometric and value is not None})

                window_depth = None if scene is None else resize_depth(
                    scene, int(warp_mapping_shape["source_width"]),
                    int(warp_mapping_shape["source_height"]))
                # Only columns count here. Rows move by two cells of the field at most, about one
                # row of this measure's own raster.
                window = sbs_stereo_window_metrics.measure_stereo_window_violation(
                    warp_mapping[..., 0], warp_mapping_shape, src_rgb,
                    depth=window_depth, coverage_mask=coverage_map, compact=True)
                retained_window = {
                    "experimental_stereo_window_support_count",
                    "experimental_stereo_window_support_pct",
                    "experimental_stereo_window_crossed_burden_pct",
                }
                out.update({key: float(value) for key, value in window.items()
                            if key in retained_window and value is not None})

        out.update(exact_warp_mapping_metrics(
            warp_mapping, warp_mapping_shape, scene=scene, warp_mask=warp_mask,
            binocular_geometry=binocular_geometry, depth_ends=asked_depth))
    return out, sbs, left


SEQUENCE_SPATIAL_WORKERS_ENV = "SBSBENCH_SPATIAL_WORKERS"
SEQUENCE_SPATIAL_BACKEND_ENV = "SBSBENCH_SPATIAL_BACKEND"
SEQUENCE_SPATIAL_PIXEL_BUDGET_ENV = "SBSBENCH_SPATIAL_PIXEL_BUDGET_MPX"
SEQUENCE_SPATIAL_MAX_WORKERS = 24
SEQUENCE_SPATIAL_MAX_CONFIGURED_WORKERS = 64
SEQUENCE_SPATIAL_DEFAULT_PIXEL_BUDGET_MPX = 24.0
_SEQUENCE_SPATIAL_EXECUTOR = None
_SEQUENCE_SPATIAL_EXECUTOR_BACKEND = None


def _sequence_spatial_worker_count(frame_count, packed_pixels=None):
    """Return a deterministic CPU- and image-memory-bounded spatial worker count."""
    if frame_count < 1:
        return 0
    configured = os.environ.get(SEQUENCE_SPATIAL_WORKERS_ENV)
    if configured is not None:
        try:
            requested = int(configured)
        except ValueError as exc:
            raise ValueError(
                f"{SEQUENCE_SPATIAL_WORKERS_ENV} must be an integer from 1 to "
                f"{SEQUENCE_SPATIAL_MAX_CONFIGURED_WORKERS}") from exc
        if not 1 <= requested <= SEQUENCE_SPATIAL_MAX_CONFIGURED_WORKERS:
            raise ValueError(
                f"{SEQUENCE_SPATIAL_WORKERS_ENV} must be from 1 to "
                f"{SEQUENCE_SPATIAL_MAX_CONFIGURED_WORKERS}, got {configured!r}")
        return min(requested, frame_count)
    if frame_count < 8:
        return 1
    workers = min(SEQUENCE_SPATIAL_MAX_WORKERS, os.cpu_count() or 1, frame_count)
    if packed_pixels is not None and packed_pixels > 0:
        try:
            pixel_budget_mpx = float(os.environ.get(
                SEQUENCE_SPATIAL_PIXEL_BUDGET_ENV,
                SEQUENCE_SPATIAL_DEFAULT_PIXEL_BUDGET_MPX))
        except ValueError as exc:
            raise ValueError(
                f"{SEQUENCE_SPATIAL_PIXEL_BUDGET_ENV} must be positive") from exc
        if not np.isfinite(pixel_budget_mpx) or pixel_budget_mpx <= 0.0:
            raise ValueError(f"{SEQUENCE_SPATIAL_PIXEL_BUDGET_ENV} must be positive")
        memory_workers = max(1, int(pixel_budget_mpx * 1_000_000 // packed_pixels))
        workers = min(workers, memory_workers)
    return workers


def _measure_sequence_spatial_job(job):
    """Load and measure one frame in a worker; return scalars only, never image arrays."""
    frame_id = job["frame_id"]
    try:
        depth = load_depth(job["depth_path"]) if job["depth_path"] else None
        src_rgb = load_rgb(job["source_path"]) if job["source_path"] else None
        src = rgb_luma(src_rgb) if src_rgb is not None else None
        gt_depth = load_depth(job["gt_depth_path"]) if job["gt_depth_path"] else None
        gt_valid = None
        if job["gt_valid_path"]:
            with Image.open(job["gt_valid_path"]) as valid_image:
                gt_valid = np.asarray(valid_image.convert("L"), dtype=np.uint8) >= 128
        subtitle_region = None
        if job.get("subtitle_region_path"):
            if src is None:
                raise ValueError("subtitle region exists without a source frame")
            subtitle_region = load_binary_source_mask(
                job["subtitle_region_path"], src.shape)
        subtitle_overlay_mask = None
        if job.get("subtitle_overlay_mask_path"):
            if src is None:
                raise ValueError("subtitle overlay mask exists without a source frame")
            subtitle_overlay_mask = load_binary_source_mask(
                job["subtitle_overlay_mask_path"], src.shape)
        warp_mask = None
        if job["warp_mask_path"]:
            with Image.open(job["warp_mask_path"]) as mask_image:
                # Every canonical consumer uses the red channel only. Keep conversion semantics
                # identical for palette/grayscale inputs without retaining a 3-channel NumPy
                # array for the lifetime of this high-resolution frame job.
                red_channel = mask_image.convert("RGB").getchannel("R")
                warp_mask = np.asarray(red_channel, np.float32) / 255.0
        warp_mapping = (
            load_warp_mapping(job["warp_mapping_path"], job["mapping_shape"])
            if job["warp_mapping_path"] else None)
        scene_field = (load_scene_field(job["scene_field_path"], job["scene_field_layout"])
                       if job.get("scene_field_path") else None)
        row, _, _ = measure_seq_frame(
            job["sbs_path"], depth, src, gt_depth, job["gt_kind"],
            gt_depth_valid=gt_valid, warp_mask=warp_mask,
            warp_mapping=warp_mapping, warp_mapping_shape=job["mapping_shape"],
            scene_taps=(load_scene_taps(job["taps_path"], job["mapping_shape"], frame_id)
                        if job.get("taps_path") else (None, None)),
            src_rgb=src_rgb, compact=job["compact"], scene_field=scene_field,
            asked_depth=job.get("asked_depth"),
            subtitle_region=subtitle_region, subtitle_overlay_mask=subtitle_overlay_mask)
        row["_frame_id"] = frame_id
        return row
    except Exception as exc:
        raise RuntimeError(
            f"spatial metric worker failed for frame {frame_id}: {exc}") from exc


def enable_reusable_spatial_executor() -> None:
    """Keep one ordered worker pool alive across clips in a CLI evaluation process."""
    global _SEQUENCE_SPATIAL_EXECUTOR, _SEQUENCE_SPATIAL_EXECUTOR_BACKEND
    if _SEQUENCE_SPATIAL_EXECUTOR is not None:
        return
    worker_count = _sequence_spatial_worker_count(1_000_000)
    if worker_count <= 1:
        return
    backend = os.environ.get(SEQUENCE_SPATIAL_BACKEND_ENV, "process").strip().lower()
    if backend not in {"process", "thread"}:
        raise ValueError(
            f"{SEQUENCE_SPATIAL_BACKEND_ENV} must be 'process' or 'thread', got {backend!r}")
    executor_type = (concurrent.futures.ThreadPoolExecutor if backend == "thread" else
                     concurrent.futures.ProcessPoolExecutor)
    _SEQUENCE_SPATIAL_EXECUTOR = executor_type(max_workers=worker_count)
    _SEQUENCE_SPATIAL_EXECUTOR_BACKEND = backend


def disable_reusable_spatial_executor() -> None:
    """Release the optional run-level pool; safe to call repeatedly and from ``atexit``."""
    global _SEQUENCE_SPATIAL_EXECUTOR, _SEQUENCE_SPATIAL_EXECUTOR_BACKEND
    executor, _SEQUENCE_SPATIAL_EXECUTOR = _SEQUENCE_SPATIAL_EXECUTOR, None
    _SEQUENCE_SPATIAL_EXECUTOR_BACKEND = None
    if executor is not None:
        executor.shutdown(wait=True)


atexit.register(disable_reusable_spatial_executor)


def _measure_sequence_spatial_rows(jobs):
    """Run independent jobs serially or in an ordered bounded process pool."""
    packed_pixels = None
    if jobs:
        shape = jobs[0].get("mapping_shape")
        if isinstance(shape, dict):
            width, height = shape.get("width"), shape.get("height")
            if isinstance(width, int) and isinstance(height, int):
                packed_pixels = width * height
    worker_count = _sequence_spatial_worker_count(len(jobs), packed_pixels)
    if worker_count <= 1:
        return [_measure_sequence_spatial_job(job) for job in jobs]
    backend = os.environ.get(SEQUENCE_SPATIAL_BACKEND_ENV, "process").strip().lower()
    if backend not in {"process", "thread"}:
        raise ValueError(
            f"{SEQUENCE_SPATIAL_BACKEND_ENV} must be 'process' or 'thread', got {backend!r}")
    # Direct build_report.py execution selects threads because a spawn-based process executor would
    # recursively execute its top-level report construction. The guarded generate_report.py
    # launcher, evaluator, and rescorer can safely select isolated process workers.
    # A run-level executor removes Windows process-spawn/import cost for every later clip. Submit
    # at most the image-memory-bounded worker count at once even when the shared pool is larger.
    if _SEQUENCE_SPATIAL_EXECUTOR is not None:
        if backend != _SEQUENCE_SPATIAL_EXECUTOR_BACKEND:
            raise ValueError("spatial backend changed while a reusable executor was active")
        rows = []
        for start in range(0, len(jobs), worker_count):
            rows.extend(_SEQUENCE_SPATIAL_EXECUTOR.map(
                _measure_sequence_spatial_job, jobs[start:start + worker_count]))
        return rows
    executor_type = (concurrent.futures.ThreadPoolExecutor if backend == "thread" else
                     concurrent.futures.ProcessPoolExecutor)
    with executor_type(max_workers=worker_count) as executor:
        # executor.map preserves input order. Materialize before temporal work so a worker failure
        # cannot leak a partial sequence result into aggregate/worst-frame selection.
        return list(executor.map(_measure_sequence_spatial_job, jobs))


def measure_sequence(
        seq_dir: str | os.PathLike[str],
        frames_dir: str | os.PathLike[str] | None = None,
        compact: bool = False) -> tuple[list[dict[str, Any]], dict[str, Any]] | None:
    """Measure one authenticated harness clip under spatial and motion-aware contracts.

    Temporal image changes are never measured as raw frame differences: ordinary source motion
    would dominate them. ``static_jitter`` uses independently static source support, while
    ``flow_temporal`` compensates source motion using authenticated flow before measuring output
    residuals. Authenticated depth and stereo sidecars add GT-only evidence without becoming
    enhanced-pop labels.
    """
    sbs_by_id = indexed_files(os.path.join(seq_dir, "sbs_*.png"), "sbs_")
    if not sbs_by_id:
        return None
    frame_ids = sorted(sbs_by_id)
    src_by_id = indexed_files(os.path.join(frames_dir, "frame_*.*"), "frame_") if frames_dir else {}
    src_by_id = {i: p for i, p in src_by_id.items()
                 if p.lower().endswith((".png", ".jpg", ".jpeg"))}
    if frames_dir and set(src_by_id) != set(frame_ids):
        missing_src = sorted(set(frame_ids) - set(src_by_id))
        missing_sbs = sorted(set(src_by_id) - set(frame_ids))
        raise ValueError(f"source/SBS frame-id mismatch: missing source={missing_src}, missing SBS={missing_sbs}")
    depth_by_id = indexed_files(os.path.join(seq_dir, "depth_*.png"), "depth_")
    if depth_by_id and set(depth_by_id) != set(frame_ids):
        missing_depth = sorted(set(frame_ids) - set(depth_by_id))
        extra_depth = sorted(set(depth_by_id) - set(frame_ids))
        raise ValueError(f"depth/SBS frame-id mismatch: missing depth={missing_depth}, extra depth={extra_depth}")
    # The harness writes the scene's field for every frame. Pictures from elsewhere may come without.
    scene_field_by_id = indexed_files(
        os.path.join(seq_dir, "base_parallax_*.f32"), "base_parallax_")
    field_layout = asked_depth = None
    if scene_field_by_id:
        if set(scene_field_by_id) != set(frame_ids):
            missing_field = sorted(set(frame_ids) - set(scene_field_by_id))
            extra_field = sorted(set(scene_field_by_id) - set(frame_ids))
            raise ValueError(
                f"scene-field/SBS frame-id mismatch: missing field={missing_field}, "
                f"extra field={extra_field}")
        contract_path = os.path.join(seq_dir, "contract.json")
        try:
            with open(contract_path, encoding="utf-8") as contract_file:
                contract = json.load(contract_file)
            field_layout, asked_depth = scene_field_layout(contract), depth_ends(contract)
        except (OSError, ValueError) as exc:
            raise ValueError(f"scene fields lack a valid contract {contract_path}: {exc}") from exc
    mask_by_id = indexed_files(os.path.join(seq_dir, "warp_mask_*.png"), "warp_mask_")
    if mask_by_id and set(mask_by_id) != set(frame_ids):
        missing_mask = sorted(set(frame_ids) - set(mask_by_id))
        extra_mask = sorted(set(mask_by_id) - set(frame_ids))
        raise ValueError(
            f"warp-mask/SBS frame-id mismatch: missing mask={missing_mask}, extra mask={extra_mask}")
    mapping_by_id = indexed_files(os.path.join(seq_dir, "warp_map_*.f32"), "warp_map_")
    taps_by_id = indexed_files(os.path.join(seq_dir, "warp_taps_*.bin"), "warp_taps_")
    mapping_shape = None
    if mapping_by_id:
        missing_mapping = sorted(set(frame_ids) - set(mapping_by_id))
        extra_mapping = sorted(set(mapping_by_id) - set(frame_ids))
        if missing_mapping or extra_mapping:
            raise ValueError(
                "warp-map/SBS frame-id mismatch: "
                f"missing map={missing_mapping}, extra map={extra_mapping}")
        shape_path = os.path.join(seq_dir, "warp_map_shape.json")
        try:
            with open(shape_path, encoding="utf-8") as shape_file:
                mapping_shape = json.load(shape_file)
        except (OSError, ValueError) as exc:
            raise ValueError(f"invalid warp-map shape contract {shape_path}: {exc}") from exc
    elif os.path.exists(os.path.join(seq_dir, "warp_map_shape.json")):
        raise ValueError("warp-map shape contract exists without frame maps")
    if taps_by_id or (mapping_shape and mapping_shape.get("live_sample") == SCENE_SAMPLE_POLICY):
        if not mapping_by_id or set(taps_by_id) != set(frame_ids):
            raise ValueError("scene sample/SBS frame-id mismatch")
    gt_by_id = indexed_files(
        os.path.join(frames_dir, "gt_depth", "frame_*.*"), "frame_") if frames_dir else {}
    if gt_by_id and set(gt_by_id) != set(frame_ids):
        missing_gt = sorted(set(frame_ids) - set(gt_by_id))
        extra_gt = sorted(set(gt_by_id) - set(frame_ids))
        raise ValueError(f"GT-depth/SBS frame-id mismatch: missing GT={missing_gt}, extra GT={extra_gt}")
    gt_valid_by_id = indexed_files(
        os.path.join(frames_dir, "gt_depth_valid", "frame_*.*"),
        "frame_") if frames_dir else {}
    if gt_valid_by_id and set(gt_valid_by_id) != set(gt_by_id):
        missing_valid = sorted(set(gt_by_id) - set(gt_valid_by_id))
        extra_valid = sorted(set(gt_valid_by_id) - set(gt_by_id))
        raise ValueError(
            "GT-depth-valid/frame-id mismatch: "
            f"missing validity={missing_valid}, extra validity={extra_valid}")
    subtitle_region_by_id = indexed_files(
        os.path.join(frames_dir, "gt_subtitle_region", "frame_*.png"),
        "frame_") if frames_dir else {}
    if subtitle_region_by_id and set(subtitle_region_by_id) != set(frame_ids):
        missing_region = sorted(set(frame_ids) - set(subtitle_region_by_id))
        extra_region = sorted(set(subtitle_region_by_id) - set(frame_ids))
        raise ValueError(
            "GT-subtitle-region/SBS frame-id mismatch: "
            f"missing region={missing_region}, extra region={extra_region}")
    subtitle_overlay_by_id = indexed_files(
        os.path.join(frames_dir, "gt_subtitle_overlay_mask", "frame_*.png"),
        "frame_") if frames_dir else {}
    if subtitle_overlay_by_id and set(subtitle_overlay_by_id) != set(frame_ids):
        missing_overlay = sorted(set(frame_ids) - set(subtitle_overlay_by_id))
        extra_overlay = sorted(set(subtitle_overlay_by_id) - set(frame_ids))
        raise ValueError(
            "GT-subtitle-overlay-mask/SBS frame-id mismatch: "
            f"missing overlay={missing_overlay}, extra overlay={extra_overlay}")
    gt_right_by_id = indexed_files(
        os.path.join(frames_dir, "gt_right", "frame_*.*"), "frame_") if frames_dir else {}
    if gt_right_by_id and set(gt_right_by_id) != set(frame_ids):
        missing_gt = sorted(set(frame_ids) - set(gt_right_by_id))
        extra_gt = sorted(set(gt_right_by_id) - set(frame_ids))
        raise ValueError(
            f"GT-right/SBS frame-id mismatch: missing GT={missing_gt}, extra GT={extra_gt}")
    flow_by_id = indexed_files(
        os.path.join(frames_dir, "gt_flow", "frame_*.npz"), "frame_") if frames_dir else {}
    expected_flow_ids = set(frame_ids[1:])
    if flow_by_id and set(flow_by_id) != expected_flow_ids:
        missing_flow = sorted(expected_flow_ids - set(flow_by_id))
        extra_flow = sorted(set(flow_by_id) - expected_flow_ids)
        raise ValueError(f"GT-flow/frame-id mismatch: missing GT={missing_flow}, extra GT={extra_flow}")
    gt_kind = "disparity"
    clip_meta = {}
    require_gt_depth = require_gt_flow = require_subtitle_region = False
    require_subtitle_tight_mask = require_subtitle_oracle = False
    reference_stereo_available = False
    if frames_dir:
        meta_path = os.path.join(frames_dir, "meta.json")
        try:
            with open(meta_path, encoding="utf-8") as meta_file:
                clip_meta = json.load(meta_file)
            if not isinstance(clip_meta, dict):
                raise ValueError("metadata root must be an object")
            if "required_gt_stereo" in clip_meta:
                raise ValueError(
                    "required_gt_stereo is retired; use reference_stereo_available")
            gt_kind = clip_meta.get("gt_depth_kind", gt_kind)
            require_gt_depth, require_gt_flow = depth_flow_evidence_requirements(clip_meta)
            require_subtitle_region = clip_meta.get(
                "required_gt_subtitle_region", False)
            require_subtitle_tight_mask = clip_meta.get(
                "required_gt_subtitle_tight_mask", False)
            if require_subtitle_tight_mask and not require_subtitle_region:
                raise ValueError(
                    "required_gt_subtitle_tight_mask requires "
                    "required_gt_subtitle_region=true")
            require_subtitle_oracle = clip_meta.get(
                "required_gt_subtitle_sanitizer_oracle", False)
            reference_stereo_available = bool(
                clip_meta.get("reference_stereo_available", False))
        except OSError as exc:
            raise ValueError(f"cannot read clip metadata {meta_path}: {exc}") from exc
        except (TypeError, ValueError) as exc:
            raise ValueError(f"invalid clip metadata {meta_path}: {exc}") from exc
    if require_gt_depth and not gt_by_id:
        raise ValueError("clip requires GT depth, but no gt_depth sidecars were found")
    if require_gt_depth and gt_kind not in ("metric", "depth") and not gt_valid_by_id:
        raise ValueError(
            "clip requires disparity GT, but no authenticated gt_depth_valid sidecars were found")
    if require_gt_flow and not flow_by_id:
        raise ValueError("clip requires GT optical flow, but no gt_flow sidecars were found")
    if require_subtitle_region and not subtitle_region_by_id:
        raise ValueError(
            "clip requires GT subtitle regions, but no gt_subtitle_region sidecars were found")
    if require_subtitle_region and not mapping_by_id:
        raise ValueError("clip requires GT subtitle metrics, but exact warp maps are unavailable")
    if (require_subtitle_tight_mask or require_subtitle_oracle) and not subtitle_overlay_by_id:
        raise ValueError(
            "clip requires an authenticated subtitle tight mask, but no "
            "gt_subtitle_overlay_mask sidecars were found")
    if reference_stereo_available and not gt_right_by_id:
        raise ValueError(
            "clip declares diagnostic stereo reference availability, but no gt_right sidecars "
            "were found")

    spatial_jobs = [{
        "frame_id": frame_id,
        "sbs_path": sbs_by_id[frame_id],
        "depth_path": depth_by_id.get(frame_id),
        "scene_field_path": scene_field_by_id.get(frame_id),
        "scene_field_layout": field_layout,
        "asked_depth": asked_depth,
        "source_path": src_by_id.get(frame_id),
        "gt_depth_path": gt_by_id.get(frame_id),
        "gt_valid_path": gt_valid_by_id.get(frame_id),
        "subtitle_region_path": subtitle_region_by_id.get(frame_id),
        "subtitle_overlay_mask_path": (
            subtitle_overlay_by_id.get(frame_id)
            if require_subtitle_tight_mask or require_subtitle_oracle else None),
        "warp_mask_path": mask_by_id.get(frame_id),
        "warp_mapping_path": mapping_by_id.get(frame_id),
        "taps_path": taps_by_id.get(frame_id),
        "mapping_shape": mapping_shape,
        "gt_kind": gt_kind,
        "compact": compact,
    } for frame_id in frame_ids]
    rows = _measure_sequence_spatial_rows(spatial_jobs)
    measured_ids = [row.get("_frame_id") for row in rows]
    if measured_ids != frame_ids:
        raise RuntimeError(
            f"spatial metric frame order changed: expected={frame_ids}, got={measured_ids}")
    static_jitters = []
    flow_temporals, depth_gt_lags = [], []
    transition_counts = {
        "temporal_expected_transition_count": max(0, len(frame_ids) - 1),
        "source_temporal_transition_count": 0,
        "static_applicable_transition_count": 0,
        "static_measured_transition_count": 0,
        "flow_applicable_transition_count": 0,
        "flow_measured_transition_count": 0,
        "gt_depth_transition_count": 0,
        "gt_depth_lag_measured_transition_count": 0,
    }
    track_surfaces = bool(gt_by_id and flow_by_id and mapping_by_id)
    previous_field = previous_truth = settling = None
    state_by_id = indexed_files(os.path.join(seq_dir, "v2_state_*.json"), "v2_state_")
    if state_by_id and set(state_by_id) != set(frame_ids):
        raise ValueError("depth-state/SBS frame-id mismatch")
    prev_left = prev_right = prev_src = prev_src_rgb = prev_gt_depth = prev_gt_valid = prev_mapping = None
    prev_taps = (None, None)
    if len(frame_ids) > 1:
        for row, frame_id in zip(rows, frame_ids):
            sbs = rgb_luma(load_rgb(sbs_by_id[frame_id]))
            left, right = split_eyes(sbs)
            # Static and canonical flow-temporal scoring do not consume depth. Decode it in this
            # second pass only when authenticated GT temporal metrics can use it; spatial scoring
            # already measured depth for every frame above.
            depth = (load_depth(depth_by_id[frame_id])
                     if frame_id in depth_by_id and gt_by_id else None)
            src_rgb = load_rgb(src_by_id[frame_id]) if frame_id in src_by_id else None
            src = rgb_luma(src_rgb) if src_rgb is not None else None
            mapping = (load_warp_mapping(mapping_by_id[frame_id], mapping_shape)
                       if src is not None and mapping_by_id else None)
            gt_depth = load_depth(gt_by_id[frame_id]) if frame_id in gt_by_id else None
            gt_valid = None
            if frame_id in gt_valid_by_id:
                with Image.open(gt_valid_by_id[frame_id]) as valid_image:
                    gt_valid = np.asarray(valid_image.convert("L"), dtype=np.uint8) >= 128
            if state_by_id:
                with open(state_by_id[frame_id], encoding="utf-8") as state_file:
                    fresh = json.load(state_file)["named_values"]["fresh"]
                row["near_mid_reset_count"] = float(prev_left is not None and fresh != 0)
            if track_surfaces:
                # Reconstruct only on flow clips. Keep two source fields, never the full sequence
                # of binocular rasters in worker results. A reset remains visible in the score.
                coverage = None
                if frame_id in mask_by_id:
                    with Image.open(mask_by_id[frame_id]) as mask:
                        coverage = np.asarray(mask.convert("RGB").getchannel("R")) < 128
                truth = sbs_near_mid_metrics.reference_nearness(gt_depth, gt_kind, gt_valid)
                field = sbs_relief.subpixel_disparity(
                    mapping, mapping_shape, truth.shape[1], truth.shape[0], coverage)
            if prev_left is not None:
                if src is not None and prev_src is not None:
                    transition_counts["source_temporal_transition_count"] += 1
                    jitter, support = static_region_jitter(
                        left, right, prev_left, prev_right, src, prev_src,
                        geometry=clip_meta.get("preparation_geometry"),
                        prev_mapping=prev_mapping, prev_taps=prev_taps,
                        source_rgb_pair=(src_rgb, prev_src_rgb),
                        mapping=mapping, mapping_shape=mapping_shape)
                    row["static_support"] = support
                    if support >= TEMPORAL_MIN_SUPPORT:
                        transition_counts["static_applicable_transition_count"] += 1
                    if jitter is not None:
                        row["static_jitter"] = jitter
                        static_jitters.append(jitter)
                        transition_counts["static_measured_transition_count"] += 1
                    reference_flow = reference_valid = None
                    if frame_id in flow_by_id:
                        with np.load(flow_by_id[frame_id], allow_pickle=False) as flow_data:
                            reference_flow = np.asarray(flow_data["flow"], dtype=np.float32)
                            if "valid" in flow_data:
                                reference_valid = np.asarray(flow_data["valid"], dtype=bool)
                    # Canonical temporal metrics use authenticated dataset flow only; ordinary
                    # clips abstain and may be inspected by the separately versioned oracle.
                    if reference_flow is not None:
                        if track_surfaces:
                            tracked, settling = sbs_near_mid_motion.measure_transition(
                                previous_field, field, previous_truth, truth, reference_flow,
                                reference_valid, settling)
                            row.update(tracked)
                        flow_temporal, _flow_depth_diagnostic, flow_support = (
                            flow_temporal_metrics(
                                left, right, prev_left, prev_right, src, prev_src,
                                reference_flow=reference_flow,
                                reference_valid=reference_valid))
                        row["flow_support"] = flow_support
                        if flow_support >= TEMPORAL_MIN_SUPPORT:
                            transition_counts["flow_applicable_transition_count"] += 1
                        if flow_temporal is not None:
                            row["flow_temporal"] = flow_temporal
                            flow_temporals.append(flow_temporal)
                            transition_counts["flow_measured_transition_count"] += 1
                if depth is not None and gt_depth is not None and prev_gt_depth is not None:
                    transition_counts["gt_depth_transition_count"] += 1
                    depth_gt_lag = depth_ground_truth_lag(
                        depth, gt_depth, prev_gt_depth, gt_kind,
                        validity=gt_valid, previous_validity=prev_gt_valid,
                        current_edge_f1=row.get("depth_gt_edge_f1"))
                    if depth_gt_lag is not None:
                        row["depth_gt_lag_f1"] = depth_gt_lag
                        depth_gt_lags.append(depth_gt_lag)
                        transition_counts["gt_depth_lag_measured_transition_count"] += 1
            prev_left, prev_right = left, right
            prev_mapping = mapping
            prev_taps = (load_scene_taps(taps_by_id[frame_id], mapping_shape, frame_id)
                         if mapping is not None and frame_id in taps_by_id else (None, None))
            prev_src, prev_src_rgb, prev_gt_depth = src, src_rgb, gt_depth
            prev_gt_valid = gt_valid
            if track_surfaces:
                previous_field, previous_truth = field, truth
    agg = aggregate(rows)
    for metric in ("near_mid_motion", "near_mid_stop"):
        values = [row[metric] for row in rows if metric in row]
        if values:
            agg[metric + "_p95"] = float(np.percentile(values, 95))
    agg.update({key: float(value) for key, value in transition_counts.items()})
    if (transition_counts["static_measured_transition_count"] !=
            transition_counts["static_applicable_transition_count"]):
        raise ValueError(
            "static temporal metric missing on an evidence-qualified transition: "
            f"measured={transition_counts['static_measured_transition_count']}, "
            f"applicable={transition_counts['static_applicable_transition_count']}")
    if (transition_counts["flow_measured_transition_count"] !=
            transition_counts["flow_applicable_transition_count"]):
        raise ValueError(
            "flow temporal metric missing on an evidence-qualified transition: "
            f"measured={transition_counts['flow_measured_transition_count']}, "
            f"applicable={transition_counts['flow_applicable_transition_count']}")
    if static_jitters:
        agg["static_jitter_p50"] = float(np.percentile(static_jitters, 50))
        agg["static_jitter_p95"] = float(np.percentile(static_jitters, 95))
    if flow_temporals:
        agg["flow_temporal_p50"] = float(np.percentile(flow_temporals, 50))
        agg["flow_temporal_p95"] = float(np.percentile(flow_temporals, 95))
    if depth_gt_lags:
        agg["depth_gt_lag_f1_p50"] = float(np.percentile(depth_gt_lags, 50))
        agg["depth_gt_lag_f1_p95"] = float(np.percentile(depth_gt_lags, 95))
    if require_gt_depth:
        missing = [k for k in ("depth_gt_affine_nrmse_pct", "depth_gt_edge_f1")
                   if k not in agg]
        if (transition_counts["gt_depth_lag_measured_transition_count"] !=
                transition_counts["gt_depth_transition_count"]):
            missing.append("depth_gt_lag_f1_p95")
        if missing:
            raise ValueError(f"required GT-depth metrics unavailable: {missing}")
    if require_gt_flow and "flow_temporal_p95" not in agg:
        raise ValueError("required GT-flow temporal metric unavailable")
    if require_subtitle_region:
        missing = [key for key in (
            "subtitle_region_binocular_support_pct",
            "subtitle_constant_plane_rms_error_pct",
            "subtitle_plane_abs_disparity_pct",
            "subtitle_disparity_variance_pct2",
            "subtitle_sharpness_preservation_pct",
        ) if key not in agg]
        if missing:
            raise ValueError(f"required GT-subtitle-region metrics unavailable: {missing}")
    if require_subtitle_tight_mask or require_subtitle_oracle:
        missing = [key for key in (
            "subtitle_glyph_sample_visibility_pct",
            "subtitle_glyph_soft_plane_inlier_pct",
        ) if key not in agg]
        if missing:
            raise ValueError(f"required GT-subtitle-glyph metrics unavailable: {missing}")
    return rows, agg


def filter_aggregate_by_evidence(
        rows: list[dict[str, Any]],
        aggregate_metrics: dict[str, Any],
        metric_specs: dict[str, dict[str, Any]],
        clip_meta: dict[str, Any] | None = None) -> dict[str, Any]:
    """Keep the compact policy/evidence vector and exclude unsupported detector outputs.

    Standalone validators may expose sub-components or raw residuals for visual debugging. They are
    deliberately absent from canonical results and cannot leak into model features. A low-support
    numeric value also must not contaminate a clip mean/max merely because another frame has enough
    support. Aggregate-only temporal percentiles are left intact because their producers already
    apply transition support before publishing them.
    """
    policy_names = set(metric_specs)
    evidence_names = {
        spec.get("requires") for spec in metric_specs.values()
        if isinstance(spec.get("requires"), str)
    }
    retained = policy_names | evidence_names
    filtered = {
        key: value for key, value in aggregate_metrics.items()
        if key in retained or key.startswith("_") or key.endswith("_transition_count")
    }
    # A clip maximum proves the detector fired at least once, but cannot tell
    # whether a difficult transition vanished on just one side of a comparison.
    for key in ("near_mid_pair_count", "near_mid_motion_count", "near_mid_stop_count"):
        if key in filtered:
            filtered["_" + key + "_frames"] = [
                row.get("_frame_id", i) for i, row in enumerate(rows)
                if metric_evidence_state(key, {"requires": key}, row, clip_meta) == "applicable"]
    spread = "exact_visible_pop_spread_pct"
    if (clip_meta and clip_meta.get("name") == "fast_motion" and len(rows) == 24
            and spread in metric_specs and all(
                metric_evidence_state(spread, metric_specs[spread], row, clip_meta) == "applicable"
                and metric_value_valid(row, spread) and row[spread] >= 0 for row in rows)):
        filtered["_max_visible_pop_spread_pct"] = max(row[spread] for row in rows)
    for metric, spec in metric_specs.items():
        if not any(metric in row for row in rows):
            continue
        values = [float(row[metric]) for row in rows
                  if metric_evidence_state(metric, spec, row, clip_meta) == "applicable"
                  and metric_value_valid(row, metric)]
        if not values:
            filtered.pop(metric, None)
            continue
        filtered[metric] = float(
            max(values) if metric in HARD_MAX_AGG else
            min(values) if metric in HARD_MIN_AGG else
            sum(values) if metric in SUM_AGG else np.mean(values))
    return filtered


# ---------------------------------------------------------------------------- main

FMT = ["vmisalign_p99_pct", "source_coverage_pct", "image_integrity_pct"]
SEQ_FMT = [
    "near_mid_order_pct", "near_mid_relief_error_pct", "near_mid_relief_pct",
    "near_mid_motion_p95", "near_mid_stop_p95", "near_mid_reset_count",
    "exact_visible_pop_spread_pct",
    "exact_positive_disparity_pct", "exact_negative_disparity_pct",
    "exact_beyond_setting_pct", "exact_polarity_ok",
    "source_coverage_pct", "source_coverage_worst_patch_bad_pct",
    "image_integrity_pct", "image_integrity_worst_patch_bad_pct",
    "subtitle_glyph_sample_visibility_pct",
    "subtitle_glyph_soft_plane_inlier_pct",
    "subtitle_plane_abs_disparity_pct",
    "vmisalign_p99_pct",
    "exact_mapping_stretch_pct", "exact_mapping_fold_pct",
    "warp_cross_row_shear_severity_pct",
    "experimental_stereo_window_crossed_burden_pct",
    "interocular_phase_orientation_burden_pct",
    "interocular_exposure_rivalry_burden_pct",
    "interocular_color_gain_rivalry_burden_pct",
    "static_jitter_p95", "flow_temporal_p95",
    "depth_gt_affine_nrmse_pct", "depth_gt_edge_f1",
]
TEMPORAL_KEYS = [
    "near_mid_motion_p95", "near_mid_stop_p95",
    "static_jitter_p95", "flow_temporal_p95",
    "depth_gt_lag_f1_p95",
]


def print_table(rows: list[dict[str, Any]], agg: dict[str, Any], fmt: Sequence[str] = FMT) -> None:
    hdr = f"{'dump':<26}{'model':<22}" + "".join(f"{k.replace('pop_', '').replace('_px', ''):>13}" for k in fmt)
    print(hdr)
    print("-" * len(hdr))
    for r in rows:
        line = f"{r.get('_dump', ''):<26}{r.get('_model', ''):<22}"
        line += "".join(f"{r[k]:>13.3f}" if k in r else f"{'-':>13}" for k in fmt)
        print(line)
    print("-" * len(hdr))
    line = f"{'MEAN (n=%d)' % agg['_n']:<48}"
    line += "".join(f"{agg[k]:>13.3f}" if k in agg else f"{'-':>13}" for k in fmt)
    print(line)


def print_diff(agg: dict[str, Any], base: dict[str, Any], fmt: Sequence[str] = FMT) -> None:
    print("\nvs baseline:")
    for k in dict.fromkeys((*fmt, *TEMPORAL_KEYS)):
        if k in agg and k in base:
            d = agg[k] - base[k]
            pct = (d / base[k] * 100.0) if base[k] else 0.0
            arrow = "+" if d >= 0 else ""
            print(f"  {k:<16} {base[k]:>10.3f} -> {agg[k]:>10.3f}   {arrow}{d:>8.3f} ({arrow}{pct:.1f}%)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Validated visual metrics for host SBS output.")
    ap.add_argument("dumps", nargs="*", help="dump_* folders, or a harness output dir with --seq")
    ap.add_argument("--glob", help="glob pattern for dump folders (quote it)")
    ap.add_argument("--seq", help="harness clip: a directory of sbs_*.png (adds temporal metrics)")
    ap.add_argument(
        "--frames",
        help="harness input frames and optional authenticated GT/temporal sidecars")
    ap.add_argument("--json", help="write the scorecard JSON here")
    ap.add_argument("--baseline", help="print deltas vs this scorecard JSON")
    args = ap.parse_args()

    if args.seq:
        res = measure_sequence(args.seq, args.frames)
        if not res:
            sys.exit(f"no sbs_*.png in {args.seq}")
        rows, agg = res
        print_table(rows, agg, SEQ_FMT)
        if args.baseline:
            with open(args.baseline) as f:
                base = json.load(f)
            print_diff(agg, base.get("aggregate", base), SEQ_FMT)
        if args.json:
            with open(args.json, "w") as f:
                json.dump({"aggregate": agg, "frames": rows}, f, indent=2)
            print(f"\nwrote {args.json}")
        return

    dirs = list(args.dumps)
    if args.glob:
        dirs += glob.glob(args.glob)
    dirs = [d for d in dirs if os.path.isdir(d)]
    if not dirs:
        ap.error("no dump folders given (positional args or --glob)")

    rows = []
    for d in sorted(dirs):
        try:
            m = measure(d)
        except (KeyError, OSError, ValueError) as exc:
            print(f"skip {d}: {exc}", file=sys.stderr)
            continue
        if m:
            rows.append(m)
        else:
            print(f"skip {d}: no sbs.png", file=sys.stderr)
    if not rows:
        sys.exit("no measurable dumps")

    agg = aggregate(rows)
    print_table(rows, agg)

    if args.baseline:
        with open(args.baseline) as f:
            base = json.load(f)
        print_diff(agg, base.get("aggregate", base))

    if args.json:
        with open(args.json, "w") as f:
            json.dump({"aggregate": agg, "frames": rows}, f, indent=2)
        print(f"\nwrote {args.json}")


if __name__ == "__main__":
    main()
