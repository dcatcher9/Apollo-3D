"""Source-aligned relief from final per-eye UV maps for scoring and visual evidence."""

from __future__ import annotations

import numpy as np

from sbs_interocular_metrics import _invert_row


def subpixel_disparity(mapping, shape, width, height, coverage_map=None, *, crop=None):
    """Recover (left X - right X) in percent of the full output eye width.

    For each eye, follow a fixed source U down the output rows, then invert V
    along that path. Interpolating *that eye's* X at the recovered fractional
    row keeps a sloping surface smooth even when the two eyes sample different
    rows. Never interpolate between disconnected runs or across missing rows.
    A crop selects source pixel centres in [x0,x1) x [y0,y1) on the full grid.
    """
    h, w = int(shape["height"]), int(shape["eye_width"])
    sx, sy = float(shape["content_scale_x"]), float(shape["content_scale_y"])
    uv = np.asarray(mapping, dtype=np.float32)
    if min(h, w, width, height) <= 0 or not (0 < sx <= 1 and 0 < sy <= 1):
        raise ValueError("invalid source or output geometry")
    if uv.shape != (h, 2 * w, 2) or not np.isfinite(uv).all():
        raise ValueError("expected a finite full stereo UV map")
    if coverage_map is not None:
        coverage_map = np.asarray(coverage_map, dtype=bool)
        if coverage_map.shape != uv.shape[:2]:
            raise ValueError("coverage must match both eyes")
    x0, y0, x1, y1 = (0, 0, width, height) if crop is None else crop
    if not (0 <= x0 < x1 <= width and 0 <= y0 < y1 <= height):
        raise ValueError("invalid source crop")
    x, y = np.arange(w, dtype=np.float32), np.arange(h, dtype=np.float32)
    u = (np.arange(x0, x1, dtype=np.float32) + .5) / width
    v = (np.arange(y0, y1, dtype=np.float32) + .5) / height
    columns = np.abs((x + .5) / w - .5) <= .5 * sx
    rows = np.flatnonzero(np.abs((y + .5) / h - .5) <= .5 * sy)

    def project(offset):
        # Keep gaps as NaNs through both inversions. In particular, don't
        # compact the array before the column pass, which would join holes.
        ox = np.full((h, u.size), np.nan, dtype=np.float32)
        sv = np.full_like(ox, np.nan)
        eye = slice(offset, offset + w)
        for i in rows:
            src_u, src_v = uv[i, eye].T
            usable = columns & (src_v >= 0) & (src_v <= 1)
            if coverage_map is not None:
                usable &= coverage_map[i, eye]
            ox[i], _ = _invert_row(x, src_u, usable, u, values_are_output_positions=True,
                                   require_unique_run=True)
            sv[i] = np.interp(ox[i], x, src_v)
        result = np.empty((v.size, u.size), dtype=np.float32)
        for j, column in enumerate(sv.T):
            oy, _ = _invert_row(y, column, np.isfinite(column), v,
                                values_are_output_positions=True, require_unique_run=True)
            result[:, j] = np.interp(oy, y, ox[:, j])
        return result

    return (project(0) - project(w)) * (100.0 / w)


def shade_relief(disparity_px, valid=None, *, light=(.70, .47, .54), gain=4.0):
    """Shade a disparity surface in source-grid pixels. Blue marks missing support."""
    z = np.asarray(disparity_px, dtype=np.float32)
    direction = np.asarray(light, dtype=np.float64)
    if z.ndim != 2 or (valid is not None and np.shape(valid) != z.shape):
        raise ValueError("expected a 2D disparity and matching support")
    if (direction.shape != (3,) or not np.isfinite(direction).all()
            or np.linalg.norm(direction) == 0 or not np.isfinite(gain) or gain <= 0):
        raise ValueError("expected a nonzero light vector and positive finite gain")
    lx, ly, lz = direction / np.linalg.norm(direction)
    rgb = np.full((*z.shape, 3), (22, 38, 52), dtype=np.uint8)
    ok = np.isfinite(z)
    if valid is not None:
        ok &= np.asarray(valid, dtype=bool)
    support = (ok[1:-1, 1:-1] & ok[:-2, 1:-1] & ok[2:, 1:-1]
               & ok[1:-1, :-2] & ok[1:-1, 2:])
    dx = (z[1:-1, 2:][support] - z[1:-1, :-2][support]) * (.5 * gain)
    dy = (z[2:, 1:-1][support] - z[:-2, 1:-1][support]) * (.5 * gain)
    dot = (lz + lx * dx + ly * dy) / np.sqrt(1 + dx * dx + dy * dy)
    grey = np.rint(255 * np.clip(.19 + .71 * dot, 0, 1)).astype(np.uint8)
    rgb[1:-1, 1:-1][support] = grey[:, None]
    return rgb
