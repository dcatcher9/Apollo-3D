"""Metrics measured from the exact warp map of a frame: binocular geometry, visible disparity, image integrity and
the source-relative residual.
"""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

import numpy as np

import sbs_interocular_metrics
from sbsbench_io import SCENE_SAMPLE_POLICY, rgb_luma
from sbsbench_image_ops import (
    _compose_scene_samples, _largest_component_pct, _local_mean, _sample_rgb_uv, _sample_scalar_uv, weighted_pct, weighted_pcts,
)

if TYPE_CHECKING:
    from numpy.typing import ArrayLike


def _exact_expected_source_luma(
        eye_shape: tuple[int, int],
        src_gray: ArrayLike,
        source_places: ArrayLike,
        shape: dict[str, Any],
        src_rgb: ArrayLike | None = None,
        taps=None) -> tuple[np.ndarray, np.ndarray | None, np.ndarray]:
    """Reconstruct the luma sampled by one production eye and its content mask.

    The map names the centre. Sparse samples supply additional colour contributions
    without changing geometry. Keeping this reconstruction here prevents vertical-alignment
    and source-fidelity metrics from drifting apart.
    """
    source_places = np.asarray(source_places, dtype=np.float32)
    if source_places.shape != (*eye_shape, 2):
        raise ValueError(
            f"source-coordinate eye {source_places.shape} != output eye {eye_shape} with x and y")
    if not np.isfinite(source_places).all():
        raise ValueError("source-coordinate eye contains non-finite coordinates")
    height, eye_width = eye_shape
    scale_x = float(shape.get("content_scale_x", 0.0))
    scale_y = float(shape.get("content_scale_y", 0.0))
    if not (0.0 < scale_x <= 1.0 and 0.0 < scale_y <= 1.0):
        raise ValueError("exact source metric requires valid content scales")

    output_u = (np.arange(eye_width, dtype=np.float32) + 0.5) / float(eye_width)
    output_v = (np.arange(height, dtype=np.float32) + 0.5) / float(height)
    lo_x, lo_y = 0.5 * (1.0 - scale_x), 0.5 * (1.0 - scale_y)
    valid = ((output_v[:, None] >= lo_y) & (output_v[:, None] <= lo_y + scale_y)
             & (output_u[None, :] >= lo_x) & (output_u[None, :] <= lo_x + scale_x))
    if not valid.any():
        raise ValueError("exact source metric has no valid content pixels")
    live_u, live_v = np.moveaxis(np.clip(source_places, 0.0, 1.0), -1, 0)

    expected_rgb = None
    if taps is None and shape.get("live_sample") == SCENE_SAMPLE_POLICY:
        raise ValueError("missing scene sample evidence")
    if src_rgb is None:
        expected = _sample_scalar_uv(src_gray, live_u, live_v)
        if taps is not None:
            _compose_scene_samples(expected, src_gray, valid, taps)
    else:
        expected_rgb = _sample_rgb_uv(src_rgb, live_u, live_v)
        if taps is not None:
            _compose_scene_samples(expected_rgb, src_rgb, valid, taps)
        expected = rgb_luma(expected_rgb)
    return expected, expected_rgb, valid


REFERENCE_STREAM_ASPECT = sbs_interocular_metrics.REFERENCE_STREAM_ASPECT


def perceived_disparity_pct(disparity_px: ArrayLike, eye_width: float, eye_height: float) -> float | np.ndarray:
    """Disparity as a reference-aspect-equivalent percentage of image geometry.

    Raw percent-of-width changes meaning when the requested image shape changes. Convert through
    eye height and express the result at the validated 5120x2160 reference aspect. No physical
    display size or placement is assumed.
    """
    return sbs_interocular_metrics.perceived_disparity_pct(
        disparity_px, eye_width, eye_height)


def _inverse_position_jacobian(position: ArrayLike, valid: ArrayLike, nominal_step: float) -> np.ndarray:
    """Output-pixel area represented by each sample of an inverted source-U row.

    ``_invert_row`` has already rejected folds, clamps, non-monotonic runs, and ambiguous
    duplicate correspondences.  This second pass refuses to bridge a missing source interval and
    converts the remaining source-uniform samples into output-area weights.  The latter matters
    for comfort tails: a one-source-pixel sample stretched over ten output pixels must contribute
    more rendered area than an ordinary one-pixel sample.
    """
    position = np.asarray(position, dtype=np.float32)
    valid = np.asarray(valid, dtype=bool) & np.isfinite(position)
    weights = np.zeros(position.shape, dtype=np.float32)
    if position.size < 2:
        return weights
    step = np.diff(position)
    adjacent = valid[:-1] & valid[1:] & (step > 1e-6)
    ordinary = step[adjacent]
    typical_step = float(np.median(ordinary)) if ordinary.size else float(nominal_step)
    # Match the monotonic-run inversion's conservative gap rule in output space.  A genuine
    # smooth stretch remains area evidence; an occlusion jump between independent runs does not.
    maximum_step = max(4.0 * float(nominal_step), 8.0 * typical_step)
    usable = adjacent & (step <= maximum_step)
    interval_weight = np.where(usable, step, 0.0).astype(np.float32)
    weights[:-1] += 0.5 * interval_weight
    weights[1:] += 0.5 * interval_weight
    return weights


