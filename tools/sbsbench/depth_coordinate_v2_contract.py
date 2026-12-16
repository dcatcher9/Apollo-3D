#!/usr/bin/env python3
"""Read-only Python view of the generated depth-coordinate-v2 calibration contract."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import struct
from typing import Any, Optional


CONTRACT_PATH = (
    Path(__file__).resolve().parent / "contracts" / "depth-coordinate-v2-v1.json"
)
CALIBRATED_DEFAULT_NAMES = (
    "collapse_abs_epsilon",
    "adaptive_policy_id",
    "gain_per_pop",
    "reference_pop_strength",
    "direct_container_limit",
    "max_horizontal_slope",
    "max_vertical_shear",
    "vertical_majorant_share",
    "convergence_curve_default",
    "adaptive_time_constant_seconds",
    "adaptive_log_scale_rate",
    "adaptive_zero_budget_per_second",
    "adaptive_max_tick_gap_ms",
    "host_percentile_bin_count",
    "host_percentile_low",
    "host_percentile_high",
)


def _float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", float(value)))[0]


MODEL_CALIBRATION_KEYS = {
    "calibration_id", "depth_model", "depth_model_url", "onnx_sha256",
    "raw_coordinate_scale", "calibrated_input_shapes", "preprocess",
}
PREPROCESS_KEYS = {
    "profile", "source_closure_schema", "source_file", "source_entrypoint",
    "source_target", "source_compile_flags", "source_macro_count",
    "source_closure_sha256", "model_input_schema", "dtype", "layout", "channels",
    "patch_multiple", "maximum_dimension", "imagenet_mean", "imagenet_std", "stage",
}
SHADER_IMPLEMENTATION_KEYS = {
    "source_closure_schema", "source_compile_flags", "source_macro_count", "source_specs",
    "source_closure_sha256",
}
SHADER_SOURCE_SPECS = (
    ("rgb_to_nchw_near_identical_cs.hlsl", "fused_domain_main", "cs_5_0"),
    ("rgb_to_nchw_near_identical_cs.hlsl", "fused_tiled_domain_main", "cs_5_0"),
    ("buffer_to_tex_cs.hlsl", "domain_main", "cs_5_0"),
    ("buffer_to_tex_cs.hlsl", "domain_pad_main", "cs_5_0"),
    ("depth_coordinate_v2_moments_cs.hlsl", "domain_main", "cs_5_0"),
    ("depth_coordinate_v2_frame_resolve_cs.hlsl", "main", "cs_5_0"),
    ("depth_coordinate_v2_histogram_cs.hlsl", "domain_main", "cs_5_0"),
    ("depth_coordinate_v2_quantiles_cs.hlsl", "publish_main", "cs_5_0"),
    ("depth_coordinate_v2_map_cs.hlsl", "domain_main", "cs_5_0"),
    ("depth_coordinate_v2_map_cs.hlsl", "compact_domain_main", "cs_5_0"),
    ("depth_coordinate_v2_vertical_limit_cs.hlsl", "main", "cs_5_0"),
    ("depth_coordinate_v2_limit_cs.hlsl", "main", "cs_5_0"),
    ("depth_coordinate_v2_vertical_limit_cs.hlsl", "compact_main", "cs_5_0"),
    ("depth_coordinate_v2_limit_cs.hlsl", "compact_main", "cs_5_0"),
    ("host_sbs_text_mask_preprocess_cs.hlsl", "main", "cs_5_0"),
    ("host_sbs_text_plane_cs.hlsl", "begin_main", "cs_5_0"),
    ("host_sbs_text_mask_cs.hlsl", "main_cs", "cs_5_0"),
    ("host_sbs_text_plane_cs.hlsl", "count_main", "cs_5_0"),
    ("host_sbs_text_plane_cs.hlsl", "resolve_main", "cs_5_0"),
)
EXPECTED_SELECTED_MAP = {'schema': 2,
 'authority': 'authenticated-ordinary-base-inverse-v2',
 'base_inverse': 'at-most-11-step-contractive-fixed-point-on-ordinary-base-with-existing-roi-embedding',
 'sample_policy': 'one-native-bilinear-color-sample-at-authenticated-base-uv',
 'subtitle_policy': 'ordinary-renderers-have-no-subtitle-selector',
 'shared_map': 'separate-authenticated-same-draw-native-shared-pin-field-and-inverse-not-this-base-diagnostic',
 'invalid_subtitle_policy': 'preserve-authorized-base-with-subtitle-permission-disabled',
 'invalid_depth_policy': 'independent-flat-identity-renderer',
 'empty_policy': 'joined-new-empty-matte-zero-scp-inactive-immediate-base-no-added-frame-delay'}
EXPECTED_FINAL_PARALLAX = {'schema': 4,
 'authority': 'authenticated-subtitle-conditioned-r32f-diagnostic-only',
 'publication_policy': 'atomic-joined-publication-retains-independent-final-diagnostic',
 'reuse_policy': 'reuse-keeps-base-and-state-and-observes-the-text-of-every-submitted-frame',
 'invalid_policy': 'fail-closed-flat',
 'current_rgb_policy': 'bounded-matched-color-reuse-current-draw-can-only-revoke-matte'}
EXPECTED_TEXT_MASK = {'schema': 46,
 'logical_model': 'text_mask_small_modelopt_fp16',
 'asset_path': 'models/text_mask_small_mixed_fp16_fp32io.onnx',
 'artifact_onnx_sha256': 'ff576e5958a4391a4c3d1333117d6b0888d85d0571647aed9a77fb16982c8afd',
 'source_url': 'local-training://p1/simple/Aster45/161334d291f8ddb92d9658ea3e350c02e40b87824969b872f7621337780c488f',
 'source_onnx_sha256': 'cd8a29c86a3d997b66cf9e87eee06bf8f4ac4562380a79d18392a92e6f77d4e4',
 'conversion_tool': 'nvidia-modelopt',
 'conversion_version': '0.45.0',
 'conversion_recipe': 'nvidia-modelopt-autocast-fp16-keep-io-fp32-v1',
 'conversion_calibration_profile': 'apollo-text-mask-whole-960x544-v1',
 'engine_recipe': 'trt-strong-modelopt045-fp16-iofp32-tf32-point-profile-per-shape-level5-v5',
 'preprocess_profile': 'apollo-text-mask-whole-picture-nearest-shape-area-mean-rgb-unit-v4',
 'source_crop': 'whole-picture-nearest-shape',
 'input_tensor': {'name': 'band',
                  'dtype': 'float32',
                  'layout': 'NCHW',
                  'shape': [1, 3, 544, 960],
                  'channels': ['R', 'G', 'B']},
 'output_tensor': {'name': 'maps', 'dtype': 'float32', 'layout': 'NCHW', 'shape': [1, 2, 544, 960]},
 'picture_shapes': [{'width': 544, 'height': 960},
                    {'width': 608, 'height': 832},
                    {'width': 704, 'height': 704},
                    {'width': 832, 'height': 608},
                    {'width': 960, 'height': 544},
                    {'width': 1088, 'height': 448},
                    {'width': 1344, 'height': 384}],
 'field_policy': {'live_field_shapes': [{'width': 1540, 'height': 868},
                                        {'width': 2044, 'height': 868},
                                        {'width': 2072, 'height': 868},
                                        {'width': 868, 'height': 1540},
                                        {'width': 868, 'height': 2044},
                                        {'width': 868, 'height': 2072},
                                        {'width': 1148, 'height': 868},
                                        {'width': 1232, 'height': 868},
                                        {'width': 1260, 'height': 868},
                                        {'width': 1316, 'height': 868},
                                        {'width': 1400, 'height': 868},
                                        {'width': 1736, 'height': 868},
                                        {'width': 1876, 'height': 868},
                                        {'width': 1932, 'height': 868},
                                        {'width': 1960, 'height': 868},
                                        {'width': 868, 'height': 1148},
                                        {'width': 868, 'height': 1232},
                                        {'width': 868, 'height': 1260},
                                        {'width': 868, 'height': 1316},
                                        {'width': 868, 'height': 1400},
                                        {'width': 868, 'height': 1736},
                                        {'width': 868, 'height': 1876},
                                        {'width': 868, 'height': 1932},
                                        {'width': 868, 'height': 1960},
                                        {'width': 868, 'height': 868}],
                  'source_crop_whole_picture': True},
 'condition_params': {'schema': 4,
                      'word_count': 6,
                      'current_count_word': 2,
                      'current_kind_mask_word': 3,
                      'active_word': 4,
                      'fully_active_value': 2,
                      'target_word': 5,
                      'tag': 877675347},
 'geometry_authority': 'text-mask-pixels-held-at-one-plane-with-ordinary-base',
 'ui_plane_policy': 'current-clearance-goal-first-visible-and-new-line-immediate-symmetric-source-time-exponential-native-slew-empty-reset-v4',
 'identity_policy': {'schema': 5,
                    'recipe': 27,
                    'band_max_extent': 5120,
                    'tag': 894714707,
                    'word_count': 32,
                    'matte_valid_word': 23,
                    'band_rgb_distance': 0.08,
                    'reserved_offset': 24,
                    'reserved_word_count': 8},
 'plane_state': {'schema': 4,
                 'word_count': 40,
                 'header_word_count': 24,
                 'flags_word': 2,
                 'current_valid_flag': 1,
                 'current_slot_mask_word': 3,
                 'frame_offset': 4,
                 'analysis_generation_offset': 6,
                 'observation_timestamp_offset': 8,
                 'source_extent_offset': 10,
                 'field_extent_offset': 12,
                 'content_offset': 16,
                 'identity_reserved_word': 20,
                 'reserved_offset': 23,
                 'reserved_word_count': 1,
                 'adaptive_offset': 24,
                 'adaptive_word_count': 16,
                 'adaptive_known_flags': 28,
                 'tag': 877676885,
                 'history_reset_mask_word': 21,
                 'warmup_word': 22,
                 'adaptive_presented_flag': 16,
                 'smoothing_time_constant_ms': 100,
                 'slew_source_pixels_per_second': 30,
                 'max_tick_gap_ms': 50}}


@dataclass(frozen=True)
class CalibratedDefaults:
    collapse_abs_epsilon: float
    adaptive_policy_id: int
    gain_per_pop: float
    reference_pop_strength: float
    direct_container_limit: float
    max_horizontal_slope: float
    max_vertical_shear: float
    vertical_majorant_share: float
    convergence_curve_default: float
    adaptive_time_constant_seconds: float
    adaptive_log_scale_rate: float
    adaptive_zero_budget_per_second: float
    adaptive_max_tick_gap_ms: float
    host_percentile_bin_count: float
    host_percentile_low: float
    host_percentile_high: float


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
    raw_coordinate_scale: float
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
    ui_plane_policy: str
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
    source_crop_whole_picture: bool
    plane_schema: int
    plane_word_count: int
    plane_header_word_count: int
    plane_flags_word: int
    plane_current_valid_flag: int
    plane_current_slot_mask_word: int
    plane_frame_offset: int
    plane_analysis_generation_offset: int
    plane_observation_timestamp_offset: int
    plane_source_extent_offset: int
    plane_field_extent_offset: int
    plane_content_offset: int
    plane_identity_reserved_word: int
    # Legacy reset-mask name: word21 is the current-core probability cue mask.
    plane_history_reset_mask_word: int
    plane_warmup_word: int
    plane_reserved_offset: int
    plane_reserved_word_count: int
    plane_adaptive_offset: int
    plane_adaptive_word_count: int
    plane_adaptive_known_flags: int
    plane_adaptive_presented_flag: int
    plane_smoothing_time_constant_ms: int
    plane_slew_source_pixels_per_second: int
    plane_max_tick_gap_ms: int
    plane_tag: int
    condition_param_schema: int
    condition_param_tag: int
    condition_param_word_count: int
    condition_param_current_count_word: int
    condition_param_current_kind_mask_word: int
    condition_param_active_word: int
    condition_param_fully_active_value: int
    condition_param_target_word: int


def _text_mask_contract(contract: dict[str, Any]) -> TextMaskContract:
    value = contract.get("text_mask")
    if value != EXPECTED_TEXT_MASK:
        raise ValueError(
            "depth-coordinate-v2 text_mask identity or ABI does not match the current "
            "authenticated text mask contract")
    if value["field_policy"]["source_crop_whole_picture"] is not True:
        raise ValueError("text_mask.field_policy.source_crop_whole_picture must be exactly true")
    for name in ("plane_state", "condition_params"):
        if any(type(word) is not int for word in value[name].values()):
            raise ValueError(f"text_mask.{name} layout words must be exact integers")
    for name, expected in EXPECTED_TEXT_MASK["identity_policy"].items():
        if type(expected) is bool:
            if type(value["identity_policy"][name]) is not bool:
                raise ValueError("text_mask.identity_policy switches must be exact booleans")
            continue
        if type(expected) is not int:
            continue
        if type(value["identity_policy"][name]) is not int:
            raise ValueError("text_mask.identity_policy layout words must be exact integers")
    input_tensor = value["input_tensor"]
    output_tensor = value["output_tensor"]
    field_policy = value["field_policy"]
    plane = value["plane_state"]
    condition = value["condition_params"]
    return TextMaskContract(
        geometry_authority=value["geometry_authority"],
        ui_plane_policy=value["ui_plane_policy"],
        schema=value["schema"],
        logical_model=value["logical_model"],
        asset_path=value["asset_path"],
        artifact_onnx_sha256=value["artifact_onnx_sha256"],
        source_url=value["source_url"],
        source_onnx_sha256=value["source_onnx_sha256"],
        conversion_tool=value["conversion_tool"],
        conversion_version=value["conversion_version"],
        conversion_recipe=value["conversion_recipe"],
        conversion_calibration_profile=value["conversion_calibration_profile"],
        engine_recipe=value["engine_recipe"],
        preprocess_profile=value["preprocess_profile"],
        source_crop=value["source_crop"],
        input_name=input_tensor["name"],
        input_dtype=input_tensor["dtype"],
        input_layout=input_tensor["layout"],
        input_shape=tuple(input_tensor["shape"]),
        input_channels=tuple(input_tensor["channels"]),
        output_name=output_tensor["name"],
        output_dtype=output_tensor["dtype"],
        output_layout=output_tensor["layout"],
        output_shape=tuple(output_tensor["shape"]),
        source_crop_whole_picture=field_policy["source_crop_whole_picture"],
        plane_schema=plane["schema"],
        plane_word_count=plane["word_count"],
        plane_header_word_count=plane["header_word_count"],
        plane_flags_word=plane["flags_word"],
        plane_current_valid_flag=plane["current_valid_flag"],
        plane_current_slot_mask_word=plane["current_slot_mask_word"],
        plane_frame_offset=plane["frame_offset"],
        plane_analysis_generation_offset=plane["analysis_generation_offset"],
        plane_observation_timestamp_offset=plane["observation_timestamp_offset"],
        plane_source_extent_offset=plane["source_extent_offset"],
        plane_field_extent_offset=plane["field_extent_offset"],
        plane_content_offset=plane["content_offset"],
        plane_identity_reserved_word=plane["identity_reserved_word"],
        plane_history_reset_mask_word=plane["history_reset_mask_word"],
        plane_warmup_word=plane["warmup_word"],
        plane_reserved_offset=plane["reserved_offset"],
        plane_reserved_word_count=plane["reserved_word_count"],
        plane_adaptive_offset=plane["adaptive_offset"],
        plane_adaptive_word_count=plane["adaptive_word_count"],
        plane_adaptive_known_flags=plane["adaptive_known_flags"],
        plane_adaptive_presented_flag=plane["adaptive_presented_flag"],
        plane_smoothing_time_constant_ms=plane["smoothing_time_constant_ms"],
        plane_slew_source_pixels_per_second=plane["slew_source_pixels_per_second"],
        plane_max_tick_gap_ms=plane["max_tick_gap_ms"],
        plane_tag=plane["tag"],
        condition_param_schema=condition["schema"],
        condition_param_tag=condition["tag"],
        condition_param_word_count=condition["word_count"],
        condition_param_current_count_word=condition["current_count_word"],
        condition_param_current_kind_mask_word=condition["current_kind_mask_word"],
        condition_param_active_word=condition["active_word"],
        condition_param_fully_active_value=condition["fully_active_value"],
        condition_param_target_word=condition["target_word"],
    )


def _shader_implementation(contract: dict[str, Any]) -> ShaderImplementation:
    implementation = contract.get("shader_implementation")
    if (not isinstance(implementation, dict) or
            set(implementation) != SHADER_IMPLEMENTATION_KEYS):
        raise ValueError("depth-coordinate-v2 shader_implementation schema mismatch")
    if (implementation.get("source_closure_schema") != 2 or
            implementation.get("source_compile_flags") != 0x00008800 or
            implementation.get("source_macro_count") != 0):
        raise ValueError("depth-coordinate-v2 shader implementation policy is unsupported")
    entries = implementation.get("source_specs")
    if not isinstance(entries, list):
        raise ValueError("depth-coordinate-v2 shader source specs must be an ordered list")
    parsed: list[tuple[str, str, str]] = []
    for entry in entries:
        if (not isinstance(entry, dict) or
                set(entry) != {"source_file", "source_entrypoint", "source_target"}):
            raise ValueError("depth-coordinate-v2 shader source spec schema mismatch")
        values = tuple(entry[name] for name in (
            "source_file", "source_entrypoint", "source_target"))
        if any(not isinstance(value, str) or not value for value in values):
            raise ValueError("depth-coordinate-v2 shader source spec values must be strings")
        parsed.append(values)  # type: ignore[arg-type]
    if tuple(parsed) != SHADER_SOURCE_SPECS:
        raise ValueError("depth-coordinate-v2 shader source set is unsupported")
    digest = implementation.get("source_closure_sha256")
    if (not isinstance(digest, str) or len(digest) != 64 or
            any(character not in "0123456789abcdef" for character in digest)):
        raise ValueError("depth-coordinate-v2 shader source digest must be lowercase SHA-256")
    return ShaderImplementation(
        source_closure_schema=implementation["source_closure_schema"],
        source_compile_flags=implementation["source_compile_flags"],
        source_macro_count=implementation["source_macro_count"],
        source_specs=tuple(parsed),
        source_closure_sha256=digest,
    )


def _final_parallax_contract(contract: dict[str, Any]) -> FinalParallaxContract:
    value = contract.get("final_parallax")
    if value != EXPECTED_FINAL_PARALLAX:
        raise ValueError(
            "depth-coordinate-v2 final_parallax contract is unsupported")
    return FinalParallaxContract(
        schema=value["schema"],
        authority=value["authority"],
        publication_policy=value["publication_policy"],
        reuse_policy=value["reuse_policy"],
        invalid_policy=value["invalid_policy"],
        current_rgb_policy=value["current_rgb_policy"],
    )


def _model_calibrations(contract: dict[str, Any]) -> tuple[ModelCalibration, ...]:
    entries = contract.get("model_calibrations")
    if not isinstance(entries, list) or not entries:
        raise ValueError("depth-coordinate-v2 model_calibrations must be non-empty")
    result: list[ModelCalibration] = []
    calibration_ids: set[str] = set()
    model_names: set[str] = set()
    model_hashes: set[str] = set()
    for index, entry in enumerate(entries):
        prefix = f"depth-coordinate-v2 model_calibrations[{index}]"
        if not isinstance(entry, dict) or set(entry) != MODEL_CALIBRATION_KEYS:
            raise ValueError(f"{prefix} schema mismatch")
        preprocess = entry.get("preprocess")
        if not isinstance(preprocess, dict) or set(preprocess) != PREPROCESS_KEYS:
            raise ValueError(f"{prefix}.preprocess schema mismatch")
        string_fields = (
            "calibration_id", "depth_model", "depth_model_url", "onnx_sha256")
        if any(not isinstance(entry.get(name), str) or not entry[name]
               for name in string_fields):
            raise ValueError(f"{prefix} identity strings must be non-empty")
        if (len(entry["onnx_sha256"]) != 64 or
                any(character not in "0123456789abcdef" for character in entry["onnx_sha256"])):
            raise ValueError(f"{prefix}.onnx_sha256 must be lowercase SHA-256")
        scale = entry.get("raw_coordinate_scale")
        if (not isinstance(scale, (int, float)) or isinstance(scale, bool) or
                not math.isfinite(float(scale)) or float(scale) <= 0.0):
            raise ValueError(f"{prefix}.raw_coordinate_scale must be finite and positive")
        for name in ("profile", "dtype", "layout", "stage"):
            if not isinstance(preprocess.get(name), str) or not preprocess[name]:
                raise ValueError(f"{prefix}.preprocess.{name} must be a non-empty string")
        source_closure_sha256 = preprocess.get("source_closure_sha256")
        if (not isinstance(source_closure_sha256, str) or len(source_closure_sha256) != 64 or
                any(character not in "0123456789abcdef"
                    for character in source_closure_sha256)):
            raise ValueError(
                f"{prefix}.preprocess.source_closure_sha256 must be lowercase SHA-256")
        if (preprocess.get("source_closure_schema") != 2 or
                preprocess.get("source_file") != "rgb_to_nchw_near_identical_cs.hlsl" or
                preprocess.get("source_entrypoint") != "fused_domain_main" or
                preprocess.get("source_target") != "cs_5_0" or
                preprocess.get("source_compile_flags") != 0x00008800 or
                preprocess.get("source_macro_count") != 0):
            raise ValueError(f"{prefix}.preprocess shader source identity is unsupported")
        if preprocess.get("model_input_schema") != 1:
            raise ValueError(f"{prefix}.preprocess.model_input_schema must be one")
        if preprocess.get("dtype") != "float32-le" or preprocess.get("layout") != "NCHW":
            raise ValueError(f"{prefix}.preprocess tensor semantics are unsupported")
        channels = preprocess.get("channels")
        if channels != ["R", "G", "B"]:
            raise ValueError(f"{prefix}.preprocess.channels must be RGB")
        patch = preprocess.get("patch_multiple")
        maximum = preprocess.get("maximum_dimension")
        if (not isinstance(patch, int) or isinstance(patch, bool) or patch <= 0 or
                not isinstance(maximum, int) or isinstance(maximum, bool) or
                maximum < patch or maximum % patch):
            raise ValueError(f"{prefix}.preprocess spatial contract is invalid")
        shape_entries = entry.get("calibrated_input_shapes")
        if not isinstance(shape_entries, list) or not shape_entries:
            raise ValueError(f"{prefix}.calibrated_input_shapes must be non-empty")
        calibrated_shapes: list[tuple[int, int]] = []
        for shape in shape_entries:
            if (not isinstance(shape, dict) or set(shape) != {"width", "height"} or
                    not isinstance(shape.get("width"), int) or
                    isinstance(shape.get("width"), bool) or shape["width"] <= 0 or
                    not isinstance(shape.get("height"), int) or
                    isinstance(shape.get("height"), bool) or shape["height"] <= 0 or
                    shape["width"] > maximum or shape["height"] > maximum or
                    shape["width"] % patch or shape["height"] % patch):
                raise ValueError(f"{prefix}.calibrated_input_shapes is invalid")
            calibrated_shapes.append((shape["width"], shape["height"]))
        if len(set(calibrated_shapes)) != len(calibrated_shapes):
            raise ValueError(f"{prefix}.calibrated_input_shapes contains duplicates")
        vectors: dict[str, tuple[float, float, float]] = {}
        for name in ("imagenet_mean", "imagenet_std"):
            values = preprocess.get(name)
            if (not isinstance(values, list) or len(values) != 3 or
                    any(not isinstance(value, (int, float)) or isinstance(value, bool) or
                        not math.isfinite(float(value)) for value in values) or
                    (name == "imagenet_std" and any(float(value) <= 0.0 for value in values))):
                raise ValueError(f"{prefix}.preprocess.{name} is invalid")
            vectors[name] = tuple(float(value) for value in values)  # type: ignore[assignment]
        if (entry["calibration_id"] in calibration_ids or
                entry["depth_model"] in model_names or
                entry["onnx_sha256"] in model_hashes):
            raise ValueError(
                "depth-coordinate-v2 calibration ids, model names, and hashes must be unique")
        calibration_ids.add(entry["calibration_id"])
        model_names.add(entry["depth_model"])
        model_hashes.add(entry["onnx_sha256"])
        result.append(ModelCalibration(
            calibration_id=entry["calibration_id"],
            depth_model=entry["depth_model"],
            depth_model_url=entry["depth_model_url"],
            onnx_sha256=entry["onnx_sha256"],
            raw_coordinate_scale=float(scale),
            calibrated_input_shapes=tuple(calibrated_shapes),
            preprocess=ModelInputContract(
                profile=preprocess["profile"],
                source_closure_schema=preprocess["source_closure_schema"],
                source_file=preprocess["source_file"],
                source_entrypoint=preprocess["source_entrypoint"],
                source_target=preprocess["source_target"],
                source_compile_flags=preprocess["source_compile_flags"],
                source_macro_count=preprocess["source_macro_count"],
                source_closure_sha256=source_closure_sha256,
                model_input_schema=preprocess["model_input_schema"],
                dtype=preprocess["dtype"],
                layout=preprocess["layout"],
                channels=tuple(channels),
                patch_multiple=patch,
                maximum_dimension=maximum,
                imagenet_mean=vectors["imagenet_mean"],
                imagenet_std=vectors["imagenet_std"],
                stage=preprocess["stage"],
            ),
        ))
    return tuple(result)


def load_contract(path: Path = CONTRACT_PATH) -> dict[str, Any]:
    """Load the manifest and fail closed if its calibrated-default surface is malformed."""

    with path.open(encoding="utf-8") as stream:
        contract = json.load(stream)
    provenance = contract.get("capture_provenance") if isinstance(contract, dict) else None
    if (not isinstance(provenance, dict) or
            set(provenance) != {"schema", "manifest_key", "binding"} or
            not isinstance(provenance.get("schema"), int) or
            isinstance(provenance.get("schema"), bool) or provenance["schema"] < 1 or
            any(not isinstance(provenance.get(name), str) or not provenance[name]
                for name in ("manifest_key", "binding"))):
        raise ValueError("depth-coordinate-v2 capture_provenance schema mismatch")
    defaults = contract.get("calibrated_defaults") if isinstance(contract, dict) else None
    if not isinstance(defaults, dict) or set(defaults) != set(CALIBRATED_DEFAULT_NAMES):
        raise ValueError("depth-coordinate-v2 calibrated_defaults schema mismatch")
    for name in CALIBRATED_DEFAULT_NAMES:
        value = defaults[name]
        if (not isinstance(value, (int, float)) or isinstance(value, bool) or
                not math.isfinite(float(value))):
            raise ValueError(f"depth-coordinate-v2 default {name} must be finite")
        if name == "adaptive_policy_id":
            if type(value) is not int or value != 3:
                raise ValueError("adaptive_policy_id must be exactly integer three")
        elif name == "convergence_curve_default":
            if float(value) != 0.0:
                raise ValueError("convergence_curve_default must be exactly zero")
        elif float(value) <= 0.0:
            raise ValueError(f"depth-coordinate-v2 default {name} must be positive")
    if defaults["max_horizontal_slope"] >= 1.0:
        raise ValueError("max_horizontal_slope must be below one")
    majorant_share = _float32(defaults["vertical_majorant_share"])
    minorant_share = _float32(_float32(1.0) - majorant_share)
    if majorant_share <= 0.0 or minorant_share <= 0.0:
        raise ValueError(
            "vertical_majorant_share and its complement must remain positive in float32")
    _shader_implementation(contract)
    _final_parallax_contract(contract)
    _text_mask_contract(contract)
    _model_calibrations(contract)
    return contract


_CONTRACT = load_contract()
CONTRACT_CANONICAL_SHA256 = hashlib.sha256(json.dumps(
    _CONTRACT, sort_keys=True, separators=(",", ":"), ensure_ascii=True
).encode("ascii")).hexdigest()
CALIBRATED_DEFAULTS = CalibratedDefaults(
    **{name: (_CONTRACT["calibrated_defaults"][name] if name == "adaptive_policy_id"
              else float(_CONTRACT["calibrated_defaults"][name]))
       for name in CALIBRATED_DEFAULT_NAMES}
)
CONTRACT_SCHEMA = int(_CONTRACT["schema"])
CAPTURE_PROVENANCE_SCHEMA = int(_CONTRACT["capture_provenance"]["schema"])
CAPTURE_PROVENANCE_KEY = str(_CONTRACT["capture_provenance"]["manifest_key"])
CAPTURE_PROVENANCE_BINDING = str(_CONTRACT["capture_provenance"]["binding"])
SHADER_IMPLEMENTATION = _shader_implementation(_CONTRACT)
if _CONTRACT.get("selected_map") != EXPECTED_SELECTED_MAP:
    raise ValueError("depth-coordinate-v2 selected_map contract is unsupported")
SELECTED_MAP = dict(_CONTRACT["selected_map"])
FINAL_PARALLAX = _final_parallax_contract(_CONTRACT)
TEXT_MASK = _text_mask_contract(_CONTRACT)
MODEL_CALIBRATIONS = _model_calibrations(_CONTRACT)


def text_mask_field_cell_scale(field_width: int, field_height: int) -> int:
    """Return 1 for coarse fields, 2 for convex-2x live fields, or 0 if invalid."""

    coarse = any(
        (field_width, field_height) in calibration.calibrated_input_shapes
        for calibration in MODEL_CALIBRATIONS
    )
    if coarse:
        return 1
    live = any(
        shape.get("width") == field_width and shape.get("height") == field_height
        for shape in _CONTRACT["text_mask"]["field_policy"]["live_field_shapes"]
    )
    return 2 if live else 0


def text_mask_field_is_calibrated(field_width: int, field_height: int) -> bool:
    """Return whether text mask projection may target a coarse or Stage-2 live field."""

    return text_mask_field_cell_scale(field_width, field_height) != 0


def find_model_calibration(
        depth_model: str, depth_model_url: str, onnx_sha256: str) -> Optional[ModelCalibration]:
    """Return the one calibration bound to an exact model name, URL, and ONNX digest."""

    matches = [
        calibration for calibration in MODEL_CALIBRATIONS
        if calibration.depth_model == depth_model and
        calibration.depth_model_url == depth_model_url and
        calibration.onnx_sha256 == onnx_sha256
    ]
    if len(matches) > 1:
        raise ValueError("depth-coordinate-v2 model calibration identity is ambiguous")
    return matches[0] if matches else None


__all__ = [
    "CALIBRATED_DEFAULTS",
    "CALIBRATED_DEFAULT_NAMES",
    "CONTRACT_PATH",
    "CONTRACT_CANONICAL_SHA256",
    "CONTRACT_SCHEMA",
    "EXPECTED_TEXT_MASK",
    "CAPTURE_PROVENANCE_BINDING",
    "CAPTURE_PROVENANCE_KEY",
    "CAPTURE_PROVENANCE_SCHEMA",
    "CalibratedDefaults",
    "EXPECTED_FINAL_PARALLAX",
    "FINAL_PARALLAX",
    "FinalParallaxContract",
    "MODEL_CALIBRATIONS",
    "MODEL_CALIBRATION_KEYS",
    "ModelCalibration",
    "ModelInputContract",
    "PREPROCESS_KEYS",
    "SHADER_IMPLEMENTATION",
    "SHADER_IMPLEMENTATION_KEYS",
    "SHADER_SOURCE_SPECS",
    "ShaderImplementation",
    "TEXT_MASK",
    "TextMaskContract",
    "find_model_calibration",
    "load_contract",
    "text_mask_field_is_calibrated",
]
