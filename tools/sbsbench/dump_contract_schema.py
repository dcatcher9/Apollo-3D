"""Schema constants and scalar field readers shared by the depth-coordinate-v2 dump readers."""

from __future__ import annotations

import math
import struct
from typing import Any, Dict

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
    from . import generate_depth_coordinate_v2_contract as generator
    from . import host_sbs_shader_manifest as shader_manifest
    from . import prod_zipdepth_convex2x as convex2x_contract
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore
    import generate_depth_coordinate_v2_contract as generator  # type: ignore
    import host_sbs_shader_manifest as shader_manifest  # type: ignore
    import prod_zipdepth_convex2x as convex2x_contract  # type: ignore

DUMP_MANIFEST_SCHEMA = 55
GPU_TRACE_RING_SCHEMA = 6
GPU_TRACE_CONTRACT_SCHEMA = 8
GPU_TRACE_DECODED_SCHEMA = 10
GPU_TRACE_RING_TAG = 0x48525447
GPU_TRACE_RECORD_TAG = 0x31525447
GPU_TRACE_CAPACITY = 300
GPU_TRACE_HEADER_WORD_COUNT = 16
GPU_TRACE_RECORD_WORD_COUNT = 122
GPU_TRACE_TRANSACTION_WORD_COUNT = 64
GPU_TRACE_RING_WORD_COUNT = (
    GPU_TRACE_HEADER_WORD_COUNT + GPU_TRACE_CAPACITY * GPU_TRACE_RECORD_WORD_COUNT)
GPU_TRACE_RING_BYTE_COUNT = GPU_TRACE_RING_WORD_COUNT * 4
GPU_TRACE_SOURCE_CLOSURE_SHA256 = shader_manifest.GPU_TRACE_GROUP.source_closure_sha256
_GPU_TRACE_SPEC = shader_manifest.GPU_TRACE_GROUP.specs[0]
GPU_TRACE_SHADER_SPEC = (
    _GPU_TRACE_SPEC.source_file,
    _GPU_TRACE_SPEC.source_entrypoint,
    _GPU_TRACE_SPEC.source_target,
)
GPU_TRACE_DECISION_COOKIE = 0xD1EC15A5
GPU_TRACE_TOKEN_LOW_COOKIE = 0xA3756C91
GPU_TRACE_TOKEN_HIGH_COOKIE = 0x5C8A936E
GPU_TRACE_WORK_FLAGS_COOKIE = 0x6F435257
GPU_TRACE_PROPOSAL_MAGIC = 0x504F5250
GPU_TRACE_REQUEST_MAGIC = 0x54535152
GPU_TRACE_RECEIPT_MAGIC = 0x47524243
GPU_TRACE_OPTIONAL_RECEIPT_MAGIC = 0x52434F4F
GPU_TRACE_WORK_NONE = 0
GPU_TRACE_WORK_OPTIONAL_TEXT_MASK = 1 << 0
GPU_TRACE_WORK_SUBTITLE_OBSERVATION = 1 << 1
GPU_TRACE_KNOWN_FLAGS = 0x2f
GPU_TRACE_FLAG_INPUT_DOMAIN_RESET = 1 << 0
GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE = 1 << 1
# The trace format keeps this name. It says the mask network's child of the root was consumed.
GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED = 1 << 2
GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED = 1 << 3
GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED = 1 << 5
GPU_TRACE_HEADER_OFFSETS = {
    "schema": 0, "tag": 1, "capacity": 2, "record_words": 3,
    "next_sequence_low": 4, "next_sequence_high": 5,
    "next_slot": 6, "committed_count": 7, "reserved_begin": 8,
    "end": 16,
}
GPU_TRACE_RECORD_OFFSETS = {
    "schema": 0, "commit_tag": 1, "sequence_low": 2, "sequence_high": 3,
    "frame_low": 4, "frame_high": 5,
    "analysis_generation_low": 6, "analysis_generation_high": 7,
    "domain_tag_low": 8, "domain_tag_high": 9,
    "transaction_token_low": 10, "transaction_token_high": 11,
    "submission_class": 12, "depth_disposition": 13, "expected_work": 14,
    "subtitle_disposition": 15, "flags": 16, "host_subtitle_outcome": 17,
    "source_width": 18, "source_height": 19,
    "field_width": 20, "field_height": 21, "transaction_words": 22,
    "reserved0": 23, "transaction_begin": 24, "identity_begin": 88,
    "observation_timestamp_low": 120, "observation_timestamp_high": 121,
    "reserved_begin": 122, "end": 122,
}
# The identity of the observation a text mask is of.
_SUBTITLE_IDENTITY_LAYOUT = coordinate_contract.EXPECTED_TEXT_MASK["identity_policy"]
SUBTITLE_IDENTITY_SCHEMA = _SUBTITLE_IDENTITY_LAYOUT["schema"]
SUBTITLE_IDENTITY_TAG = _SUBTITLE_IDENTITY_LAYOUT["tag"]
SUBTITLE_IDENTITY_WORD_COUNT = _SUBTITLE_IDENTITY_LAYOUT["word_count"]
SUBTITLE_IDENTITY_RECIPE = _SUBTITLE_IDENTITY_LAYOUT["recipe"]
_SUBTITLE_IDENTITY_MASK_COPY_WORD = _SUBTITLE_IDENTITY_LAYOUT["matte_valid_word"]
_SUBTITLE_BAND_MAX_EXTENT = _SUBTITLE_IDENTITY_LAYOUT["band_max_extent"]
DEPTH_INPUT_REGION_SCHEMA = 4
WINDOW_REGION_SCHEMA = 1
WINDOW_REGION_AUTHORITY_KINDS = frozenset({"chromium-video", "foreground-client"})
V2_STATE_DUMP_SCHEMA = 20
V2_FRAME_STATS_DUMP_SCHEMA = 3
LIVE_RENDERER_SOURCE_CLOSURE_SHA256 = (
    shader_manifest.PARALLAX_V2_LIVE_RENDERER_GROUP.source_closure_sha256)