def _exact_binocular_geometry(
        mapping: ArrayLike,
        shape: dict[str, Any],
        coverage_map: ArrayLike | None = None) -> dict[str, Any]:
    """Invert both exact eye maps onto common source columns.

    The monotonic-run inversion is applied to the two eyes independently, then actual binocular
    disparity is measured as ``x_right - x_left`` only where the same source point is uniquely and
    mutually visible.  Doubling one eye's displacement instead would make a common sideways movement
    look like stereo disparity and double a one-eye fault.

    An output row shows source rows that lie a little above or below it.  ``output_v`` is the place of
    the output rows in the source when nothing is moved, ``source_v`` the row that is really shown
    at each sample, and ``row_difference`` how much lower the right eye's row lies than the left
    eye's, in output pixels.  A sample that is not valid has the output row's own place.
    ``common_shift`` is how far beside its own place both eyes together show a sample, in output
    pixels: near things are drawn a little larger and the background comes in at their outlines.

    Returned ``weight`` is the mean left/right output Jacobian in output-eye pixels.  Columns outside
    [0, 1], bars, folds, map gaps, ambiguous duplicate runs, and (when supplied) invalid forward
    coverage never receive weight.
    """
    mapping = np.asarray(mapping, dtype=np.float32)
    height = int(shape.get("height", 0))
    eye_width = int(shape.get("eye_width", 0))
    scale_x = float(shape.get("content_scale_x", 0.0))
    scale_y = float(shape.get("content_scale_y", 0.0))
    if mapping.shape != (height, 2 * eye_width, 2):
        raise ValueError("binocular geometry map does not match its shape contract")
    if not np.isfinite(mapping).all():
        raise ValueError("binocular geometry map contains non-finite coordinates")
    if min(height, eye_width, scale_x, scale_y) <= 0.0:
        raise ValueError("binocular geometry contract is missing positive geometry")
    if coverage_map is not None:
        coverage_map = np.asarray(coverage_map, dtype=bool)
        if coverage_map.shape != mapping.shape[:2]:
            raise ValueError("forward coverage does not match binocular geometry")

    lo_x = 0.5 * (1.0 - scale_x)
    lo_y = 0.5 * (1.0 - scale_y)
    output_u = (np.arange(eye_width, dtype=np.float32) + 0.5) / float(eye_width)
    output_v = (np.arange(height, dtype=np.float32) + 0.5) / float(height)
    content_x = (output_u >= lo_x) & (output_u <= lo_x + scale_x)
    content_rows = np.flatnonzero((output_v >= lo_y) & (output_v <= lo_y + scale_y))
    analysis_width = max(2, int(round(scale_x * eye_width)))
    target_u = (np.arange(analysis_width, dtype=np.float32) + 0.5) / analysis_width
    straight_v = np.clip((output_v[content_rows] - lo_y) / scale_y, 0.0, 1.0)
    unwarped_x = (lo_x + target_u * scale_x) * eye_width - 0.5
    output_x = np.arange(eye_width, dtype=np.float32)
    nominal_step = scale_x * eye_width / analysis_width

    disparity = np.full((content_rows.size, analysis_width), np.nan, dtype=np.float32)
    common_shift = np.full_like(disparity, np.nan)
    source_v = np.broadcast_to(straight_v[:, None], disparity.shape).copy()
    row_difference = np.zeros_like(disparity)
    weight = np.zeros_like(disparity)
    support_weight = np.zeros_like(disparity)
    for target_row, output_row in enumerate(content_rows):
        positions = []
        jacobians = []
        rows = []
        for eye_index in range(2):
            offset = eye_index * eye_width
            source_u_row, source_v_row = mapping[output_row, offset:offset + eye_width].T
            invertible = content_x.copy()
            if coverage_map is not None:
                invertible &= coverage_map[output_row, offset:offset + eye_width]
            position, unique = sbs_interocular_metrics._invert_row(
                output_x, source_u_row, invertible, target_u,
                values_are_output_positions=True)
            positions.append(position)
            jacobians.append(_inverse_position_jacobian(position, unique, nominal_step))
            rows.append(np.interp(position, output_x, source_v_row))
        common = (np.isfinite(positions[0]) & np.isfinite(positions[1])
                  & (jacobians[0] > 0.0) & (jacobians[1] > 0.0))
        if not common.any():
            continue
        disparity[target_row, common] = (
            positions[1][common] - positions[0][common])
        common_shift[target_row, common] = (
            0.5 * (positions[0][common] + positions[1][common])
            - unwarped_x[common])
        source_v[target_row, common] = np.clip(
            0.5 * (rows[0][common] + rows[1][common]), 0.0, 1.0)
        row_difference[target_row, common] = (
            rows[1][common] - rows[0][common]) * scale_y * height
        weight[target_row, common] = (
            0.5 * (jacobians[0][common] + jacobians[1][common]))
        # Common *rendered area* is limited by the smaller eye footprint. Counting source-grid
        # samples alone lets a map cover the entire source inside a narrow output strip and hide
        # the collapse from the disparity-tail denominator. Keep statistical sample count and
        # output-area support separate.
        support_weight[target_row, common] = np.minimum(
            jacobians[0][common], jacobians[1][common])

    return {
        "eye_width": eye_width,
        "target_u": target_u,
        "output_v": straight_v,
        "source_v": source_v,
        "disparity": disparity,
        "common_shift": common_shift,
        "row_difference": row_difference,
        "weight": weight,
        "support_weight": support_weight,
        "valid": weight > 0.0,
        "possible_count": int(content_rows.size * analysis_width),
    }


