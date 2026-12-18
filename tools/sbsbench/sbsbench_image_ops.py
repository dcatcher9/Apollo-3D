"""Small image operations the SBS metrics share: sampling, colour transfer, dilation and local statistics."""

from __future__ import annotations

from typing import TYPE_CHECKING, Sequence

import numpy as np
from PIL import Image

if TYPE_CHECKING:
    from numpy.typing import ArrayLike


def translation_residual(a: np.ndarray, b: np.ndarray, dy: float, dx: float) -> float:
    """Mean absolute error after an integer non-wrapping translation of b onto a."""
    iy, ix = int(round(dy)), int(round(dx))
    h, w = a.shape
    ay0, ay1 = max(0, iy), min(h, h + iy)
    ax0, ax1 = max(0, ix), min(w, w + ix)
    by0, by1 = max(0, -iy), min(h, h - iy)
    bx0, bx1 = max(0, -ix), min(w, w - ix)
    if ay0 >= ay1 or ax0 >= ax1:
        return float("inf")
    return float(np.mean(np.abs(a[ay0:ay1, ax0:ax1] - b[by0:by1, bx0:bx1])))


def weighted_pct(vals: np.ndarray, wts: np.ndarray, q: float) -> float:
    order = np.argsort(vals)
    vals = vals[order]
    wts = wts[order]
    c = np.cumsum(wts)
    c /= c[-1]
    return float(np.interp(q, c, vals))


def weighted_pcts(vals: np.ndarray, wts: np.ndarray, quantiles: Sequence[float]) -> tuple[float, ...]:
    """Evaluate several weighted quantiles with one identical sort/cumulative-weight pass."""
    order = np.argsort(vals)
    vals = vals[order]
    wts = wts[order]
    c = np.cumsum(wts)
    c /= c[-1]
    return tuple(float(value) for value in np.interp(quantiles, c, vals))


def _sample_scalar_uv(image: ArrayLike, u: ArrayLike, v: ArrayLike) -> np.ndarray:
    """D3D-style bilinear/clamped normalized sampling for metric-side depth association."""
    image = np.asarray(image, dtype=np.float32)
    h, w = image.shape
    x = np.clip(np.asarray(u, np.float32) * w - 0.5, 0.0, w - 1.0)
    y = np.clip(np.asarray(v, np.float32) * h - 0.5, 0.0, h - 1.0)
    x0, y0 = np.floor(x).astype(np.int32), np.floor(y).astype(np.int32)
    x1, y1 = np.minimum(x0 + 1, w - 1), np.minimum(y0 + 1, h - 1)
    wx, wy = x - x0, y - y0
    return ((1.0 - wx) * (1.0 - wy) * image[y0, x0]
            + wx * (1.0 - wy) * image[y0, x1]
            + (1.0 - wx) * wy * image[y1, x0]
            + wx * wy * image[y1, x1]).astype(np.float32)


def _sample_rgb_uv(image: ArrayLike, u: ArrayLike, v: ArrayLike) -> np.ndarray:
    """D3D-style bilinear/clamped normalized sampling for an RGB texture."""
    image = np.asarray(image, dtype=np.float32)
    if image.ndim != 3 or image.shape[2] != 3:
        raise ValueError(f"RGB sampler requires HxWx3, got {image.shape}")
    # Coordinates and bilinear weights are identical for all three channels.  Compute them once
    # instead of invoking the scalar sampler three times over the same UV grid.
    h, w, _ = image.shape
    x = np.clip(np.asarray(u, np.float32) * w - 0.5, 0.0, w - 1.0)
    y = np.clip(np.asarray(v, np.float32) * h - 0.5, 0.0, h - 1.0)
    x0, y0 = np.floor(x).astype(np.int32), np.floor(y).astype(np.int32)
    x1, y1 = np.minimum(x0 + 1, w - 1), np.minimum(y0 + 1, h - 1)
    wx, wy = x - x0, y - y0
    return (((1.0 - wx) * (1.0 - wy))[..., None] * image[y0, x0]
            + (wx * (1.0 - wy))[..., None] * image[y0, x1]
            + ((1.0 - wx) * wy)[..., None] * image[y1, x0]
            + (wx * wy)[..., None] * image[y1, x1]).astype(np.float32)


def _srgb_to_linear(rgb: ArrayLike) -> np.ndarray:
    rgb = np.asarray(rgb, dtype=np.float32)
    return np.where(rgb <= 0.04045, rgb / 12.92,
                    np.power((rgb + 0.055) / 1.055, 2.4)).astype(np.float32)


