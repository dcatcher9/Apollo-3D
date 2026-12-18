"""Loaders for the images, depth maps, masks and warp maps of an SBS dump."""

from __future__ import annotations

import glob
import os
import re
from typing import TYPE_CHECKING, Any, Iterable, Sequence

import numpy as np
from PIL import Image

if TYPE_CHECKING:
    from numpy.typing import ArrayLike

CURRENT_REQUIRED_GT_KEYS = frozenset({
    "required_gt_depth",
    "required_gt_flow",
    "required_gt_subtitle_region",
    "required_gt_subtitle_tight_mask",
    "required_gt_subtitle_sanitizer_oracle",
})


# ---------------------------------------------------------------------------- io

def load_rgb(path: str | os.PathLike[str]) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0


def rgb_luma(rgb: ArrayLike) -> np.ndarray:
    rgb = np.asarray(rgb, dtype=np.float32)
    return rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722


def load_gray(path: str | os.PathLike[str]) -> np.ndarray:
    # Rec.709 luma; the depth PNG is grayscale so any channel would do, but this is general.
    return rgb_luma(load_rgb(path))


def load_depth(path: str, shape: tuple[int, int] | None = None) -> np.ndarray:
    """Depth map -> float array. NPY preserves public-dataset metric depth; image sidecars and
    harness depth retain their existing normalized representation."""
    if path.lower().endswith(".f32"):
        if (not isinstance(shape, tuple) or len(shape) != 2 or
                any(type(value) is not int or value <= 0 for value in shape)):
            raise ValueError(f"raw float32 depth requires an exact (height, width) shape: {path}")
        depth = np.fromfile(path, dtype="<f4")
        if depth.size != shape[0] * shape[1]:
            raise ValueError(
                f"raw float32 depth size mismatch: {depth.size} != {shape[0] * shape[1]}: {path}")
        depth = depth.reshape(shape)
        if not np.isfinite(depth).all():
            raise ValueError(f"raw float32 depth contains non-finite values: {path}")
        return depth
    if path.lower().endswith(".npy"):
        depth = np.asarray(np.load(path, allow_pickle=False), dtype=np.float32).squeeze()
        if depth.ndim != 2:
            raise ValueError(f"GT depth must be HxW, got {depth.shape}: {path}")
        return depth
    im = Image.open(path)
    if im.mode in ("I;16", "I;16B", "I"):
        return np.asarray(im, dtype=np.float32) / 65535.0
    if im.mode == "L":
        return np.asarray(im, dtype=np.float32) / 255.0
    return load_gray(path)


def load_binary_source_mask(path: str | os.PathLike[str], shape: Sequence[int]) -> np.ndarray:
    """Load an authored 0/255 mask under an exact source-geometry contract."""
    with Image.open(path) as mask_image:
        if mask_image.format != "PNG" or mask_image.mode != "L":
            raise ValueError(
                f"binary source mask must be an 8-bit single-channel PNG, got "
                f"format={mask_image.format!r}, mode={mask_image.mode!r}: {path}")
        values = np.asarray(mask_image, dtype=np.uint8)
    if values.shape != tuple(shape):
        raise ValueError(
            f"binary source mask {values.shape} does not match source {tuple(shape)}: {path}")
    if not np.all((values == 0) | (values == 255)):
        raise ValueError(f"binary source mask contains values other than 0/255: {path}")
    return values == 255


