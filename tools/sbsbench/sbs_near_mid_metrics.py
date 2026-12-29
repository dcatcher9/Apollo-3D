"""Local shape on registered near and middle surfaces in the delivered binocular image."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

import numpy as np

from sbsbench_depth_ground_truth import resize_disparity_ground_truth, resize_metric_depth

if TYPE_CHECKING:
    from numpy.typing import ArrayLike


MIN_PAIRS = 256


def source_disparity(binocular: dict[str, Any], width: int, height: int) -> np.ndarray:
    """Place valid matched eye samples on source pixels, positive near, in % of eye width.

    The horizontal inversion already identifies the source column. Vertical enlargement means
    the actual source row can differ from the output row. Assign each sample to its nearest
    source pixel. Do not fill holes or average across folds, occlusions or disconnected rows.
    """
    d = np.asarray(binocular["disparity"], np.float32)
    u = np.asarray(binocular["target_u"], np.float32)
    v = np.asarray(binocular["source_v"], np.float32)
    valid = np.asarray(binocular["valid"], bool)
    if d.ndim != 2 or u.shape != (d.shape[1],) or v.shape != d.shape or valid.shape != d.shape:
        raise ValueError("binocular samples must share a raster and source columns")
    eye_width = int(binocular.get("eye_width", d.shape[1]))
    if min(width, height, eye_width) <= 0:
        raise ValueError("source and eye sizes must be positive")
    keep = valid & np.isfinite(d) & (v >= 0) & (v < 1) & (u >= 0) & (u < 1)
    # Each source pixel can vote at most once. Leave genuine gaps empty.
    x = (np.where((u >= 0) & (u < 1), u, 0) * width).astype(np.intp)
    y = (np.where(keep, v, 0) * height).astype(np.intp)
    index = (y * width + x)[keep]
    count = np.bincount(index, minlength=width * height)
    out = np.full(width * height, np.nan, np.float32)
    out[index] = d[keep] * (-100.0 / eye_width)
    out[count > 1] = np.nan
    # Foreground magnification regularly places two adjacent samples on one source
    # row. Throwing both away would cut horizontal stripes through the subject and
    # eliminate most vertical chords. Keep the closer sample only for a strictly
    # increasing pair in the same column. Folds, repeats and disjoint runs abstain.
    row, col = np.nonzero(keep[:-1] & keep[1:] & (y[:-1] == y[1:]) & (v[:-1] < v[1:]))
    if row.size:
        dst = y[row, col] * width + x[col]
        pair = count[dst] == 2
        row, col, dst = row[pair], col[pair], dst[pair]
        center = (y[row, col] + 0.5) / height
        lower = center - v[row, col] > v[row + 1, col] - center
        out[dst] = d[row + lower, col] * (-100.0 / eye_width)
    return out.reshape(height, width)


def reference_nearness(
        gt_depth: ArrayLike, gt_kind: str, gt_valid: ArrayLike | None = None) -> np.ndarray:
    """Keep the native GT lattice. Larger values mean nearer and NaN means unavailable."""
    reference = np.asarray(gt_depth, np.float32)
    if reference.ndim != 2:
        raise ValueError("reference depth must be a 2D raster")
    h, w = reference.shape
    if gt_kind in ("depth", "metric"):
        values, valid = resize_metric_depth(reference, w, h, gt_valid)
        np.reciprocal(values, out=values, where=valid)
    elif gt_kind == "disparity":
        values, valid = resize_disparity_ground_truth(reference, w, h, gt_valid)
    else:
        raise ValueError(f"unsupported GT depth kind {gt_kind!r}")
    values[~valid] = np.nan
    return values


def near_mid_shape(disparity: ArrayLike, nearness: ArrayLike) -> dict[str, float]:
    """Judge local order and curvature against GT, independently of global stereo strength.

    Measure the center's signed rise above the line joining two endpoints. A sloping plane
    has no rise. An object with the correct foreground/background separation but no internal
    shape has 100% error. Reversals and excess relief can both be worse than flattening.
    Each eligible chord casts one order vote against its more distinct endpoint in GT.
    """
    shown = np.asarray(disparity, np.float32)
    truth = np.asarray(nearness, np.float32)
    if truth.ndim != 2 or shown.shape != truth.shape:
        raise ValueError("shape comparison requires co-registered 2D rasters")
    out = {"near_mid_pair_count": 0.0}
    gt_ok = np.isfinite(truth)
    common = gt_ok & np.isfinite(shown)
    if np.count_nonzero(common) < MIN_PAIRS:
        return out

    # Select the near and middle two thirds from GT alone. Use the same robust percentiles
    # on each field so a change of units, convergence or overall scale gets no reward.
    far, near = np.percentile(truth[gt_ok], (1, 99))
    span = float(near - far)
    if span <= 0:
        return out
    model_far, model_near = np.percentile(shown[common], (1, 99))
    model_span = float(model_near - model_far)
    target = (truth - float(far)) / span
    visible = common & (target >= 1.0 / 3.0)
    # A constant output is measured as a collapse, not a lack of evidence.
    actual = (shown - float(model_far)) / model_span if model_span > 0 else np.zeros_like(shown)
    radii = sorted({max(1, round(min(truth.shape) / divisor)) for divisor in (60, 30, 15, 8)})
    count = correct = error = aligned = 0
    for gt, pred, mask in ((target, actual, visible), (target.T, actual.T, visible.T)):
        # Prefix sums mark uninterrupted runs. A single missing point or a depth step
        # of 4% of scene range breaks the path, even between non-adjacent endpoints.
        breaks = ~(mask[:, :-1] & mask[:, 1:]) | (np.abs(np.diff(gt, axis=1)) >= 0.04)
        run = np.zeros(gt.shape, np.int32)
        np.cumsum(breaks, axis=1, out=run[:, 1:])
        for r in radii:
            if 2 * r >= gt.shape[1]:
                continue
            inside = run[:, :-2 * r] == run[:, 2 * r:]
            rise = gt[:, r:-r] - 0.5 * (gt[:, :-2 * r] + gt[:, 2 * r:])
            keep = inside & (np.abs(rise) >= 0.01)
            if not keep.any():
                continue
            a, b, c = gt[:, :-2 * r][keep], gt[:, r:-r][keep], gt[:, 2 * r:][keep]
            x, y, z = pred[:, :-2 * r][keep], pred[:, r:-r][keep], pred[:, 2 * r:][keep]
            left = np.abs(b - a) >= np.abs(b - c)
            ordered = (y - np.where(left, x, z)) * np.sign(b - np.where(left, a, c))
            correct += np.count_nonzero(ordered > 0) + 0.5 * np.count_nonzero(ordered == 0)
            # Compare both directions symmetrically. Halving and doubling a rise are
            # equally wrong. Neither a large noisy spike nor shallow GT can dominate.
            delivered = y - 0.5 * (x + z)
            expected = rise[keep]
            residual = np.abs(delivered - expected) / np.maximum(np.abs(delivered), np.abs(expected))
            error += residual.sum(dtype=np.float64)
            # Retain the absolute amplitude too. Reducing all disparities scales
            # down motion error even when the relative shape scores do not move.
            # Do not credit reversed relief or overshoot beyond the reference.
            supported = np.clip(delivered * np.sign(expected), 0, np.abs(expected))
            aligned += supported.sum(dtype=np.float64)
            count += ordered.size
    if count >= MIN_PAIRS:
        out["near_mid_pair_count"] = float(count)
        out["near_mid_order_pct"] = float(100.0 * correct / count)
        out["near_mid_relief_error_pct"] = float(100.0 * error / count)
        out["near_mid_relief_pct"] = float(model_span * aligned / count)
    return out
