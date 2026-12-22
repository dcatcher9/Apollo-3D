"""Offline horizontal strip rasterizer for the foreground replacement preview."""

import hashlib
import json
from pathlib import Path

import numpy as np

from depth_coordinate_v2_contract import CALIBRATED_DEFAULTS
from sbs_interocular_metrics import _invert_row
from sbsbench_image_ops import _sample_scalar_uv


def candidate_files(directory, maps, shape):
    """Match the optional native fields to an already authenticated capture and frame IDs."""
    capture = json.loads((directory / "contract.json").read_text(encoding="utf-8")).get("candidate_capture")
    if not isinstance(capture, dict):
        raise ValueError("Recapture with --extra --capture-candidate for pre-limiter projection")
    expected = {
        "schema": 1, "source": "v2_candidate_parallax", "units": "source-u",
        "dtype": "float32-le", "size": list(shape[::-1]),
    }
    hashes = capture.pop("sha256", None)
    ids = {key: Path(path).stem.removeprefix("warp_map_") for key, path in maps.items()}
    if (capture != expected or not isinstance(hashes, dict) or set(hashes) != set(ids.values()) or
            {p.name for p in directory.glob("candidate_*.f32")} !=
            {f"candidate_{frame}.f32" for frame in ids.values()}):
        raise ValueError("Candidate contract, grid or frame set mismatch")
    return {key: (directory / f"candidate_{frame}.f32", hashes[frame]) for key, frame in ids.items()}


def candidate_shift(artifact, shape, size):
    """Convert signed GPU candidate source U to per-eye pixel shifts on the full source."""
    path, digest = artifact
    data = path.read_bytes()
    if len(data) != 4 * shape[0] * shape[1] or hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Candidate size or hash mismatch for {path}")
    field = np.frombuffer(data, dtype="<f4").reshape(shape)
    if not np.isfinite(field).all() or np.max(np.abs(field)) > np.float32(CALIBRATED_DEFAULTS.direct_container_limit):
        raise ValueError(f"Invalid signed candidate field in {path}")
    w, h = size
    u = (np.arange(w, dtype=np.float32) + 0.5) / w
    v = (np.arange(h, dtype=np.float32)[:, None] + 0.5) / h
    return w * _sample_scalar_uv(field, u, v)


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


def strip_displacements(y, x, shift, inset, guard=False):
    """Return run IDs and shifts for nonempty, row-major foreground positions."""
    # Never interpolate through the plate. Keep thin runs rigid and carry the
    # inner displacement out to the contour of wider ones, separately at each end.
    starts = np.flatnonzero(np.r_[True, (np.diff(y) != 0) | (np.diff(x) != 1)])
    ends = np.r_[starts[1:], len(x)] - 1
    run = np.repeat(np.arange(len(starts)), ends - starts + 1)
    pad = np.minimum(inset, (ends - starts) / 2)
    idx = np.clip(np.arange(len(x)), (starts + pad)[run], (ends - pad)[run])
    d = np.interp(idx, np.arange(len(x)), shift[y, x])
    if guard:
        # Upper envelope only inside each contiguous foreground run. Space the runs
        # farther apart than the entire shift range so neither sweep crosses a gap.
        slope = CALIBRATED_DEFAULTS.max_horizontal_slope
        ramp = np.arange(len(x)) * slope + run * (np.ptp(d) + 1)
        left = np.maximum.accumulate(d + ramp) - ramp
        right = np.maximum.accumulate((d - ramp)[::-1])[::-1] + ramp
        d = np.maximum(left, right)
    return run, d


def project_strips(color, alpha, shift, inset, *, guard=False):
    """Rasterize premultiplied foreground strips. Positive shift moves left-eye content right."""
    h, w = alpha.shape
    if color.shape != (h, w, 3) or shift.shape != alpha.shape or inset < 0:
        raise ValueError("Expected aligned foreground and shift with nonnegative edge inset")
    out = np.zeros((h, 2 * w, 4), np.float32)
    y, x = np.nonzero(alpha > 0)
    if not len(x):
        return out
    run, d = strip_displacements(y, x, shift, inset, guard)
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
