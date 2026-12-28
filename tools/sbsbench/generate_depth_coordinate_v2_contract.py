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

EXPECTED_TOP_LEVEL_KEYS = {
    "schema", "capture_provenance", "text_mask", "final_parallax", "shader_implementation",
    "field_limits", "model_calibrations", "v2_state", "selected_map",
}
# What the passes and the renderer keep to; both languages read them from the generated files.
FIELD_LIMIT_NAMES = (
    "shift_limit",
    "seen_slope",
    "covered_slope",
    "vertical_shift_cells",
    "row_step_cells",
    "setting_total_maximum",
    "setting_behind_maximum",
    "window_multiplier_maximum",
)
EXPECTED_MODEL_CALIBRATION_KEYS = {
    "calibration_id", "depth_model", "depth_model_url", "onnx_sha256",
    "calibrated_input_shapes", "preprocess",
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
CANONICAL_SELECTED_MAP = {
    "schema": 3,
    "authority": "authenticated-eye-fields-inverse-v3",
    "base_inverse": "exact-cell-by-cell-search-in-the-output-row-then-one-row-lookup",
    "sample_policy": "one-native-bilinear-color-sample-at-the-scene-place-or-at-the-letter-place",
    "subtitle_policy": "letters-are-the-frames-own-pixels-moved-flat-over-the-finished-scene",
    "shared_map": "one-row-map-for-both-eyes-and-one-sideways-field-per-eye",
    "invalid_subtitle_policy": "the-scene-stays-as-it-is-and-letters-stay-in-it",
    "invalid_depth_policy": "independent-flat-identity-renderer",
    "empty_policy": "without-letters-the-scene-is-drawn-alone-without-delay",
}
CANONICAL_FINAL_PARALLAX = {
    "schema": 5,
    "authority": "the-scenes-shift-for-one-eye-without-text",
    "publication_policy": "base-with-its-eye-and-row-fields-state-and-text-mask-are-published-together",
    "reuse_policy": "reuse-keeps-depth-and-clock-remakes-the-fields-only-for-a-changed-setting-"
                    "and-observes-the-text-of-every-submitted-frame",
    "invalid_policy": "fail-closed-flat",
    "current_rgb_policy": "bounded-matched-color-reuse-current-draw-can-only-revoke-matte",
}
CANONICAL_TEXT_MASK = {'schema': 48,
                       'logical_model': 'text_mask_small_modelopt_fp16',
                       'asset_path': 'models/text_mask_small_mixed_fp16_fp32io.onnx',
                       'artifact_onnx_sha256': 'ff576e5958a4391a4c3d1333117d6b0888d85d0571647aed9a77fb16982c8afd',
                       'source_url': 'local-training://p1/simple/Aster45/'
                                     '161334d291f8ddb92d9658ea3e350c02e40b87824969b872f7621337780c488f',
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
                       'output_tensor': {'name': 'maps',
                                         'dtype': 'float32',
                                         'layout': 'NCHW',
                                         'shape': [1, 2, 544, 960]},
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
                       'geometry_authority': 'one-flat-piece-per-text-at-the-p95-of-the-scenes-shift-under-its-letters',
                       'identity_policy': {'schema': 6,
                                           'recipe': 28,
                                           'band_max_extent': 5120,
                                           'tag': 911491923,
                                           'word_count': 32,
                                           'matte_valid_word': 23,
                                           'band_rgb_distance': 0.08,
                                           'reserved_offset': 28,
                                           'reserved_word_count': 4}}

EXPECTED_STATE_FIELD_KEYS = {"index", "name", "type", "gpu_encoding", "initial"}
# The words of the state record in their physical order, as dumps and readbacks list them.
STATE_FIELD_NAMES = (
    "tag",
    "authorised",
    "pictures",
    "cuts",
    "clock_low",
    "clock_high",
    "fresh",
    "reserved_word",
    "far_end",
    "scale",
    "page",
    "elapsed",
    "far_tail",
    "near_tail",
    "finite_share",
    "reserved",
    "no_match",
    "colour_change",
    "picture_change",
    "no_match_held",
    "colour_change_held",
    "in_front",
    "behind",
    "window",
)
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


def contract_tag(contract: dict[str, Any]) -> int:
    """The word that marks a state record as this contract's.

    A record nobody has written reads as zero on the GPU, so the first word of the digest that is
    not zero is the tag.
    """

    digest = hashlib.sha256(contract_tag_semantic_bytes(contract)).digest()
    return next(word for word in struct.unpack(">8I", digest) if word)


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
    if contract["text_mask"]["field_policy"]["source_crop_whole_picture"] is not True:
        raise ValueError("text_mask.field_policy.source_crop_whole_picture must be exactly true")
    for name, expected in CANONICAL_TEXT_MASK["identity_policy"].items():
        if type(contract["text_mask"]["identity_policy"][name]) is not type(expected):
            raise ValueError("text_mask.identity_policy layout words must be exact integers")
    if contract.get("selected_map") != CANONICAL_SELECTED_MAP:
        raise ValueError("selected_map must exactly match the lookup the renderer does")
    if contract.get("final_parallax") != CANONICAL_FINAL_PARALLAX:
        raise ValueError("final_parallax must exactly match what a publication holds")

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

    limits = contract.get("field_limits")
    if not isinstance(limits, dict) or set(limits) != set(FIELD_LIMIT_NAMES):
        raise ValueError("field_limits keys must be exactly " + ", ".join(FIELD_LIMIT_NAMES))
    for name, value in limits.items():
        if (not isinstance(value, (int, float)) or isinstance(value, bool) or
                not math.isfinite(float(value)) or float(value) <= 0.0):
            raise ValueError(f"field_limits.{name} must be finite and positive")
    # A slope above one would fold the picture. Just one cuts from a near thing to what is seen beside it.
    if not limits["seen_slope"] < limits["covered_slope"] <= 1.0:
        raise ValueError("field_limits.seen_slope < field_limits.covered_slope <= 1 must hold")
    if limits["shift_limit"] >= 0.5:
        raise ValueError("field_limits.shift_limit must be below half of the picture")
    if limits["setting_behind_maximum"] > limits["setting_total_maximum"]:
        raise ValueError("field_limits.setting_behind_maximum cannot exceed setting_total_maximum")
    if limits["window_multiplier_maximum"] < 1.0:
        raise ValueError("field_limits.window_multiplier_maximum cannot be below one")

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
        if (not isinstance(model, str) or
                shader_manifest_generator.IDENTIFIER.fullmatch(model) is None):
            raise ValueError(f"{prefix}.depth_model must be an identifier")
        if not isinstance(url, str) or not url.startswith("https://"):
            raise ValueError(f"{prefix}.depth_model_url must be an HTTPS URL")
        if not isinstance(digest, str) or re.fullmatch(r"[0-9a-f]{64}", digest) is None:
            raise ValueError(f"{prefix}.onnx_sha256 must be lowercase SHA-256")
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

    v2_state = contract.get("v2_state")
    if (not isinstance(v2_state, dict) or
            set(v2_state) != {"source", "capture", "fields"}):
        raise ValueError("v2_state must contain exactly source, capture, and fields")
    for key in ("source", "capture"):
        if not isinstance(v2_state.get(key), str) or not v2_state[key]:
            raise ValueError(f"v2_state {key} must be a non-empty string")
    fields = v2_state.get("fields")
    if (not isinstance(fields, list) or
            any(not isinstance(field, dict) or set(field) != EXPECTED_STATE_FIELD_KEYS
                for field in fields)):
        raise ValueError(
            "every v2_state field must contain exactly " +
            ", ".join(sorted(EXPECTED_STATE_FIELD_KEYS)))
    if [field["index"] for field in fields] != list(range(len(fields))):
        raise ValueError("v2_state fields must be ordered by contiguous index")
    if tuple(field["name"] for field in fields) != STATE_FIELD_NAMES:
        raise ValueError(
            "v2_state physical field order must be exactly " + ", ".join(STATE_FIELD_NAMES))
    for field in fields:
        name, initial = field["name"], field["initial"]
        if field["type"] == "float32":
            if field["gpu_encoding"] != "float":
                raise ValueError(f"float32 field {name} must use float encoding")
            if (not isinstance(initial, (int, float)) or isinstance(initial, bool) or
                    not math.isfinite(float(initial))):
                raise ValueError(f"float32 field {name} needs a finite initial value")
        elif field["type"] == "uint32":
            if field["gpu_encoding"] != "uint_bits":
                raise ValueError(f"uint32 field {name} must use uint_bits encoding")
            if (not isinstance(initial, int) or isinstance(initial, bool) or
                    not 0 <= initial <= 0xFFFFFFFF):
                raise ValueError(f"uint32 field {name} needs a uint32 initial value")
        else:
            raise ValueError(f"unsupported field type for {name}: {field['type']!r}")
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


def _initial_word_cpp(field: dict[str, Any]) -> str:
    if field["type"] == "uint32":
        return f"{field['initial']}u"
    return f"std::bit_cast<std::uint32_t>({_float_literal(field['initial'])})"


def render_cpp(contract: dict[str, Any]) -> str:
    fields = contract["v2_state"]["fields"]
    limits = contract["field_limits"]
    tag = contract_tag(contract)
    digest = contract_digest(contract)
    tag_semantic_digest = contract_tag_semantic_digest(contract)
    calibrations = contract["model_calibrations"]
    text_mask = contract["text_mask"]
    final_parallax = contract["final_parallax"]
    text_mask_input = text_mask["input_tensor"]
    text_mask_output = text_mask["output_tensor"]
    field_policy = text_mask["field_policy"]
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
        f'  inline constexpr std::string_view v2_state_source = "{contract["v2_state"]["source"]}";',
        f'  inline constexpr std::string_view v2_state_capture = "{contract["v2_state"]["capture"]}";',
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
        f"  inline constexpr std::string_view selected_map_contract_json = "
        f"{json.dumps(json.dumps(contract['selected_map'], separators=(',', ':')))};",
        f"  inline constexpr std::string_view subtitle_geometry_authority = "
        f"{json.dumps(text_mask['geometry_authority'])};",
        f"  inline constexpr std::uint32_t text_mask_contract_schema = "
        f"{text_mask['schema']}u;",
        f"  inline constexpr std::uint32_t text_identity_schema = {text_mask['identity_policy']['schema']}u;",
        f"  inline constexpr std::uint32_t text_identity_recipe = {text_mask['identity_policy']['recipe']}u;",
        f"  inline constexpr std::uint32_t text_identity_tag = {text_mask['identity_policy']['tag']}u;",
        f"  inline constexpr std::uint32_t text_identity_word_count = {text_mask['identity_policy']['word_count']}u;",
        f"  inline constexpr std::uint32_t text_identity_matte_valid_word = "
        f"{text_mask['identity_policy']['matte_valid_word']}u;",
        f"  inline constexpr std::uint32_t text_identity_reserved_offset = "
        f"{text_mask['identity_policy']['reserved_offset']}u;",
        f"  inline constexpr std::uint32_t text_identity_reserved_word_count = "
        f"{text_mask['identity_policy']['reserved_word_count']}u;",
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
        "  // The network's picture is the one of these (width, height) whose width to height is nearest the",
        "  // picture's own; the tensor shapes above are the 16:9 one.",
        f"  inline constexpr std::array<std::array<std::uint32_t, 2>, {len(text_mask['picture_shapes'])}> "
        "text_mask_picture_shapes {{" + ", ".join(
            f"{{{{{shape['width']}u, {shape['height']}u}}}}" for shape in text_mask['picture_shapes']) + "}};",
        "  // The mask network reads the whole picture: its crop is every row, stretched to the input.",
        f"  inline constexpr bool text_mask_crop_whole_picture = "
        f"{'true' if field_policy['source_crop_whole_picture'] else 'false'};",
        '  static_assert(text_identity_reserved_offset == 28u && text_identity_reserved_word_count == 4u);',
        "  static_assert(text_mask_input_n == 1u && text_mask_input_c == 3u);",
        "  static_assert(text_mask_output_n == 1u && text_mask_output_c == 2u);",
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
        f"  inline constexpr float {name} = {_float_literal(limits[name])};"
        for name in FIELD_LIMIT_NAMES
    )
    lines.extend([
        "  static_assert(seen_slope > 0.0f && seen_slope < 1.0f && covered_slope > seen_slope && "
        "covered_slope <= 1.0f);",
        "  static_assert(shift_limit > 0.0f && shift_limit < 0.5f);",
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
        "  enum class state_gpu_encoding_e {",
        "    float_value,",
        "    uint_bits,",
        "  };",
        "",
        "  enum class state_word_e : std::size_t {",
    ])
    lines.extend(
        f"    {field['name']} = {field['index']}u," for field in fields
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
        f"  inline constexpr std::size_t state_{field['name']} = "
        f"state_index(state_word_e::{field['name']});"
        for field in fields
    )
    lines.extend([
        "",
        "  inline constexpr std::size_t state_word_count =",
        "    state_index(state_word_e::count);",
        "  using state_words_t = std::array<std::uint32_t, state_word_count>;",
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
                field["name"],
                field["name"],
                field["type"],
                encoding,
                _initial_word_cpp(field),
            )
        )
    lines.extend([
        "  }};",
        "",
        "  inline constexpr std::array<const char *, state_word_count> "
        "state_field_names {{",
    ])
    lines.extend(f'    "{field["name"]}",' for field in fields)
    lines.extend([
        "  }};",
        "",
        "  inline constexpr state_words_t state_initial_words {{",
    ])
    lines.extend(f"    {_initial_word_cpp(field)}," for field in fields)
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
        "  static_assert(state_field_layout_matches_indices());",
        "  static_assert(contract_tag != 0u);",
        "}  // namespace models::depth_coordinate_v2",
        "",
    ])
    return "\n".join(lines)