DIAGNOSTIC_SOURCE_CLOSURE_SHA256 = (
    shader_manifest.PARALLAX_V2_LIVE_DIAGNOSTIC_GROUP.source_closure_sha256)
_CONTRACT = coordinate_contract.load_contract()
_CONTRACT_TAG = generator.contract_tag(_CONTRACT)
_STATE_FIELDS = tuple(_CONTRACT["v2_state"]["fields"])
_FRAME_STATS_FIELDS = tuple(_CONTRACT["frame_stats"]["fields"])
_DEFAULTS = coordinate_contract.CALIBRATED_DEFAULTS
_RESERVED_CALIBRATION_REVISION = 0xFFFFFFFF
_ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX = 0.005
_RAW_COORDINATE_SCALE_AUTHENTICATION_TOLERANCE = 2.0e-6
_REQUESTED_GAIN_AUTHENTICATION_TOLERANCE = 1.0e-7
_PRODUCTION_DEPTH_SHORT_SIDE = 432
_PRODUCTION_DEPTH_MAX_ASPECT = 4.0
_PRODUCTION_CALIBRATION = coordinate_contract.MODEL_CALIBRATIONS[0]
_AUTHENTICATED_DAV2_TENSOR_SHAPES = frozenset(
    _PRODUCTION_CALIBRATION.calibrated_input_shapes)
_AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES = frozenset(
    (shape.width, shape.height)
    for shape in convex2x_contract.supported_high_shapes())
_COMPOSITE_RUNTIME_PROVENANCE_KEYS = {
    "schema", "runtime", "model", "onnx_sha256", "embedded_dav2_onnx_sha256",
    "zipdepth_checkpoint_sha256", "guidance_preprocess_source_closure_sha256",
    "engine_recipe", "engine_artifact", "active_engine_manifest",
}
_MAXIMUM_SOURCE_LONG_SIDE = 5120
_MAXIMUM_SOURCE_PIXELS = 5120 * 2160

