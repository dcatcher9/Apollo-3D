"""Follow source surfaces through authored motion and the first three frames after it stops."""

from __future__ import annotations

import numpy as np


MIN_TRACKS = 256
SETTLE_FRAMES = 3


def measure_transition(
        previous: np.ndarray, current: np.ndarray,
        previous_gt: np.ndarray, current_gt: np.ndarray,
        flow: np.ndarray, valid: np.ndarray | None,
        remaining: np.ndarray | None) -> tuple[dict[str, float], np.ndarray]:
    """Track rigid, constant-depth points from source frame t-1 to t.

    The previous pixel owns the forward vector. Only one-to-one destinations with ground-truth
    support at both ends may vote. Keep the post-motion window per material point, so that a
    moving object elsewhere never turns an entire stationary background into stop evidence.
    """
    h, w = previous.shape
    if (current.shape != (h, w) or previous_gt.shape != (h, w) or current_gt.shape != (h, w)
            or flow.shape != (h, w, 2) or (valid is not None and valid.shape != (h, w))
            or (remaining is not None and remaining.shape != (h, w))):
        raise ValueError("near/mid tracking requires registered GT, flow and disparity rasters")

    out = {"near_mid_motion_count": 0.0, "near_mid_stop_count": 0.0}
    next_remaining = np.zeros((h, w), np.uint8)
    available = np.isfinite(previous_gt)
    if not available.any():
        return out, next_remaining
    far, near = np.percentile(previous_gt[available], (1, 99))
    span = near - far
    if span <= 0:
        return out, next_remaining

    # Pixel centers are rounded once. Never average two objects that land on the same pixel.
    allowed = np.isfinite(flow).all(axis=-1)
    if valid is not None:
        allowed &= valid
    y, x = np.nonzero(allowed)
    dx, dy = flow[y, x].T
    # Break half-pixel ties in a single direction. Rounding to even would turn
    # a uniform 1.5 px pan into alternating holes and two-to-one collisions.
    tx, ty = np.floor(x + dx + 0.5), np.floor(y + dy + 0.5)
    inside = (tx >= 0) & (tx < w) & (ty >= 0) & (ty < h)
    tx, ty = tx[inside].astype(np.intp), ty[inside].astype(np.intp)
    ids = ty * w + tx
    unique = np.bincount(ids, minlength=w * h)[ids] == 1
    y, x, ty, tx = y[inside][unique], x[inside][unique], ty[unique], tx[unique]
    # Exclude approaches/recession: a genuine change in depth is not temporal instability.
    gt = previous_gt[y, x]
    same = (gt >= far + span / 3) & (np.abs(current_gt[ty, tx] - gt) <= 0.01 * span)
    speed = np.hypot(flow[y, x, 0], flow[y, x, 1])
    moving = same & (speed >= 0.75)
    next_remaining[ty[moving], tx[moving]] = SETTLE_FRAMES
    stopping = same & (speed <= 0.25)
    if remaining is not None:
        stopping &= remaining[y, x] > 0
        next_remaining[ty[stopping], tx[stopping]] = remaining[y[stopping], x[stopping]] - 1
    else:
        stopping[:] = False

    error = np.abs(current[ty, tx] - previous[y, x])
    for key, cohort in (("near_mid_motion", moving), ("near_mid_stop", stopping)):
        values = error[cohort & np.isfinite(error)]
        out[key + "_count"] = float(values.size)
        if values.size >= MIN_TRACKS:
            out[key] = float(np.percentile(values, 95))
    return out, next_remaining
