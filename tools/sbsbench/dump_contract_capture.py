"""Grid, draw-shader and analysed-region rules of a depth-coordinate-v2 dump."""

from __future__ import annotations

import math
import struct
from typing import Any, Dict

try:
    from . import generate_depth_coordinate_v2_contract as generator
    from .dump_contract_schema import (
        DEPTH_INPUT_REGION_SCHEMA, DIAGNOSTIC_SOURCE_CLOSURE_SHA256, LIVE_RENDERER_SOURCE_CLOSURE_SHA256,
        WINDOW_REGION_AUTHORITY_KINDS, WINDOW_REGION_SCHEMA, _AUTHENTICATED_DAV2_TENSOR_SHAPES,
        _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES, _FIELD_LIMITS, _MAXIMUM_SOURCE_LONG_SIDE, _MAXIMUM_SOURCE_PIXELS,
        _PRODUCTION_CALIBRATION, _PRODUCTION_DEPTH_MAX_ASPECT, _PRODUCTION_DEPTH_SHORT_SIDE, _canonical_hwnd,
        _finite_number, _float32, _int32, _pixel_extent, _pixel_rect, _uint32, _uint64,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import generate_depth_coordinate_v2_contract as generator  # type: ignore
    from dump_contract_schema import (  # type: ignore
        DEPTH_INPUT_REGION_SCHEMA, DIAGNOSTIC_SOURCE_CLOSURE_SHA256, LIVE_RENDERER_SOURCE_CLOSURE_SHA256,
        WINDOW_REGION_AUTHORITY_KINDS, WINDOW_REGION_SCHEMA, _AUTHENTICATED_DAV2_TENSOR_SHAPES,
        _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES, _FIELD_LIMITS, _MAXIMUM_SOURCE_LONG_SIDE, _MAXIMUM_SOURCE_PIXELS,
        _PRODUCTION_CALIBRATION, _PRODUCTION_DEPTH_MAX_ASPECT, _PRODUCTION_DEPTH_SHORT_SIDE, _canonical_hwnd,
        _finite_number, _float32, _int32, _pixel_extent, _pixel_rect, _uint32, _uint64,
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

    ``scale=1`` selects the depth network's own grid and ``scale=2`` the grid of the joined network,
    which every field has. A source whose fitted shape is not one of the calibrated ones has no
    grid and returns ``None``.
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


def _draw_shaders(live_closure: str, diagnostic_closure: str) -> dict:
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


def require_current_draw_shaders(manifest: dict) -> None:
    """The draw, and the pass that writes its map and mask, ran the current shaders."""
    if manifest.get("renderer") != {"live_shader_source": _draw_shaders(
            LIVE_RENDERER_SOURCE_CLOSURE_SHA256, DIAGNOSTIC_SOURCE_CLOSURE_SHA256)}:
        raise ValueError("dump_manifest.json does not name the current draw shaders")


def _window_content(
        width: int, height: int, plan_width: int, plan_height: int
) -> tuple[int, int, int, int]:
    """Centred whole-cell fit without stretching; an odd spare cell is at the right or the bottom."""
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


def _field_to_source_scale(left: int, right: int, source_width: int) -> float:
    """The analysed part's share of the source's width, in the shader's float32 steps."""
    width = _float32(float(source_width))
    return _float32(_float32(_float32(float(right)) / width) - _float32(_float32(float(left)) / width))


def _page_around_window(tensor_content: tuple[int, int, int, int]) -> Dict[str, Any]:
    """How the page around a window follows the window's edge: DUMP_FORMAT.md, Analysis domains."""
    left, top, right, bottom = tensor_content
    return {
        "construction": "the shift at the rectangle's edge, less the loss, never past zero",
        "loss_per_rectangle_width": _FIELD_LIMITS.seen_slope,
        "loss_per_rectangle_height": _float32(
            _float32(_FIELD_LIMITS.vertical_shift_cells * (bottom - top)) / (right - left)),
        "in_place_from_loss": _FIELD_LIMITS.shift_limit,
    }


def _window_profile(
        width: int, height: int, source_width: int, source_height: int) -> tuple[int, int] | None:
    """The calibrated size that a window inside the source fills best."""
    whole = expected_capture_grid_for_source(source_width, source_height, scale=1)
    if (whole is None or not 0 < width <= source_width or not 0 < height <= source_height or
            (width, height) == (source_width, source_height)):
        return None
    # Exact integer fill ratios: a rounded one could choose another size than the host. Of equal
    # ones the whole source's size wins, then the first in the calibration's order.
    best, best_cells, best_area = None, 0, 1
    for shape in _PRODUCTION_CALIBRATION.calibrated_input_shapes:
        left, top, right, bottom = _window_content(width, height, *shape)
        cells = (right - left) * (bottom - top)
        area = shape[0] * shape[1]
        if (cells * best_area > best_cells * area or
                (cells * best_area == best_cells * area and shape == whole)):
            best, best_cells, best_area = shape, cells, area
    return best


def _plan_window_region(
        semantic: tuple[int, int, int, int], source_width: int, source_height: int
) -> tuple[tuple[int, int], tuple[int, int, int, int], float] | None:
    """Field size, the window's cells in it and the padded share that belong to one observed window.

    The window is fitted into the calibrated size in whole cells, and the field is exactly twice that.
    """
    left, top, right, bottom = semantic
    if left < 0 or top < 0 or right > source_width or bottom > source_height:
        return None
    profile = _window_profile(right - left, bottom - top, source_width, source_height)
    if profile is None:
        return None
    content = _window_content(right - left, bottom - top, *profile)
    cells = (content[2] - content[0]) * (content[3] - content[1])
    return ((2 * profile[0], 2 * profile[1]), tuple(2 * value for value in content),
            _float32(1.0 - cells / (profile[0] * profile[1])))


def _validate_region_authorization(value: Any) -> Dict[str, Any]:
    """Who named the window: the identity that window_region.json tells in full."""
    if not isinstance(value, dict) or set(value) != {
            "authority_kind", "observer_generation", "hwnd", "process_id", "document_id", "video_id"}:
        raise ValueError("depth_input_region.json has an unknown authorization layout")
    kind = value["authority_kind"]
    if kind not in WINDOW_REGION_AUTHORITY_KINDS:
        raise ValueError("depth_input_region.json has an unknown authority kind")
    hwnd_text, hwnd = _canonical_hwnd(value["hwnd"], "depth input HWND")
    authorization = {
        "authority_kind": kind,
        "observer_generation": _uint64(value["observer_generation"], "observer generation"),
        "hwnd": hwnd,
        "hwnd_text": hwnd_text,
        "process_id": _uint32(value["process_id"], "process id"),
        "document_id": _int32(value["document_id"], "document id"),
        "video_id": _int32(value["video_id"], "video id"),
    }
    if authorization["observer_generation"] == 0 or authorization["process_id"] == 0:
        raise ValueError("depth_input_region.json has an incomplete window identity")
    if kind == "chromium-video" and (authorization["document_id"] == 0 or authorization["video_id"] == 0):
        raise ValueError("depth_input_region.json has an incomplete Chromium identity")
    if kind == "foreground-client" and (authorization["document_id"] != 0 or authorization["video_id"] != 0):
        raise ValueError("depth_input_region.json foreground authority carries DOM identity")
    return authorization


def validate_depth_input_region_document(
        document: Any, *, matched_frame_id: int | None = None,
        source_width: int | None = None, source_height: int | None = None,
        tensor_width: int | None = None, tensor_height: int | None = None) -> Dict[str, Any]:
    """Check ``depth_input_region.json``: the analysed part of the source, and how the fields belong to it."""
    if not isinstance(document, dict) or set(document) != {
            "schema", "capture", "role", "matched_frame_id", "mode",
            "coordinate_space", "analysis", "renderer", "authorization"}:
        raise ValueError("depth_input_region.json has an unknown layout")
    legacy = document["schema"] == 5
    if type(document["schema"]) is not int or (not legacy and document["schema"] != DEPTH_INPUT_REGION_SCHEMA):
        raise ValueError("depth_input_region.json has an unknown serialization schema")
    if (document["capture"] !=
            "same matched source/color/model/depth/render frame as the parent Dump 3D package" or
            document["role"] !=
            "authoritative analysis-domain placement and live-render embedding contract"):
        raise ValueError("depth_input_region.json has unknown capture semantics")
    frame_id = _uint64(document["matched_frame_id"], "depth input matched frame id")
    if frame_id == 0 or (matched_frame_id is not None and frame_id != matched_frame_id):
        raise ValueError("depth_input_region.json does not match the parent frame")
    mode = document["mode"]
    if mode not in {"full-source", "window-region"}:
        raise ValueError("depth_input_region.json has an unknown analysis mode")
    window = mode == "window-region"

    space = document["coordinate_space"]
    if (not isinstance(space, dict) or set(space) != {
            "name", "rect_semantics", "source_extent_px", "semantic_rect_px", "inference_rect_px"} or
            space["name"] != "matched-source-pixels" or
            space["rect_semantics"] != "half-open [left, top, right, bottom)"):
        raise ValueError("depth_input_region.json has an unknown coordinate layout")
    width, height = _pixel_extent(space["source_extent_px"], "depth input source extent")
    if ((source_width is not None and width != source_width) or
            (source_height is not None and height != source_height)):
        raise ValueError("depth_input_region.json source extent does not match the dump")
    inference = _pixel_rect(space["inference_rect_px"], "depth input inference rectangle")
    semantic = (_pixel_rect(space["semantic_rect_px"], "depth input semantic rectangle") if window else
                space["semantic_rect_px"])
    authorization = _validate_region_authorization(document["authorization"]) if window else document["authorization"]

    analysis = document["analysis"]
    if not isinstance(analysis, dict) or set(analysis) != {
            "analysis_generation", "tensor_extent_px", "tensor_content_rect_px",
            "padded_area_fraction", "fit_method", "crop_method",
            "scene_analysis_domain", "input_domain_reset"}:
        raise ValueError("depth_input_region.json has an unknown analysis layout")
    generation = _uint64(analysis["analysis_generation"], "analysis generation")
    tensor = _pixel_extent(analysis["tensor_extent_px"], "depth input tensor extent")
    if ((tensor_width is not None and tensor[0] != tensor_width) or
            (tensor_height is not None and tensor[1] != tensor_height)):
        raise ValueError("depth_input_region.json tensor extent does not match dumped geometry")
    content = _pixel_rect(analysis["tensor_content_rect_px"], "depth input tensor content rectangle")
    padding = _finite_number(analysis["padded_area_fraction"], "padded area fraction")
    if not isinstance(analysis["input_domain_reset"], bool):
        raise ValueError("depth_input_region.json input_domain_reset must be boolean")

    renderer = document["renderer"]
    renderer_keys = {"final_parallax_units", "full_source_parallax_scale", "inside_inference_rect",
                     "outside", "source_sampling", "inverse_iterations"}
    if not isinstance(renderer, dict) or set(renderer) not in (renderer_keys, renderer_keys | {"video_picture_uv"}):
        raise ValueError("depth_input_region.json has an unknown renderer layout")
    picture = {}
    inside, sampling = "no taper", "full matched source; never clamp to inference rectangle"
    if "video_picture_uv" in renderer:
        uv = renderer["video_picture_uv"]
        if not isinstance(uv, list) or len(uv) != 4:
            raise ValueError("video_picture_uv needs four normalized coordinates")
        uv = tuple(_finite_number(v, "video_picture_uv") for v in uv)
        if not all(0 <= v <= 1 for v in uv):
            raise ValueError("video_picture_uv falls outside the source")
        sizes = width, height, width, height
        pixels = tuple(round(v * size) for v, size in zip(uv, sizes))
        if (not all(v == _float32(p / size) for v, p, size in zip(uv, pixels, sizes)) or
                not inference[0] <= pixels[0] < pixels[2] <= inference[2] or
                not inference[1] <= pixels[1] < pixels[3] <= inference[3] or pixels == (0, 0, width, height)):
            raise ValueError("video_picture_uv does not describe an inset pixel rectangle inside the analysis")
        picture["video_picture_rect"] = pixels
        inside = "bounded video samples"
        sampling = "video texel centres with four-tap projected video coverage over the stationary desktop"
        if legacy:
            # Schema 5 describes the earlier projection with its original, imprecise label.
            sampling = "video texel centres; zero-disparity exterior with projected foreground"
            picture["legacy_video_projection"] = True
    if (renderer["inside_inference_rect"] != inside or renderer["source_sampling"] != sampling or
            type(renderer["inverse_iterations"]) is not int or renderer["inverse_iterations"] != (13 if legacy else 14)):
        raise ValueError("depth_input_region.json has unknown renderer semantics")

    if window:
        if generation == 0 or inference != semantic:
            raise ValueError("depth_input_region.json did not analyse the window it names")
        plan = _plan_window_region(semantic, width, height)
        if plan is None or plan != (tensor, content, padding):
            raise ValueError("depth_input_region.json is not the fit that belongs to this window")
        words = ("centered-integer-contain-with-edge-replicated-excluded-padding",
                 "direct retained-source rectangle sampling", "inference-rectangle-only", "roi-local-source-u")
        embedding = (_field_to_source_scale(inference[0], inference[2], width), _page_around_window(content))
    else:
        if semantic is not None or authorization is not None or generation != 0 or inference != (0, 0, width, height):
            raise ValueError("depth_input_region.json names a window for the whole source")
        if (tensor != expected_capture_grid_for_source(width, height, scale=2) or
                content != (0, 0, *tensor) or padding != 0.0):
            raise ValueError("depth_input_region.json is not the field that belongs to this source")
        words = ("full-tensor", "full-source", "full-source", "full-source-u")
        embedding = (1.0, None)
    if words != (analysis["fit_method"], analysis["crop_method"], analysis["scene_analysis_domain"],
                 renderer["final_parallax_units"]):
        raise ValueError("depth_input_region.json describes its fit in unknown words")
    if embedding != (renderer["full_source_parallax_scale"], renderer["outside"]):
        raise ValueError("depth_input_region.json places the field in the source by another rule")
    return {
        "schema": document["schema"],
        "matched_frame_id": frame_id,
        "mode": mode,
        "source_width": width,
        "source_height": height,
        "inference_rect": inference,
        "inference_width": inference[2] - inference[0],
        "inference_height": inference[3] - inference[1],
        "tensor_width": tensor[0],
        "tensor_height": tensor[1],
        "tensor_content_rect": content,
        "padded_area_fraction": padding,
        "analysis_generation": generation,
        "input_domain_reset": analysis["input_domain_reset"],
        "authorization": authorization,
        "outside": renderer["outside"],
        **picture,
    }


def verify_geometry_constants(payload: bytes, region: Dict[str, Any], fit: Dict[str, float]) -> None:
    """Compare the optional literal b2 readback with the independently recorded placement."""
    window = region["mode"] == "window-region"
    sizes = (region["source_width"], region["source_height"]) * 2
    roi = [p / size for p, size in zip(region["inference_rect"], sizes)]
    zero = (0, 0, 0, 0)
    cells = region["tensor_content_rect"] if window else zero
    expected = struct.pack("<8f4I", fit["scale_x"], fit["scale_y"], float(window), 0., *roi, *cells)
    # Before the picture register, full scenes and ordinary windows bound only the first three.
    if region["schema"] == 5 and "video_picture_rect" not in region and payload == expected:
        return
    picture = [p / size for p, size in zip(region.get("video_picture_rect", zero), sizes)]
    if payload != expected + struct.pack("<4f", *picture):
        raise ValueError("actual_geometry_constants.u32 disagrees with the content fit, analysis or video picture")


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
