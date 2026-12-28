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

# How the harness writes the places of the source that the output shows. ``contract.json`` and
# ``warp_map_shape.json`` both say it, so that a file cannot be read as something else.
WARP_MAP_SHAPE_SCHEMA = 2
WARP_MAP_FORMAT = {
    "format": "R32G32_FLOAT",
    "dtype": "float32-le",
    "layout": "row-major",
    "channels": 2,
    "channel_names": ["source_x", "source_y"],
}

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


def load_depth(path: str) -> np.ndarray:
    """Depth map -> float array. NPY preserves public-dataset metric depth; image sidecars and
    harness depth retain their existing normalized representation."""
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


def scene_field_layout(contract: dict[str, Any]) -> tuple[int, int, tuple[int, int, int, int]]:
    """Width, height and the picture's own part of ``base_parallax``, from a run's ``contract.json``."""
    fields = contract.get("depth_fields") or {}
    base = fields.get("base_parallax") or {}
    size, content = base.get("size"), fields.get("content")
    numbers = [*size, *content] if isinstance(size, list) and isinstance(content, list) else []
    if (len(numbers) != 6 or len(size) != 2 or any(type(value) is not int for value in numbers) or
            not (0 <= content[0] < content[2] <= size[0] and 0 <= content[1] < content[3] <= size[1]) or
            base.get("file_pattern") != "base_parallax_<frame-id>.f32" or
            fields.get("dtype") != "float32-le" or fields.get("layout") != "row-major"):
        raise ValueError("contract.json does not describe base_parallax")
    return size[0], size[1], tuple(content)


def depth_ends(contract: dict[str, Any]) -> tuple[float, float]:
    """How far in front of and behind the screen a run asked its scenes to reach, in percent of their width."""
    setting = contract.get("depth_setting") or {}
    numbers = [setting.get(key) for key in ("in_front", "behind", "window_multiplier")]
    if any(type(number) not in (int, float) or not 0.0 <= number < np.inf for number in numbers):
        raise ValueError("contract.json does not name the depth setting")
    in_front, behind, window_multiplier = numbers
    return in_front * window_multiplier, behind * window_multiplier


def load_scene_field(
        path: str | os.PathLike[str], layout: tuple[int, int, tuple[int, int, int, int]]) -> np.ndarray:
    """The scene's shift for one eye over the whole source, without the padding of the network's size."""
    width, height, (left, top, right, bottom) = layout
    field = np.fromfile(path, dtype="<f4")
    if field.size != width * height:
        raise ValueError(f"scene field size mismatch: {field.size} floats != {width * height}: {path}")
    field = field.reshape(height, width)[top:bottom, left:right]
    if not np.isfinite(field).all():
        raise ValueError(f"scene field contains non-finite values: {path}")
    return field


def load_warp_mapping(path: str | os.PathLike[str], shape: dict[str, Any]) -> np.ndarray:
    """The place of the source that each output pixel shows: height x both eyes x (x, y).

    Both run 0 to 1 over the source. Beside the picture x lies outside of that, and the draw shows
    the picture's edge there. Pixels that show no picture have 0, 0.
    """
    required = {"schema": WARP_MAP_SHAPE_SCHEMA, **WARP_MAP_FORMAT}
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
    expected_values = width * height * 2
    if values.size != expected_values:
        raise ValueError(
            f"warp-map size mismatch: {values.size} floats != {expected_values}: {path}")
    mapping = values.reshape(height, width, 2)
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
