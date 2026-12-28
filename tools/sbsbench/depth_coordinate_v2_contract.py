#!/usr/bin/env python3
"""Read-only Python view of the depth-coordinate-v2 contract.

generate_depth_coordinate_v2_contract.py owns the rules the contract has to keep and refuses one
that breaks them; this module gives its content Python types.
"""

from __future__ import annotations

from dataclasses import dataclass
import struct
from typing import Any, Optional

try:
    from . import generate_depth_coordinate_v2_contract as generator
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import generate_depth_coordinate_v2_contract as generator  # type: ignore


load_contract = generator.load_contract


@dataclass(frozen=True)
class FieldLimits:
    """What the depth field's passes and the renderer keep to.

    The values are the float32 numbers the shaders and the host compile, so a field that touches a
    limit compares equal to it here too.
    """

    shift_limit: float  # one eye, share of the analysed picture's width
    seen_slope: float  # where an eye looks behind a near thing
    covered_slope: float  # where the near thing covers the background
    vertical_shift_cells: float  # change from one row to the next on the page around a video
    row_step_cells: float  # two rows further apart than this are blended less, from twice as far not at all
    setting_total_maximum: float  # percent of the width, both eyes together
    setting_behind_maximum: float
    window_multiplier_maximum: float


@dataclass(frozen=True)
class ModelInputContract:
    profile: str
    source_closure_schema: int
    source_file: str
    source_entrypoint: str
    source_target: str
    source_compile_flags: int
    source_macro_count: int
    source_closure_sha256: str
    model_input_schema: int
    dtype: str
    layout: str
    channels: tuple[str, str, str]
    patch_multiple: int
    maximum_dimension: int
    imagenet_mean: tuple[float, float, float]
    imagenet_std: tuple[float, float, float]
    stage: str


@dataclass(frozen=True)
class ModelCalibration:
    calibration_id: str
    depth_model: str
    depth_model_url: str
    onnx_sha256: str
    calibrated_input_shapes: tuple[tuple[int, int], ...]
    preprocess: ModelInputContract


@dataclass(frozen=True)
class ShaderImplementation:
    source_closure_schema: int
    source_compile_flags: int
    source_macro_count: int
    source_specs: tuple[tuple[str, str, str], ...]
    source_closure_sha256: str


@dataclass(frozen=True)
class FinalParallaxContract:
    schema: int
    authority: str
    publication_policy: str
    reuse_policy: str
    invalid_policy: str
    current_rgb_policy: str


@dataclass(frozen=True)
class TextMaskContract:
    geometry_authority: str
    schema: int
    logical_model: str
    asset_path: str
    artifact_onnx_sha256: str
    source_url: str
    source_onnx_sha256: str
    conversion_tool: str
    conversion_version: str
    conversion_recipe: str
    conversion_calibration_profile: str
    engine_recipe: str
    preprocess_profile: str
    source_crop: str
    input_name: str
    input_dtype: str
    input_layout: str
    input_shape: tuple[int, int, int, int]
    input_channels: tuple[str, str, str]
    output_name: str
    output_dtype: str
    output_layout: str
    output_shape: tuple[int, int, int, int]
    picture_shapes: tuple[tuple[int, int], ...]
    source_crop_whole_picture: bool
    identity_policy: dict[str, Any]


def _float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def _shapes(entries: list[dict[str, int]]) -> tuple[tuple[int, int], ...]:
    return tuple((entry["width"], entry["height"]) for entry in entries)


def _model_calibration(entry: dict[str, Any]) -> ModelCalibration:
    preprocess = entry["preprocess"]
    vectors = {name: tuple(preprocess[name]) for name in ("channels", "imagenet_mean", "imagenet_std")}
    return ModelCalibration(**{
        **entry,
        "calibrated_input_shapes": _shapes(entry["calibrated_input_shapes"]),
        "preprocess": ModelInputContract(**{**preprocess, **vectors}),
    })


def _shader_implementation(entry: dict[str, Any]) -> ShaderImplementation:
    specs = tuple((spec["source_file"], spec["source_entrypoint"], spec["source_target"])
                  for spec in entry["source_specs"])
    return ShaderImplementation(**{**entry, "source_specs": specs})