# A field whose nearest and farthest places differ by less than this share of the width has no order
# to judge: at 320 columns the eyes would differ by three hundredths of a pixel.
SCENE_MIN_RANGE = 5.0e-5


def scene_order(field: ArrayLike) -> np.ndarray:
    """The scene's field on a scale of 0 (its farthest place) to 1 (its nearest).

    Depth order and flattened depth are judged by shares of the picture's own range, so that they
    mean the same for every depth setting.
    """
    field = np.asarray(field, dtype=np.float32)
    farthest, nearest = float(field.min()), float(field.max())
    if nearest - farthest < SCENE_MIN_RANGE:
        return np.zeros_like(field)
    return (field - farthest) / (nearest - farthest)


def exact_warp_mapping_metrics(
        mapping: ArrayLike,
        shape: dict[str, Any],
        scene: ArrayLike | None = None,
        warp_mask: ArrayLike | None = None,
        tail: float = 0.999,
        binocular_geometry: dict[str, Any] | None = None,
        depth_ends: tuple[float, float] | None = None) -> dict[str, Any]:
    """Geometry metrics from the production shader's exact inverse map.

    Unlike tile phase correlation, this sees smooth/thin/local subjects and does not depend on
    output texture. ``scene`` is the scene's field over the whole source as ``scene_order`` gives it;
    without it the measures of depth order and of flattened depth abstain. ``depth_ends`` is how far
    in front of and behind the screen the scene was asked to reach, in percent of the picture's
    width; without it the measure of what lies beyond abstains.
    """
    mapping = np.asarray(mapping, dtype=np.float32)
    if mapping.ndim != 3 or mapping.shape[2] != 2:
        raise ValueError(f"warp mapping must be Hx(2W)x2, got {mapping.shape}")
    if not np.isfinite(mapping).all():
        raise ValueError("warp mapping contains non-finite coordinates")
    height, packed_width = mapping.shape[:2]
    if packed_width % 2:
        raise ValueError(f"warp mapping width must be even, got {mapping.shape}")
    eye_width = packed_width // 2
    if shape.get("width") != packed_width or shape.get("height") != height:
        raise ValueError("warp mapping array does not match its shape contract")
    if shape.get("eye_width") != eye_width or shape.get("eye_height") != height:
        raise ValueError("warp mapping eye geometry is inconsistent")
    source_width = float(shape.get("source_width", 0))
    source_height = float(shape.get("source_height", 0))
    scale_x = float(shape.get("content_scale_x", 0))
    scale_y = float(shape.get("content_scale_y", 0))
    if min(source_width, source_height, scale_x, scale_y) <= 0.0:
        raise ValueError("warp mapping is missing positive source/content geometry")

    if warp_mask is not None:
        warp_mask = np.asarray(warp_mask, dtype=np.float32)
        if warp_mask.shape[:2] != mapping.shape[:2] or warp_mask.ndim not in (2, 3):
            raise ValueError(
                f"warp mask {warp_mask.shape} does not match warp mapping {mapping.shape}")
        hole_map = warp_mask if warp_mask.ndim == 2 else warp_mask[..., 0]
        coverage_map = hole_map < 0.5
    else:
        coverage_map = None

    stretch_pcts = []
    fold_pcts = []
    mapping_support_pcts = []
    output_v = (np.arange(height, dtype=np.float32) + 0.5) / float(height)
    lo_y = 0.5 * (1.0 - scale_y)
    content_y = (output_v >= lo_y) & (output_v <= lo_y + scale_y)
    output_u = (np.arange(eye_width, dtype=np.float32) + 0.5) / float(eye_width)
    lo_x = 0.5 * (1.0 - scale_x)
    content_x = (output_u >= lo_x) & (output_u <= lo_x + scale_x)
    content = content_y[:, None] & content_x[None, :]

    for eye_index in range(2):
        sampled_u = mapping[:, eye_index * eye_width:(eye_index + 1) * eye_width, 0]
        valid = content & np.isfinite(sampled_u)
        if not valid.any():
            raise ValueError("warp mapping has no valid content pixels")
        # Topology is measured from the coordinate the live sampler consumes. Off-screen demand
        # is clipped here and therefore appears as a repeated-column stretch instead of a second,
        # redundant clamp percentage.
        live_sampled_u = np.clip(sampled_u, 0.0, 1.0)

        # Exact source-coordinate Jacobian. A healthy unwarped mapping advances by one baseline
        # source step per output pixel. Near-zero/reversed steps expose repeated columns, folds,
        # and rubber-band fill without depending on source texture or a candidate-chosen matcher.
        # Topology measures the coordinate consumed by the texture sampler, not merely requested
        # geometry. Columns beside the picture collapse onto its edge when the shader clamps them
        # and must therefore appear as repeated columns/stretch.
        source_x = live_sampled_u * source_width
        source_step = np.diff(source_x, axis=1)
        adjacent = valid[:, 1:] & valid[:, :-1]
        content_adjacent = content[:, 1:] & content[:, :-1]
        mapping_support_pcts.append(float(
            np.count_nonzero(adjacent) / max(np.count_nonzero(content_adjacent), 1) * 100.0))
        baseline_step = source_width / max(scale_x * eye_width, 1.0)
        ratio_map = np.abs(source_step) / max(baseline_step, 1e-6)
        ratio = ratio_map[adjacent]
        if ratio.size:
            stretch_pcts.append(float(np.mean(ratio < 0.35) * 100.0))
            fold_pcts.append(float(np.mean(
                source_step[adjacent] < -0.05 * baseline_step) * 100.0))

    binocular = (binocular_geometry if binocular_geometry is not None else
                 _exact_binocular_geometry(mapping, shape, coverage_map))
    binocular_valid = binocular["valid"]
    binocular_count = int(np.count_nonzero(binocular_valid))
    possible_count = max(int(binocular["possible_count"]), 1)
    binocular_output_area = float(np.sum(binocular["support_weight"]))
    out = {
        "exact_binocular_support_pct": float(
            np.clip(binocular_output_area / possible_count * 100.0, 0.0, 100.0)),
        "exact_binocular_support_count": binocular_count,
        "exact_mapping_support_pct": min(mapping_support_pcts, default=0.0),
        "exact_mapping_stretch_pct": max(stretch_pcts, default=0.0),
        "exact_mapping_fold_pct": max(fold_pcts, default=0.0),
        "exact_local_polarity_support_pct": 0.0,
        "exact_local_polarity_support_count": 0,
    }

    if binocular_count:
        signed = binocular["disparity"][binocular_valid]
        area_weight = binocular["weight"][binocular_valid]
        lo_tail, hi_tail = weighted_pcts(
            signed, area_weight, (1.0 - tail, tail))
        one_pixel_pct = perceived_disparity_pct(1.0, eye_width, height)
        disparity_pct = signed * one_pixel_pct
        out.update({
            "exact_positive_disparity_pct": perceived_disparity_pct(
                max(0.0, hi_tail), eye_width, height),
            "exact_negative_disparity_pct": perceived_disparity_pct(
                max(0.0, -lo_tail), eye_width, height),
            "exact_over_3pct_area_pct": float(
                np.sum(area_weight[np.abs(disparity_pct) > 3.0])
                / np.sum(area_weight) * 100.0),
            "exact_common_shift_p95_px": weighted_pct(
                np.abs(binocular["common_shift"][binocular_valid]), area_weight, 0.95),
        })
        out["exact_common_shift_p95_pct"] = perceived_disparity_pct(
            out["exact_common_shift_p95_px"], eye_width, height)
        if depth_ends is not None:
            in_front, behind = depth_ends
            asked, width_pct = in_front + behind, 100.0 / (scale_x * eye_width)
            # Behind there is only rounding to allow for, so a single point too far fails. The depth
            # formula has no end in front, so there the nearest things have room of their own and
            # the last thousandth of the area does not count; METRICS.md says how much and why.
            rounding = 0.02 * width_pct
            room = max(0.22 * asked + 0.25 * min(asked, 1.0), rounding)
            nearest = -lo_tail if asked > 0.0 else -float(signed.min())
            out["exact_beyond_setting_pct"] = 100.0 * max(
                0.0, (nearest * width_pct - in_front) / room,
                (float(signed.max()) * width_pct - behind) / rounding)

    # The raw binocular sign above is the standard left-to-right displacement xR-xL. What is near
    # moves right in the left eye and left in the right eye, so near-is-high ordering is positive
    # in -disparity. Keeping that sign conversion explicit prevents the comfort tails (which are
    # directional xR-xL evidence) from being confused with depth order.
    if scene is not None:
        out["exact_polarity_support_pct"] = 0.0
    if scene is not None and binocular_count >= 64:
        target_u = np.broadcast_to(
            binocular["target_u"][None, :], binocular["disparity"].shape)
        sampled_depth = _sample_scalar_uv(scene, target_u, binocular["source_v"])
        near_signed = -binocular["disparity"]
        area_weight_map = binocular["weight"]
        sampled = sampled_depth[binocular_valid]
        ordered = near_signed[binocular_valid]
        sample_weight = area_weight_map[binocular_valid]
        # Disparity plateaus. Places of different depth that a limit pins to one end of the range
        # all render at an identical disparity -- a flat plane with no relief.
        # exact_visible_pop_spread_pct cannot see this: it is a p0.5..p99.5 spread, so pinning
        # pixels onto the two extremes places those percentiles inside the plateaus and REWARDS
        # clipping. Report each plateau separately, with the depth range it swallowed:
        # a plateau covering one depth is legitimate flat geometry (sky, a far wall) and the
        # correct rendering, while one spanning a wide depth range is destroyed relief. Both are
        # needed -- the plateau fraction alone conflates the two, which is exactly the mistake the
        # cardboarding work made before splitting near from far.
        depth_p01, d20, d80, depth_p99 = weighted_pcts(
            sampled, sample_weight, (0.01, 0.20, 0.80, 0.99))
        depth_span = depth_p99 - depth_p01
        for _name, _extreme in (("far", float(np.min(ordered))),
                                ("near", float(np.max(ordered)))):
            _at = np.isclose(ordered, _extreme, atol=1e-3, rtol=0.0)
            _w = float(np.sum(sample_weight))
            out[f"exact_disparity_plateau_{_name}_pct"] = float(
                np.sum(sample_weight[_at]) / max(_w, 1e-9) * 100.0)
            _span = 0.0
            if np.count_nonzero(_at) >= 64 and depth_span > 1e-6:
                _at_p01, _at_p99 = weighted_pcts(
                    sampled[_at], sample_weight[_at], (0.01, 0.99))
                _span = float((_at_p99 - _at_p01) / depth_span * 100.0)
            out[f"exact_disparity_plateau_{_name}_depth_span_pct"] = _span
        far, near = sampled <= d20, sampled >= d80
        if d80 - d20 >= 0.02 and far.any() and near.any():
            margin = (weighted_pct(ordered[near], sample_weight[near], 0.50)
                      - weighted_pct(ordered[far], sample_weight[far], 0.50))
            out["exact_polarity_ok"] = 100.0 if margin > 0.01 else 0.0
            out["exact_polarity_support_pct"] = float(
                (np.sum(sample_weight[far]) + np.sum(sample_weight[near]))
                / np.sum(sample_weight) * 100.0)
        else:
            out["exact_polarity_ok"] = 100.0

        # Local order must agree too: a globally correct median can hide an inverted face,
        # weapon, or thin subject. Pair tests operate only on mutually visible source samples,
        # never across a rejected fold/gap or an invalid forward-coverage region.
        violation = np.zeros(binocular_valid.shape, dtype=bool)
        local_support = np.zeros(binocular_valid.shape, dtype=bool)
        comparable_count = 0
        grid_height, grid_width = binocular_valid.shape
        for dy, dx in ((0, 1), (0, 4), (1, 0), (4, 0)):
            if dy >= grid_height or dx >= grid_width:
                continue
            a_y = slice(0, grid_height - dy if dy else grid_height)
            b_y = slice(dy, grid_height)
            a_x = slice(0, grid_width - dx if dx else grid_width)
            b_x = slice(dx, grid_width)
            pair_valid = binocular_valid[a_y, a_x] & binocular_valid[b_y, b_x]
            depth_delta = sampled_depth[b_y, b_x] - sampled_depth[a_y, a_x]
            comparable = pair_valid & (np.abs(depth_delta) >= 0.02)
            ordered_delta = ((near_signed[b_y, b_x] - near_signed[a_y, a_x])
                             * np.sign(depth_delta))
            wrong = comparable & (ordered_delta < -0.05)
            comparable_count += int(np.count_nonzero(comparable))
            local_support[a_y, a_x] |= comparable
            local_support[b_y, b_x] |= comparable
            violation[a_y, a_x] |= wrong
            violation[b_y, b_x] |= wrong
        local_support_count = int(np.count_nonzero(local_support))
        out["exact_local_polarity_support_count"] = local_support_count
        out["exact_local_polarity_support_pct"] = float(
            local_support_count / max(binocular_count, 1) * 100.0)
        if comparable_count:
            out["exact_local_polarity_component_pct"] = _largest_component_pct(
                violation, binocular_valid)
    return out