def _linear_to_srgb(rgb: ArrayLike) -> np.ndarray:
    rgb = np.clip(np.asarray(rgb, dtype=np.float32), 0.0, 1.0)
    return np.where(rgb <= 0.0031308, 12.92 * rgb,
                    1.055 * np.power(rgb, 1.0 / 2.4) - 0.055).astype(np.float32)


def _hdr_preview_rgb(linear_rgb: ArrayLike) -> np.ndarray:
    """Tone-map linear scRGB to an sRGB preview (used by the HDR stereo-window validator)."""
    rgb = np.maximum(np.asarray(linear_rgb, dtype=np.float32), 0.0)
    luminance = (rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152
                 + rgb[..., 2] * 0.0722)
    rgb = rgb / (1.0 + luminance[..., None])
    peak = np.maximum(1.0, np.max(rgb, axis=-1))
    return _linear_to_srgb(rgb / peak[..., None])


def _largest_component_pct(mask: ArrayLike, denominator: ArrayLike | None = None, max_width: int = 256) -> float:
    """Largest 4-connected region as a percentage, bounded for offline metric cost.

    Exact per-pixel area is reported separately.  Component size is evaluated on a conservative
    validation raster so a thin but long sword/limb is not erased merely because the deployment
    output is wide.  This is a topology signal, not a replacement for native area.
    """
    mask = np.asarray(mask, dtype=bool)
    denominator = (np.ones(mask.shape, dtype=bool) if denominator is None
                   else np.asarray(denominator, dtype=bool))
    if denominator.shape != mask.shape:
        raise ValueError("component denominator must match its mask")
    if not mask.any() or not denominator.any():
        return 0.0
    scale = min(1.0, max_width / float(mask.shape[1]))
    if scale < 1.0:
        width = max(1, round(mask.shape[1] * scale))
        height = max(1, round(mask.shape[0] * scale))
        mask = np.asarray(Image.fromarray(mask.astype(np.float32), mode="F").resize(
            (width, height), Image.BOX), dtype=np.float32) > 0.0
        denominator = np.asarray(
            Image.fromarray(denominator.astype(np.uint8) * 255, mode="L").resize(
                (width, height), Image.NEAREST), dtype=np.uint8) >= 128
    mask &= denominator
    height, width = mask.shape
    visited = np.zeros(mask.shape, dtype=bool)
    largest = 0
    for start_y, start_x in zip(*np.nonzero(mask)):
        if visited[start_y, start_x]:
            continue
        visited[start_y, start_x] = True
        stack = [int(start_y * width + start_x)]
        size = 0
        while stack:
            index = stack.pop()
            y, x = divmod(index, width)
            size += 1
            for ny, nx in ((y - 1, x), (y + 1, x), (y, x - 1), (y, x + 1)):
                if (0 <= ny < height and 0 <= nx < width and mask[ny, nx]
                        and not visited[ny, nx]):
                    visited[ny, nx] = True
                    stack.append(ny * width + nx)
        largest = max(largest, size)
    return float(largest / max(np.count_nonzero(denominator), 1) * 100.0)


def hdilate(mask: np.ndarray, px: int) -> np.ndarray:
    """Dilate a boolean mask horizontally by +/- px columns."""
    out = mask.copy()
    for s in range(1, px + 1):
        out[:, s:] |= mask[:, :-s]
        out[:, :-s] |= mask[:, s:]
    return out


def dilate2d(mask: np.ndarray, px: int) -> np.ndarray:
    """Dilate a boolean mask in both image axes without wraparound."""
    padded = np.pad(mask, px, mode="constant")
    h, w = mask.shape
    return np.logical_or.reduce([
        padded[px + dy:px + dy + h, px + dx:px + dx + w]
        for dy in range(-px, px + 1) for dx in range(-px, px + 1)
    ])


def resize_mask_conservative(mask: ArrayLike, w: int, h: int) -> np.ndarray:
    """Resize boolean evidence without dropping thin support during downscaling.

    Nearest-neighbour downscaling can sample around a one-pixel silhouette and turn a real edge
    into false-perfect zero support. BOX computes fractional coverage; any covered destination
    pixel remains evidence. Upscaling stays nearest so the mask is not blurred into new support.
    """
    mask = np.asarray(mask, dtype=bool)
    if mask.shape == (h, w):
        return mask.copy()
    shrinking = w <= mask.shape[1] and h <= mask.shape[0]
    image = Image.fromarray(mask.astype(np.float32), mode="F")
    resized = np.asarray(image.resize((w, h), Image.BOX if shrinking else Image.NEAREST),
                         dtype=np.float32)
    return resized > 0.0