def load_warp_mapping(path: str | os.PathLike[str], shape: dict[str, Any]) -> np.ndarray:
    """Load the harness-only exact inverse-warp map under its fail-closed shape contract."""
    required = {
        "schema": 1,
        "dtype": "float32-le",
        "layout": "row-major",
        "channels": ["raw_reproject_source_u_normalized"],
    }
    mismatched = {key: (expected, shape.get(key)) for key, expected in required.items()
                  if shape.get(key) != expected}
    width, height = shape.get("width"), shape.get("height")
    eye_width, eye_height = shape.get("eye_width"), shape.get("eye_height")
    source_width, source_height = shape.get("source_width"), shape.get("source_height")
    scale_x, scale_y = shape.get("content_scale_x"), shape.get("content_scale_y")
    valid_geometry = (
        isinstance(width, int) and width > 0 and width % 2 == 0
        and isinstance(height, int) and height > 0
        and isinstance(eye_width, int) and eye_width * 2 == width
        and eye_height == height
        and isinstance(source_width, int) and source_width > 0
        and isinstance(source_height, int) and source_height > 0
        and isinstance(scale_x, (int, float)) and 0.0 < scale_x <= 1.0
        and isinstance(scale_y, (int, float)) and 0.0 < scale_y <= 1.0)
    if mismatched or not valid_geometry:
        raise ValueError(f"invalid warp-map shape contract: fields={mismatched}, shape={shape}")
    values = np.fromfile(path, dtype="<f4")
    expected_values = width * height
    if values.size != expected_values:
        raise ValueError(
            f"warp-map size mismatch: {values.size} floats != {expected_values}: {path}")
    mapping = values.reshape(height, width)
    if not np.isfinite(mapping).all():
        raise ValueError(f"warp map contains non-finite values: {path}")
    return mapping


def split_eyes(sbs_gray: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """SBS is [left | right], each half the width."""
    if sbs_gray.ndim < 2 or sbs_gray.shape[1] % 2:
        raise ValueError(f"packed SBS width must be even, got shape {sbs_gray.shape}")
    w = sbs_gray.shape[1] // 2
    return sbs_gray[:, :w], sbs_gray[:, w:2 * w]


def indexed_files(pattern: str, prefix: str) -> dict[int, str]:
    """Return {numeric_frame_id: path}, rejecting ambiguous names/duplicates.

    Eval assets are joined by identity, never list position. Positional zipping silently compared
    frame N against N+1 whenever extraction or rendering dropped a frame.
    """
    out = {}
    rx = re.compile(r"^" + re.escape(prefix) + r"(\d+)")
    for path in glob.glob(pattern):
        m = rx.match(os.path.basename(path))
        if not m:
            continue
        frame_id = int(m.group(1))
        if frame_id in out:
            raise ValueError(f"duplicate {prefix} frame id {frame_id}: {out[frame_id]} and {path}")
        out[frame_id] = path
    return out


def depth_flow_evidence_requirements(clip_meta: Any) -> tuple[bool, bool]:
    """Return current depth/flow declarations without inferring them from dataset names."""

    if not isinstance(clip_meta, dict):
        raise ValueError("metadata root must be an object")
    unknown = sorted(
        key for key in clip_meta
        if key.startswith("required_gt_") and key not in CURRENT_REQUIRED_GT_KEYS)
    if unknown:
        raise ValueError(f"unknown required-GT metadata keys: {unknown}")
    for key in CURRENT_REQUIRED_GT_KEYS:
        if key in clip_meta and not isinstance(clip_meta[key], bool):
            raise ValueError(f"{key} must be boolean")
    if ("reference_stereo_available" in clip_meta and
            not isinstance(clip_meta["reference_stereo_available"], bool)):
        raise ValueError("reference_stereo_available must be boolean")
    if "dataset" in clip_meta:
        missing = [
            key for key in ("required_gt_depth", "required_gt_flow")
            if key not in clip_meta
        ]
        if missing:
            raise ValueError(
                f"dataset metadata lacks explicit current evidence declarations: {missing}")
    return (
        clip_meta.get("required_gt_depth", False),
        clip_meta.get("required_gt_flow", False),
    )


def predecessor_frame_id(indexed: Iterable[int], frame_id: int) -> int | None:
    """Previous available numeric identity, independent of padding or contiguity."""
    return max((candidate for candidate in indexed if candidate < frame_id), default=None)