def _horizontal_structure_map(gray: ArrayLike, reference_width: float = 3066.0) -> np.ndarray:
    """Horizontal correspondence evidence at several deployment-normalized scales.

    Stereo disparity is horizontal. A horizontal line can have a strong 2-D gradient while
    carrying almost no horizontal matching evidence except at its endpoints, so a generic
    gradient magnitude overstates its visible stereo contribution. This map intentionally uses
    only left/right contrast and preserves both sides of each transition.
    """
    gray = np.asarray(gray, dtype=np.float32)
    if gray.ndim != 2:
        raise ValueError(f"visible-disparity source must be scalar HxW, got {gray.shape}")
    structure = np.zeros(gray.shape, dtype=np.float32)
    offsets = sorted({
        1,
        max(1, round(4.0 * gray.shape[1] / reference_width)),
        max(1, round(16.0 * gray.shape[1] / reference_width)),
    })
    for offset in offsets:
        if offset >= gray.shape[1]:
            continue
        delta = np.abs(gray[:, offset:] - gray[:, :-offset])
        structure[:, offset:] = np.maximum(structure[:, offset:], delta)
        structure[:, :-offset] = np.maximum(structure[:, :-offset], delta)
    return structure


def exact_visible_disparity_metrics(
        mapping: ArrayLike,
        shape: dict[str, Any],
        src_gray: ArrayLike,
        tail: float = 0.995,
        warp_mask: ArrayLike | None = None,
        binocular_geometry: dict[str, Any] | None = None) -> dict[str, float]:
    """Measure disparity that has independent horizontal image evidence.

    The exact inverse map is authoritative for requested geometry, but geometry in a completely
    textureless region is not by itself proof of visible stereo volume. Weight its signed
    disparity by horizontal structure from the original source. Stereo volume is deliberately a
    style descriptor rather than a reward: a high-tail local-relief score was removed because a
    single disparity spike could improve it while making the picture worse.
    """
    mapping = np.asarray(mapping, dtype=np.float32)
    source = np.asarray(src_gray, dtype=np.float32)
    if not np.isfinite(mapping).all():
        raise ValueError("visible-disparity map contains non-finite coordinates")
    height = int(shape.get("height", 0))
    eye_width = int(shape.get("eye_width", 0))
    source_width = int(shape.get("source_width", 0))
    source_height = int(shape.get("source_height", 0))
    scale_x = float(shape.get("content_scale_x", 0.0))
    scale_y = float(shape.get("content_scale_y", 0.0))
    if mapping.shape != (height, 2 * eye_width, 2):
        raise ValueError("visible-disparity map does not match its shape contract")
    if source.shape != (source_height, source_width):
        raise ValueError(
            f"visible-disparity source {source.shape} does not match "
            f"contract {(source_height, source_width)}")
    if min(height, eye_width, source_width, source_height, scale_x, scale_y) <= 0:
        raise ValueError("visible-disparity contract is missing positive geometry")

    coverage_map = None
    if warp_mask is not None:
        warp_mask = np.asarray(warp_mask, dtype=np.float32)
        if warp_mask.shape[:2] != mapping.shape[:2] or warp_mask.ndim not in (2, 3):
            raise ValueError(
                f"warp mask {warp_mask.shape} does not match warp mapping {mapping.shape}")
        hole_map = warp_mask if warp_mask.ndim == 2 else warp_mask[..., 0]
        coverage_map = hole_map < 0.5

    geometry = (binocular_geometry if binocular_geometry is not None else
                _exact_binocular_geometry(mapping, shape, coverage_map))
    valid = geometry["valid"]
    target_u = np.broadcast_to(geometry["target_u"][None, :], valid.shape)
    sampled_structure = _sample_scalar_uv(
        _horizontal_structure_map(source), target_u, geometry["source_v"])
    # Two code values of source contrast establish evidence. Above eight code values the sample
    # receives full weight, avoiding domination by compression noise while retaining low-contrast
    # film edges. Geometry's output-Jacobian weight keeps a stretched rendered area proportional.
    evidence_weight = np.clip(sampled_structure * 255.0 / 8.0, 0.0, 1.0)
    supported = valid & (sampled_structure * 255.0 >= 2.0)
    support_count = int(np.count_nonzero(supported))
    content_count = max(int(geometry["possible_count"]), 1)

    out = {
        "exact_visible_support_pct": float(
            support_count / max(content_count, 1) * 100.0),
        "exact_visible_support_count": support_count,
    }
    # Abstain rather than inventing zero when the image has no usable horizontal evidence.
    if support_count < 16:
        return out
    signed = geometry["disparity"][supported]
    signed_weights = geometry["weight"][supported] * evidence_weight[supported]
    lo, hi = weighted_pcts(signed, signed_weights, (1.0 - tail, tail))
    out.update({
        "exact_visible_pop_spread_pct": perceived_disparity_pct(
            hi - lo, eye_width, height),
    })
    return out