_SUBTITLE_MODE_NONE = "none"
_SUBTITLE_MODE_TEXT_MASK = "text-groups-v1"
_GAME_LAYER_PROTECTIONS = {
    "game-text-layers-v1": "screen-plane-overlay",
    "game-text-layers-v2": "ink-p95-overlay",
}
_GAME_LAYER_ARTIFACTS = {
    "clean_scene": "render_source.bin", "original": "game_original.bin",
    "premultiplied_ink": "game_ink.bin", "background_kind": "game_background_kind.u8",
}
_BACKGROUND_KINDS = {"0": "unchanged", "1": "estimated", "2": "native", "3": "unresolved"}
_SUBTITLE_PROTECTION = "per-group-p05-p95-on-final-parallax"
_TEXT_MASK_CONTRACT_SCHEMA = coordinate_contract.TEXT_MASK.schema
_TEXT_MASK_MODEL_NAME = coordinate_contract.TEXT_MASK.logical_model
_TEXT_MASK_ASSET_PATH = coordinate_contract.TEXT_MASK.asset_path
_TEXT_MASK_ARTIFACT_ONNX_SHA256 = (
    coordinate_contract.TEXT_MASK.artifact_onnx_sha256)
_TEXT_MASK_SOURCE_URL = coordinate_contract.TEXT_MASK.source_url
_TEXT_MASK_SOURCE_ONNX_SHA256 = coordinate_contract.TEXT_MASK.source_onnx_sha256
_TEXT_MASK_CONVERSION_TOOL = coordinate_contract.TEXT_MASK.conversion_tool
_TEXT_MASK_CONVERSION_VERSION = coordinate_contract.TEXT_MASK.conversion_version
_TEXT_MASK_CONVERSION_RECIPE = coordinate_contract.TEXT_MASK.conversion_recipe
_TEXT_MASK_CONVERSION_CALIBRATION_PROFILE = (
    coordinate_contract.TEXT_MASK.conversion_calibration_profile)
_TEXT_MASK_ENGINE_RECIPE = coordinate_contract.TEXT_MASK.engine_recipe
_TEXT_MASK_PICTURE_SHAPES = tuple(
    (entry["width"], entry["height"])
    for entry in coordinate_contract.EXPECTED_TEXT_MASK["picture_shapes"])
_TEXT_MASK_SHAPE_HOLD = 0.02
# The producer's subtitle passes, in the producer closure's order: the pass that makes the
# mask network's input and the band, the pass that makes the matte, and the plane's three.
_SUBTITLE_MASK_SHADER_SPECS = tuple(
    spec for spec in coordinate_contract.SHADER_SOURCE_SPECS
    if spec[0] in {"host_sbs_text_mask_preprocess_cs.hlsl", "host_sbs_text_mask_cs.hlsl"})
# The text protection's artifacts by role. The matte itself is recorded with the actual draw.
_SUBTITLE_ARTIFACT_FILES = {
    "identity": "text_identity.u32",
    "band": "text_band.rgba16f",
    "scene_field": "v2_final_parallax.f32",
}
_SUBTITLE_ARTIFACT_STAGES = {
    "identity": "text mask identity",
    "band": "text band",
}
_SUBTITLE_ARTIFACT_DIMENSIONS = {
    "identity": "text_identity",
    "band": "text_band",
}
_SUBTITLE_SIDECAR_STAGES = {
    "render_source.bin": "exact rendered native color source",
}
_SUBTITLE_MATTE_ARTIFACT = "actual_draw_M.u32"


def _float32(value: float) -> float:
    try:
        result = struct.unpack("<f", struct.pack("<f", value))[0]
    except (OverflowError, struct.error) as error:
        raise ValueError("value is not representable as finite float32") from error
    if not math.isfinite(result):
        raise ValueError("value is not representable as finite float32")
    return result