def render_hlsl(contract: dict[str, Any]) -> str:
    fields = contract["v2_state"]["fields"]
    limits = contract["field_limits"]
    text_mask = contract["text_mask"]
    text_mask_input = text_mask["input_tensor"]
    text_mask_output = text_mask["output_tensor"]
    field_policy = text_mask["field_policy"]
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
    lines = [
        "// Generated by tools/sbsbench/generate_depth_coordinate_v2_contract.py.",
        "// Edit tools/sbsbench/contracts/depth-coordinate-v2-v1.json instead.",
        "#ifndef DEPTH_COORDINATE_V2_CONTRACT_GENERATED_HLSL",
        "#define DEPTH_COORDINATE_V2_CONTRACT_GENERATED_HLSL",
        "",
        f"#define V2_CONTRACT_SCHEMA {contract['schema']}u",
        f"#define V2_CONTRACT_TAG 0x{tag:08X}u",
        f"#define V2_STATE_WORD_COUNT {len(fields)}u",
        f"#define V2_STATE_BYTE_COUNT {4 * len(fields)}u",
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
        *shape_macros,
        *live_field_shape_macros,
        f"#define V2_TEXT_MASK_CROP_WHOLE_PICTURE "
        f"{1 if field_policy['source_crop_whole_picture'] else 0}u",
        *(f"#define V2_{name.upper()} {_float_literal(limits[name])}" for name in FIELD_LIMIT_NAMES),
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
        "// The authenticated crop the mask network reads: the whole picture, every row of it,",
        "// stretched to the network's input.",
        "bool V2TextMaskComputeCrop(",
        "    uint source_width, uint source_height, out uint crop_top, out uint crop_height) {",
        "    crop_top = 0u;",
        "    crop_height = 0u;",
        "    if (source_width == 0u || source_height == 0u) return false;",
        "    crop_height = source_height;",
        "    return true;",
        "}",
        "",
        "// The record a scene leaves from picture to picture.",
        "struct DepthFieldState {",
        *(f"    {'uint' if field['type'] == 'uint32' else 'float'} {field['name']};"
          for field in fields),
        "};",
        "",
        "#endif",
        "",
    ]
    return "\n".join(lines)


def _write_or_check(path: Path, expected: str, check: bool) -> bool:
    return shader_manifest_generator._write_or_check(path, expected, check, "contract")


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
