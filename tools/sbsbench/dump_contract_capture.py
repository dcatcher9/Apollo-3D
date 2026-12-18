"""Capture-grid, runtime-provenance and window-region rules of a depth-coordinate-v2 dump."""

from __future__ import annotations

import math
import re
from typing import Any, Dict

try:
    from . import generate_depth_coordinate_v2_contract as generator
    from . import prod_zipdepth_convex2x as convex2x_contract
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import generate_depth_coordinate_v2_contract as generator  # type: ignore
    import prod_zipdepth_convex2x as convex2x_contract  # type: ignore

try:
    from .dump_contract_schema import (
        DIAGNOSTIC_SOURCE_CLOSURE_SHA256, LIVE_RENDERER_SOURCE_CLOSURE_SHA256, WINDOW_REGION_AUTHORITY_KINDS,
        WINDOW_REGION_SCHEMA, _AUTHENTICATED_DAV2_TENSOR_SHAPES, _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES,
        _COMPOSITE_RUNTIME_PROVENANCE_KEYS, _DEFAULTS, _MAXIMUM_SOURCE_LONG_SIDE, _MAXIMUM_SOURCE_PIXELS,
        _PRODUCTION_CALIBRATION, _PRODUCTION_DEPTH_MAX_ASPECT, _PRODUCTION_DEPTH_SHORT_SIDE, _canonical_hwnd,
        _float32, _int32, _uint32, _uint64,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # type: ignore
        DIAGNOSTIC_SOURCE_CLOSURE_SHA256, LIVE_RENDERER_SOURCE_CLOSURE_SHA256, WINDOW_REGION_AUTHORITY_KINDS,
        WINDOW_REGION_SCHEMA, _AUTHENTICATED_DAV2_TENSOR_SHAPES, _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES,
        _COMPOSITE_RUNTIME_PROVENANCE_KEYS, _DEFAULTS, _MAXIMUM_SOURCE_LONG_SIDE, _MAXIMUM_SOURCE_PIXELS,
        _PRODUCTION_CALIBRATION, _PRODUCTION_DEPTH_MAX_ASPECT, _PRODUCTION_DEPTH_SHORT_SIDE, _canonical_hwnd,
        _float32, _int32, _uint32, _uint64,
    )