_STATE_ROOT_KEYS = {
    "schema", "coordinate_contract", "source", "capture",
    "wire_contract", "units", "constants", "fields", "named_values", "decoded",
    "adaptation_semantics",
}
_STATE_CONSTANT_KEYS = {
    "raw_coordinate_scale", "collapse_abs_epsilon",
    "gain_per_pop",
    "reference_pop_strength", "reference_gain_at_reference_pop", "requested_gain",
    "requested_pop_strength", "direct_container_limit", "max_horizontal_slope",
    "max_vertical_shear", "convergence_curve_default",
    "vertical_majorant_share",
}
_DECODED_KEYS = {
    "frame_valid", "camera_valid", "calibration_revision", "contract_tag",
    "requested_gain", "requested_pop_strength", "latched_scale",
    "convergence_curve", "container_scale", "effective_gain",
    "camera_center_integrity_bits", "renderer_authorization_bits",
    "joint_plane_mode",
}
_DECODED_FLOAT_KEYS = {
    "requested_gain", "requested_pop_strength", "latched_scale",
    "convergence_curve", "container_scale", "effective_gain",
}


def _finite_number(value: Any, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{label} must be a finite number")
    result = float(value)
    if not math.isfinite(result):
        raise ValueError(f"{label} must be a finite number")
    return result


def _finite_float32(value: Any, label: str) -> float:
    result = _finite_number(value, label)
    try:
        return _float32(result)
    except ValueError as error:
        raise ValueError(f"{label} must be a finite float32") from error


def _display_budget_for_mode(requested_gain: Any, mode: int | None) -> float:
    if type(mode) is not int or mode != 3:
        raise ValueError("invalid joint plane mode")
    return _float32(_DEFAULTS.direct_container_limit)


def display_budget_for_mode(requested_gain: float, mode: int) -> float:
    """Return the immutable one-eye representation bound, independent of strength."""
    return _display_budget_for_mode(requested_gain, mode)


def adaptation_semantics_for_mode(mode: int) -> Dict[str, str]:
    if type(mode) is not int or mode != 3:
        raise ValueError("invalid adaptive policy identity; expected 3")
    return {
        "coordinate": "bounded-source-time-linear-raw-mean-and-robust-amplitude-reference",
        "convergence_curve": "continuously-tracked-mean-is-zero-plane",
        "requested_gain": "immutable-cfg-pop-strength-independent-of-display-limit",
        "container_scale": "abi-retained-identity-mode3-hard-representation-cap",
        "near_curve": "linear-coordinate-no-depth-curve-before-hard-representation-cap",
        "spatial_conditioner": "fixed-75pct-vertical-majorant-share-then-horizontal-majorant",
    }


def _same_serialized_number(left: Any, right: Any) -> bool:
    """Compare redundant JSON numbers exactly, including the sign of zero."""

    if left != right:
        return False
    if left == 0:
        return math.copysign(1.0, float(left)) == math.copysign(1.0, float(right))
    return True


def v2_state_constant_float32(document: Any, name: str) -> float:
    """Return one serialized V2 state constant with native float32 semantics."""

    constants = document.get("constants") if isinstance(document, dict) else None
    if (name not in _STATE_CONSTANT_KEYS or not isinstance(constants, dict) or
            name not in constants):
        raise ValueError(f"v2_state.json has no known constant {name!r}")
    return _finite_float32(
        constants[name], f"v2_state.json constants.{name}")


def v2_frame_valid_from_statistics(
        state_document: Any, statistics: Dict[str, float]) -> bool:
    """Mirror native moments, mandatory quantiles and finite robust-amplitude admission."""
    collapse = v2_state_constant_float32(state_document, "collapse_abs_epsilon")
    raw_scale = v2_state_constant_float32(state_document, "raw_coordinate_scale")
    try:
        minimum, maximum, mean, std = (statistics[name] for name in (
            "minimum", "maximum", "mean", "population_std"))
        low, high, bin_width = (statistics[name] for name in (
            "percentile_low", "percentile_high", "percentile_bin_width"))
        half_span = _float32(_float32(high - low) * _float32(.5))
        strength = v2_state_constant_float32(state_document, "requested_pop_strength")
        reference = _float32(max(half_span, _DEFAULTS.depth_floor(raw_scale, strength)))
        inverse = _float32(1.0 / reference) if reference > 0.0 else 0.0
        return bool(
            statistics["valid"] == 1.0 and statistics["percentile_valid"] == 1.0 and
            all(math.isfinite(value) for value in (
                minimum, maximum, mean, std, low, high, bin_width,
                half_span, raw_scale, reference, inverse)) and
            maximum > minimum and minimum <= mean <= maximum and std > collapse and
            minimum <= low <= high <= maximum and bin_width >= 0.0 and
            raw_scale > 0.0 and reference > 0.0 and inverse > 0.0)
    except (KeyError, OverflowError, ValueError, ZeroDivisionError):
        return False


def _uint32(value: Any, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF:
        raise ValueError(f"{label} must be a uint32")
    return value


def _uint64(value: Any, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFFFFFFFFFF:
        raise ValueError(f"{label} must be a uint64")
    return value


def _uint32_words(payload: Any, word_count: int, label: str) -> tuple[int, ...]:
    if not isinstance(payload, (bytes, bytearray, memoryview)):
        raise ValueError(f"{label} must be a little-endian uint32 byte record")
    raw = bytes(payload)
    expected_size = word_count * 4
    if len(raw) != expected_size:
        raise ValueError(f"{label} must contain exactly {word_count} uint32 words")
    return struct.unpack(f"<{word_count}I", raw)


def _uint64_words(low: int, high: int) -> int:
    return low | (high << 32)


def _float32_bits(word: int) -> float:
    return struct.unpack("<f", struct.pack("<I", word))[0]


def _int32(value: Any, label: str) -> int:
    if (isinstance(value, bool) or not isinstance(value, int) or
            not -0x80000000 <= value <= 0x7FFFFFFF):
        raise ValueError(f"{label} must be an int32")
    return value


def _canonical_hwnd(value: Any, label: str) -> tuple[str, int]:
    if (not isinstance(value, str) or not value.startswith("0x") or len(value) < 3 or
            value[2] == "0" or any(character not in "0123456789ABCDEF" for character in value[2:])):
        raise ValueError(f"{label} must be canonical uppercase hexadecimal")
    parsed = int(value, 16)
    if parsed <= 0 or parsed > 0xFFFFFFFFFFFFFFFF:
        raise ValueError(f"{label} is outside uintptr range")
    return value, parsed


def _pixel_extent(value: Any, label: str) -> tuple[int, int]:
    if not isinstance(value, dict) or set(value) != {"width", "height"}:
        raise ValueError(f"{label} must be a width/height object")
    width = _uint32(value.get("width"), f"{label} width")
    height = _uint32(value.get("height"), f"{label} height")
    if width == 0 or height == 0:
        raise ValueError(f"{label} must be non-empty")
    return width, height


def _pixel_rect(value: Any, label: str) -> tuple[int, int, int, int]:
    if not isinstance(value, dict) or set(value) != {"left", "top", "right", "bottom"}:
        raise ValueError(f"{label} must be a half-open rectangle object")
    left = _uint32(value.get("left"), f"{label} left")
    top = _uint32(value.get("top"), f"{label} top")
    right = _uint32(value.get("right"), f"{label} right")
    bottom = _uint32(value.get("bottom"), f"{label} bottom")
    if right <= left or bottom <= top:
        raise ValueError(f"{label} must be non-empty")
    return left, top, right, bottom


def _calibration_revision(value: Any, label: str) -> int:
    revision = _uint32(value, label)
    if revision == _RESERVED_CALIBRATION_REVISION:
        raise ValueError(f"{label} uses the reserved calibration revision")
    return revision


def _within_absolute_tolerance(left: Any, right: Any, tolerance: float) -> bool:
    if isinstance(left, bool) or isinstance(right, bool):
        return False
    if not isinstance(left, (int, float)) or not isinstance(right, (int, float)):
        return False
    return abs(float(left) - float(right)) <= tolerance


def _is_sha256_hex(value: Any) -> bool:
    return (isinstance(value, str) and len(value) == 64 and
            all(c in "0123456789abcdef" for c in value))