def exact_image_integrity_maps(
        eye: ArrayLike,
        expected: ArrayLike,
        valid: ArrayLike,
        radius: int = 2) -> tuple[np.ndarray, np.ndarray]:
    """Return localized source-texture support and corruption maps.

    A point-gradient ratio is unstable at anti-aliased edges and sees blur only at the few pixels
    where a first difference happens to cross the source threshold.  Instead, compare 5x5 local
    RMS gradient energy and the RMS gradient-vector residual.  The energy ratio catches lost
    texture and ringing, while the vector residual catches equal-energy phase/orientation errors.
    Fixed code-value floors keep the meaning independent of unrelated image contrast.

    The helper is the single detector-map contract used by both the scalar evaluator and the
    actual-output corruption validator.  ``bad`` is meaningful only where ``textured`` is true.
    """
    eye = np.asarray(eye, dtype=np.float32)
    expected = np.asarray(expected, dtype=np.float32)
    valid = np.asarray(valid, dtype=bool)
    if eye.shape != expected.shape or eye.shape != valid.shape:
        raise ValueError(
            f"integrity evidence geometry differs: eye={eye.shape}, "
            f"expected={expected.shape}, valid={valid.shape}")
    if not (np.isfinite(eye).all() and np.isfinite(expected).all()):
        raise ValueError("integrity evidence contains non-finite values")
    if radius < 1:
        raise ValueError("integrity detector radius must be positive")

    gx_eye = np.diff(eye, axis=1, prepend=eye[:, :1])
    gy_eye = np.diff(eye, axis=0, prepend=eye[:1, :])
    gx_expected = np.diff(expected, axis=1, prepend=expected[:, :1])
    gy_expected = np.diff(expected, axis=0, prepend=expected[:1, :])

    expected_energy = np.sqrt(np.maximum(
        _local_mean(gx_expected * gx_expected + gy_expected * gy_expected, radius), 0.0))
    eye_energy = np.sqrt(np.maximum(
        _local_mean(gx_eye * gx_eye + gy_eye * gy_eye, radius), 0.0))
    vector_error = np.sqrt(np.maximum(_local_mean(
        (gx_eye - gx_expected) ** 2 + (gy_eye - gy_expected) ** 2, radius), 0.0))

    # A local window crossing a bar/map hole has no exact reference contract. Exclude it instead
    # of allowing invalid neighbours to create artificial edge energy at the support boundary.
    interior = _local_mean(valid.astype(np.float32), radius) >= 1.0 - 1e-6

    texture_floor = 3.0 / 255.0
    textured = interior & (expected_energy >= texture_floor)
    energy_ratio = eye_energy / np.maximum(expected_energy, 1e-6)
    relative_vector_error = vector_error / np.maximum(expected_energy, texture_floor)
    # Exact source reconstruction is floating point, while harness PNG evidence is quantized.
    # Near the texture floor, a sub-code-value rounding residual can be a large *relative*
    # gradient error and make a handful of perfectly rendered edge pixels look corrupt. Require
    # more than the two-axis RMS of one 8-bit code step before a relative failure is actionable.
    # Real blur/ringing at the 3-code texture floor still clears this absolute guard.
    absolute_gradient_error_floor = 1.5 / 255.0
    energy_bad = (
        ((energy_ratio < 0.78) | (energy_ratio > 1.28))
        & (np.abs(eye_energy - expected_energy) > absolute_gradient_error_floor))
    vector_bad = (
        (relative_vector_error > 0.25)
        & (vector_error > absolute_gradient_error_floor))
    bad = textured & (energy_bad | vector_bad)
    return bad, textured