def fit_host_sbs_v2_depth_tensor_shape(width: int, height: int) -> tuple[int, int]:
    """Return the exact production DAV2 coarse shape derived from a source extent."""

    patch = _PRODUCTION_CALIBRATION.preprocess.patch_multiple
    maximum = _PRODUCTION_CALIBRATION.preprocess.maximum_dimension

    def round_to_patch(value: float) -> int:
        # All inputs are positive. floor(x + .5) therefore mirrors C++ std::round.
        quotient = _float32(_float32(value) / _float32(float(patch)))
        return max(patch, int(math.floor(quotient + 0.5)) * patch)

    if type(width) is not int or type(height) is not int or width <= 0 or height <= 0:
        return 0, 0
    aspect = _float32(_float32(float(width)) / _float32(float(height)))
    max_aspect = _float32(_PRODUCTION_DEPTH_MAX_ASPECT)
    if aspect >= 1.0:
        fitted_aspect = min(aspect, max_aspect)
    else:
        inverse_aspect = _float32(_float32(1.0) / aspect)
        fitted_aspect = _float32(_float32(1.0) / min(inverse_aspect, max_aspect))
    bounded_short = min(max(_PRODUCTION_DEPTH_SHORT_SIDE, patch), maximum)
    max_width = max(patch, (min(width, maximum) // patch) * patch)
    max_height = max(patch, (min(height, maximum) // patch) * patch)
    requested_short = round_to_patch(float(bounded_short))
    if fitted_aspect >= 1.0:
        for candidate_height in range(min(requested_short, max_height), patch - 1, -patch):
            candidate_width = round_to_patch(
                _float32(_float32(float(candidate_height)) * fitted_aspect))
            if candidate_width <= max_width:
                return candidate_width, candidate_height
    else:
        for candidate_width in range(min(requested_short, max_width), patch - 1, -patch):
            candidate_height = round_to_patch(
                _float32(_float32(float(candidate_width)) / fitted_aspect))
            if candidate_height <= max_height:
                return candidate_width, candidate_height
    return patch, patch


def source_raster_within_budget(width: int, height: int) -> bool:
    """Check the native exact-area preprocessing limits before fitting a tensor."""
    return (type(width) is int and type(height) is int and
            0 < width <= _MAXIMUM_SOURCE_LONG_SIDE and 0 < height <= _MAXIMUM_SOURCE_LONG_SIDE and
            width * height <= _MAXIMUM_SOURCE_PIXELS)


def expected_capture_grid_for_source(
        source_width: int, source_height: int, *, scale: int) -> tuple[int, int] | None:
    """Return the exact calibrated coarse or single-high grid for a source extent.

    ``scale=1`` selects the legacy DAV2 grid and ``scale=2`` selects the fused public grid.
    Sources whose fitted DAV2 shape is not one of the calibrated point profiles have no
    production grid and return ``None``.
    """

    if type(scale) is not int or scale not in (1, 2):
        raise ValueError("capture-grid scale must be exactly 1 or 2")
    if not source_raster_within_budget(source_width, source_height):
        return None
    coarse = fit_host_sbs_v2_depth_tensor_shape(source_width, source_height)
    if coarse not in _AUTHENTICATED_DAV2_TENSOR_SHAPES:
        return None
    if scale == 1:
        return coarse
    high = (2 * coarse[0], 2 * coarse[1])
    return high if high in _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES else None


# Retain the private spelling for existing internal callers while keeping one implementation.
_fit_host_sbs_v2_depth_tensor_shape = fit_host_sbs_v2_depth_tensor_shape


def composite_engine_filename_matches(engine_name: Any, model: str, recipe: str, onnx_sha256: str) -> bool:
    """Strict current cache tokens or historical explicit device/ONNX names; never paths."""
    if not isinstance(engine_name, str):
        return False
    prefix = re.escape(f"{model}.{recipe}.")
    current = prefix + r"cache-[0-9a-f]{64}\.engine"
    legacy = (prefix + r"trt[0-9]+_[0-9]+_[0-9]+_[0-9]+-sm[0-9]+-gpu[0-9a-f]{1,16}" +
              re.escape(f"-onnx{onnx_sha256}.engine"))
    return bool(re.fullmatch(current, engine_name) or re.fullmatch(legacy, engine_name))


def _live_shader_source(live_closure: str, diagnostic_closure: str) -> dict:
    return {
        "source_closure_schema": generator.SOURCE_CLOSURE_SCHEMA,
        "source_compile_flags": generator.SHADER_COMPILE_FLAGS,
        "source_macro_count": 0,
        "source_closure_sha256": live_closure,
        "source_file": "sbs_reprojection_v2_live_ps.hlsl",
        "entrypoint": "main_ps",
        "target": "ps_5_0",
        "diagnostic_source_closure_sha256": diagnostic_closure,
        "mapping_source_file": "sbs_reprojection_v2_diagnostics_ps.hlsl",
        "mapping_entrypoint": "mapping_ps",
        "mask_source_file": "sbs_reprojection_v2_diagnostics_ps.hlsl",
        "mask_entrypoint": "mask_ps",
    }


def _require_current_live_shader_source(manifest: dict) -> None:
    """A capture names the current renderer and diagnostic closures, or none."""
    renderer = manifest.get("renderer", {})
    if not isinstance(renderer, dict):
        raise ValueError("dump_manifest.json has malformed capture renderer attribution")
    source = renderer.get("live_shader_source")
    if source is not None and source != _live_shader_source(
            LIVE_RENDERER_SOURCE_CLOSURE_SHA256, DIAGNOSTIC_SOURCE_CLOSURE_SHA256):
        raise ValueError("dump_manifest.json has unknown V2 conditioner attribution")


def validate_composite_runtime_provenance(
        value: Any, *, expected_dav2_onnx_sha256: str | None = None,
        expected_preprocess_source_closure_sha256: str | None = None,
        capture_manifest: dict | None = None) -> Dict[str, Any]:
    """Authenticate schema-2 fused runtime evidence against the frozen production contract."""

    if not isinstance(value, dict) or set(value) != _COMPOSITE_RUNTIME_PROVENANCE_KEYS:
        raise ValueError(
            "dump_manifest.json lacks exact schema-2 fused composite runtime provenance")
    contract = convex2x_contract.load_contract()
    sources = contract["sources"]
    fused = sources["fused_onnx"]
    dav2 = sources["dav2"]
    zipdepth = sources["zipdepth"]
    tensorrt = contract["tensorrt"]
    model = str(fused["logical_model"])
    if capture_manifest is not None:
        _require_current_live_shader_source(capture_manifest)
    onnx_sha256 = str(fused["sha256"])
    dav2_sha256 = str(dav2["onnx_sha256"])
    zipdepth_sha256 = str(zipdepth["checkpoint_sha256"])
    engine_recipe = str(tensorrt["engine_recipe"])
    engine_artifact = value.get("engine_artifact")
    active_manifest = f"{model}.active-engine.json"
    if (value.get("schema") != int(contract["schema"]) or
            value.get("runtime") != "dav2_zipdepth_convex2x_composite" or
            value.get("model") != model or
            value.get("onnx_sha256") != onnx_sha256 or
            value.get("embedded_dav2_onnx_sha256") != dav2_sha256 or
            value.get("zipdepth_checkpoint_sha256") != zipdepth_sha256 or
            value.get("guidance_preprocess_source_closure_sha256") !=
            _PRODUCTION_CALIBRATION.preprocess.source_closure_sha256 or
            value.get("engine_recipe") != engine_recipe or
            not composite_engine_filename_matches(engine_artifact, model, engine_recipe, onnx_sha256) or
            value.get("active_engine_manifest") != active_manifest):
        raise ValueError(
            "dump_manifest.json has unauthenticated schema-2 fused composite runtime provenance")
    if (expected_dav2_onnx_sha256 is not None and
            dav2_sha256 != expected_dav2_onnx_sha256):
        raise ValueError(
            "dump_manifest.json fused composite does not embed the captured DAV2 model")
    if (expected_preprocess_source_closure_sha256 is not None and
            value["guidance_preprocess_source_closure_sha256"] !=
            expected_preprocess_source_closure_sha256):
        raise ValueError(
            "dump_manifest.json fused composite does not bind the captured preprocess closure")
    return dict(value)


def _window_content(
        width: int, height: int, plan_width: int, plan_height: int
) -> tuple[int, int, int, int]:
    """Centered integer contain fit in coarse cells, with the odd spare cell at right/bottom."""
    content_left = 0
    content_top = 0
    content_right = plan_width
    content_bottom = plan_height
    if width * plan_height > height * plan_width:
        content_height = max(1, plan_width * height // width)
        content_top = (plan_height - content_height) // 2
        content_bottom = content_top + content_height
    elif width * plan_height < height * plan_width:
        content_width = max(1, plan_height * width // height)
        content_left = (plan_width - content_width) // 2
        content_right = content_left + content_width
    return content_left, content_top, content_right, content_bottom


def _roi_renderer_constants(
        inference: tuple[int, int, int, int], source_width: int, source_height: int,
        tensor_content: tuple[int, int, int, int]) -> tuple[float, float]:
    """Mirror the production constant-buffer/shader float32 instruction order."""

    left, top, right, bottom = inference
    width = _float32(float(source_width))
    height = _float32(float(source_height))
    roi_left = _float32(_float32(float(left)) / width)
    roi_top = _float32(_float32(float(top)) / height)
    roi_right = _float32(_float32(float(right)) / width)
    roi_bottom = _float32(_float32(float(bottom)) / height)
    roi_width = _float32(roi_right - roi_left)
    roi_height = _float32(roi_bottom - roi_top)
    source_height_in_source_u = _float32(height / max(width, _float32(1.0)))
    roi_pixel_aspect = _float32(
        _float32(roi_width * width) /
        max(_float32(roi_height * height), _float32(1.0e-6)))
    vertical_slope = _float32(
        _float32(_float32(_DEFAULTS.max_vertical_shear) * roi_pixel_aspect) *
        _float32(_float32(float(tensor_content[3] - tensor_content[1])) /
                 max(_float32(float(tensor_content[2] - tensor_content[0])),
                     _float32(1.0))))
    vertical_budget = _float32(vertical_slope * source_height_in_source_u)
    return roi_width, vertical_budget


def validate_window_region_document(
        document: Any, *, matched_frame_id: int | None = None,
        source_width: int | None = None, source_height: int | None = None) -> Dict[str, Any]:
    """Validate optional matched-source window-region provenance."""

    root_keys = {
        "schema", "capture", "role", "authority_kind", "matched_frame_id",
        "coordinate_space", "identity", "freshness",
    }
    if not isinstance(document, dict) or set(document) != root_keys:
        raise ValueError("window_region.json has an unknown layout")
    if document.get("schema") != WINDOW_REGION_SCHEMA:
        raise ValueError("window_region.json has an unknown serialization schema")
    if document.get("capture") != (
            "same matched source/color/depth/render frame as the parent Dump 3D package"):
        raise ValueError("window_region.json has unknown capture semantics")
    if document.get("role") != (
            "matched-window region provenance; no independent geometry or renderer authority"):
        raise ValueError("window_region.json claims unknown authority")
    authority_kind = document.get("authority_kind")
    if authority_kind not in WINDOW_REGION_AUTHORITY_KINDS:
        raise ValueError("window_region.json has an unknown authority kind")

    frame_id = _uint64(document.get("matched_frame_id"), "matched frame id")
    if frame_id == 0 or (matched_frame_id is not None and frame_id != matched_frame_id):
        raise ValueError("window_region.json does not match the parent frame")

    coordinate = document.get("coordinate_space")
    if not isinstance(coordinate, dict) or set(coordinate) != {
            "name", "rect_semantics", "source_extent_px", "capture_rect_px"}:
        raise ValueError("window_region.json has an unknown coordinate layout")
    if (coordinate.get("name") != "matched-source-pixels" or
            coordinate.get("rect_semantics") != "half-open [left, top, right, bottom)"):
        raise ValueError("window_region.json has unknown rectangle semantics")
    extent = coordinate.get("source_extent_px")
    rect = coordinate.get("capture_rect_px")
    if (not isinstance(extent, dict) or set(extent) != {"width", "height"} or
            not isinstance(rect, dict) or set(rect) != {"left", "top", "right", "bottom"}):
        raise ValueError("window_region.json has malformed capture geometry")
    width = _uint32(extent.get("width"), "source width")
    height = _uint32(extent.get("height"), "source height")
    if (width == 0 or height == 0 or
            (source_width is not None and width != source_width) or
            (source_height is not None and height != source_height)):
        raise ValueError("window_region.json source extent does not match the dump")
    left = _int32(rect.get("left"), "rectangle left")
    top = _int32(rect.get("top"), "rectangle top")
    right = _int32(rect.get("right"), "rectangle right")
    bottom = _int32(rect.get("bottom"), "rectangle bottom")
    if left < 0 or top < 0 or right <= left or bottom <= top or right > width or bottom > height:
        raise ValueError("window_region.json rectangle is empty or out of bounds")

    identity = document.get("identity")
    if not isinstance(identity, dict) or set(identity) != {
            "hwnd", "process_id", "document_id", "video_id", "generation"}:
        raise ValueError("window_region.json has an unknown identity layout")
    hwnd, hwnd_value = _canonical_hwnd(identity.get("hwnd"), "window-region HWND")
    process_id = _uint32(identity.get("process_id"), "process id")
    document_id = _int32(identity.get("document_id"), "document id")
    video_id = _int32(identity.get("video_id"), "video id")
    generation = _uint64(identity.get("generation"), "generation")
    if hwnd_value <= 0 or process_id == 0 or generation == 0:
        raise ValueError("window_region.json has an incomplete identity")
    if authority_kind == "chromium-video" and (document_id == 0 or video_id == 0):
        raise ValueError("window_region.json has incomplete Chromium identity")
    if authority_kind == "foreground-client" and (document_id != 0 or video_id != 0):
        raise ValueError("window_region.json foreground authority carries DOM identity")

    freshness = document.get("freshness")
    if not isinstance(freshness, dict) or set(freshness) != {
            "latest_observation_age_ms_at_capture", "maximum_observation_age_ms",
            "geometry_continuity_ms_at_capture", "source_content_age_ms_at_capture",
            "fresh", "causal_geometry"}:
        raise ValueError("window_region.json has an unknown freshness layout")
    observation_age_ms = _uint32(
        freshness.get("latest_observation_age_ms_at_capture"), "latest observation age")
    maximum_observation_age_ms = _uint32(
        freshness.get("maximum_observation_age_ms"), "maximum observation age")
    geometry_continuity_ms = _uint64(
        freshness.get("geometry_continuity_ms_at_capture"), "geometry continuity")
    source_content_age_ms = _uint64(
        freshness.get("source_content_age_ms_at_capture"), "source content age")
    if (freshness.get("fresh") is not True or maximum_observation_age_ms == 0 or
            observation_age_ms > maximum_observation_age_ms):
        raise ValueError("window_region.json is stale")
    if (freshness.get("causal_geometry") is not True or
            geometry_continuity_ms < source_content_age_ms):
        raise ValueError("window_region.json geometry postdates the source content")
    return {
        "authority_kind": authority_kind,
        "matched_frame_id": frame_id,
        "source_width": width,
        "source_height": height,
        "left": left,
        "top": top,
        "right": right,
        "bottom": bottom,
        "hwnd": hwnd_value,
        "hwnd_text": hwnd,
        "process_id": process_id,
        "document_id": document_id,
        "video_id": video_id,
        "generation": generation,
        "latest_observation_age_ms_at_capture": observation_age_ms,
        "maximum_observation_age_ms": maximum_observation_age_ms,
        "geometry_continuity_ms_at_capture": geometry_continuity_ms,
        "source_content_age_ms_at_capture": source_content_age_ms,
    }
