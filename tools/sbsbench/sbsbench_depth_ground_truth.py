"""Resizing, alignment and edges of depth ground truth for the SBS metrics."""

from __future__ import annotations

from typing import TYPE_CHECKING

import numpy as np
from PIL import Image

if TYPE_CHECKING:
    from numpy.typing import ArrayLike

from sbsbench_image_ops import dilate2d


def resize_depth(depth: ArrayLike, w: int, h: int) -> np.ndarray:
    """Float depth resize without the 8-bit quantization used by resize_to()."""
    depth = np.asarray(depth, dtype=np.float32)
    if depth.shape == (h, w):
        return depth.copy()
    im = Image.fromarray(depth, mode="F")
    return np.asarray(im.resize((w, h), Image.BILINEAR), dtype=np.float32)


def _resize_valid_ground_truth(
        raster: np.ndarray,
        valid: np.ndarray,
        w: int,
        h: int,
        validity: ArrayLike | None,
        name: str) -> tuple[np.ndarray, np.ndarray]:
    if validity is not None:
        validity = np.asarray(validity, dtype=bool)
        if validity.shape != raster.shape:
            raise ValueError(
                f"GT validity {validity.shape} does not match {name} {raster.shape}")
        valid &= validity
    values = resize_depth(np.where(valid, raster, 0.0), w, h)
    weights = resize_depth(valid.astype(np.float32), w, h)
    resized = np.divide(values, weights, out=np.zeros_like(values), where=weights > 1e-6)
    return resized, weights >= 0.999


def resize_metric_depth(
        depth: ArrayLike,
        w: int,
        h: int,
        validity: ArrayLike | None = None) -> tuple[np.ndarray, np.ndarray]:
    """Resize metric depth without bleeding invalid zero/NaN pixels into valid inverse depth.

    Bilinear interpolation of a valid depth beside zero creates a tiny positive value. Inverting
    that value produces an arbitrarily large false GT error, especially on real RGB-D silhouette
    holes. Interpolate values and validity weights separately, normalize, and accept only pixels
    whose bilinear footprint was effectively all valid.
    """
    depth = np.asarray(depth, dtype=np.float32)
    valid = np.isfinite(depth) & (depth > 1e-6)
    return _resize_valid_ground_truth(depth, valid, w, h, validity, "depth")


def resize_disparity_ground_truth(
        disparity: ArrayLike,
        w: int,
        h: int,
        validity: ArrayLike | None = None) -> tuple[np.ndarray, np.ndarray]:
    """Resize disparity while keeping invalid/occluded samples out of interpolation."""
    disparity = np.asarray(disparity, dtype=np.float32)
    valid = np.isfinite(disparity) & (disparity >= 0.0)
    return _resize_valid_ground_truth(disparity, valid, w, h, validity, "disparity")


def align_relative_depth(prediction: ArrayLike, target: np.ndarray, valid: np.ndarray) -> tuple[np.ndarray, float]:
    """Affine-align relative disparity without allowing a polarity inversion.

    A negative scale is not a monocular scale ambiguity: it swaps near and far. Collapse such a
    fit to the best constant prediction so both structure and edge metrics reject the inversion.
    Returns ``(aligned, scale)``; flat targets use shift-only alignment and scale 1.
    """
    pred = np.asarray(prediction, np.float32)
    pv, tv = pred[valid], target[valid]
    t5, t95 = np.percentile(tv, (5, 95))
    if t95 - t5 < 1e-4:
        return pred + float(np.median(tv) - np.median(pv)), 1.0

    def weighted_fit(weights):
        weights = np.asarray(weights, np.float64)
        pred64, target64 = pv.astype(np.float64), tv.astype(np.float64)
        weight_sum = float(weights.sum())
        if weight_sum <= 1e-9:
            return None
        pred_mean = float(np.sum(weights * pred64) / weight_sum)
        target_mean = float(np.sum(weights * target64) / weight_sum)
        variance = float(np.sum(weights * (pred64 - pred_mean) ** 2))
        if variance <= 1e-12:
            return 0.0, target_mean
        fitted_scale = float(np.sum(
            weights * (pred64 - pred_mean) * (target64 - target_mean)) / variance)
        return fitted_scale, target_mean - fitted_scale * pred_mean

    scale, shift = weighted_fit(np.ones_like(pv, dtype=np.float64))
    if scale <= 0.0:
        return np.full_like(pred, float(np.median(tv))), float(scale)
    # Robust positive IRLS: isolated invalid/reflective GT values must not rotate the global
    # affine fit and turn a good relative-depth map into a bad training/evaluation target.
    for _ in range(4):
        residual = tv.astype(np.float64) - (scale * pv.astype(np.float64) + shift)
        center = float(np.median(residual))
        sigma = 1.4826 * float(np.median(np.abs(residual - center))) + 1e-9
        cutoff = 1.5 * sigma
        weights = np.minimum(1.0, cutoff / np.maximum(np.abs(residual - center), 1e-12))
        fitted = weighted_fit(weights)
        if fitted is None or fitted[0] <= 0.0:
            break
        scale, shift = fitted
    return pred * float(scale) + float(shift), float(scale)