def worst_local_bad_fraction(
        bad: ArrayLike,
        support: ArrayLike,
        radius: int | None = None,
        min_support_fraction: float = 0.20) -> float | None:
    """Worst supported local defect fraction on a resolution-scaled visual patch."""
    bad = np.asarray(bad, dtype=bool)
    support = np.asarray(support, dtype=bool)
    if bad.shape != support.shape or bad.ndim != 2:
        raise ValueError("localized defect/support maps must be matching HxW arrays")
    if radius is None:
        radius = max(3, int(round(min(bad.shape) / 100.0)))
    support_fraction = _local_mean(support.astype(np.float32), radius)
    bad_fraction = _local_mean((bad & support).astype(np.float32), radius)
    eligible = support_fraction >= float(min_support_fraction)
    if not np.any(eligible):
        return None
    local_fraction = np.divide(
        bad_fraction, support_fraction, out=np.zeros_like(bad_fraction),
        where=support_fraction > 1e-6)
    return float(np.max(local_fraction[eligible]) * 100.0)


def exact_source_relative_metrics(
        eye: ArrayLike,
        src_gray: ArrayLike,
        source_places: ArrayLike,
        shape: dict[str, Any],
        coverage_error: float = 4.0 / 255.0,
        eye_rgb: ArrayLike | None = None,
        src_rgb: ArrayLike | None = None,
        expected_evidence: tuple[np.ndarray, np.ndarray | None, np.ndarray] | None = None,
        compact: bool = False) -> dict[str, float]:
    """Source fidelity using the exact place of the source that the production shader looked up.

    A matcher that picks whichever nearby source patch best explains the output would be unsafe as
    a label: a distorted warp could change the selected correspondence or erase its own support.
    This path reconstructs the source sample from the eye's part of the warp map, evaluates at
    native output resolution, and exposes attempted support explicitly. Baked source rims/specular
    edges cancel because they are present in both the source sample and the output; only new
    bright/dark residuals remain.
    """
    eye = np.asarray(eye, dtype=np.float32)
    if (eye_rgb is None) != (src_rgb is None):
        raise ValueError("exact source RGB evidence requires both output and source RGB")
    if expected_evidence is None:
        expected, expected_rgb, valid = _exact_expected_source_luma(
            eye.shape, src_gray, source_places, shape, src_rgb=src_rgb)
    else:
        expected, expected_rgb, valid = expected_evidence
    if eye_rgb is not None:
        eye_rgb = np.asarray(eye_rgb, dtype=np.float32)
        if eye_rgb.shape != eye.shape + (3,):
            raise ValueError(f"output RGB {eye_rgb.shape} does not match luma {eye.shape}")
        eye = rgb_luma(eye_rgb)
    residual = np.abs(eye - expected)
    values = residual[valid] * 255.0
    coverage_bad = valid & (residual > coverage_error)
    out = {
        "source_coverage_pct": float(np.mean(values <= coverage_error * 255.0) * 100.0),
        "source_fidelity_support_pct": float(np.mean(valid) * 100.0),
    }
    if not compact:
        # Standalone corruption validators retain the residual distribution. Canonical scoring
        # consumes only the coverage/integrity contract below, so sorting millions of residuals
        # for these discarded diagnostics would be redundant there.
        out.update({
            "source_residual_p50": float(np.percentile(values, 50)),
            "source_residual_p95": float(np.percentile(values, 95)),
        })
    local_coverage = worst_local_bad_fraction(
        coverage_bad, valid, min_support_fraction=0.80)
    if local_coverage is not None:
        out["source_coverage_worst_patch_bad_pct"] = local_coverage
    if expected_rgb is not None and not compact:
        rgb_delta = np.abs(eye_rgb - expected_rgb)
        color_error = np.max(rgb_delta, axis=-1)[valid] * 255.0
        out["source_color_residual_p95"] = float(np.percentile(color_error, 95))

    integrity_bad, textured = exact_image_integrity_maps(eye, expected, valid)
    out["image_integrity_support"] = float(np.mean(textured) * 100.0)
    if textured.any():
        out["image_integrity_pct"] = float(
            np.mean(~integrity_bad[textured]) * 100.0)
        local_integrity = worst_local_bad_fraction(
            integrity_bad, textured, min_support_fraction=0.20)
        if local_integrity is not None:
            out["image_integrity_worst_patch_bad_pct"] = local_integrity

    return out