def _text_mask(entry: dict[str, Any]) -> TextMaskContract:
    tensors = {}
    for side in ("input", "output"):
        tensor = entry[f"{side}_tensor"]
        tensors.update({f"{side}_{name}": tensor[name] for name in ("name", "dtype", "layout")})
        tensors[f"{side}_shape"] = tuple(tensor["shape"])
    reshaped = {"input_tensor", "output_tensor", "picture_shapes", "field_policy"}
    return TextMaskContract(
        **{name: value for name, value in entry.items() if name not in reshaped},
        **tensors,
        input_channels=tuple(entry["input_tensor"]["channels"]),
        picture_shapes=_shapes(entry["picture_shapes"]),
        source_crop_whole_picture=entry["field_policy"]["source_crop_whole_picture"],
    )


_CONTRACT = load_contract()
CONTRACT_CANONICAL_SHA256 = generator.contract_digest(_CONTRACT)
CONTRACT_SCHEMA = _CONTRACT["schema"]
CAPTURE_PROVENANCE_SCHEMA = _CONTRACT["capture_provenance"]["schema"]
CAPTURE_PROVENANCE_KEY = _CONTRACT["capture_provenance"]["manifest_key"]
CAPTURE_PROVENANCE_BINDING = _CONTRACT["capture_provenance"]["binding"]
SHADER_IMPLEMENTATION = _shader_implementation(_CONTRACT["shader_implementation"])
SELECTED_MAP = dict(_CONTRACT["selected_map"])
FINAL_PARALLAX = FinalParallaxContract(**_CONTRACT["final_parallax"])
FIELD_LIMITS = FieldLimits(**{name: _float32(value) for name, value in _CONTRACT["field_limits"].items()})
TEXT_MASK = _text_mask(_CONTRACT["text_mask"])
MODEL_CALIBRATIONS = tuple(map(_model_calibration, _CONTRACT["model_calibrations"]))
_COARSE_FIELDS = frozenset(
    shape for calibration in MODEL_CALIBRATIONS for shape in calibration.calibrated_input_shapes)
_LIVE_FIELDS = frozenset(_shapes(_CONTRACT["text_mask"]["field_policy"]["live_field_shapes"]))


def text_mask_field_cell_scale(field_width: int, field_height: int) -> int:
    """Return 1 for coarse fields, 2 for convex-2x live fields, or 0 if invalid."""

    if (field_width, field_height) in _COARSE_FIELDS:
        return 1
    return 2 if (field_width, field_height) in _LIVE_FIELDS else 0


def text_mask_field_is_calibrated(field_width: int, field_height: int) -> bool:
    """Return whether text mask projection may target a coarse or Stage-2 live field."""

    return text_mask_field_cell_scale(field_width, field_height) != 0


def find_model_calibration(
        depth_model: str, depth_model_url: str, onnx_sha256: str) -> Optional[ModelCalibration]:
    """Return the one calibration bound to an exact model name, URL, and ONNX digest."""

    # The contract holds no model name and no digest twice.
    return next((
        calibration for calibration in MODEL_CALIBRATIONS
        if (calibration.depth_model, calibration.depth_model_url, calibration.onnx_sha256) ==
        (depth_model, depth_model_url, onnx_sha256)), None)


__all__ = [
    "CAPTURE_PROVENANCE_BINDING",
    "CAPTURE_PROVENANCE_KEY",
    "CAPTURE_PROVENANCE_SCHEMA",
    "CONTRACT_CANONICAL_SHA256",
    "CONTRACT_SCHEMA",
    "FIELD_LIMITS",
    "FINAL_PARALLAX",
    "FieldLimits",
    "FinalParallaxContract",
    "MODEL_CALIBRATIONS",
    "ModelCalibration",
    "ModelInputContract",
    "SELECTED_MAP",
    "SHADER_IMPLEMENTATION",
    "ShaderImplementation",
    "TEXT_MASK",
    "TextMaskContract",
    "find_model_calibration",
    "load_contract",
    "text_mask_field_cell_scale",
    "text_mask_field_is_calibrated",
]