def prepare_depth_ground_truth(
        prediction: ArrayLike,
        ground_truth: ArrayLike,
        kind: str = "disparity",
        validity: ArrayLike | None = None) -> tuple[np.ndarray, np.ndarray, np.ndarray, float, float, float] | None:
    """Return polarity-preserving alignment, validity, range, normalization, and fitted scale."""
    pred = np.asarray(prediction, np.float32)
    if kind in ("metric", "depth"):
        gt, valid = resize_metric_depth(
            ground_truth, pred.shape[1], pred.shape[0], validity)
    else:
        gt, valid = resize_disparity_ground_truth(
            ground_truth, pred.shape[1], pred.shape[0], validity)
    if kind in ("metric", "depth"):
        target = np.zeros_like(gt)
        target[valid] = 1.0 / gt[valid]
    else:
        valid &= gt >= 0.0
        target = gt
    if valid.sum() < max(64, int(np.ceil(pred.size * 0.05))):
        return None

    tv = target[valid]
    t5, t95 = np.percentile(tv, (5, 95))
    trange = float(t95 - t5)
    if trange < 1e-4:
        aligned, scale = align_relative_depth(pred, target, valid)
        norm = 1.0
    else:
        aligned, scale = align_relative_depth(pred, target, valid)
        norm = trange
    return aligned, target, valid, trange, norm, scale


def depth_ground_truth_edges(
        aligned: np.ndarray,
        target: np.ndarray,
        valid: np.ndarray,
        trange: float,
        threshold_factor: float = 0.08) -> tuple[np.ndarray, np.ndarray]:
    """Return range-normalized prediction and GT boundaries.

    Metric-depth inputs are converted to inverse metres, whose absolute scale varies drastically
    with scene distance. Normalize both fields by the authenticated robust GT range before taking
    gradients so the edge contract is dimensionless instead of silently erasing distant edges.
    """
    edge_scale = max(float(trange), 1e-6)
    normalized_target = target / edge_scale
    normalized_aligned = aligned / edge_scale
    gx_t = np.abs(np.diff(normalized_target, axis=1, prepend=normalized_target[:, :1]))
    gy_t = np.abs(np.diff(normalized_target, axis=0, prepend=normalized_target[:1, :]))
    gx_p = np.abs(np.diff(normalized_aligned, axis=1, prepend=normalized_aligned[:, :1]))
    gy_p = np.abs(np.diff(normalized_aligned, axis=0, prepend=normalized_aligned[:1, :]))
    # A gradient is valid only when both samples used to form it are valid. Otherwise the edge of
    # a missing/zero metric-depth region is incorrectly scored as scene geometry.
    valid_x = valid & np.concatenate((valid[:, :1], valid[:, :-1]), axis=1)
    valid_y = valid & np.concatenate((valid[:1, :], valid[:-1, :]), axis=0)
    edge_threshold = float(threshold_factor)
    gt_edge = ((valid_x & (gx_t >= edge_threshold)) |
               (valid_y & (gy_t >= edge_threshold)))
    pred_edge = ((valid_x & (gx_p >= edge_threshold)) |
                 (valid_y & (gy_p >= edge_threshold)))
    return pred_edge, gt_edge


def _boundary_f1(pred_edge: np.ndarray, gt_edge: np.ndarray, tolerance: int) -> float:
    if not gt_edge.any():
        return 100.0 if not pred_edge.any() else 0.0
    if not pred_edge.any():
        return 0.0
    gt_near = dilate2d(gt_edge, tolerance)
    pred_near = dilate2d(pred_edge, tolerance)
    precision = float(np.mean(gt_near[pred_edge]))
    recall = float(np.mean(pred_near[gt_edge]))
    return 200.0 * precision * recall / max(precision + recall, 1e-9)
