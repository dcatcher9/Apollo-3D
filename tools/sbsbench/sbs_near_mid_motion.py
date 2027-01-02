"""Follow source surfaces through authored motion and the first three frames after it stops."""

from __future__ import annotations

import numpy as np


MIN_TRACKS = 256
SETTLE_FRAMES = 3


def _axis_taps(position: np.ndarray):
    """Use only the exact sample on integer axes, even in a mixed flow field."""
    base = np.floor(position).astype(np.intp)
    fraction = position - base
    if not fraction.any():
        return ((base, 1.0),)
    # Reuse the same index at exact centres so 0 * NaN cannot erase evidence.
    return ((base, 1.0 - fraction), (base + (fraction > 0), fraction))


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

    # Assign a discrete owner only for collision checks and transport of the
    # settling window. Break half-pixel ties in one direction to preserve pans.
    allowed = np.isfinite(flow).all(axis=-1)
    if valid is not None:
        allowed &= valid
    y, x = np.nonzero(allowed)
    dx, dy = flow[y, x].T
    tx, ty = x + dx, y + dy
    inside = (tx >= 0) & (tx <= w - 1) & (ty >= 0) & (ty <= h - 1)
    tx, ty = tx[inside], ty[inside]
    bx, by = np.floor(tx + 0.5).astype(np.intp), np.floor(ty + 0.5).astype(np.intp)
    owners = np.bincount(by * w + bx, minlength=w * h).reshape(h, w)
    y, x = y[inside], x[inside]
    active = previous_gt[y, x] >= far + span / 3
    y, x, bx, by = y[active], x[active], bx[active], by[active]
    tx, ty = tx[active], ty[active]

    # Compare at the fractional destination itself. Every contributing tap
    # needs a unique owner, even if the centre itself was unambiguous.
    columns = _axis_taps(tx)
    same = np.ones_like(x, dtype=bool)
    gt_min = np.full_like(tx, np.inf)
    gt_max = np.full_like(tx, -np.inf)
    target_gt = np.zeros_like(tx)
    target = np.zeros_like(tx)
    for row, wy in _axis_taps(ty):
        for col, wx in columns:
            same &= owners[row, col] == 1
            tap = current_gt[row, col]
            gt_min = np.minimum(gt_min, tap)
            gt_max = np.maximum(gt_max, tap)
            weight = wx * wy
            target_gt += weight * tap
            target += weight * current[row, col]
    # A mixture of two different depths can match the previous GT exactly.
    # Require one continuous reference surface as well as constant depth.
    same &= (gt_max - gt_min < 0.04 * span)
    same &= np.abs(target_gt - previous_gt[y, x]) <= 0.01 * span
    moved = (flow[y, x, 0] != 0) | (flow[y, x, 1] != 0)
    moving = same & moved
    next_remaining[by[moving], bx[moving]] = SETTLE_FRAMES
    stopping = same & ~moved
    if remaining is not None:
        stopping &= remaining[y, x] > 0
        next_remaining[by[stopping], bx[stopping]] = remaining[y[stopping], x[stopping]] - 1
    else:
        stopping[:] = False

    error = np.abs(target - previous[y, x])
    for key, cohort in (("near_mid_motion", moving), ("near_mid_stop", stopping)):
        values = error[cohort & np.isfinite(error)]
        out[key + "_count"] = float(values.size)
        if values.size >= MIN_TRACKS:
            out[key] = float(np.percentile(values, 95))
    return out, next_remaining
