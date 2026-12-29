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

DUMP_MANIFEST_SCHEMA = 57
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
_SUBTITLE_IDENTITY_LAYOUT = coordinate_contract.TEXT_MASK.identity_policy
SUBTITLE_IDENTITY_SCHEMA = _SUBTITLE_IDENTITY_LAYOUT["schema"]
SUBTITLE_IDENTITY_TAG = _SUBTITLE_IDENTITY_LAYOUT["tag"]
SUBTITLE_IDENTITY_WORD_COUNT = _SUBTITLE_IDENTITY_LAYOUT["word_count"]
SUBTITLE_IDENTITY_RECIPE = _SUBTITLE_IDENTITY_LAYOUT["recipe"]
_SUBTITLE_IDENTITY_MASK_COPY_WORD = _SUBTITLE_IDENTITY_LAYOUT["matte_valid_word"]
_SUBTITLE_BAND_MAX_EXTENT = _SUBTITLE_IDENTITY_LAYOUT["band_max_extent"]
DEPTH_INPUT_REGION_SCHEMA = 5
WINDOW_REGION_SCHEMA = 1
WINDOW_REGION_AUTHORITY_KINDS = frozenset({"chromium-video", "foreground-client"})
V2_STATE_DUMP_SCHEMA = 22
WARP_MAP_CONTRACT_SCHEMA = 4
CONFIG_SCHEMA = 4
ACTUAL_DRAW_EVIDENCE_SCHEMA = 4
LIVE_RENDERER_SOURCE_CLOSURE_SHA256 = (
    shader_manifest.PARALLAX_V2_LIVE_RENDERER_GROUP.source_closure_sha256)
DIAGNOSTIC_SOURCE_CLOSURE_SHA256 = (
    shader_manifest.PARALLAX_V2_LIVE_DIAGNOSTIC_GROUP.source_closure_sha256)
_CONTRACT = coordinate_contract.load_contract()
_CONTRACT_TAG = generator.contract_tag(_CONTRACT)
_STATE_FIELDS = tuple(_CONTRACT["v2_state"]["fields"])
_FIELD_LIMITS = coordinate_contract.FIELD_LIMITS
# What rounding may add to a number of a field, as a share of the picture. DUMP_FORMAT.md, Fields.
FIELD_TOLERANCE = 2.0e-6
_PRODUCTION_DEPTH_SHORT_SIDE = 432
_PRODUCTION_DEPTH_MAX_ASPECT = 4.0
_PRODUCTION_CALIBRATION = coordinate_contract.MODEL_CALIBRATIONS[0]
_AUTHENTICATED_DAV2_TENSOR_SHAPES = frozenset(
    _PRODUCTION_CALIBRATION.calibrated_input_shapes)
_AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES = frozenset(
    (shape.width, shape.height)
    for shape in convex2x_contract.supported_high_shapes())
# The formats of the captured and of the finished picture: DXGI number and bytes of a pixel.
PICTURE_FORMATS = {
    "DXGI_FORMAT_B8G8R8A8_UNORM": (87, 4),
    "DXGI_FORMAT_B8G8R8X8_UNORM": (88, 4),
    "DXGI_FORMAT_R8G8B8A8_UNORM": (28, 4),
    "DXGI_FORMAT_R16G16B16A16_FLOAT": (10, 8),
}
_MAXIMUM_SOURCE_LONG_SIDE = 5120
_MAXIMUM_SOURCE_PIXELS = 5120 * 2160

_SUBTITLE_MODE_NONE = "none"
_SUBTITLE_MODE_TEXT_MASK = "text-letters-v1"
_GAME_LAYER_PROTECTIONS = {"game-text-layers-v2": "ink-p95-overlay"}
_GAME_LAYER_ARTIFACTS = {
    "clean_scene": "render_source.bin", "original": "game_original.bin",
    "premultiplied_ink": "game_ink.bin", "background_kind": "game_background_kind.u8",
}
_BACKGROUND_KINDS = {"0": "unchanged", "1": "estimated", "3": "unresolved"}
_SUBTITLE_PROTECTION = coordinate_contract.TEXT_MASK.geometry_authority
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
_TEXT_MASK_PICTURE_SHAPES = coordinate_contract.TEXT_MASK.picture_shapes
_TEXT_MASK_SHAPE_HOLD = 0.02
# The mask network's passes, in the producer closure's order: the one that makes its input and the
# band, and the one that makes the mask.
_SUBTITLE_MASK_SHADER_SPECS = tuple(
    spec for spec in coordinate_contract.SHADER_IMPLEMENTATION.source_specs
    if spec[0] in {"host_sbs_text_mask_preprocess_cs.hlsl", "host_sbs_text_mask_cs.hlsl"})
# The text protection's artifacts by role. The matte itself is recorded with the actual draw.
_SUBTITLE_ARTIFACT_FILES = {
    "identity": "text_identity.u32",
    "band": "text_band.rgba16f",
    "scene_field": "base_parallax.f32",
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
    "render_source.bin": "native colour source",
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


def _finite_number(value: Any, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{label} must be a finite number")
    result = float(value)
    if not math.isfinite(result):
        raise ValueError(f"{label} must be a finite number")
    return result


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


def _is_sha256_hex(value: Any) -> bool:
    return (isinstance(value, str) and len(value) == 64 and
            all(c in "0123456789abcdef" for c in value))


def require_artifact(
        artifacts: Dict[str, Any], name: str, stage: str, *, required: bool = True, available: bool = True,
        hashed: bool = True, byte_count: int | None = None) -> None:
    """Check one entry of the manifest's list of files."""
    entry = artifacts.get(name)
    keys = {"available", "required", "stage", "description"}
    if available and hashed:
        keys.add("sha256")
    if byte_count is not None:
        keys.add("byte_count")
    if (not isinstance(entry, dict) or set(entry) != keys or entry["available"] is not available or
            entry["required"] is not required or entry["stage"] != stage or
            not isinstance(entry["description"], str) or not entry["description"] or
            ("sha256" in keys and not _is_sha256_hex(entry["sha256"])) or
            (byte_count is not None and entry["byte_count"] != byte_count)):
        raise ValueError(f"dump_manifest.json has an invalid entry for {name}")
