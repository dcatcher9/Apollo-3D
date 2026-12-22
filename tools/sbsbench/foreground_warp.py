"""Offline horizontal strip rasterizer for the foreground replacement preview."""

import numpy as np

from sbs_interocular_metrics import _invert_row


def source_shift(source_u, active):
    """Recover half the crossed disparity in eye pixels, keeping native scene scale."""
    h, w = active.shape
    if source_u.shape != (h, 2 * w) or not np.isfinite(source_u).all():
        raise ValueError("Expected finite, full-resolution SBS source coordinates")
    x = np.arange(w, dtype=np.float32)
    u = (x + 0.5) / w
    content = np.ones(w, bool)
    shift = np.zeros_like(active, dtype=np.float32)
    for y in np.flatnonzero(active.any(axis=1)):
        left, right = [
            _invert_row(x, row, content, u, values_are_output_positions=True)[0]
            for row in np.split(source_u[y], 2)
        ]
        # At a sensor edge only one eye may see the sample.
        row = np.where(np.isnan(left), x - right,
                       np.where(np.isnan(right), left - x, (left - right) / 2))
        good = np.isfinite(row)
        if not good.any():
            raise ValueError("No invertible eye positions on a foreground row")
        shift[y] = np.interp(x, x[good], row[good])
    return shift


def _resolve_overlaps(out, dest, rgba, near, lo, hi):
    """Integrate only competing fragments in depth order over their actual subpixel spans."""
    unique, first, counts = np.unique(dest, return_index=True, return_counts=True)
    out[unique] = rgba[first] * (hi - lo)[first, None]
    multiple = counts > 1
    if not multiple.any():
        return
    order = np.argsort(dest, kind="stable")
    offsets = counts.cumsum() - counts
    for pixel, start, count in zip(unique[multiple], offsets[multiple], counts[multiple]):
        ids = order[start:start + count]
        ids = ids[np.argsort(-near[ids], kind="stable")]
        edges = np.unique(np.r_[lo[ids], hi[ids]])
        out[pixel] = 0
        for a, b in zip(edges[:-1], edges[1:]):
            remaining = b - a
            for i in ids:
                if lo[i] <= a and hi[i] >= b:
                    out[pixel] += remaining * rgba[i]
                    remaining *= 1 - rgba[i, 3]
                    if remaining <= 0:
                        break


def project_strips(color, alpha, shift, inset):
    """Rasterize premultiplied foreground strips. Positive shift moves left-eye content right."""
    h, w = alpha.shape
    if color.shape != (h, w, 3) or shift.shape != alpha.shape or inset < 0:
        raise ValueError("Expected aligned foreground and shift with nonnegative edge inset")
    out = np.zeros((h, 2 * w, 4), np.float32)
    y, x = np.nonzero(alpha > 0)
    if not len(x):
        return out
    # Never interpolate through the plate. Keep thin runs rigid and carry the
    # inner displacement out to the contour of wider ones, separately at each end.
    starts = np.flatnonzero(np.r_[True, (np.diff(y) != 0) | (np.diff(x) != 1)])
    ends = np.r_[starts[1:], len(x)] - 1
    run = np.repeat(np.arange(len(starts)), ends - starts + 1)
    pad = np.minimum(inset, (ends - starts) / 2)
    idx = np.clip(np.arange(len(x)), (starts + pad)[run], (ends - pad)[run])
    d = np.interp(idx, np.arange(len(x)), shift[y, x])
    rgba = np.column_stack((color[y, x], np.ones(len(x)))) * alpha[y, x, None]
    for eye, sign in enumerate((1, -1)):
        center = x + 0.5 + sign * d
        # A fold separates two independently visible surfaces.
        breaks = np.flatnonzero(np.r_[True, (np.diff(run) != 0) | (np.diff(center) <= 0)])
        last = np.r_[breaks[1:], len(x)] - 1
        left = np.clip(center[breaks] - 0.5, 0, w)
        right = np.clip(center[last] + 0.5, 0, w)
        first = np.floor(left).astype(int)
        counts = np.ceil(right).astype(int) - first
        strip = np.repeat(np.arange(len(breaks)), counts)
        px = np.arange(len(strip)) + (first - counts.cumsum() + counts)[strip]
        lo = np.maximum(left[strip] - px, 0)
        hi = np.minimum(right[strip] - px, 1)
        # Disjoint coordinate domains allow one vectorized interpolation for all
        # strips. Clamp to each strip's own end texels, including one-pixel runs.
        stride = w + 2 * np.max(np.abs(d)) + 2
        domain = center + stride * np.repeat(np.arange(len(breaks)), last - breaks + 1)
        sample = np.clip(px + 0.5, center[breaks[strip]], center[last[strip]])
        t = np.interp(sample + stride * strip, domain, np.arange(len(x)))
        i, j = np.floor(t).astype(int), np.ceil(t).astype(int)
        frag = rgba[i] + (t - i)[:, None] * (rgba[j] - rgba[i])
        near = d[i] + (t - i) * (d[j] - d[i])
        dest = y[breaks[strip]] * (2 * w) + eye * w + px
        _resolve_overlaps(out.reshape(-1, 4), dest, frag, near, lo, hi)
    return out
