#!/usr/bin/env python3
"""Generate native and HLSL declarations for the complete depth-coordinate-v2 contract."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import re
import struct
import sys
from pathlib import Path
from typing import Any

try:
    from . import generate_host_sbs_shader_manifest as shader_manifest_generator
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import generate_host_sbs_shader_manifest as shader_manifest_generator  # type: ignore


ROOT = Path(__file__).resolve().parents[2]
MANIFEST = (
    ROOT / "tools" / "sbsbench" / "contracts" /
    "depth-coordinate-v2-v1.json"
)
CPP_TARGET = ROOT / "src" / "generated" / "depth_coordinate_v2_contract.h"
HLSL_TARGET = (
    ROOT / "src_assets" / "windows" / "assets" / "shaders" / "directx" /
    "include" / "depth_coordinate_v2_contract.generated.hlsl"
)
SHADER_ROOT = HLSL_TARGET.parent.parent
# Lines of LIMITER_SERIAL_MAX_LINES cells or fewer keep the serial float recurrence. Longer
# lines are scanned in LIMITER_LINE_CHUNKS Q30 chunks, LIMITER_GROUP_LINES adjacent lines per
# group, so neighboring threads read and write neighboring texels.
LIMITER_SERIAL_MAX_LINES = 32
LIMITER_GROUP_LINES = 8
LIMITER_LINE_CHUNKS = 8
LIMITER_Q_FRACTION_BITS = 30
LIMITER_Q_SCALE = 1 << LIMITER_Q_FRACTION_BITS

EXPECTED_TOP_LEVEL_KEYS = {
    "schema", "vector_width", "calibrated_defaults", "constant_buffer", "frame_stats",
    "shadow_state", "model_calibrations", "capture_provenance", "shader_implementation",
    "text_mask", "final_parallax", "selected_map",
}


def _float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", float(value)))[0]


EXPECTED_FIELD_KEYS = {"index", "name", "type", "gpu_encoding", "initial"}
EXPECTED_LAYOUT_FIELD_KEYS = {"index", "name", "type"}
EXPECTED_DEFAULT_NAMES = (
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
EXPECTED_DEFAULT_KEYS = set(EXPECTED_DEFAULT_NAMES)
EXPECTED_MODEL_CALIBRATION_KEYS = {
    "calibration_id", "depth_model", "depth_model_url", "onnx_sha256",
    "raw_coordinate_scale", "calibrated_input_shapes", "preprocess",
}
EXPECTED_PREPROCESS_KEYS = {
    "profile", "source_closure_schema", "source_file", "source_entrypoint",
    "source_target", "source_compile_flags", "source_macro_count",
    "source_closure_sha256", "model_input_schema", "dtype", "layout", "channels",
    "patch_multiple", "maximum_dimension", "imagenet_mean", "imagenet_std", "stage",
}
EXPECTED_SHADER_IMPLEMENTATION_KEYS = {
    "source_closure_schema", "source_compile_flags", "source_macro_count", "source_specs",
    "source_closure_sha256",
}
EXPECTED_SHADER_SPEC_KEYS = {
    "source_file", "source_entrypoint", "source_target",
}
CANONICAL_SELECTED_MAP = {'schema': 2,
 'authority': 'authenticated-ordinary-base-inverse-v2',
 'base_inverse': 'at-most-11-step-contractive-fixed-point-on-ordinary-base-with-existing-roi-embedding',
 'sample_policy': 'one-native-bilinear-color-sample-at-authenticated-base-uv',
 'subtitle_policy': 'ordinary-renderers-have-no-subtitle-selector',
 'shared_map': 'separate-authenticated-same-draw-native-shared-pin-field-and-inverse-not-this-base-diagnostic',
 'invalid_subtitle_policy': 'preserve-authorized-base-with-subtitle-permission-disabled',
 'invalid_depth_policy': 'independent-flat-identity-renderer',
 'empty_policy': 'joined-new-empty-matte-zero-scp-inactive-immediate-base-no-added-frame-delay'}
CANONICAL_FINAL_PARALLAX = {'schema': 4,
 'authority': 'authenticated-subtitle-conditioned-r32f-diagnostic-only',
 'publication_policy': 'atomic-joined-publication-retains-independent-final-diagnostic',
 'reuse_policy': 'reuse-keeps-base-and-state-and-observes-the-text-of-every-submitted-frame',
 'invalid_policy': 'fail-closed-flat',
 'current_rgb_policy': 'bounded-matched-color-reuse-current-draw-can-only-revoke-matte'}
CANONICAL_TEXT_MASK = {'schema': 40,
 'logical_model': 'text_mask_small_modelopt_fp16',
 'asset_path': 'models/text_mask_small_mixed_fp16_fp32io.onnx',
 'artifact_onnx_sha256': '6229be182a5815e1d50225e23c9f69b9b8ae800e6aebd41280327a291831e1a7',
 'source_url': 'local-training://mask-own-20261129/claude-a19/step-12000',
 'source_onnx_sha256': 'd0fec2743c71fde9508c28926de4850cf0932761def71d45df9ca5adcb2e5b30',
 'conversion_tool': 'nvidia-modelopt',
 'conversion_version': '0.45.0',
 'conversion_recipe': 'nvidia-modelopt-autocast-fp16-keep-io-fp32-v1',
 'conversion_calibration_profile': 'apollo-text-mask-bands-960x160-v1',
 'engine_recipe': 'trt-strong-modelopt045-fp16-iofp32-tf32-fixed960x160-level5-v2',
 'preprocess_profile': 'apollo-text-mask-bottom-6x1-or-8x27h-stretched-area-mean-rgb-unit-v2',
 'source_crop': 'bottom-6:1-or-8/27-height-stretched',
 'input_tensor': {'name': 'band',
                  'dtype': 'float32',
                  'layout': 'NCHW',
                  'shape': [1, 3, 160, 960],
                  'channels': ['R', 'G', 'B']},
 'output_tensor': {'name': 'maps', 'dtype': 'float32', 'layout': 'NCHW', 'shape': [1, 11, 160, 960]},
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
                                        {'width': 868, 'height': 1960}],
                  'source_crop_aspect_width': 6,
                  'source_crop_aspect_height': 1,
                  'source_crop_min_height_numerator': 8,
                  'source_crop_min_height_denominator': 27},
 'condition_params': {'schema': 4,
                      'word_count': 6,
                      'current_count_word': 2,
                      'current_kind_mask_word': 3,
                      'active_word': 4,
                      'fully_active_value': 2,
                      'target_word': 5,
                      'tag': 877675347},
 'geometry_authority': 'text-mask-pixels-held-at-one-plane-with-ordinary-base',
 'ui_plane_policy': 'current-clearance-goal-first-visible-immediate-symmetric-source-time-exponential-native-slew-empty-reset-v3',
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

EXPECTED_CONSTANT_FIELD_NAMES = (
    "raw_coordinate_scale",
    "collapse_abs_epsilon",
    "coordinate_reserved0",
    "coordinate_reserved1",
    "requested_gain",
    "max_horizontal_slope",
    "direct_container_limit",
    "convergence_curve_default",
    "joint_plane_mode",
    "joint_plane_reserved0",
    "joint_plane_reserved1",
    "joint_plane_reserved2",
    "joint_observation_timestamp_low",
    "joint_observation_timestamp_high",
    "joint_observation_reserved0",
    "joint_observation_reserved1",
)
EXPECTED_FRAME_STAT_FIELD_NAMES = (
    "mean",
    "population_std",
    "minimum",
    "maximum",
    "valid_count",
    "texel_count",
    "valid",
    "reserved",
    "percentile_low", "percentile_high", "percentile_valid", "percentile_bin_width",
)
EXPECTED_SHADOW_STATE_FIELD_NAMES = (
    "center",
    "inverse_scale",
    "convergence_curve",
    "container_scale",
    "calibration_revision",
    "frame_valid",
    "control_reserved_0",
    "contract_tag_bits",
    "camera_center_integrity_bits",
    "renderer_authorization_bits",
    "joint_plane_mode_bits",
    "mapping_state_reserved_2",
    "gain_last_observation_low", "gain_last_observation_high",
    "gain_clock_armed", "gain_seed_count",
    "gain_target_zero", "gain_target_inverse_scale", "gain_target_nearest",
    "gain_display_limit",
    "gain_seed_first_low", "gain_seed_first_high",
    "gain_seed_last_low", "gain_seed_last_high",
    "gain_seed_mean_nearest", "gain_seed_mean_zero", "gain_reserved0", "gain_reserved1",
)
CONTRACT_TAG_SENTINEL = "contract_tag"
SHADER_MANIFEST = shader_manifest_generator.load_manifest()
PREPROCESS_SHADER_ROOT = shader_manifest_generator.SHADER_ROOT
PREPROCESS_SHADER_SPECS = shader_manifest_generator.group_specs(
    SHADER_MANIFEST, "preprocess")
PARALLAX_V2_SHADER_SPECS = shader_manifest_generator.group_specs(
    SHADER_MANIFEST, "parallax_v2_producer")
SHADER_COMPILE_FLAGS = SHADER_MANIFEST["shader_compile_flags"]
SOURCE_CLOSURE_SCHEMA = SHADER_MANIFEST["source_closure_schema"]
ALGORITHM_TAG_SHADER_DIGEST_SENTINEL = (
    "shader-source-closure-sha256-authenticated-separately-v1")

def _identifier(value: str) -> str:
    identifier = re.sub(r"[^a-zA-Z0-9_]", "_", value)
    if not identifier or identifier[0].isdigit():
        raise ValueError(f"cannot turn {value!r} into an identifier")
    return identifier


def _upper_identifier(value: str) -> str:
    return _identifier(value).upper()


shader_source_closure_sha256 = shader_manifest_generator.shader_source_closure_sha256


def validate_renderer_source_closure_pins(
        shader_root: Path = PREPROCESS_SHADER_ROOT) -> dict[str, str]:
    """Validate and expose the renderer projection from the named closure manifest."""

    shader_manifest_generator.validate_group_pins(SHADER_MANIFEST, shader_root)
    return {
        "parallax_v2_live_renderer_source_closure_sha256":
            shader_manifest_generator.closure_group(
                SHADER_MANIFEST, "parallax_v2_live_renderer")["source_closure_sha256"],
    }


def canonical_bytes(contract: dict[str, Any]) -> bytes:
    """Return the complete normalized manifest used for its full provenance digest."""

    return json.dumps(
        contract, sort_keys=True, separators=(",", ":"), ensure_ascii=True
    ).encode("ascii")


def contract_digest(contract: dict[str, Any]) -> str:
    return hashlib.sha256(canonical_bytes(contract)).hexdigest()


def contract_tag_semantic_bytes(contract: dict[str, Any]) -> bytes:
    """Canonical tag input without the independently authenticated shader-body digest.

    The generated HLSL is itself part of the shader source closure, so hashing the closure digest
    into the GPU tag would be self-referential.  Replace only that digest with a fixed domain
    sentinel.  All shader specs/compiler policy and every non-implementation contract semantic
    remain in the tag; the complete manifest digest plus shader closure digest authenticate the
    final source bodies without a circular fixed-point search.
    """

    tag_contract = dict(contract)
    implementation = dict(contract["shader_implementation"])
    implementation["source_closure_sha256"] = ALGORITHM_TAG_SHADER_DIGEST_SENTINEL
    tag_contract["shader_implementation"] = implementation
    return canonical_bytes(tag_contract)


def contract_tag_semantic_digest(contract: dict[str, Any]) -> str:
    return hashlib.sha256(contract_tag_semantic_bytes(contract)).hexdigest()


def tag_is_finite_normal(tag: int) -> bool:
    """Whether ``tag`` survives an exact uint-as-float-as-uint GPU round trip."""

    exponent = (tag >> 23) & 0xFF
    return 0 < exponent < 0xFF


def contract_tag(contract: dict[str, Any]) -> int:
    # One GPU word is available and transported through a float4 via asfloat/asuint. Reject
    # zero/subnormal and NaN/Inf encodings because drivers may flush or canonicalize those bits.
    digest = hashlib.sha256(contract_tag_semantic_bytes(contract)).digest()
    tag = int.from_bytes(digest[:4], "big")
    nonce = 0
    while not tag_is_finite_normal(tag):
        nonce += 1
        candidate = hashlib.sha256(
            digest + b"\0depth-coordinate-v2-tag\0" + nonce.to_bytes(4, "big")
        ).digest()
        tag = int.from_bytes(candidate[:4], "big")
    return tag


def validate_contract(
        contract: Any, *, verify_shader_source_closure: bool = True,
        verify_preprocess_source_closure: bool = True) -> dict[str, Any]:
    if not isinstance(contract, dict):
        raise ValueError("manifest root must be an object")
    if set(contract) != EXPECTED_TOP_LEVEL_KEYS:
        raise ValueError(
            "manifest keys must be exactly " + ", ".join(sorted(EXPECTED_TOP_LEVEL_KEYS)))
    schema = contract.get("schema")
    if not isinstance(schema, int) or isinstance(schema, bool) or schema < 1:
        raise ValueError("manifest schema must be a positive integer")
    if contract.get("vector_width") != 4:
        raise ValueError("depth-coordinate-v2 state vector width must be exactly four")

    provenance = contract.get("capture_provenance")
    if (not isinstance(provenance, dict) or
            set(provenance) != {"schema", "manifest_key", "binding"} or
            not isinstance(provenance.get("schema"), int) or
            isinstance(provenance.get("schema"), bool) or provenance["schema"] < 1 or
            any(not isinstance(provenance.get(name), str) or not provenance[name]
                for name in ("manifest_key", "binding"))):
        raise ValueError(
            "capture_provenance must contain a positive schema, manifest_key, and binding")

    if contract.get("text_mask") != CANONICAL_TEXT_MASK:
        raise ValueError(
            "text_mask must exactly match the authenticated text mask contract")
    for name in ("plane_state", "condition_params"):
        if any(type(value) is not int for value in contract["text_mask"][name].values()):
            raise ValueError(f"text_mask.{name} layout words must be exact integers")
    for name, expected in CANONICAL_TEXT_MASK["identity_policy"].items():
        if type(expected) is bool:
            if type(contract["text_mask"]["identity_policy"][name]) is not bool:
                raise ValueError("text_mask.identity_policy switches must be exact booleans")
            continue
        if type(expected) is not int:
            continue
        if type(contract["text_mask"]["identity_policy"][name]) is not int:
            raise ValueError("text_mask.identity_policy layout words must be exact integers")
    if contract.get("selected_map") != CANONICAL_SELECTED_MAP:
        raise ValueError("selected_map must exactly match the ordinary authenticated Base inverse")
    if contract.get("final_parallax") != CANONICAL_FINAL_PARALLAX:
        raise ValueError(
            "final_parallax must exactly match the authenticated direct-render contract")

    shader_implementation = contract.get("shader_implementation")
    if (not isinstance(shader_implementation, dict) or
            set(shader_implementation) != EXPECTED_SHADER_IMPLEMENTATION_KEYS):
        raise ValueError(
            "shader_implementation keys must be exactly " +
            ", ".join(sorted(EXPECTED_SHADER_IMPLEMENTATION_KEYS)))
    if (shader_implementation.get("source_closure_schema") != SOURCE_CLOSURE_SCHEMA or
            shader_implementation.get("source_compile_flags") != SHADER_COMPILE_FLAGS or
            shader_implementation.get("source_macro_count") != 0):
        raise ValueError("shader_implementation compiler/source identity is unsupported")
    source_specs = shader_implementation.get("source_specs")
    if not isinstance(source_specs, list):
        raise ValueError("shader_implementation.source_specs must be an ordered list")
    parsed_specs: list[tuple[str, str, str]] = []
    for index, spec in enumerate(source_specs):
        if not isinstance(spec, dict) or set(spec) != EXPECTED_SHADER_SPEC_KEYS:
            raise ValueError(
                f"shader_implementation.source_specs[{index}] has an unknown schema")
        values = tuple(spec[name] for name in (
            "source_file", "source_entrypoint", "source_target"))
        if any(not isinstance(value, str) or not value for value in values):
            raise ValueError(
                f"shader_implementation.source_specs[{index}] values must be non-empty strings")
        parsed_specs.append(values)  # type: ignore[arg-type]
    if tuple(parsed_specs) != PARALLAX_V2_SHADER_SPECS:
        raise ValueError("shader_implementation.source_specs is not the selected V2 shader set")
    shader_digest = shader_implementation.get("source_closure_sha256")
    if (not isinstance(shader_digest, str) or
            re.fullmatch(r"[0-9a-f]{64}", shader_digest) is None):
        raise ValueError("shader_implementation.source_closure_sha256 must be lowercase SHA-256")
    producer_closure_pin = shader_manifest_generator.closure_group(
        SHADER_MANIFEST, "parallax_v2_producer")["source_closure_sha256"]
    if verify_shader_source_closure and shader_digest != producer_closure_pin:
        raise ValueError(
            "shader_implementation.source_closure_sha256 is not the generated producer view")

    calibrated_defaults = contract.get("calibrated_defaults")
    if not isinstance(calibrated_defaults, dict) or set(calibrated_defaults) != EXPECTED_DEFAULT_KEYS:
        raise ValueError(
            "calibrated_defaults keys must be exactly " +
            ", ".join(sorted(EXPECTED_DEFAULT_KEYS)))
    for name, value in calibrated_defaults.items():
        if (not isinstance(value, (int, float)) or isinstance(value, bool) or
                not math.isfinite(float(value))):
            raise ValueError(f"calibrated default {name} must be finite")
        if name == "adaptive_policy_id":
            if type(value) is not int or value != 3:
                raise ValueError("adaptive_policy_id must be exactly integer 3")
        elif name == "convergence_curve_default":
            if float(value) != 0.0:
                raise ValueError("convergence_curve_default must be exactly zero")
        elif float(value) <= 0.0:
            raise ValueError(f"calibrated default {name} must be positive")
    if calibrated_defaults["max_horizontal_slope"] >= 1.0:
        raise ValueError("max_horizontal_slope must be below one")
    if (calibrated_defaults["host_percentile_bin_count"] != 256 or
            not 0.0 < calibrated_defaults["host_percentile_low"] <
            calibrated_defaults["host_percentile_high"] < 1.0):
        raise ValueError("Host percentile histogram bins or ranks are invalid")
    if calibrated_defaults["adaptive_max_tick_gap_ms"] != 250:
        raise ValueError("adaptive source-clock gap limit is invalid")
    for name in ("max_horizontal_slope", "max_vertical_shear"):
        scaled = float(calibrated_defaults[name]) * LIMITER_Q_SCALE
        if not scaled.is_integer() or scaled <= 0.0 or scaled > 0xFFFFFFFF:
            raise ValueError(f"{name} must have an exact unsigned Q30 numerator")
    limiter_q_limit = math.ceil(
        _float32(calibrated_defaults["direct_container_limit"]) * LIMITER_Q_SCALE)
    if limiter_q_limit <= 0 or 4 * limiter_q_limit > 0x7FFFFFFF:
        raise ValueError("direct_container_limit is unsafe for signed Q30 limiter arithmetic")
    majorant_share = _float32(calibrated_defaults["vertical_majorant_share"])
    minorant_share = _float32(_float32(1.0) - majorant_share)
    if majorant_share <= 0.0 or minorant_share <= 0.0:
        raise ValueError(
            "vertical_majorant_share and its complement must remain positive in float32")

    calibrations = contract.get("model_calibrations")
    if not isinstance(calibrations, list) or not calibrations:
        raise ValueError("model_calibrations must be a non-empty list")
    seen_ids: set[str] = set()
    seen_models: set[str] = set()
    seen_hashes: set[str] = set()
    for position, calibration in enumerate(calibrations):
        prefix = f"model_calibrations[{position}]"
        if not isinstance(calibration, dict) or set(calibration) != EXPECTED_MODEL_CALIBRATION_KEYS:
            raise ValueError(
                f"{prefix} keys must be exactly " +
                ", ".join(sorted(EXPECTED_MODEL_CALIBRATION_KEYS)))
        calibration_id = calibration.get("calibration_id")
        model = calibration.get("depth_model")
        url = calibration.get("depth_model_url")
        digest = calibration.get("onnx_sha256")
        if not isinstance(calibration_id, str) or not calibration_id:
            raise ValueError(f"{prefix}.calibration_id must be a non-empty string")
        if (not isinstance(model, str) or not model or _identifier(model) != model):
            raise ValueError(f"{prefix}.depth_model must be an identifier")
        if not isinstance(url, str) or not url.startswith("https://"):
            raise ValueError(f"{prefix}.depth_model_url must be an HTTPS URL")
        if not isinstance(digest, str) or re.fullmatch(r"[0-9a-f]{64}", digest) is None:
            raise ValueError(f"{prefix}.onnx_sha256 must be lowercase SHA-256")
        scale = calibration.get("raw_coordinate_scale")
        if (not isinstance(scale, (int, float)) or isinstance(scale, bool) or
                not math.isfinite(float(scale)) or float(scale) <= 0.0):
            raise ValueError(f"{prefix}.raw_coordinate_scale must be finite and positive")
        if calibration_id in seen_ids or model in seen_models or digest in seen_hashes:
            raise ValueError("model calibration ids, model names, and ONNX hashes must be unique")
        seen_ids.add(calibration_id)
        seen_models.add(model)
        seen_hashes.add(digest)

        preprocess = calibration.get("preprocess")
        if not isinstance(preprocess, dict) or set(preprocess) != EXPECTED_PREPROCESS_KEYS:
            raise ValueError(
                f"{prefix}.preprocess keys must be exactly " +
                ", ".join(sorted(EXPECTED_PREPROCESS_KEYS)))
        for name in ("profile", "stage"):
            if not isinstance(preprocess.get(name), str) or not preprocess[name]:
                raise ValueError(f"{prefix}.preprocess.{name} must be a non-empty string")
        source_closure_sha256 = preprocess.get("source_closure_sha256")
        if (not isinstance(source_closure_sha256, str) or
                re.fullmatch(r"[0-9a-f]{64}", source_closure_sha256) is None):
            raise ValueError(
                f"{prefix}.preprocess.source_closure_sha256 must be lowercase SHA-256")
        expected_source_identity = {
            "source_closure_schema": SOURCE_CLOSURE_SCHEMA,
            "source_file": PREPROCESS_SHADER_SPECS[0][0],
            "source_entrypoint": PREPROCESS_SHADER_SPECS[0][1],
            "source_target": PREPROCESS_SHADER_SPECS[0][2],
            "source_compile_flags": SHADER_COMPILE_FLAGS,
            "source_macro_count": 0,
        }
        if any(preprocess.get(name) != value
               for name, value in expected_source_identity.items()):
            raise ValueError(
                f"{prefix}.preprocess shader source identity is unsupported")
        preprocess_closure_pin = shader_manifest_generator.closure_group(
            SHADER_MANIFEST, "preprocess")["source_closure_sha256"]
        if (verify_preprocess_source_closure and
                source_closure_sha256 != preprocess_closure_pin):
            raise ValueError(
                f"{prefix}.preprocess.source_closure_sha256 is not the generated preprocess view")
        if (preprocess.get("model_input_schema") != 1 or
                preprocess.get("dtype") != "float32-le" or
                preprocess.get("layout") != "NCHW" or
                preprocess.get("channels") != ["R", "G", "B"]):
            raise ValueError(f"{prefix}.preprocess has unsupported model-input semantics")
        patch = preprocess.get("patch_multiple")
        maximum = preprocess.get("maximum_dimension")
        if (not isinstance(patch, int) or isinstance(patch, bool) or patch <= 0 or
                not isinstance(maximum, int) or isinstance(maximum, bool) or
                maximum < patch or maximum % patch):
            raise ValueError(
                f"{prefix}.preprocess dimensions need a positive patch multiple and aligned max")
        shapes = calibration.get("calibrated_input_shapes")
        if not isinstance(shapes, list) or not shapes:
            raise ValueError(f"{prefix}.calibrated_input_shapes must be non-empty")
        seen_shapes: set[tuple[int, int]] = set()
        for shape_index, shape in enumerate(shapes):
            if (not isinstance(shape, dict) or set(shape) != {"width", "height"} or
                    not isinstance(shape.get("width"), int) or
                    isinstance(shape.get("width"), bool) or shape["width"] <= 0 or
                    not isinstance(shape.get("height"), int) or
                    isinstance(shape.get("height"), bool) or shape["height"] <= 0 or
                    shape["width"] > maximum or shape["height"] > maximum or
                    shape["width"] % patch or shape["height"] % patch):
                raise ValueError(
                    f"{prefix}.calibrated_input_shapes[{shape_index}] violates preprocessing")
            dimensions = (shape["width"], shape["height"])
            if dimensions in seen_shapes:
                raise ValueError(f"{prefix}.calibrated_input_shapes contains a duplicate")
            seen_shapes.add(dimensions)
        for name in ("imagenet_mean", "imagenet_std"):
            values = preprocess.get(name)
            if (not isinstance(values, list) or len(values) != 3 or
                    any(not isinstance(value, (int, float)) or isinstance(value, bool) or
                        not math.isfinite(float(value)) for value in values) or
                    (name == "imagenet_std" and any(float(value) <= 0.0 for value in values))):
                raise ValueError(f"{prefix}.preprocess.{name} must contain three finite values")

    def validate_float_layout(
            name: str, fields: Any, expected_names: tuple[str, ...]) -> None:
        if not isinstance(fields, list) or not fields:
            raise ValueError(f"{name} fields must be a non-empty list")
        if len(fields) % contract["vector_width"]:
            raise ValueError(f"{name} field count must contain complete float4 vectors")
        if any(not isinstance(field, dict) or set(field) != EXPECTED_LAYOUT_FIELD_KEYS
               for field in fields):
            raise ValueError(
                f"every {name} field must contain exactly " +
                ", ".join(sorted(EXPECTED_LAYOUT_FIELD_KEYS)))
        if [field["index"] for field in fields] != list(range(len(fields))):
            raise ValueError(f"{name} fields must be ordered by contiguous index")
        names = [field["name"] for field in fields]
        if any(not isinstance(value, str) or not value or _identifier(value) != value
               for value in names):
            raise ValueError(f"{name} field names must be C/HLSL identifiers")
        if len(set(names)) != len(names):
            raise ValueError(f"{name} field names must be unique")
        if tuple(names) != expected_names:
            raise ValueError(
                f"{name} physical field order must be exactly " +
                ", ".join(expected_names))
        expected_types = (["float32"] * 8 + ["uint32"] * 8
                          if name == "constant_buffer" else ["float32"] * len(fields))
        if [field["type"] for field in fields] != expected_types:
            raise ValueError(f"{name} has an invalid ordered field type layout")

    constant_buffer = contract.get("constant_buffer")
    if (not isinstance(constant_buffer, dict) or
            set(constant_buffer) != {"name", "register", "fields"}):
        raise ValueError("constant_buffer must contain exactly name, register, and fields")
    if (_identifier(str(constant_buffer.get("name", ""))) != constant_buffer.get("name") or
            not re.fullmatch(r"b[0-9]+", str(constant_buffer.get("register", "")))):
        raise ValueError("constant_buffer requires an identifier name and bN register")
    validate_float_layout(
        "constant_buffer", constant_buffer.get("fields"), EXPECTED_CONSTANT_FIELD_NAMES)

    frame_stats = contract.get("frame_stats")
    if (not isinstance(frame_stats, dict) or set(frame_stats) != {"source", "fields"} or
            not isinstance(frame_stats.get("source"), str) or not frame_stats["source"]):
        raise ValueError("frame_stats must contain a non-empty source and fields")
    validate_float_layout(
        "frame_stats", frame_stats.get("fields"), EXPECTED_FRAME_STAT_FIELD_NAMES)

    shadow_state = contract.get("shadow_state")
    if (not isinstance(shadow_state, dict) or
            set(shadow_state) != {"source", "capture", "fields"}):
        raise ValueError("shadow_state must contain exactly source, capture, and fields")
    for key in ("source", "capture"):
        if not isinstance(shadow_state.get(key), str) or not shadow_state[key]:
            raise ValueError(f"shadow_state {key} must be a non-empty string")
    fields = shadow_state.get("fields")
    if not isinstance(fields, list) or not fields:
        raise ValueError("manifest fields must be a non-empty list")
    if len(fields) % contract["vector_width"]:
        raise ValueError("manifest field count must contain complete float4 vectors")
    if any(not isinstance(field, dict) or set(field) != EXPECTED_FIELD_KEYS
           for field in fields):
        raise ValueError(
            "every field must contain exactly " + ", ".join(sorted(EXPECTED_FIELD_KEYS)))
    indices = [field["index"] for field in fields]
    if indices != list(range(len(fields))):
        raise ValueError("manifest fields must be ordered by contiguous index")
    names = [field["name"] for field in fields]
    if any(not isinstance(name, str) or not name or _identifier(name) != name
           for name in names):
        raise ValueError("field names must be non-empty C/HLSL identifiers")
    if len(set(names)) != len(names):
        raise ValueError("field names must be unique")
    if tuple(names) != EXPECTED_SHADOW_STATE_FIELD_NAMES:
        raise ValueError(
            "shadow_state physical field order must be exactly " +
            ", ".join(EXPECTED_SHADOW_STATE_FIELD_NAMES))

    tag_fields = []
    for field in fields:
        field_type = field["type"]
        encoding = field["gpu_encoding"]
        initial = field["initial"]
        if field_type == "float32":
            if encoding != "float":
                raise ValueError(f"float32 field {field['name']} must use float encoding")
            if (not isinstance(initial, (int, float)) or isinstance(initial, bool) or
                    not math.isfinite(float(initial))):
                raise ValueError(f"float32 field {field['name']} needs a finite initial value")
        elif field_type == "uint32":
            if encoding != "uint_bits":
                raise ValueError(f"uint32 field {field['name']} must use uint_bits encoding")
            if initial == CONTRACT_TAG_SENTINEL:
                tag_fields.append(field)
            elif (not isinstance(initial, int) or isinstance(initial, bool) or
                  not 0 <= initial <= 0xFFFFFFFF):
                raise ValueError(f"uint32 field {field['name']} needs a uint32 initial value")
        else:
            raise ValueError(f"unsupported field type for {field['name']}: {field_type!r}")
    if (len(tag_fields) != 1 or tag_fields[0]["name"] != "contract_tag_bits" or
            tag_fields[0]["index"] !=
            EXPECTED_SHADOW_STATE_FIELD_NAMES.index("contract_tag_bits")):
        raise ValueError(
            "contract_tag_bits must be the sole uint32 contract tag sentinel at its "
            "authenticated physical index")
    contract_tag(contract)
    return contract


def load_contract(
        path: Path = MANIFEST, *, verify_shader_source_closure: bool = True,
        verify_preprocess_source_closure: bool = True) -> dict[str, Any]:
    with path.open(encoding="utf-8") as stream:
        return validate_contract(
            json.load(stream),
            verify_shader_source_closure=verify_shader_source_closure,
            verify_preprocess_source_closure=verify_preprocess_source_closure,
        )


def _float_literal(value: float | int) -> str:
    numeric = float(value)
    if numeric.is_integer():
        return f"{int(numeric)}.0f"
    return f"{numeric:.9g}f"


def _initial_word_cpp(field: dict[str, Any], tag: int) -> str:
    initial = field["initial"]
    if initial == CONTRACT_TAG_SENTINEL:
        return "contract_tag"
    if field["type"] == "uint32":
        return f"{int(initial)}u"
    return f"std::bit_cast<std::uint32_t>({_float_literal(initial)})"


def render_cpp(contract: dict[str, Any]) -> str:
    fields = contract["shadow_state"]["fields"]
    defaults = contract["calibrated_defaults"]
    constants = contract["constant_buffer"]["fields"]
    frame_stats = contract["frame_stats"]["fields"]
    tag = contract_tag(contract)
    digest = contract_digest(contract)
    tag_semantic_digest = contract_tag_semantic_digest(contract)
    calibrations = contract["model_calibrations"]
    text_mask = contract["text_mask"]
    final_parallax = contract["final_parallax"]
    text_mask_input = text_mask["input_tensor"]
    text_mask_output = text_mask["output_tensor"]
    field_policy = text_mask["field_policy"]
    plane_state = text_mask["plane_state"]
    condition_params = text_mask["condition_params"]
    calibrated_shapes = [
        (calibration["calibration_id"], shape["width"], shape["height"])
        for calibration in calibrations
        for shape in calibration["calibrated_input_shapes"]
    ]
    live_field_shapes = [
        (shape["width"], shape["height"])
        for shape in field_policy["live_field_shapes"]
    ]
    lines = [
        "// Generated by tools/sbsbench/generate_depth_coordinate_v2_contract.py.",
        "// Edit tools/sbsbench/contracts/depth-coordinate-v2-v1.json instead.",
        "#pragma once",
        "",
        "#include \"host_sbs_shader_manifest.h\"",
        "",
        "#include <array>",
        "#include <bit>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "#include <type_traits>",
        "",
        "namespace models::depth_coordinate_v2 {",
        f"  inline constexpr std::uint32_t contract_schema = {contract['schema']}u;",
        f"  inline constexpr std::uint32_t contract_tag = 0x{tag:08X}u;",
        f'  inline constexpr std::string_view contract_canonical_sha256 = "{digest}";',
        f'  inline constexpr std::string_view contract_tag_semantic_sha256 = "{tag_semantic_digest}";',
        f'  inline constexpr std::string_view shadow_state_source = "{contract["shadow_state"]["source"]}";',
        f'  inline constexpr std::string_view shadow_state_capture = "{contract["shadow_state"]["capture"]}";',
        f'  inline constexpr std::string_view frame_stats_source = "{contract["frame_stats"]["source"]}";',
        f'  inline constexpr std::string_view constant_buffer_name = "{contract["constant_buffer"]["name"]}";',
        f'  inline constexpr std::string_view constant_buffer_register = "{contract["constant_buffer"]["register"]}";',
        f"  inline constexpr std::uint32_t capture_provenance_schema = "
        f"{contract['capture_provenance']['schema']}u;",
        f"  inline constexpr std::string_view capture_provenance_manifest_key = "
        f"{json.dumps(contract['capture_provenance']['manifest_key'])};",
        f"  inline constexpr std::string_view capture_provenance_binding = "
        f"{json.dumps(contract['capture_provenance']['binding'])};",
        f"  inline constexpr std::uint32_t final_parallax_contract_schema = "
        f"{final_parallax['schema']}u;",
        f"  inline constexpr std::string_view final_parallax_authority = "
        f"{json.dumps(final_parallax['authority'])};",
        f"  inline constexpr std::string_view final_parallax_publication_policy = "
        f"{json.dumps(final_parallax['publication_policy'])};",
        f"  inline constexpr std::string_view final_parallax_reuse_policy = "
        f"{json.dumps(final_parallax['reuse_policy'])};",
        f"  inline constexpr std::string_view final_parallax_invalid_policy = "
        f"{json.dumps(final_parallax['invalid_policy'])};",
        f"  inline constexpr std::string_view final_parallax_current_rgb_policy = "
        f"{json.dumps(final_parallax['current_rgb_policy'])};",
        f"  inline constexpr std::string_view selected_map_contract_json = {json.dumps(json.dumps(contract['selected_map'], separators=(',', ':')))};",
        f"  inline constexpr std::string_view subtitle_geometry_authority = "
        f"{json.dumps(text_mask['geometry_authority'])};",
        f"  inline constexpr std::string_view subtitle_ui_plane_policy = {json.dumps(text_mask['ui_plane_policy'])};",
        f"  inline constexpr std::uint32_t text_mask_contract_schema = "
        f"{text_mask['schema']}u;",
        f"  inline constexpr std::uint32_t text_identity_schema = {text_mask['identity_policy']['schema']}u;",
        f"  inline constexpr std::uint32_t text_identity_recipe = {text_mask['identity_policy']['recipe']}u;",
        f"  inline constexpr std::uint32_t text_identity_tag = {text_mask['identity_policy']['tag']}u;",
        f"  inline constexpr std::uint32_t text_identity_word_count = {text_mask['identity_policy']['word_count']}u;",
        f"  inline constexpr std::uint32_t text_identity_matte_valid_word = {text_mask['identity_policy']['matte_valid_word']}u;",
        f"  inline constexpr std::uint32_t text_identity_reserved_offset = {text_mask['identity_policy']['reserved_offset']}u;",
        f"  inline constexpr std::uint32_t text_identity_reserved_word_count = {text_mask['identity_policy']['reserved_word_count']}u;",
        f"  inline constexpr std::uint32_t text_band_max_extent = {text_mask['identity_policy']['band_max_extent']}u;",
        f"  inline constexpr std::string_view text_mask_model_name = "
        f"{json.dumps(text_mask['logical_model'])};",
        f"  inline constexpr std::string_view text_mask_asset_path = "
        f"{json.dumps(text_mask['asset_path'])};",
        f"  inline constexpr std::string_view text_mask_artifact_onnx_sha256 = "
        f"{json.dumps(text_mask['artifact_onnx_sha256'])};",
        f"  inline constexpr std::string_view text_mask_source_url = "
        f"{json.dumps(text_mask['source_url'])};",
        f"  inline constexpr std::string_view text_mask_source_onnx_sha256 = "
        f"{json.dumps(text_mask['source_onnx_sha256'])};",
        f"  inline constexpr std::string_view text_mask_conversion_tool = "
        f"{json.dumps(text_mask['conversion_tool'])};",
        f"  inline constexpr std::string_view text_mask_conversion_version = "
        f"{json.dumps(text_mask['conversion_version'])};",
        f"  inline constexpr std::string_view text_mask_conversion_recipe = "
        f"{json.dumps(text_mask['conversion_recipe'])};",
        f"  inline constexpr std::string_view text_mask_conversion_calibration_profile = "
        f"{json.dumps(text_mask['conversion_calibration_profile'])};",
        f"  inline constexpr std::string_view text_mask_engine_recipe = "
        f"{json.dumps(text_mask['engine_recipe'])};",
        f"  inline constexpr std::string_view text_mask_preprocess_profile = "
        f"{json.dumps(text_mask['preprocess_profile'])};",
        f"  inline constexpr std::string_view text_mask_source_crop = "
        f"{json.dumps(text_mask['source_crop'])};",
        f"  inline constexpr std::string_view text_mask_input_name = "
        f"{json.dumps(text_mask_input['name'])};",
        f"  inline constexpr std::string_view text_mask_input_dtype = "
        f"{json.dumps(text_mask_input['dtype'])};",
        f"  inline constexpr std::string_view text_mask_input_layout = "
        f"{json.dumps(text_mask_input['layout'])};",
        f"  inline constexpr std::uint32_t text_mask_input_n = {text_mask_input['shape'][0]}u;",
        f"  inline constexpr std::uint32_t text_mask_input_c = {text_mask_input['shape'][1]}u;",
        f"  inline constexpr std::uint32_t text_mask_input_height = {text_mask_input['shape'][2]}u;",
        f"  inline constexpr std::uint32_t text_mask_input_width = {text_mask_input['shape'][3]}u;",
        "  inline constexpr std::array<std::string_view, 3> text_mask_input_channels {{" +
        ", ".join(json.dumps(value) for value in text_mask_input["channels"]) + "}};",
        f"  inline constexpr std::string_view text_mask_output_name = "
        f"{json.dumps(text_mask_output['name'])};",
        f"  inline constexpr std::string_view text_mask_output_dtype = "
        f"{json.dumps(text_mask_output['dtype'])};",
        f"  inline constexpr std::string_view text_mask_output_layout = "
        f"{json.dumps(text_mask_output['layout'])};",
        f"  inline constexpr std::uint32_t text_mask_output_n = {text_mask_output['shape'][0]}u;",
        f"  inline constexpr std::uint32_t text_mask_output_c = {text_mask_output['shape'][1]}u;",
        f"  inline constexpr std::uint32_t text_mask_output_height = {text_mask_output['shape'][2]}u;",
        f"  inline constexpr std::uint32_t text_mask_output_width = {text_mask_output['shape'][3]}u;",
        f"  inline constexpr std::uint32_t text_mask_crop_aspect_width = "
        f"{field_policy['source_crop_aspect_width']}u;",
        f"  inline constexpr std::uint32_t text_mask_crop_aspect_height = "
        f"{field_policy['source_crop_aspect_height']}u;",
        f"  inline constexpr std::uint32_t text_mask_crop_min_height_numerator = "
        f"{field_policy['source_crop_min_height_numerator']}u;",
        f"  inline constexpr std::uint32_t text_mask_crop_min_height_denominator = "
        f"{field_policy['source_crop_min_height_denominator']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_state_schema = {plane_state['schema']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_state_word_count = {plane_state['word_count']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_header_word_count = {plane_state['header_word_count']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_flags_word = {plane_state['flags_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_current_valid_flag = {plane_state['current_valid_flag']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_current_slot_mask_word = {plane_state['current_slot_mask_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_frame_offset = {plane_state['frame_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_analysis_generation_offset = {plane_state['analysis_generation_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_observation_timestamp_offset = {plane_state['observation_timestamp_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_source_extent_offset = {plane_state['source_extent_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_field_extent_offset = {plane_state['field_extent_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_content_offset = {plane_state['content_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_identity_reserved_word = {plane_state['identity_reserved_word']}u;",
        "  // Legacy reset-mask name: current-core probability cues block neighbor fallback only.",
        f"  inline constexpr std::uint32_t subtitle_plane_history_reset_mask_word = {plane_state['history_reset_mask_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_warmup_word = {plane_state['warmup_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_reserved_offset = {plane_state['reserved_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_reserved_word_count = {plane_state['reserved_word_count']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_adaptive_offset = {plane_state['adaptive_offset']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_adaptive_word_count = {plane_state['adaptive_word_count']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_adaptive_known_flags = {plane_state['adaptive_known_flags']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_adaptive_presented_flag = {plane_state['adaptive_presented_flag']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_smoothing_time_constant_ms = {plane_state['smoothing_time_constant_ms']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_slew_source_pixels_per_second = {plane_state['slew_source_pixels_per_second']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_max_tick_gap_ms = {plane_state['max_tick_gap_ms']}u;",
        f"  inline constexpr std::uint32_t subtitle_plane_state_tag = 0x{plane_state['tag']:08X}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_schema = "
        f"{condition_params['schema']}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_tag = "
        f"0x{condition_params['tag']:08X}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_word_count = "
        f"{condition_params['word_count']}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_current_count_word = {condition_params['current_count_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_current_kind_mask_word = {condition_params['current_kind_mask_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_active_word = {condition_params['active_word']}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_fully_active_value = {condition_params['fully_active_value']}u;",
        f"  inline constexpr std::uint32_t subtitle_condition_param_target_word = {condition_params['target_word']}u;",
        '  static_assert(subtitle_plane_state_schema == 4u && subtitle_plane_state_tag == 0x34504955u);',
        '  static_assert(subtitle_plane_state_word_count == 40u && subtitle_plane_header_word_count == 24u);',
        '  static_assert(subtitle_plane_reserved_offset + subtitle_plane_reserved_word_count == subtitle_plane_adaptive_offset);',
        '  static_assert(subtitle_plane_adaptive_offset == subtitle_plane_header_word_count);',
        '  static_assert(subtitle_plane_state_word_count == subtitle_plane_adaptive_offset + subtitle_plane_adaptive_word_count);',
        '  static_assert(subtitle_condition_param_schema == 4u && subtitle_condition_param_word_count == 6u);',
        '  static_assert(subtitle_condition_param_target_word + 1u == subtitle_condition_param_word_count);',
        '  static_assert(text_identity_reserved_offset == 24u && text_identity_reserved_word_count == 8u);',
        "  static_assert(text_mask_input_n == 1u && text_mask_input_c == 3u);",
        "  static_assert(text_mask_output_n == 1u && text_mask_output_c == 11u);",
        "  static_assert(subtitle_condition_param_word_count == 6u);",
        "  inline constexpr std::uint32_t shader_source_closure_schema =",
        "    host_sbs_shader_cache::source_closure_schema;",
        "  inline constexpr std::uint32_t shader_source_compile_flags =",
        "    host_sbs_shader_cache::shader_compile_flags;",
        "  inline constexpr std::uint32_t shader_source_macro_count =",
        "    host_sbs_shader_cache::source_macro_count;",
        "  inline constexpr std::string_view shader_source_closure_sha256 =",
        "    host_sbs_shader_cache::parallax_v2_producer_source_closure_sha256;",
        "",
        "  using shader_source_spec_t = host_sbs_shader_cache::shader_spec;",
        "  inline constexpr auto &shader_source_specs =",
        "    host_sbs_shader_cache::parallax_v2_producer_specs;",
        "",
    ]
    lines.extend(
        (f"  inline constexpr std::uint32_t {_identifier(name)} = {defaults[name]}u;"
         if name == "adaptive_policy_id" else
         f"  inline constexpr float {_identifier(name)} = {_float_literal(defaults[name])};")
        for name in EXPECTED_DEFAULT_NAMES
    )
    lines.extend([
        f"  inline constexpr std::uint32_t limiter_serial_max_lines = {LIMITER_SERIAL_MAX_LINES}u;",
        f"  inline constexpr std::uint32_t limiter_group_lines = {LIMITER_GROUP_LINES}u;",
        f"  inline constexpr std::uint32_t limiter_line_chunks = {LIMITER_LINE_CHUNKS}u;",
        f"  inline constexpr std::uint32_t limiter_q_fraction_bits = "
        f"{LIMITER_Q_FRACTION_BITS}u;",
        f"  inline constexpr std::uint32_t limiter_q_scale = {LIMITER_Q_SCALE}u;",
        f"  inline constexpr std::int32_t limiter_container_q_limit = "
        f"{math.ceil(_float32(defaults['direct_container_limit']) * LIMITER_Q_SCALE)};",
        f"  inline constexpr std::uint32_t limiter_horizontal_step_q_numerator = "
        f"{int(float(defaults['max_horizontal_slope']) * LIMITER_Q_SCALE)}u;",
        f"  inline constexpr std::uint32_t limiter_vertical_step_q_numerator = "
        f"{int(float(defaults['max_vertical_shear']) * LIMITER_Q_SCALE)}u;",
        "  inline constexpr std::string_view direct_parallax_decode_expression = "
        f'"(encoded * 2 - 1) * {json.dumps(float(defaults["direct_container_limit"]))}";',
        "  static_assert(convergence_curve_default == 0.0f);",
        "  static_assert(max_horizontal_slope > 0.0f && max_horizontal_slope < 1.0f);",
        "  static_assert(max_vertical_shear > 0.0f);",
        "  static_assert(vertical_majorant_share > 0.0f && vertical_majorant_share < 1.0f);",
        "",
        "  struct model_preprocess_contract_t {",
        "    std::string_view profile;",
        "    std::uint32_t source_closure_schema;",
        "    std::string_view source_file;",
        "    std::string_view source_entrypoint;",
        "    std::string_view source_target;",
        "    std::uint32_t source_compile_flags;",
        "    std::uint32_t source_macro_count;",
        "    std::string_view source_closure_sha256;",
        "    std::uint32_t model_input_schema;",
        "    std::string_view dtype;",
        "    std::string_view layout;",
        "    std::array<std::string_view, 3> channels;",
        "    std::uint32_t patch_multiple;",
        "    std::uint32_t maximum_dimension;",
        "    std::array<float, 3> imagenet_mean;",
        "    std::array<float, 3> imagenet_std;",
        "    std::string_view stage;",
        "  };",
        "",
        "  struct model_calibration_t {",
        "    std::string_view calibration_id;",
        "    std::string_view depth_model;",
        "    std::string_view depth_model_url;",
        "    std::string_view onnx_sha256;",
        "    float raw_coordinate_scale;",
        "    model_preprocess_contract_t preprocess;",
        "  };",
        "",
        "  struct model_calibrated_shape_t {",
        "    std::string_view calibration_id;",
        "    std::uint32_t width;",
        "    std::uint32_t height;",
        "  };",
        "",
        f"  inline constexpr std::array<model_calibration_t, {len(calibrations)}> "
        "model_calibrations {{",
    ])
    for calibration in calibrations:
        preprocess = calibration["preprocess"]
        means = ", ".join(_float_literal(value) for value in preprocess["imagenet_mean"])
        stds = ", ".join(_float_literal(value) for value in preprocess["imagenet_std"])
        channels = ", ".join(json.dumps(value) for value in preprocess["channels"])
        lines.extend([
            "    {",
            f"      {json.dumps(calibration['calibration_id'])},",
            f"      {json.dumps(calibration['depth_model'])},",
            f"      {json.dumps(calibration['depth_model_url'])},",
            f"      {json.dumps(calibration['onnx_sha256'])},",
            f"      {_float_literal(calibration['raw_coordinate_scale'])},",
            "      {",
            f"        {json.dumps(preprocess['profile'])},",
            f"        {preprocess['source_closure_schema']}u,",
            f"        {json.dumps(preprocess['source_file'])},",
            f"        {json.dumps(preprocess['source_entrypoint'])},",
            f"        {json.dumps(preprocess['source_target'])},",
            f"        {preprocess['source_compile_flags']}u,",
            f"        {preprocess['source_macro_count']}u,",
            f"        {json.dumps(preprocess['source_closure_sha256'])},",
            f"        {preprocess['model_input_schema']}u,",
            f"        {json.dumps(preprocess['dtype'])},",
            f"        {json.dumps(preprocess['layout'])},",
            f"        {{{{{channels}}}}},",
            f"        {preprocess['patch_multiple']}u,",
            f"        {preprocess['maximum_dimension']}u,",
            f"        {{{{{means}}}}},",
            f"        {{{{{stds}}}}},",
            f"        {json.dumps(preprocess['stage'])},",
            "      },",
            "    },",
        ])
    lines.extend([
        "  }};",
        "",
        f"  inline constexpr std::array<model_calibrated_shape_t, {len(calibrated_shapes)}> "
        "model_calibrated_shapes {{",
    ])
    lines.extend(
        f"    {{{json.dumps(calibration_id)}, {width}u, {height}u}},"
        for calibration_id, width, height in calibrated_shapes
    )
    lines.extend([
        "  }};",
        "",
        f"  inline constexpr std::array<std::array<std::uint32_t, 2>, "
        f"{len(live_field_shapes)}> text_mask_live_field_shapes {{{{",
    ])
    lines.extend(
        f"    {{{{{width}u, {height}u}}}},"
        for width, height in live_field_shapes
    )
    lines.extend([
        "  }};",
        "",
        "  constexpr std::uint32_t text_mask_field_cell_scale(",
        "    const std::uint32_t width,",
        "    const std::uint32_t height",
        "  ) {",
        "    for (const auto &shape : model_calibrated_shapes) {",
        "      if (shape.width == width && shape.height == height) {",
        "        return 1u;",
        "      }",
        "    }",
        "    for (const auto &shape : text_mask_live_field_shapes) {",
        "      if (shape[0] == width && shape[1] == height) {",
        "        return 2u;",
        "      }",
        "    }",
        "    return 0u;",
        "  }",
        "",
        "  constexpr bool text_mask_field_is_calibrated(",
        "    const std::uint32_t width,",
        "    const std::uint32_t height",
        "  ) {",
        "    return text_mask_field_cell_scale(width, height) != 0u;",
        "  }",
        "",
        "  constexpr std::uint64_t text_mask_ceil_div(",
        "    const std::uint64_t numerator,",
        "    const std::uint64_t denominator",
        "  ) {",
        "    return denominator == 0u ? 0u :",
        "      numerator / denominator + (numerator % denominator != 0u);",
        "  }",
        "",
        "  constexpr bool model_calibration_supports_shape(",
        "    const model_calibration_t &calibration,",
        "    const std::uint32_t width,",
        "    const std::uint32_t height",
        "  ) {",
        "    for (const auto &shape : model_calibrated_shapes) {",
        "      if (shape.calibration_id == calibration.calibration_id &&",
        "          shape.width == width && shape.height == height) {",
        "        return true;",
        "      }",
        "    }",
        "    return false;",
        "  }",
        "",
        "  enum class constant_word_e : std::size_t {",
    ])
    lines.extend(
        f"    {_identifier(field['name'])} = {field['index']}u," for field in constants
    )
    lines.extend([
        f"    count = {len(constants)}u,",
        "  };",
        "",
        "  constexpr std::size_t constant_index(const constant_word_e word) {",
        "    return static_cast<std::size_t>(word);",
        "  }",
        "",
        "  inline constexpr std::size_t constant_float_count =",
        "    constant_index(constant_word_e::count);",
        "  inline constexpr std::size_t constant_vector_count = constant_float_count / 4u;",
        "  inline constexpr std::array<const char *, constant_float_count> "
        "constant_field_names {{",
    ])
    lines.extend(f'    "{field["name"]}",' for field in constants)
    lines.extend([
        "  }};",
        "",
        "  struct alignas(16) constants_t {",
    ])
    lines.extend(
        f"    {'float' if field['type'] == 'float32' else 'std::uint32_t'} "
        f"{_identifier(field['name'])} {{}};" for field in constants)
    lines.extend([
        "  };",
        "",
        "  static_assert(std::is_standard_layout_v<constants_t>);",
        "  static_assert(std::is_trivially_copyable_v<constants_t>);",
        "  static_assert(alignof(constants_t) == 16u);",
        "  static_assert(sizeof(constants_t) == constant_float_count * sizeof(float));",
        "  static_assert(sizeof(constants_t) % 16u == 0u);",
    ])
    lines.extend(
        f"  static_assert(offsetof(constants_t, {_identifier(field['name'])}) == "
        f"constant_index(constant_word_e::{_identifier(field['name'])}) * sizeof(float));"
        for field in constants
    )
    lines.extend([
        "",
        "  enum class frame_stat_word_e : std::size_t {",
    ])
    lines.extend(
        f"    {_identifier(field['name'])} = {field['index']}u," for field in frame_stats
    )
    lines.extend([
        f"    count = {len(frame_stats)}u,",
        "  };",
        "",
        "  constexpr std::size_t frame_stat_index(const frame_stat_word_e word) {",
        "    return static_cast<std::size_t>(word);",
        "  }",
        "",
    ])
    lines.extend(
        f"  inline constexpr std::size_t frame_stat_{_identifier(field['name'])} = "
        f"frame_stat_index(frame_stat_word_e::{_identifier(field['name'])});"
        for field in frame_stats
    )
    lines.extend([
        "",
        "  inline constexpr std::size_t frame_stats_float_count =",
        "    frame_stat_index(frame_stat_word_e::count);",
        "  inline constexpr std::size_t frame_stats_vector_count =",
        "    frame_stats_float_count / 4u;",
        "  inline constexpr std::array<const char *, frame_stats_float_count> "
        "frame_stat_names {{",
    ])
    lines.extend(f'    "{field["name"]}",' for field in frame_stats)
    lines.extend([
        "  }};",
        "",
        "  enum class state_gpu_encoding_e {",
        "    float_value,",
        "    uint_bits,",
        "  };",
        "",
        "  enum class state_word_e : std::size_t {",
    ])
    lines.extend(
        f"    {_identifier(field['name'])} = {field['index']}u," for field in fields
    )
    lines.extend([
        f"    count = {len(fields)}u,",
        "  };",
        "",
        "  constexpr std::size_t state_index(const state_word_e word) {",
        "    return static_cast<std::size_t>(word);",
        "  }",
        "",
    ])
    lines.extend(
        f"  inline constexpr std::size_t {_identifier(field['name'])} = "
        f"state_index(state_word_e::{_identifier(field['name'])});"
        for field in fields
    )
    lines.extend([
        "",
        "  inline constexpr std::size_t state_float_count =",
        "    state_index(state_word_e::count);",
        f"  inline constexpr std::size_t state_vector_width = {contract['vector_width']}u;",
        "  inline constexpr std::size_t state_vector_count =",
        "    state_float_count / state_vector_width;",
        "  using state_words_t = std::array<std::uint32_t, state_float_count>;",
        "",
        "  struct state_field_descriptor_t {",
        "    state_word_e word;",
        "    std::string_view name;",
        "    std::string_view json_type;",
        "    state_gpu_encoding_e gpu_encoding;",
        "    std::uint32_t initial_word;",
        "  };",
        "",
        f"  inline constexpr std::array<state_field_descriptor_t, {len(fields)}> "
        "state_fields {{",
    ])
    for field in fields:
        encoding = "float_value" if field["gpu_encoding"] == "float" else "uint_bits"
        lines.append(
            "    {state_word_e::%s, \"%s\", \"%s\", state_gpu_encoding_e::%s, %s},"
            % (
                _identifier(field["name"]),
                field["name"],
                field["type"],
                encoding,
                _initial_word_cpp(field, tag),
            )
        )
    lines.extend([
        "  }};",
        "",
        "  inline constexpr std::array<const char *, state_float_count> "
        "state_field_names {{",
    ])
    lines.extend(f'    "{field["name"]}",' for field in fields)
    lines.extend([
        "  }};",
        "",
        "  inline constexpr state_words_t state_initial_words {{",
    ])
    lines.extend(f"    {_initial_word_cpp(field, tag)}," for field in fields)
    lines.extend([
        "  }};",
        "",
        "  constexpr bool state_field_layout_matches_indices() {",
        "    for (std::size_t position = 0; position < state_fields.size(); ++position) {",
        "      if (state_index(state_fields[position].word) != position) {",
        "        return false;",
        "      }",
        "    }",
        "    return true;",
        "  }",
        "",
        "  constexpr bool state_word_is_uint_bits(const state_word_e word) {",
        "    return state_fields[state_index(word)].gpu_encoding ==",
        "      state_gpu_encoding_e::uint_bits;",
        "  }",
        "",
        "  constexpr bool contract_tag_is_finite_normal(const std::uint32_t value) {",
        "    const auto exponent = (value >> 23u) & 0xffu;",
        "    return exponent > 0u && exponent < 0xffu;",
        "  }",
        "",
        "  static_assert(frame_stats_float_count % 4u == 0u);",
        "  static_assert(state_float_count % state_vector_width == 0u);",
        "  static_assert(state_field_layout_matches_indices());",
        "  static_assert(contract_tag != 0u);",
        "  static_assert(contract_tag_is_finite_normal(contract_tag));",
        "  static_assert(state_initial_words[state_index(state_word_e::contract_tag_bits)] ==",
        "                contract_tag);",
        "}  // namespace models::depth_coordinate_v2",
        "",
    ])
    return "\n".join(lines)


def render_hlsl(contract: dict[str, Any]) -> str:
    fields = contract["shadow_state"]["fields"]
    constant_buffer = contract["constant_buffer"]
    constants = constant_buffer["fields"]
    frame_stats = contract["frame_stats"]["fields"]
    defaults = contract["calibrated_defaults"]
    text_mask = contract["text_mask"]
    text_mask_input = text_mask["input_tensor"]
    text_mask_output = text_mask["output_tensor"]
    field_policy = text_mask["field_policy"]
    plane_state = text_mask["plane_state"]
    condition_params = text_mask["condition_params"]
    calibrated_shapes = [
        (shape["width"], shape["height"])
        for calibration in contract["model_calibrations"]
        for shape in calibration["calibrated_input_shapes"]
    ]
    live_field_shapes = [
        (shape["width"], shape["height"])
        for shape in field_policy["live_field_shapes"]
    ]
    calibrated_max_dimension = max(
        max(width, height) for width, height in calibrated_shapes
    )
    limiter_container_q_limit = math.ceil(
        _float32(defaults["direct_container_limit"]) * LIMITER_Q_SCALE)
    limiter_horizontal_step_q_numerator = int(
        float(defaults["max_horizontal_slope"]) * LIMITER_Q_SCALE)
    limiter_vertical_step_q_numerator = int(
        float(defaults["max_vertical_shear"]) * LIMITER_Q_SCALE)
    shape_macros = [
        macro
        for index, (width, height) in enumerate(calibrated_shapes)
        for macro in (
            f"#define V2_MODEL_CALIBRATED_SHAPE_WIDTH_{index} {width}u",
            f"#define V2_MODEL_CALIBRATED_SHAPE_HEIGHT_{index} {height}u",
        )
    ]
    live_field_shape_macros = [
        macro
        for index, (width, height) in enumerate(live_field_shapes)
        for macro in (
            f"#define V2_SUBTITLE_LIVE_FIELD_WIDTH_{index} {width}u",
            f"#define V2_SUBTITLE_LIVE_FIELD_HEIGHT_{index} {height}u",
        )
    ]
    coarse_shape_predicate = " ||\n           ".join(
        [
            f"(field_width == V2_MODEL_CALIBRATED_SHAPE_WIDTH_{index} && "
            f"field_height == V2_MODEL_CALIBRATED_SHAPE_HEIGHT_{index})"
            for index in range(len(calibrated_shapes))
        ]
    )
    live_shape_predicate = " ||\n           ".join(
        [
            f"(field_width == V2_SUBTITLE_LIVE_FIELD_WIDTH_{index} && "
            f"field_height == V2_SUBTITLE_LIVE_FIELD_HEIGHT_{index})"
            for index in range(len(live_field_shapes))
        ]
    )
    tag = contract_tag(contract)
    components = ("x", "y", "z", "w")
    lines = [
        "// Generated by tools/sbsbench/generate_depth_coordinate_v2_contract.py.",
        "// Edit tools/sbsbench/contracts/depth-coordinate-v2-v1.json instead.",
        "#ifndef DEPTH_COORDINATE_V2_CONTRACT_GENERATED_HLSL",
        "#define DEPTH_COORDINATE_V2_CONTRACT_GENERATED_HLSL",
        "",
        f"#define V2_CONTRACT_SCHEMA {contract['schema']}u",
        f"#define V2_CONTRACT_TAG 0x{tag:08X}u",
        f"#define V2_SHADOW_STATE_WORD_COUNT {len(fields)}u",
        f"#define V2_SHADOW_STATE_VECTOR_COUNT {len(fields) // contract['vector_width']}u",
        f"#define V2_TEXT_IDENTITY_SCHEMA {text_mask['identity_policy']['schema']}u",
        f"#define V2_TEXT_IDENTITY_RECIPE {text_mask['identity_policy']['recipe']}u",
        f"#define V2_TEXT_IDENTITY_TAG 0x{text_mask['identity_policy']['tag']:08X}u",
        f"#define V2_TEXT_IDENTITY_WORD_COUNT {text_mask['identity_policy']['word_count']}u",
        f"#define V2_TEXT_IDENTITY_MATTE_VALID_WORD {text_mask['identity_policy']['matte_valid_word']}u",
        f"#define V2_TEXT_IDENTITY_RESERVED_OFFSET {text_mask['identity_policy']['reserved_offset']}u",
        f"#define V2_TEXT_BAND_RGB_DISTANCE {_float_literal(text_mask['identity_policy']['band_rgb_distance'])}",
        f"#define V2_TEXT_BAND_MAX_EXTENT {text_mask['identity_policy']['band_max_extent']}u",
        f"#define V2_TEXT_MASK_INPUT_N {text_mask_input['shape'][0]}u",
        f"#define V2_TEXT_MASK_INPUT_C {text_mask_input['shape'][1]}u",
        f"#define V2_TEXT_MASK_INPUT_HEIGHT {text_mask_input['shape'][2]}u",
        f"#define V2_TEXT_MASK_INPUT_WIDTH {text_mask_input['shape'][3]}u",
        f"#define V2_TEXT_MASK_OUTPUT_HEIGHT {text_mask_output['shape'][2]}u",
        f"#define V2_TEXT_MASK_OUTPUT_WIDTH {text_mask_output['shape'][3]}u",
        f"#define V2_MODEL_CALIBRATED_SHAPE_COUNT {len(calibrated_shapes)}u",
        f"#define V2_MODEL_CALIBRATED_MAX_DIMENSION {calibrated_max_dimension}u",
        f"#define V2_LIMITER_SERIAL_MAX_LINES {LIMITER_SERIAL_MAX_LINES}u",
        f"#define V2_LIMITER_GROUP_LINES {LIMITER_GROUP_LINES}u",
        f"#define V2_LIMITER_LINE_CHUNKS {LIMITER_LINE_CHUNKS}u",
        f"#define V2_LIMITER_Q_FRACTION_BITS {LIMITER_Q_FRACTION_BITS}u",
        f"#define V2_LIMITER_Q_SCALE {LIMITER_Q_SCALE}.0f",
        f"#define V2_LIMITER_CONTAINER_Q_LIMIT {limiter_container_q_limit}",
        f"#define V2_LIMITER_HORIZONTAL_STEP_Q_NUMERATOR "
        f"{limiter_horizontal_step_q_numerator}u",
        f"#define V2_LIMITER_VERTICAL_STEP_Q_NUMERATOR "
        f"{limiter_vertical_step_q_numerator}u",
        *shape_macros,
        *live_field_shape_macros,
        f"#define V2_TEXT_MASK_CROP_ASPECT_WIDTH "
        f"{field_policy['source_crop_aspect_width']}u",
        f"#define V2_TEXT_MASK_CROP_ASPECT_HEIGHT "
        f"{field_policy['source_crop_aspect_height']}u",
        f"#define V2_TEXT_MASK_CROP_MIN_HEIGHT_NUMERATOR "
        f"{field_policy['source_crop_min_height_numerator']}u",
        f"#define V2_TEXT_MASK_CROP_MIN_HEIGHT_DENOMINATOR "
        f"{field_policy['source_crop_min_height_denominator']}u",
        f"#define V2_SUBTITLE_PLANE_STATE_SCHEMA {plane_state['schema']}u",
        f"#define V2_SUBTITLE_PLANE_STATE_WORD_COUNT {plane_state['word_count']}u",
        f"#define V2_SUBTITLE_PLANE_HEADER_WORD_COUNT {plane_state['header_word_count']}u",
        f"#define V2_SUBTITLE_PLANE_FLAGS_WORD {plane_state['flags_word']}u",
        f"#define V2_SUBTITLE_PLANE_CURRENT_VALID_FLAG {plane_state['current_valid_flag']}u",
        f"#define V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD {plane_state['current_slot_mask_word']}u",
        f"#define V2_SUBTITLE_PLANE_FRAME_OFFSET {plane_state['frame_offset']}u",
        f"#define V2_SUBTITLE_PLANE_ANALYSIS_GENERATION_OFFSET {plane_state['analysis_generation_offset']}u",
        f"#define V2_SUBTITLE_PLANE_OBSERVATION_TIMESTAMP_OFFSET {plane_state['observation_timestamp_offset']}u",
        f"#define V2_SUBTITLE_PLANE_SOURCE_EXTENT_OFFSET {plane_state['source_extent_offset']}u",
        f"#define V2_SUBTITLE_PLANE_FIELD_EXTENT_OFFSET {plane_state['field_extent_offset']}u",
        f"#define V2_SUBTITLE_PLANE_CONTENT_OFFSET {plane_state['content_offset']}u",
        f"#define V2_SUBTITLE_PLANE_IDENTITY_RESERVED_WORD {plane_state['identity_reserved_word']}u",
        f"#define V2_SUBTITLE_PLANE_ADAPTIVE_OFFSET {plane_state['adaptive_offset']}u",
        f"#define V2_SUBTITLE_PLANE_ADAPTIVE_WORD_COUNT {plane_state['adaptive_word_count']}u",
        f"#define V2_SUBTITLE_PLANE_ADAPTIVE_KNOWN_FLAGS {plane_state['adaptive_known_flags']}u",
        f"#define V2_SUBTITLE_PLANE_ADAPTIVE_PRESENTED_FLAG {plane_state['adaptive_presented_flag']}u",
        f"#define V2_SUBTITLE_PLANE_SMOOTHING_TIME_CONSTANT_MS {plane_state['smoothing_time_constant_ms']}u",
        f"#define V2_SUBTITLE_PLANE_SLEW_SOURCE_PIXELS_PER_SECOND {plane_state['slew_source_pixels_per_second']}u",
        f"#define V2_SUBTITLE_PLANE_MAX_TICK_GAP_MS {plane_state['max_tick_gap_ms']}u",
        f"#define V2_SUBTITLE_PLANE_STATE_TAG 0x{plane_state['tag']:08X}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_SCHEMA {condition_params['schema']}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_TAG 0x{condition_params['tag']:08X}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_WORD_COUNT {condition_params['word_count']}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_CURRENT_COUNT_WORD {condition_params['current_count_word']}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_CURRENT_KIND_MASK_WORD {condition_params['current_kind_mask_word']}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_ACTIVE_WORD {condition_params['active_word']}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_FULLY_ACTIVE_VALUE {condition_params['fully_active_value']}u",
        f"#define V2_SUBTITLE_CONDITION_PARAM_TARGET_WORD {condition_params['target_word']}u",
        f"#define V2_DIRECT_CONTAINER_LIMIT "
        f"{_float_literal(defaults['direct_container_limit'])}",
        f"#define V2_MAX_VERTICAL_SHEAR "
        f"{_float_literal(defaults['max_vertical_shear'])}",
        f"#define V2_VERTICAL_MAJORANT_SHARE "
        f"{_float_literal(defaults['vertical_majorant_share'])}",
        # The live pixel shader authenticates the published convergence curve against this
        # compile-time contract value. It must never read the producer constant buffer, which is
        # not bound at the warp draw's pixel stage.
        f"#define V2_CONVERGENCE_CURVE_DEFAULT "
        f"{_float_literal(defaults['convergence_curve_default'])}",
        f"#define V2_ADAPTIVE_POLICY_ID {defaults['adaptive_policy_id']}u",
        *[item for name in EXPECTED_DEFAULT_NAMES if name != "adaptive_policy_id" and name.startswith(("adaptive_", "host_percentile_"))
          for item in (
              f"#define V2_{name.upper()} {_float_literal(defaults[name])}",
              f"static const float v2_{name} = V2_{name.upper()};")],
        "static const float v2_max_vertical_shear = V2_MAX_VERTICAL_SHEAR;",
        "static const float v2_vertical_majorant_share = V2_VERTICAL_MAJORANT_SHARE;",
        "",
        "uint V2TextMaskFieldCellScale(uint field_width, uint field_height) {",
        f"    if ({coarse_shape_predicate}) return 1u;",
        f"    if ({live_shape_predicate}) return 2u;",
        "    return 0u;",
        "}",
        "",
        "bool V2TextMaskFieldIsCalibrated(uint field_width, uint field_height) {",
        "    return V2TextMaskFieldCellScale(field_width, field_height) != 0u;",
        "}",
        "",
        "// The strip's rows that follow from the picture's width alone: ceil(width * 1/6), without",
        "// uint64 arithmetic. Zero when they cannot be represented.",
        "uint V2TextMaskWidthRows(uint source_width) {",
        "    uint crop_quotient = source_width / V2_TEXT_MASK_CROP_ASPECT_WIDTH;",
        "    uint crop_remainder = source_width % V2_TEXT_MASK_CROP_ASPECT_WIDTH;",
        "    if (crop_quotient > 0xffffffffu / V2_TEXT_MASK_CROP_ASPECT_HEIGHT ||",
        "        crop_remainder > 0xffffffffu / V2_TEXT_MASK_CROP_ASPECT_HEIGHT) return 0u;",
        "    return crop_quotient * V2_TEXT_MASK_CROP_ASPECT_HEIGHT +",
        "        (crop_remainder * V2_TEXT_MASK_CROP_ASPECT_HEIGHT +",
        "         V2_TEXT_MASK_CROP_ASPECT_WIDTH - 1u) / V2_TEXT_MASK_CROP_ASPECT_WIDTH;",
        "}",
        "",
        "// Resolve the authenticated bottom crop without uint64 arithmetic: as many rows as one",
        "// sixth of the width, and at least 8/27 of the height, the share a 16:9 picture has.",
        "bool V2TextMaskComputeCrop(",
        "    uint source_width, uint source_height, out uint crop_top, out uint crop_height) {",
        "    crop_top = 0u;",
        "    crop_height = 0u;",
        "    if (source_width == 0u || source_height == 0u) return false;",
        "    uint width_rows = V2TextMaskWidthRows(source_width);",
        "    uint height_quotient = source_height / V2_TEXT_MASK_CROP_MIN_HEIGHT_DENOMINATOR;",
        "    uint height_remainder = source_height % V2_TEXT_MASK_CROP_MIN_HEIGHT_DENOMINATOR;",
        "    if (width_rows == 0u ||",
        "        height_quotient > 0xffffffffu / V2_TEXT_MASK_CROP_MIN_HEIGHT_NUMERATOR) return false;",
        "    uint height_rows = height_quotient * V2_TEXT_MASK_CROP_MIN_HEIGHT_NUMERATOR +",
        "        (height_remainder * V2_TEXT_MASK_CROP_MIN_HEIGHT_NUMERATOR +",
        "         V2_TEXT_MASK_CROP_MIN_HEIGHT_DENOMINATOR - 1u) / V2_TEXT_MASK_CROP_MIN_HEIGHT_DENOMINATOR;",
        "    crop_height = min(source_height, max(width_rows, height_rows));",
        "    crop_top = source_height - crop_height;",
        "    return crop_height != 0u;",
        "}",
        "",
        f"cbuffer {constant_buffer['name']} : register({constant_buffer['register']}) {{",
    ]
    lines.extend(
        f"    {'float' if field['type'] == 'float32' else 'uint'} v2_{field['name']};"
        for field in constants)
    lines.extend([
        "};",
        "",
        f"#define V2_CONSTANT_WORD_COUNT {len(constants)}u",
        f"#define V2_CONSTANT_VECTOR_COUNT {len(constants) // contract['vector_width']}u",
        f"#define V2_FRAME_STATS_WORD_COUNT {len(frame_stats)}u",
        f"#define V2_FRAME_STATS_VECTOR_COUNT "
        f"{len(frame_stats) // contract['vector_width']}u",
        "",
    ])
    for field in frame_stats:
        upper = _upper_identifier(field["name"])
        vector = int(field["index"]) // contract["vector_width"]
        component = components[int(field["index"]) % contract["vector_width"]]
        lines.extend([
            f"#define V2_FRAME_STATS_WORD_{upper} {field['index']}u",
            f"#define V2_FRAME_STATS_VECTOR_{upper} {vector}u",
            f"#define V2_FRAME_STATS_{upper}(value) ((value).{component})",
        ])
    lines.extend([
        "",
    ])
    for field in fields:
        upper = _upper_identifier(field["name"])
        vector = int(field["index"]) // contract["vector_width"]
        component = components[int(field["index"]) % contract["vector_width"]]
        lines.extend([
            f"#define V2_STATE_WORD_{upper} {field['index']}u",
            f"#define V2_STATE_VECTOR_{upper} {vector}u",
            f"#define V2_STATE_{upper}(value) ((value).{component})",
        ])
    lines.extend(["", "#endif", ""])
    return "\n".join(lines)


def _write_or_check(path: Path, expected: str, check: bool) -> bool:
    if check:
        try:
            actual = path.read_text(encoding="utf-8")
        except OSError:
            print(f"missing generated contract: {path}", file=sys.stderr)
            return False
        if actual != expected:
            print(f"stale generated contract: {path}", file=sys.stderr)
            return False
        return True
    shader_manifest_generator._write_utf8_if_changed(path, expected)
    return True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--check",
        action="store_true",
        help="fail if committed generated files differ from the manifest",
    )
    parser.add_argument(
        "--refresh-shader-identity",
        action="store_true",
        help=("regenerate the non-circular HLSL tag, refresh the independent complete "
              "shader closure digest in the manifest, then regenerate both language contracts"),
    )
    parser.add_argument("--manifest", type=Path, default=MANIFEST, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.check and args.refresh_shader_identity:
        parser.error("--check and --refresh-shader-identity are mutually exclusive")
    if args.refresh_shader_identity:
        # First discard any hand-edited shader projection. The named closure manifest owns every
        # ordered root and checked-in pin; the DVC JSON stores only its generated projection. Do not
        # validate the old pins yet: this is the command used precisely after a shader edit makes
        # one or more of them stale.
        shader_manifest = shader_manifest_generator.load_manifest()
        # Calibration binds the preprocess closure into the GPU tag. Its source graph is
        # independent of the generated tag, so refresh it before projecting the contract.
        preprocess = shader_manifest_generator.closure_group(shader_manifest, "preprocess")
        preprocess["source_closure_sha256"] = shader_source_closure_sha256(
            PREPROCESS_SHADER_ROOT,
            shader_manifest_generator.group_specs(shader_manifest, "preprocess"),
            shader_compile_flags=shader_manifest["shader_compile_flags"],
        )
        try:
            projected = shader_manifest_generator.render_dvc_manifest(
                shader_manifest, args.manifest.read_text(encoding="utf-8")
            )
        except OSError as exc:
            raise RuntimeError(
                f"could not read the DVC manifest for shader projection: {exc}"
            ) from exc
        shader_manifest_generator._write_utf8_if_changed(args.manifest, projected)
        contract = load_contract(
            args.manifest,
            verify_shader_source_closure=False,
            verify_preprocess_source_closure=False,
        )
        # The GPU tag deliberately excludes only the shader-body digest, so this first HLSL
        # generation is final. Refresh the checked-in closure pins against that exact generated
        # include; the manifest generator then reprojects producer/preprocess identity into DVC.
        first_hlsl = render_hlsl(contract)
        _write_or_check(HLSL_TARGET, first_hlsl, False)
        if not shader_manifest_generator.generate(False, True):
            raise RuntimeError("could not refresh the named Host SBS shader closures")
        # generate() rewrites the closure manifest in this same process. Refresh the mutable
        # module view before validating its DVC projection; otherwise a real shader edit compares
        # the new JSON pin against the pre-refresh in-memory pin and incorrectly requires a second
        # invocation to converge.
        SHADER_MANIFEST.clear()
        SHADER_MANIFEST.update(shader_manifest_generator.load_manifest())
        if args.manifest != shader_manifest_generator.DVC_MANIFEST:
            refreshed_manifest = shader_manifest_generator.load_manifest()
            refreshed_projection = shader_manifest_generator.render_dvc_manifest(
                refreshed_manifest, args.manifest.read_text(encoding="utf-8")
            )
            shader_manifest_generator._write_utf8_if_changed(args.manifest, refreshed_projection)
        contract = load_contract(args.manifest)
        second_hlsl = render_hlsl(contract)
        if second_hlsl != first_hlsl:
            raise RuntimeError("shader identity refresh is not idempotent")
    else:
        contract = load_contract(args.manifest)
    valid = _write_or_check(CPP_TARGET, render_cpp(contract), args.check)
    valid &= _write_or_check(HLSL_TARGET, render_hlsl(contract), args.check)
    try:
        validate_renderer_source_closure_pins()
    except ValueError as exc:
        print(f"stale: {exc}", file=sys.stderr)
        valid = False
    return 0 if valid else 1


if __name__ == "__main__":
    raise SystemExit(main())