# Reference eye width the pixel-unit tuning was done at (full-res movie runs). All band/run/reach
# windows scale by (ew / REF_EW) so a metric means the same thing at any output resolution.
REF_EW = 3066.0
# Absolute floor for a "real" silhouette: normalized-depth step per NATIVE depth pixel. Percentile
# thresholds alone always find "edges" (even pure noise on flat content); AND-ing this floor makes
# flat scenes legitimately return zero. Real silhouettes measure ~0.1-0.3/px at depth res.
MIN_DEPTH_STEP = 0.04


def eye_scale(ew: int) -> float:
    return ew / REF_EW


def silhouette_edges(depth: np.ndarray, ew: int, eh: int, edge_pct: float = 99.3) -> np.ndarray:
    """Depth-silhouette mask at eye resolution, resolution-independently: the gradient test runs at
    the NATIVE depth resolution (constant ~602x336 regardless of clip size), with an absolute
    depth-step floor AND'd with the percentile, then the boolean mask is nearest-upsampled."""
    gx_d = np.abs(np.diff(depth, axis=1, prepend=depth[:, :1]))
    thr = max(float(np.percentile(gx_d, edge_pct)), MIN_DEPTH_STEP)
    edge_d = gx_d >= thr
    if not edge_d.any():
        return np.zeros((eh, ew), bool)
    return resize_mask_conservative(edge_d, ew, eh)


def _hopen(a: ArrayLike, r: int) -> np.ndarray:
    """Horizontal grayscale opening (erode then dilate) with radius r -- removes bright features
    narrower than 2r+1 px, leaving the broad fg/bg. eye - open = a horizontal white top-hat."""
    a = np.asarray(a)
    if r <= 0:
        return a.copy()

    def window(x, reducer):
        h, w = x.shape
        padded = np.pad(x, ((0, 0), (r, r)), mode="edge")
        return reducer([padded[:, o:o + w] for o in range(2 * r + 1)])

    return window(window(a, np.minimum.reduce), np.maximum.reduce)


def _shift_x_edge(a: np.ndarray, shift: int) -> np.ndarray:
    """Shift an image horizontally without wraparound; repeat the nearest border value."""
    if shift == 0:
        return a
    out = np.empty_like(a)
    if shift > 0:
        out[:, shift:] = a[:, :-shift]
        out[:, :shift] = a[:, :1]
    else:
        n = -shift
        out[:, :-n] = a[:, n:]
        out[:, -n:] = a[:, -1:]
    return out


def _box3(a: np.ndarray) -> np.ndarray:
    """3x3 edge-padded mean used to make source matching respond to patches, not lone pixels."""
    p = np.pad(a, ((1, 1), (1, 1)), mode="edge")
    integral = np.pad(p, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
    total = (integral[3:, 3:] - integral[:-3, 3:]
             - integral[3:, :-3] + integral[:-3, :-3])
    return total / 9.0


def hdist_x(source: ArrayLike, max_distance: int) -> np.ndarray:
    """Horizontal distance to the nearest true sample, capped at ``max_distance``."""
    source = np.asarray(source, dtype=bool)
    distance = np.full(source.shape, max_distance, np.float32)
    distance[source] = 0.0
    grown = source.copy()
    for radius in range(1, max_distance + 1):
        grown = hdilate(grown, 1)
        distance[(distance == max_distance) & grown] = radius
    return distance


def _local_mean(values: ArrayLike, radius: int) -> np.ndarray:
    """Edge-padded local mean without an optional image-processing dependency."""
    values = np.asarray(values, dtype=np.float32)
    if radius <= 0:
        return values.copy()
    size = 2 * radius + 1
    horizontal = np.zeros(values.shape, dtype=np.float32)
    padded = np.pad(values, ((0, 0), (radius, radius)), mode="edge")
    for offset in range(size):
        horizontal += padded[:, offset:offset + values.shape[1]]
    vertical = np.zeros(values.shape, dtype=np.float32)
    padded = np.pad(horizontal, ((radius, radius), (0, 0)), mode="edge")
    for offset in range(size):
        vertical += padded[offset:offset + values.shape[0], :]
    return vertical / float(size * size)
