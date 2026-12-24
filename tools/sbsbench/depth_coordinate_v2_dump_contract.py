#!/usr/bin/env python3
"""Strict readers for the diagnostic depth-coordinate-v2 JSON dump files.

The JSON serialization schemas are deliberately independent of the GPU coordinate-contract
schema.  Each document also binds the exact generated contract schema/tag and complete physical
field layout, so a consumer cannot silently reinterpret a same-sized state buffer.
"""

from __future__ import annotations

from typing import Any, Dict

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
    from . import generate_depth_coordinate_v2_contract as generator  # noqa: F401
    from . import host_sbs_shader_manifest as shader_manifest  # noqa: F401
    from . import prod_zipdepth_convex2x as convex2x_contract  # noqa: F401
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore
    import generate_depth_coordinate_v2_contract as generator  # type: ignore  # noqa: F401
    import host_sbs_shader_manifest as shader_manifest  # type: ignore  # noqa: F401
    import prod_zipdepth_convex2x as convex2x_contract  # type: ignore  # noqa: F401

try:
    from .dump_contract_schema import (  # noqa: F401
        DEPTH_INPUT_REGION_SCHEMA, DIAGNOSTIC_SOURCE_CLOSURE_SHA256, DUMP_MANIFEST_SCHEMA, GPU_TRACE_CAPACITY,
        GPU_TRACE_CONTRACT_SCHEMA, GPU_TRACE_DECISION_COOKIE, GPU_TRACE_DECODED_SCHEMA,
        GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE, GPU_TRACE_FLAG_INPUT_DOMAIN_RESET,
        GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED, GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED,
        GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED, GPU_TRACE_HEADER_OFFSETS, GPU_TRACE_HEADER_WORD_COUNT,
        GPU_TRACE_KNOWN_FLAGS, GPU_TRACE_OPTIONAL_RECEIPT_MAGIC, GPU_TRACE_PROPOSAL_MAGIC,
        GPU_TRACE_RECEIPT_MAGIC, GPU_TRACE_RECORD_OFFSETS, GPU_TRACE_RECORD_TAG, GPU_TRACE_RECORD_WORD_COUNT,
        GPU_TRACE_REQUEST_MAGIC, GPU_TRACE_RING_BYTE_COUNT, GPU_TRACE_RING_SCHEMA, GPU_TRACE_RING_TAG,
        GPU_TRACE_RING_WORD_COUNT, GPU_TRACE_SHADER_SPEC, GPU_TRACE_SOURCE_CLOSURE_SHA256,
        GPU_TRACE_TOKEN_HIGH_COOKIE, GPU_TRACE_TOKEN_LOW_COOKIE, GPU_TRACE_TRANSACTION_WORD_COUNT,
        GPU_TRACE_WORK_FLAGS_COOKIE, GPU_TRACE_WORK_NONE, GPU_TRACE_WORK_OPTIONAL_TEXT_MASK,
        GPU_TRACE_WORK_SUBTITLE_OBSERVATION, LIVE_RENDERER_SOURCE_CLOSURE_SHA256, SUBTITLE_IDENTITY_RECIPE,
        SUBTITLE_IDENTITY_SCHEMA, SUBTITLE_IDENTITY_TAG, SUBTITLE_IDENTITY_WORD_COUNT, V2_FRAME_STATS_DUMP_SCHEMA,
        V2_STATE_DUMP_SCHEMA, WINDOW_REGION_AUTHORITY_KINDS, WINDOW_REGION_SCHEMA,
        _AUTHENTICATED_DAV2_TENSOR_SHAPES, _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES, _BACKGROUND_KINDS,
        _COMPOSITE_RUNTIME_PROVENANCE_KEYS, _CONTRACT, _CONTRACT_TAG, _DECODED_FLOAT_KEYS, _DECODED_KEYS,
        _DEFAULTS, _FRAME_STATS_FIELDS, _GAME_LAYER_ARTIFACTS, _GAME_LAYER_PROTECTIONS, _GPU_TRACE_SPEC,
        _MAXIMUM_SOURCE_LONG_SIDE, _MAXIMUM_SOURCE_PIXELS, _PRODUCTION_CALIBRATION, _PRODUCTION_DEPTH_MAX_ASPECT,
        _PRODUCTION_DEPTH_SHORT_SIDE, _RAW_COORDINATE_SCALE_AUTHENTICATION_TOLERANCE,
        _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE, _RESERVED_CALIBRATION_REVISION,
        _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX, _STATE_CONSTANT_KEYS, _STATE_FIELDS, _STATE_ROOT_KEYS,
        _SUBTITLE_ARTIFACT_DIMENSIONS, _SUBTITLE_ARTIFACT_FILES, _SUBTITLE_ARTIFACT_STAGES,
        _SUBTITLE_BAND_MAX_EXTENT, _SUBTITLE_IDENTITY_LAYOUT, _SUBTITLE_IDENTITY_MASK_COPY_WORD,
        _SUBTITLE_MASK_SHADER_SPECS, _SUBTITLE_MATTE_ARTIFACT, _SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK,
        _SUBTITLE_PROTECTION, _SUBTITLE_SIDECAR_STAGES, _TEXT_MASK_ARTIFACT_ONNX_SHA256, _TEXT_MASK_ASSET_PATH,
        _TEXT_MASK_CONTRACT_SCHEMA, _TEXT_MASK_CONVERSION_CALIBRATION_PROFILE, _TEXT_MASK_CONVERSION_RECIPE,
        _TEXT_MASK_CONVERSION_TOOL, _TEXT_MASK_CONVERSION_VERSION, _TEXT_MASK_ENGINE_RECIPE,
        _TEXT_MASK_MODEL_NAME, _TEXT_MASK_PICTURE_SHAPES, _TEXT_MASK_SHAPE_HOLD, _TEXT_MASK_SOURCE_ONNX_SHA256,
        _TEXT_MASK_SOURCE_URL, _calibration_revision, _canonical_hwnd, _display_budget_for_mode, _finite_float32,
        _finite_number, _float32, _float32_bits, _int32, _is_sha256_hex, _pixel_extent, _pixel_rect,
        _same_serialized_number, _uint32, _uint32_words, _uint64, _uint64_words, _within_absolute_tolerance,
        adaptation_semantics_for_mode, display_budget_for_mode, v2_frame_valid_from_statistics,
        v2_state_constant_float32,
    )
    from .dump_contract_capture import (  # noqa: F401
        _fit_host_sbs_v2_depth_tensor_shape, _live_shader_source, _require_current_live_shader_source,
        _roi_renderer_constants, _window_content, composite_engine_filename_matches,
        expected_capture_grid_for_source, fit_host_sbs_v2_depth_tensor_shape, source_raster_within_budget,
        validate_composite_runtime_provenance, validate_window_region_document,
    )
    from .dump_contract_state import (  # noqa: F401
        _require_coordinate_binding, _validate_adaptive_controller_tail, _validate_v2_state_manifest_summary,
        camera_center_integrity_bits, camera_center_integrity_for_state_values, validate_parallax_state_words,
        validate_v2_frame_stats_document, validate_v2_state_document,
    )
    from .dump_contract_subtitle import (  # noqa: F401
        _manifest_given_text_rows, _read_hashed_artifact, _required_hashed_artifact, _subtitle_artifact_layouts,
        _subtitle_band_height, _subtitle_given_mask_contract, _subtitle_mask_contract,
        _subtitle_mask_picture_shape, _subtitle_mask_rows, _subtitle_mask_shape_fits, _subtitle_shader_contract,
        _subtitle_tensor_content, _validate_layer_inputs, _validate_subtitle_conditioning_manifest,
        _validate_subtitle_mask_rows, validate_subtitle_identity_words,
    )
    from .dump_contract_gpu_trace import (  # noqa: F401
        _GPU_TRACE_ARTIFACTS, _GPU_TRACE_CLASS_NAMES, _GPU_TRACE_DEPTH_NAMES, _GPU_TRACE_OUTCOME_NAMES,
        _GPU_TRACE_RETIRED_HELD_DISPOSITION, _GPU_TRACE_SUBTITLE_NAMES, _GPU_TRACE_WORK_NAMES,
        _gpu_trace_authenticate_receipt, _gpu_trace_contract_expected_sections, _gpu_trace_depth_owner,
        _gpu_trace_domain_tag, _gpu_trace_json_float, _gpu_trace_subtitle_disposition,
        _validate_gpu_trace_manifest, _verify_gpu_trace_artifacts, validate_gpu_trace_contract_document,
        validate_gpu_trace_ring,
    )
    from .dump_contract_geometry import (  # noqa: F401
        _GEOMETRY_CHAIN_FIELDS, _replay_v2_limiter_fields, _summarize_actual_matte,
        _validate_final_parallax_manifest, _validate_warp_map_manifest, _verify_roi_exterior_zero_warp_map,
        _verify_subtitle_conditioning_artifacts,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # noqa: F401
        DEPTH_INPUT_REGION_SCHEMA, DIAGNOSTIC_SOURCE_CLOSURE_SHA256, DUMP_MANIFEST_SCHEMA, GPU_TRACE_CAPACITY,
        GPU_TRACE_CONTRACT_SCHEMA, GPU_TRACE_DECISION_COOKIE, GPU_TRACE_DECODED_SCHEMA,
        GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE, GPU_TRACE_FLAG_INPUT_DOMAIN_RESET,
        GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED, GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED,
        GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED, GPU_TRACE_HEADER_OFFSETS, GPU_TRACE_HEADER_WORD_COUNT,
        GPU_TRACE_KNOWN_FLAGS, GPU_TRACE_OPTIONAL_RECEIPT_MAGIC, GPU_TRACE_PROPOSAL_MAGIC,
        GPU_TRACE_RECEIPT_MAGIC, GPU_TRACE_RECORD_OFFSETS, GPU_TRACE_RECORD_TAG, GPU_TRACE_RECORD_WORD_COUNT,
        GPU_TRACE_REQUEST_MAGIC, GPU_TRACE_RING_BYTE_COUNT, GPU_TRACE_RING_SCHEMA, GPU_TRACE_RING_TAG,
        GPU_TRACE_RING_WORD_COUNT, GPU_TRACE_SHADER_SPEC, GPU_TRACE_SOURCE_CLOSURE_SHA256,
        GPU_TRACE_TOKEN_HIGH_COOKIE, GPU_TRACE_TOKEN_LOW_COOKIE, GPU_TRACE_TRANSACTION_WORD_COUNT,
        GPU_TRACE_WORK_FLAGS_COOKIE, GPU_TRACE_WORK_NONE, GPU_TRACE_WORK_OPTIONAL_TEXT_MASK,
        GPU_TRACE_WORK_SUBTITLE_OBSERVATION, LIVE_RENDERER_SOURCE_CLOSURE_SHA256, SUBTITLE_IDENTITY_RECIPE,
        SUBTITLE_IDENTITY_SCHEMA, SUBTITLE_IDENTITY_TAG, SUBTITLE_IDENTITY_WORD_COUNT, V2_FRAME_STATS_DUMP_SCHEMA,
        V2_STATE_DUMP_SCHEMA, WINDOW_REGION_AUTHORITY_KINDS, WINDOW_REGION_SCHEMA,
        _AUTHENTICATED_DAV2_TENSOR_SHAPES, _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES, _BACKGROUND_KINDS,
        _COMPOSITE_RUNTIME_PROVENANCE_KEYS, _CONTRACT, _CONTRACT_TAG, _DECODED_FLOAT_KEYS, _DECODED_KEYS,
        _DEFAULTS, _FRAME_STATS_FIELDS, _GAME_LAYER_ARTIFACTS, _GAME_LAYER_PROTECTIONS, _GPU_TRACE_SPEC,
        _MAXIMUM_SOURCE_LONG_SIDE, _MAXIMUM_SOURCE_PIXELS, _PRODUCTION_CALIBRATION, _PRODUCTION_DEPTH_MAX_ASPECT,
        _PRODUCTION_DEPTH_SHORT_SIDE, _RAW_COORDINATE_SCALE_AUTHENTICATION_TOLERANCE,
        _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE, _RESERVED_CALIBRATION_REVISION,
        _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX, _STATE_CONSTANT_KEYS, _STATE_FIELDS, _STATE_ROOT_KEYS,
        _SUBTITLE_ARTIFACT_DIMENSIONS, _SUBTITLE_ARTIFACT_FILES, _SUBTITLE_ARTIFACT_STAGES,
        _SUBTITLE_BAND_MAX_EXTENT, _SUBTITLE_IDENTITY_LAYOUT, _SUBTITLE_IDENTITY_MASK_COPY_WORD,
        _SUBTITLE_MASK_SHADER_SPECS, _SUBTITLE_MATTE_ARTIFACT, _SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK,
        _SUBTITLE_PROTECTION, _SUBTITLE_SIDECAR_STAGES, _TEXT_MASK_ARTIFACT_ONNX_SHA256, _TEXT_MASK_ASSET_PATH,
        _TEXT_MASK_CONTRACT_SCHEMA, _TEXT_MASK_CONVERSION_CALIBRATION_PROFILE, _TEXT_MASK_CONVERSION_RECIPE,
        _TEXT_MASK_CONVERSION_TOOL, _TEXT_MASK_CONVERSION_VERSION, _TEXT_MASK_ENGINE_RECIPE,
        _TEXT_MASK_MODEL_NAME, _TEXT_MASK_PICTURE_SHAPES, _TEXT_MASK_SHAPE_HOLD, _TEXT_MASK_SOURCE_ONNX_SHA256,
        _TEXT_MASK_SOURCE_URL, _calibration_revision, _canonical_hwnd, _display_budget_for_mode, _finite_float32,
        _finite_number, _float32, _float32_bits, _int32, _is_sha256_hex, _pixel_extent, _pixel_rect,
        _same_serialized_number, _uint32, _uint32_words, _uint64, _uint64_words, _within_absolute_tolerance,
        adaptation_semantics_for_mode, display_budget_for_mode, v2_frame_valid_from_statistics,
        v2_state_constant_float32,
    )
    from dump_contract_capture import (  # noqa: F401
        _fit_host_sbs_v2_depth_tensor_shape, _live_shader_source, _require_current_live_shader_source,
        _roi_renderer_constants, _window_content, composite_engine_filename_matches,
        expected_capture_grid_for_source, fit_host_sbs_v2_depth_tensor_shape, source_raster_within_budget,
        validate_composite_runtime_provenance, validate_window_region_document,
    )
    from dump_contract_state import (  # noqa: F401
        _require_coordinate_binding, _validate_adaptive_controller_tail, _validate_v2_state_manifest_summary,
        camera_center_integrity_bits, camera_center_integrity_for_state_values, validate_parallax_state_words,
        validate_v2_frame_stats_document, validate_v2_state_document,
    )
    from dump_contract_subtitle import (  # noqa: F401
        _manifest_given_text_rows, _read_hashed_artifact, _required_hashed_artifact, _subtitle_artifact_layouts,
        _subtitle_band_height, _subtitle_given_mask_contract, _subtitle_mask_contract,
        _subtitle_mask_picture_shape, _subtitle_mask_rows, _subtitle_mask_shape_fits, _subtitle_shader_contract,
        _subtitle_tensor_content, _validate_layer_inputs, _validate_subtitle_conditioning_manifest,
        _validate_subtitle_mask_rows, validate_subtitle_identity_words,
    )
    from dump_contract_gpu_trace import (  # noqa: F401
        _GPU_TRACE_ARTIFACTS, _GPU_TRACE_CLASS_NAMES, _GPU_TRACE_DEPTH_NAMES, _GPU_TRACE_OUTCOME_NAMES,
        _GPU_TRACE_RETIRED_HELD_DISPOSITION, _GPU_TRACE_SUBTITLE_NAMES, _GPU_TRACE_WORK_NAMES,
        _gpu_trace_authenticate_receipt, _gpu_trace_contract_expected_sections, _gpu_trace_depth_owner,
        _gpu_trace_domain_tag, _gpu_trace_json_float, _gpu_trace_subtitle_disposition,
        _validate_gpu_trace_manifest, _verify_gpu_trace_artifacts, validate_gpu_trace_contract_document,
        validate_gpu_trace_ring,
    )
    from dump_contract_geometry import (  # noqa: F401
        _GEOMETRY_CHAIN_FIELDS, _replay_v2_limiter_fields, _summarize_actual_matte,
        _validate_final_parallax_manifest, _validate_warp_map_manifest, _verify_roi_exterior_zero_warp_map,
        _verify_subtitle_conditioning_artifacts,
    )


def _capture_grid_relation(
        width: int, height: int) -> tuple[str, int, int, int] | None:
    """Return ``(kind, scale, DAV2 width, DAV2 height)`` for an exact live grid."""

    if (width, height) in _AUTHENTICATED_DAV2_TENSOR_SHAPES:
        return "legacy-dav2", 1, width, height
    if ((width, height) in _AUTHENTICATED_SINGLE_HIGH_TENSOR_SHAPES and
            width % 2 == 0 and height % 2 == 0 and
            (width // 2, height // 2) in _AUTHENTICATED_DAV2_TENSOR_SHAPES):
        return "single-high-convex2x", 2, width // 2, height // 2
    return None


def capture_grid_relation_for_source(
        source_width: int, source_height: int,
        width: int, height: int) -> tuple[str, int, int, int] | None:
    """Classify a grid only when it is the exact profile derived from its source extent."""

    relation = _capture_grid_relation(width, height)
    if relation is None:
        return None
    expected = expected_capture_grid_for_source(
        source_width, source_height, scale=relation[1])
    return relation if expected == (width, height) else None


def _window_grid_relation(
        source_width: int, source_height: int, width: int, height: int,
        tensor_width: int, tensor_height: int) -> tuple[str, int, int, int] | None:
    """Authenticate the window profile independently of the producer's tensor claim."""
    if (width <= 0 or height <= 0 or width > source_width or height > source_height or
            (width, height) == (source_width, source_height)):
        return None
    grid = _capture_grid_relation(tensor_width, tensor_height)
    if grid is None:
        return None
    if grid[1] == 1:
        # Historical coarse-only captures used the desktop profile even for an ROI.
        return capture_grid_relation_for_source(
            source_width, source_height, tensor_width, tensor_height)
    desktop = expected_capture_grid_for_source(source_width, source_height, scale=1)
    if desktop is None:
        return None
    # Compare exact integer fill ratios. Equal scores prefer the desktop, then the first
    # profile in calibration order. A set iteration or rounded float can change that choice.
    best = None
    best_cells, best_area = 0, 1
    for shape in _PRODUCTION_CALIBRATION.calibrated_input_shapes:
        left, top, right, bottom = _window_content(width, height, *shape)
        cells = (right - left) * (bottom - top)
        area = shape[0] * shape[1]
        if (cells * best_area > best_cells * area or
                (cells * best_area == best_cells * area and shape == desktop)):
            best, best_cells, best_area = shape, cells, area
    return grid if best == grid[2:] else None


def _plan_host_sbs_v2_window_region(
        semantic: tuple[int, int, int, int], source_width: int, source_height: int,
        tensor_width: int, tensor_height: int
) -> tuple[tuple[int, int, int, int], tuple[int, int, int, int], float] | None:
    """Recompute the selected window profile and double the exact coarse content edges."""
    left, top, right, bottom = semantic
    if left < 0 or top < 0 or right > source_width or bottom > source_height:
        return None
    width, height = right - left, bottom - top
    grid = _window_grid_relation(
        source_width, source_height, width, height, tensor_width, tensor_height)
    if grid is None:
        return None
    _, scale, plan_width, plan_height = grid
    coarse_content = _window_content(width, height, plan_width, plan_height)
    x0, y0, x1, y1 = coarse_content
    content_area = (x1 - x0) * (y1 - y0)
    padded_fraction = _float32(
        1.0 - content_area / (plan_width * plan_height))
    content = tuple(scale * value for value in coarse_content)
    return semantic, content, padded_fraction


def validate_depth_input_region_document(
        document: Any, *, matched_frame_id: int | None = None,
        source_width: int | None = None, source_height: int | None = None,
        tensor_width: int | None = None, tensor_height: int | None = None) -> Dict[str, Any]:
    """Validate the authoritative analysis domain and its full-source renderer placement."""

    if not isinstance(document, dict) or set(document) != {
            "schema", "capture", "role", "matched_frame_id", "mode",
            "coordinate_space", "analysis", "renderer", "authorization"}:
        raise ValueError("depth_input_region.json has an unknown layout")
    if document.get("schema") != DEPTH_INPUT_REGION_SCHEMA:
        raise ValueError("depth_input_region.json has an unknown serialization schema")
    if document.get("capture") != (
            "same matched source/color/model/depth/render frame as the parent Dump 3D package"):
        raise ValueError("depth_input_region.json has unknown capture semantics")
    if document.get("role") != (
            "authoritative analysis-domain placement and live-render embedding contract"):
        raise ValueError("depth_input_region.json claims unknown authority")

    frame_id = _uint64(document.get("matched_frame_id"), "depth input matched frame id")
    if frame_id == 0 or (matched_frame_id is not None and frame_id != matched_frame_id):
        raise ValueError("depth_input_region.json does not match the parent frame")
    mode = document.get("mode")
    if mode not in {"full-source", "window-region"}:
        raise ValueError("depth_input_region.json has an unknown analysis mode")

    coordinate = document.get("coordinate_space")
    if not isinstance(coordinate, dict) or set(coordinate) != {
            "name", "rect_semantics", "source_extent_px", "semantic_rect_px",
            "inference_rect_px"}:
        raise ValueError("depth_input_region.json has an unknown coordinate layout")
    if (coordinate.get("name") != "matched-source-pixels" or
            coordinate.get("rect_semantics") != "half-open [left, top, right, bottom)"):
        raise ValueError("depth_input_region.json has unknown rectangle semantics")
    width, height = _pixel_extent(
        coordinate.get("source_extent_px"), "depth input source extent")
    if ((source_width is not None and width != source_width) or
            (source_height is not None and height != source_height)):
        raise ValueError("depth_input_region.json source extent does not match the dump")
    inference = _pixel_rect(
        coordinate.get("inference_rect_px"), "depth input inference rectangle")
    if inference[2] > width or inference[3] > height:
        raise ValueError("depth_input_region.json inference rectangle is outside the source")
    semantic_value = coordinate.get("semantic_rect_px")
    semantic = None if semantic_value is None else _pixel_rect(
        semantic_value, "depth input semantic rectangle")
    if semantic is not None and (semantic[2] > width or semantic[3] > height):
        raise ValueError("depth_input_region.json semantic rectangle is outside the source")

    authorization_value = document.get("authorization")
    authorization = None
    if authorization_value is not None:
        if not isinstance(authorization_value, dict) or set(authorization_value) != {
                "authority_kind", "observer_generation", "hwnd", "process_id",
                "document_id", "video_id"}:
            raise ValueError("depth_input_region.json has an unknown authorization layout")
        authority_kind = authorization_value.get("authority_kind")
        if authority_kind not in WINDOW_REGION_AUTHORITY_KINDS:
            raise ValueError("depth_input_region.json has an unknown authority kind")
        hwnd, hwnd_value = _canonical_hwnd(
            authorization_value.get("hwnd"), "depth input HWND")
        authorization = {
            "authority_kind": authority_kind,
            "observer_generation": _uint64(
                authorization_value.get("observer_generation"), "observer generation"),
            "hwnd": hwnd_value,
            "hwnd_text": hwnd,
            "process_id": _uint32(authorization_value.get("process_id"), "process id"),
            "document_id": _int32(authorization_value.get("document_id"), "document id"),
            "video_id": _int32(authorization_value.get("video_id"), "video id"),
        }
        if (authorization["observer_generation"] == 0 or authorization["hwnd"] == 0 or
                authorization["process_id"] == 0):
            raise ValueError("depth_input_region.json has incomplete ROI authorization")
        has_dom_identity = authorization["document_id"] != 0 and authorization["video_id"] != 0
        if authority_kind == "chromium-video" and not has_dom_identity:
            raise ValueError("depth_input_region.json has incomplete Chromium ROI authorization")
        if authority_kind == "foreground-client" and (
                authorization["document_id"] != 0 or authorization["video_id"] != 0):
            raise ValueError("depth_input_region.json foreground authority carries DOM identity")

    analysis = document.get("analysis")
    if not isinstance(analysis, dict) or set(analysis) != {
            "analysis_generation", "tensor_extent_px", "tensor_content_rect_px",
            "padded_area_fraction", "fit_method", "crop_method",
            "scene_analysis_domain", "input_domain_reset"}:
        raise ValueError("depth_input_region.json has an unknown analysis layout")
    generation = _uint64(analysis.get("analysis_generation"), "analysis generation")
    tensor_w, tensor_h = _pixel_extent(
        analysis.get("tensor_extent_px"), "depth input tensor extent")
    if ((tensor_width is not None and tensor_w != tensor_width) or
            (tensor_height is not None and tensor_h != tensor_height)):
        raise ValueError("depth_input_region.json tensor extent does not match dumped geometry")
    if (mode == "full-source" and
            capture_grid_relation_for_source(width, height, tensor_w, tensor_h) is None):
        raise ValueError(
            "depth_input_region.json tensor extent does not match the exact source-derived "
            "calibrated DAV2 or single-high convex-2x grid")
    tensor_content = _pixel_rect(
        analysis.get("tensor_content_rect_px"), "depth input tensor content rectangle")
    if tensor_content[2] > tensor_w or tensor_content[3] > tensor_h:
        raise ValueError("depth input tensor content rectangle is outside its tensor")
    padded_fraction = _finite_number(
        analysis.get("padded_area_fraction"), "padded area fraction")
    if not isinstance(analysis.get("input_domain_reset"), bool):
        raise ValueError("depth_input_region.json input_domain_reset must be boolean")

    renderer = document.get("renderer")
    if not isinstance(renderer, dict) or set(renderer) != {
            "final_parallax_units", "full_source_parallax_scale",
            "inside_inference_rect", "outside", "source_sampling", "inverse_iterations"}:
        raise ValueError("depth_input_region.json has an unknown renderer layout")
    scale = _finite_number(
        renderer.get("full_source_parallax_scale"), "full-source parallax scale")
    if (renderer.get("inside_inference_rect") != "no taper" or
            renderer.get("source_sampling") !=
            "full matched source; never clamp to inference rectangle" or
            renderer.get("inverse_iterations") != 11):
        raise ValueError("depth_input_region.json has unknown renderer semantics")

    inference_width = inference[2] - inference[0]
    inference_height = inference[3] - inference[1]
    if mode == "full-source":
        if (semantic is not None or authorization is not None or
                inference != (0, 0, width, height) or generation != 0 or
                tensor_content != (0, 0, tensor_w, tensor_h) or
                padded_fraction != 0.0 or analysis.get("fit_method") != "full-tensor" or
                analysis.get("crop_method") != "full-source" or
                analysis.get("scene_analysis_domain") != "full-source" or
                renderer.get("final_parallax_units") != "full-source-u" or
                scale != 1.0 or renderer.get("outside") is not None):
            raise ValueError("depth_input_region.json has inconsistent full-source semantics")
    else:
        if (semantic is None or authorization is None or generation == 0 or
                inference == (0, 0, width, height)):
            raise ValueError("depth_input_region.json has incomplete window-region authority")
        expected_plan = _plan_host_sbs_v2_window_region(
            semantic, width, height, tensor_w, tensor_h)
        if expected_plan is None:
            raise ValueError(
                "depth_input_region.json tensor extent does not match the exact source-derived "
                "window profile")
        if expected_plan[0] != inference or expected_plan[1] != tensor_content:
            raise ValueError(
                "depth_input_region.json is not the deterministic authenticated integer contain fit")
        expected_padding = expected_plan[2]
        expected_scale, expected_vertical_slope = _roi_renderer_constants(
            inference, width, height, tensor_content)
        if (padded_fraction < 0.0 or padded_fraction >= 1.0 or
                padded_fraction != expected_padding or
                analysis.get("fit_method") !=
                "centered-integer-contain-with-edge-replicated-excluded-padding" or
                analysis.get("crop_method") != "direct retained-source rectangle sampling" or
                analysis.get("scene_analysis_domain") != "inference-rectangle-only" or
                renderer.get("final_parallax_units") != "roi-local-source-u" or
                scale != expected_scale):
            raise ValueError("depth_input_region.json has inconsistent window-region analysis")
        outside = renderer.get("outside")
        if not isinstance(outside, dict) or set(outside) != {
                "construction", "horizontal_slope_source_u_per_source_u",
                "vertical_slope_source_u_per_source_v", "beyond_collar"}:
            raise ValueError("depth_input_region.json has an unknown exterior collar layout")
        horizontal_slope = _finite_number(
            outside.get("horizontal_slope_source_u_per_source_u"),
            "horizontal collar slope")
        vertical_slope = _finite_number(
            outside.get("vertical_slope_source_u_per_source_v"),
            "vertical collar slope")
        if (outside.get("construction") != "signed soft-threshold collar" or
                outside.get("beyond_collar") != "exact zero parallax" or
                horizontal_slope != _float32(_DEFAULTS.max_horizontal_slope) or
                vertical_slope != expected_vertical_slope):
            raise ValueError("depth_input_region.json has inconsistent exterior collar semantics")

    return {
        "matched_frame_id": frame_id,
        "mode": mode,
        "source_width": width,
        "source_height": height,
        "semantic_rect": semantic,
        "inference_rect": inference,
        "inference_width": inference_width,
        "inference_height": inference_height,
        "tensor_width": tensor_w,
        "tensor_height": tensor_h,
        "analysis_generation": generation,
        "authorization": authorization,
        "tensor_content_rect": tensor_content,
        "padded_area_fraction": padded_fraction,
        "input_domain_reset": analysis["input_domain_reset"],
        "full_source_parallax_scale": scale,
        "horizontal_slope_source_u_per_source_u": (
            None if mode == "full-source" else horizontal_slope),
        "vertical_slope_source_u_per_source_v": (
            None if mode == "full-source" else vertical_slope),
    }


def validate_v2_dump_manifest_document(document: Any) -> Dict[str, Any]:
    """Validate a supported V2 geometry fragment of ``dump_manifest.json``.

    The full package contains color/model metadata owned by other contracts. This reader
    deliberately validates only the candidate -> vertical envelopes/share -> row-majorant chain,
    its analysis domain, and every authenticated
    intermediate.
    """

    if (not isinstance(document, dict) or
            document.get("schema") != DUMP_MANIFEST_SCHEMA):
        raise ValueError("dump_manifest.json has an unknown serialization schema")
    if (document.get("capture_status") != "complete" or
            document.get("published_atomically") is not True):
        raise ValueError("dump_manifest.json is not a complete atomic publication")
    timestamp = _uint64(document.get("matched_observation_timestamp_us"),
                        "dump matched observation timestamp")
    if timestamp == 0:
        raise ValueError("dump matched observation timestamp must be nonzero")
    schema = document["schema"]
    renderer = document.get("renderer")
    v2_state_entry = document.get("parallax_v2_state")
    artifacts = document.get("artifacts")
    dimensions = document.get("dimensions")
    if not all(isinstance(value, dict) for value in
               (renderer, v2_state_entry, artifacts, dimensions)):
        raise ValueError("dump_manifest.json is missing its V2 geometry objects")
    if "actual_original_legacy_M.u32" in artifacts:
        raise ValueError("dump_manifest.json advertises retired render-only legacy t8 mask")

    preview_contract = document.get("float_previews")
    if preview_contract != {
            "packaged": False,
            "generator": "tools/sbsbench/generate_dump_previews.py",
            "normalization": "finite p2-p98 computed on demand"}:
        raise ValueError("dump_manifest.json has an invalid on-demand preview contract")
    packaged_png_allowlist = {
        "source.png", "depth_input_source.png", "sbs.png", "warp_mask.png"}
    if {"actual_draw_evidence.json", "focus_text_routes.u8", "focus_text_counts.u32"} <= artifacts.keys():
        packaged_png_allowlist.add("focus_text.png")
    for name in artifacts:
        if ((name.endswith(".png") and name not in packaged_png_allowlist) or
                (name.endswith("_shape.json") and name != "model_input_shape.json") or
                name.startswith("warp_depth")):
            raise ValueError(
                f"dump_manifest.json advertises retired schema-38 artifact {name}")

    shader = coordinate_contract.SHADER_IMPLEMENTATION
    expected_state_shader = {
        "source_closure_schema": shader.source_closure_schema,
        "source_compile_flags": shader.source_compile_flags,
        "source_macro_count": shader.source_macro_count,
        "source_closure_sha256": shader.source_closure_sha256,
    }
    if (set(v2_state_entry) != {"shader_source", "state"} or
            v2_state_entry.get("shader_source") != expected_state_shader):
        raise ValueError("dump_manifest.json has an invalid V2 state attribution")
    v2_state_summary = _validate_v2_state_manifest_summary(v2_state_entry.get("state"))

    state_descriptor = _required_hashed_artifact(
        artifacts, "v2_state.json", "V2 state")
    stats_descriptor = _required_hashed_artifact(
        artifacts, "v2_frame_stats.json", "V2 frame-statistics")
    if (state_descriptor.get("stage") !=
            "parallax-v2 shot calibration and attenuation state" or
            stats_descriptor.get("stage") != "parallax-v2 current-frame moments"):
        raise ValueError("dump_manifest.json has invalid V2 state artifact attribution")

    input_summary = document.get("depth_input_region")
    input_descriptor = artifacts.get("depth_input_region.json")
    input_preview_descriptor = artifacts.get("depth_input_source.png")
    expected_input_preview_description = (
        "Spatially exact full-source preview or post-completion reconstruction of the logical "
        "ROI source. Live ROI preprocessing samples the retained full matched texture directly; "
        "this transfer-aware PNG is diagnostic only, while model_input.f32 is numeric authority."
    )
    if (not isinstance(input_summary, dict) or set(input_summary) != {
            "available", "artifact", "mode", "geometry_authority", "renderer_authority"} or
            input_summary.get("available") is not True or
            input_summary.get("artifact") != "depth_input_region.json" or
            input_summary.get("mode") not in {"full-source", "window-region"} or
            input_summary.get("geometry_authority") is not True or
            input_summary.get("renderer_authority") is not True or
            not isinstance(input_descriptor, dict) or set(input_descriptor) != {
                "available", "required", "stage", "description", "sha256"} or
            input_descriptor.get("available") is not True or
            input_descriptor.get("required") is not True or
            input_descriptor.get("stage") != "depth analysis input region" or
            not isinstance(input_descriptor.get("description"), str) or
            not input_descriptor["description"] or
            not _is_sha256_hex(input_descriptor.get("sha256")) or
            not isinstance(input_preview_descriptor, dict) or
            set(input_preview_descriptor) != {"available", "required", "stage", "description"} or
            input_preview_descriptor.get("available") is not True or
            input_preview_descriptor.get("required") is not False or
            input_preview_descriptor.get("stage") != "model-depth input source preview" or
            input_preview_descriptor.get("description") !=
            expected_input_preview_description):
        raise ValueError("dump_manifest.json has an invalid depth-input-region contract")
    input_mode = input_summary["mode"]
    subtitle_conditioning = _validate_subtitle_conditioning_manifest(
        document, artifacts)
    subtitle_live = subtitle_conditioning["live"]
    gpu_trace = _validate_gpu_trace_manifest(document, artifacts)
    selected_map = document.get("selected_map")
    if (not isinstance(selected_map, dict) or
            type(selected_map.get("render_enabled")) is not bool or
            {name: value for name, value in selected_map.items() if name != "render_enabled"} !=
            coordinate_contract.SELECTED_MAP):
        raise ValueError("dump_manifest.json has an invalid ordinary Base selected-map contract")
    final_parallax = _validate_final_parallax_manifest(document)
    warp_map = _validate_warp_map_manifest(
        document, artifacts, dimensions, input_mode,
        v2_state_summary["joint_plane_mode"])

    selected = renderer.get("parallax_v2_render_selected")
    if not isinstance(selected, bool):
        raise ValueError("dump_manifest.json has invalid V2 availability flags")
    if not selected:
        raise ValueError("dump_manifest.json does not select the V2 renderer")
    requested = renderer.get("parallax_v2_render_requested")
    mapping_matches = renderer.get("mapping_artifacts_match_selected_renderer")
    actual_renderer = renderer.get("actual_draw_renderer")
    if (actual_renderer != {"schema": 2, "kind": "ordinary-base-v1", "source_closure_sha256": "",
                            "mapping_role": "authenticated Base inverse diagnostic",
                            "evidence_artifact": "actual_draw_evidence.json"}
            or type(actual_renderer["schema"]) is not int):
        raise ValueError("actual draw renderer has an unknown source or map attribution")
    if (not isinstance(requested, bool) or
            not isinstance(mapping_matches, bool) or
            not requested or
            mapping_matches != warp_map["available"]):
        raise ValueError("dump_manifest.json has invalid V2 renderer request attribution")

    expected_position = ('ordinary Base inverse + depth_input_region embedding' if input_mode == "window-region" else 'ordinary Base inverse')
    expected_authority = (
        "authenticated ordinary Base inverse with depth-input-region embedding"
        if input_mode == "window-region" else
        "authenticated-ordinary-base-inverse"
    )
    expected_inverse = (
        "at-most-11-step authenticated Base inverse; no subtitle selector or synthetic fill"
    )
    expected_coordinate_role = (
        "v2_coordinate is diagnostic only; it has no renderer authority"
    )
    _require_current_live_shader_source(document)
    expected_vertical_role = (
        "least column-wise upper envelope v+ >= candidate with adjacent-row source-U change <= "
        "max_vertical_shear/content_width; diagnostic evidence only"
    )
    expected_conditioned_role = (
        "fixed 75/25 share of column upper/lower envelopes; may raise or lower candidate and "
        "feeds the row majorant"
    )
    expected_final_role = (
        "the ordinary inverse samples the slope-limited eye field including any text groups")
    expected_collar_defocus = {
        "enabled": False,
        "role": ("disabled after live hand-boundary halo regression; live color uses one "
                 "linear sample at the inverse-warped coordinate"),
        "kernel": "none",
        "hdr": "native source sample; no clamp, tone map, or gamma conversion",
    }
    if (renderer.get("authority") != expected_authority or
            renderer.get("parallax_v2_inverse") != expected_inverse or
            renderer.get("live_shader_source") is None or
            renderer.get("parallax_v2_coordinate_role") != expected_coordinate_role or
            renderer.get("parallax_v2_position_field") != expected_position or
            renderer.get("parallax_v2_vertical_majorant_role") != expected_vertical_role or
            renderer.get("parallax_v2_vertical_conditioned_role") !=
            expected_conditioned_role or
            renderer.get("parallax_v2_conditioner_role") != expected_final_role or
            renderer.get("collar_defocus") != expected_collar_defocus):
        raise ValueError("dump_manifest.json has unknown V2 conditioner attribution")

    expected_artifacts = {
        "v2_coordinate.f32": (
            "parallax-v2 canonical coordinate diagnostic", True),
        "v2_candidate_parallax.f32": (
            "parallax-v2 pre-limiter candidate displacement", True),
        "v2_vertical_majorant.f32": (
            "parallax-v2 vertical shear-limiter intermediate", False),
        "v2_vertical_conditioned.f32":
            ("parallax-v2 orientation-selective vertical conditioner", False),
        "v2_final_parallax.f32": (
            "parallax-v2 final displacement field of the scene", True),
    }
    for name, (stage, required) in expected_artifacts.items():
        descriptor = artifacts.get(name)
        # Exact geometry fields carry a mandatory SHA-256 of the written bytes; a manifest
        # that describes a geometry field without binding its content is invalid.
        hashed = name.endswith(".f32")
        expected_keys = {"available", "required", "stage", "description"}
        if hashed:
            expected_keys = expected_keys | {"sha256"}
        if (not isinstance(descriptor, dict) or
                set(descriptor) != expected_keys or
                descriptor.get("available") is not True or
                descriptor.get("required") is not required or
                descriptor.get("stage") != stage or
                not isinstance(descriptor.get("description"), str) or
                not descriptor["description"]):
            raise ValueError(
                "dump_manifest.json has an invalid V2 geometry artifact contract")
        if hashed and not _is_sha256_hex(descriptor.get("sha256")):
            raise ValueError(
                "dump_manifest.json geometry artifact lacks a valid content sha256")
    dimension_names = _GEOMETRY_CHAIN_FIELDS
    geometry_dimensions = [dimensions.get(name) for name in dimension_names]
    if any(not isinstance(value, dict) for value in geometry_dimensions):
        raise ValueError("dump_manifest.json omits an active V2 geometry dimension")
    expected_dimensions = geometry_dimensions[0]
    if (set(expected_dimensions) != {"width", "height", "format", "format_value"} or
            type(expected_dimensions["width"]) is not int or
            type(expected_dimensions["height"]) is not int or
            expected_dimensions["width"] <= 0 or expected_dimensions["height"] <= 0 or
            expected_dimensions["format"] != "DXGI_FORMAT_R32_FLOAT" or
            expected_dimensions["format_value"] != 41 or
            any(value != expected_dimensions for value in geometry_dimensions[1:])):
        raise ValueError("dump_manifest.json V2 geometry dimensions disagree")

    geometry_width = expected_dimensions["width"]
    geometry_height = expected_dimensions["height"]
    capture_grid = _capture_grid_relation(geometry_width, geometry_height)
    if capture_grid is None:
        raise ValueError(
            "active V2 geometry is neither calibrated DAV2 nor an exact single-high grid")
    composite_runtime = document.get("composite_runtime_provenance")
    if capture_grid[0] == "single-high-convex2x":
        raw_proof = document.get(coordinate_contract.CAPTURE_PROVENANCE_KEY)
        expected_dav2 = (
            raw_proof.get("onnx_sha256") if isinstance(raw_proof, dict) else None)
        expected_preprocess = (
            raw_proof.get("preprocess_source_closure_sha256")
            if isinstance(raw_proof, dict) else None)
        validate_composite_runtime_provenance(
            composite_runtime,
            expected_dav2_onnx_sha256=expected_dav2,
            expected_preprocess_source_closure_sha256=expected_preprocess,
            capture_manifest=document)
    elif composite_runtime is not None:
        raise ValueError(
            "legacy DAV2 dump must not claim fused composite runtime provenance")
    if subtitle_live and not coordinate_contract.text_mask_field_is_calibrated(
            geometry_width, geometry_height):
        raise ValueError(
            "active text protection requires a calibrated live field")
    model_dimensions = dimensions.get("model_input")
    raw_dimensions = dimensions.get("raw_depth")
    source_dimensions = dimensions.get("source")
    analysis_source_dimensions = dimensions.get("analysis_source")
    if (not isinstance(model_dimensions, dict) or
            set(model_dimensions) != {"width", "height", "channels", "layout", "dtype"} or
            model_dimensions.get("width") != geometry_width or
            model_dimensions.get("height") != geometry_height or
            model_dimensions.get("channels") != 3 or
            model_dimensions.get("layout") != "NCHW" or
            model_dimensions.get("dtype") != "float32-le" or
            not isinstance(raw_dimensions, dict) or
            set(raw_dimensions) != {"width", "height", "format"} or
            raw_dimensions.get("width") != geometry_width or
            raw_dimensions.get("height") != geometry_height or
            raw_dimensions.get("format") != "float32-le structured buffer"):
        raise ValueError("dump_manifest.json crop-local tensor dimensions disagree")
    expected_texture_keys = {"width", "height", "format", "format_value"}
    if (not isinstance(source_dimensions, dict) or
            set(source_dimensions) != expected_texture_keys or
            not isinstance(analysis_source_dimensions, dict) or
            set(analysis_source_dimensions) != expected_texture_keys or
            type(source_dimensions.get("width")) is not int or
            type(source_dimensions.get("height")) is not int or
            source_dimensions["width"] <= 0 or source_dimensions["height"] <= 0 or
            type(analysis_source_dimensions.get("width")) is not int or
            type(analysis_source_dimensions.get("height")) is not int or
            analysis_source_dimensions["width"] <= 0 or
            analysis_source_dimensions["height"] <= 0 or
            (source_dimensions["format"], source_dimensions["format_value"]) not in {
                ("DXGI_FORMAT_B8G8R8A8_UNORM", 87),
                ("DXGI_FORMAT_B8G8R8X8_UNORM", 88),
                ("DXGI_FORMAT_R8G8B8A8_UNORM", 28),
                ("DXGI_FORMAT_R16G16B16A16_FLOAT", 10)} or
            analysis_source_dimensions["format"] != source_dimensions["format"] or
            analysis_source_dimensions["format_value"] !=
            source_dimensions["format_value"]):
        raise ValueError("dump_manifest.json has invalid analysis-source dimensions")
    for label, extent in (
            ("source", source_dimensions),
            ("analysis-source", analysis_source_dimensions)):
        extent_width = extent["width"]
        extent_height = extent["height"]
        if not source_raster_within_budget(extent_width, extent_height):
            raise ValueError(
                f"dump_manifest.json {label} dimensions exceed supported Host SBS V2 bounds")
    if input_mode == "window-region":
        source_capture_grid = _window_grid_relation(
            source_dimensions["width"], source_dimensions["height"],
            analysis_source_dimensions["width"], analysis_source_dimensions["height"],
            geometry_width, geometry_height)
    else:
        source_capture_grid = capture_grid_relation_for_source(
            source_dimensions["width"], source_dimensions["height"],
            geometry_width, geometry_height)
    if source_capture_grid is None:
        raise ValueError(
            "active V2 geometry does not match the exact source-derived production profile")
    capture_grid = source_capture_grid
    if "v2_base_final_parallax" in dimensions:
        raise ValueError("dump_manifest.json describes a second scene field in the producer")

    region_summary = document.get("window_region")
    region_descriptor = artifacts.get("window_region.json")
    region_available = False
    if (not isinstance(region_summary, dict) or set(region_summary) != {
            "available", "artifact", "observer_status", "mapping_status",
            "geometry_authority", "renderer_authority"} or
            not isinstance(region_descriptor, dict)):
        raise ValueError("dump_manifest.json has an invalid window-region contract")
    region_available = region_summary.get("available")
    region_observer_status = region_summary.get("observer_status")
    region_mapping_status = region_summary.get("mapping_status")
    region_required = input_mode == "window-region"
    expected_region_descriptor_keys = {"available", "required", "stage", "description"}
    if region_required:
        expected_region_descriptor_keys.add("sha256")
    if (set(region_descriptor) != expected_region_descriptor_keys or
            not isinstance(region_available, bool) or
            region_descriptor.get("available") is not region_available or
            region_descriptor.get("required") is not region_required or
            region_descriptor.get("stage") != "matched-frame window region provenance" or
            not isinstance(region_descriptor.get("description"), str) or
            not region_descriptor["description"] or
            region_summary.get("artifact") != (
                "window_region.json" if region_available else None) or
            not isinstance(region_observer_status, str) or not region_observer_status or
            not isinstance(region_mapping_status, str) or not region_mapping_status or
            (region_required and (
                not region_available or region_observer_status != "ok" or
                region_mapping_status != "ok" or
                not _is_sha256_hex(region_descriptor.get("sha256")))) or
            region_summary.get("geometry_authority") is not False or
            region_summary.get("renderer_authority") is not False):
        raise ValueError("dump_manifest.json has an inconsistent window-region contract")
    if region_observer_status == "ok-fullscreen":
        if (not region_available or region_mapping_status != "ok" or
                input_mode != "full-source"):
            raise ValueError(
                "ok-fullscreen Chromium evidence requires available mapped provenance, "
                "and full-source depth input")
    return {
        "manifest_schema": schema,
        "matched_observation_timestamp_us": timestamp,
        "mapping_artifacts_match_selected_renderer": mapping_matches,
        "actual_draw_renderer": actual_renderer,
        "position_field": expected_position,
        "subtitle_render_enabled": selected_map["render_enabled"],
        "capture_grid_kind": capture_grid[0],
        "capture_grid_scale": capture_grid[1],
        "embedded_dav2_width": capture_grid[2],
        "embedded_dav2_height": capture_grid[3],
        "composite_runtime_authenticated": composite_runtime is not None,
        "depth_input_mode": input_mode,
        "position_authority": (
            ["v2_final_parallax"] +
            ([_SUBTITLE_ARTIFACT_DIMENSIONS["band"],
              _SUBTITLE_ARTIFACT_DIMENSIONS["identity"], "render_source"]
             if subtitle_live else []) +
            (["depth_input_region"] if input_mode == "window-region" else [])),
        "window_region_available": region_available,
        "window_region_observer_status": region_observer_status,
        "window_region_mapping_status": region_mapping_status,
        "subtitle_conditioning": subtitle_conditioning,
        "gpu_trace": gpu_trace,
        "final_parallax": final_parallax,
        "warp_map": warp_map,
        "v2_state_summary": v2_state_summary,
    }


def verify_v2_dump_geometry(dump_dir: Any) -> Dict[str, Any]:
    """Verify a dump directory's geometry evidence against its own manifest.

    Checks, fail-closed:
      1. every chain field's ``.f32`` bytes hash to the manifest descriptor's ``sha256``;
      2. every field matches the manifest geometry dimensions and is entirely finite;
      3. the conditioning chain is internally consistent with the contract's serial/Q30 branches:
         ``vertical_majorant``/``vertical_conditioned``/``final_parallax`` are bitwise equal to
         the recurrences recomputed from ``candidate``; the draw does not modify Base;
      4. when text is protected, the plane state, the condition the draw reads, the mask's
         identity, the band and the exact rendered source agree with the completed observation.

    Returns a summary dict on success; raises ``ValueError`` on the first violation.
    """

    import hashlib
    import json
    import os

    import numpy as np

    manifest_path = os.path.join(os.fspath(dump_dir), "dump_manifest.json")
    with open(manifest_path, encoding="utf-8") as handle:
        manifest = json.load(handle)
    fragment = validate_v2_dump_manifest_document(manifest)

    dimensions = manifest["dimensions"]["v2_final_parallax"]
    height, width = int(dimensions["height"]), int(dimensions["width"])
    artifacts = manifest["artifacts"]

    source_dimensions = manifest["dimensions"].get("source")
    analysis_source_dimensions = manifest["dimensions"].get("analysis_source")
    if not isinstance(source_dimensions, dict) or not isinstance(analysis_source_dimensions, dict):
        raise ValueError("dump manifest lacks source/analysis-source dimensions")
    source_width = _uint32(source_dimensions.get("width"), "dump source width")
    source_height = _uint32(source_dimensions.get("height"), "dump source height")
    frame_id = _uint64(manifest.get("matched_frame_id"), "dump manifest matched frame id")
    if source_width == 0 or source_height == 0 or frame_id == 0:
        raise ValueError("dump_manifest.json has invalid matched source geometry")

    def read_hashed_json_artifact(name: str) -> tuple[bytes, Dict[str, Any]]:
        path = os.path.join(os.fspath(dump_dir), name)
        try:
            with open(path, "rb") as handle:
                payload = handle.read()
            document = json.loads(payload.decode("utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
            raise ValueError(f"{name} is missing or malformed") from error
        if not isinstance(document, dict):
            raise ValueError(f"{name} must contain a JSON object")
        descriptor = artifacts[name]
        if hashlib.sha256(payload).hexdigest() != descriptor["sha256"]:
            raise ValueError(f"{name} content hash mismatch")
        return payload, document

    _, v2_state_document = read_hashed_json_artifact("v2_state.json")
    v2_state = validate_v2_state_document(v2_state_document)
    _, v2_stats_document = read_hashed_json_artifact("v2_frame_stats.json")
    v2_stats = validate_v2_frame_stats_document(v2_stats_document)
    expected_frame_valid = v2_frame_valid_from_statistics(
        v2_state_document, v2_stats)
    if (v2_state["frame_valid"] > 0.5) != expected_frame_valid:
        raise ValueError("V2 state disagrees with its exact-frame statistics")
    expected_v2_summary = dict(v2_state_document["decoded"])
    expected_v2_summary["raw_coordinate_scale"] = (
        v2_state_document["constants"]["raw_coordinate_scale"])
    summary = fragment["v2_state_summary"]
    if any(
        (not _same_serialized_number(summary.get(key), value)
         if key in _DECODED_FLOAT_KEYS or key == "raw_coordinate_scale"
         else summary.get(key) != value)
        for key, value in expected_v2_summary.items()
    ):
        raise ValueError("dump manifest V2 state summary disagrees with v2_state.json")

    input_region_path = os.path.join(os.fspath(dump_dir), "depth_input_region.json")
    try:
        with open(input_region_path, "rb") as handle:
            input_region_payload = handle.read()
        input_region_document = json.loads(input_region_payload.decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("depth_input_region.json is missing or malformed") from error
    input_region_digest = hashlib.sha256(input_region_payload).hexdigest()
    if input_region_digest != artifacts["depth_input_region.json"]["sha256"]:
        raise ValueError("depth_input_region.json content hash mismatch")
    input_region = validate_depth_input_region_document(
        input_region_document,
        matched_frame_id=frame_id,
        source_width=source_width,
        source_height=source_height,
        tensor_width=width,
        tensor_height=height,
    )
    if input_region["mode"] != fragment["depth_input_mode"]:
        raise ValueError("depth-input-region mode disagrees with the manifest")
    if (analysis_source_dimensions.get("width") != input_region["inference_width"] or
            analysis_source_dimensions.get("height") != input_region["inference_height"]):
        raise ValueError("analysis-source dimensions disagree with depth_input_region.json")
    content_left, content_top, content_right, content_bottom = (
        input_region["tensor_content_rect"])
    expected_stats_texel_count = float(
        (content_right - content_left) * (content_bottom - content_top))
    if v2_stats["texel_count"] != expected_stats_texel_count:
        raise ValueError("V2 statistics disagree with the exact analysis content")
    gpu_trace = _verify_gpu_trace_artifacts(
        dump_dir,
        manifest,
        input_region=input_region,
        field_width=width,
        field_height=height,
    )

    window_region = None
    if fragment["window_region_available"]:
        region_path = os.path.join(os.fspath(dump_dir), "window_region.json")
        try:
            with open(region_path, "rb") as handle:
                region_payload = handle.read()
            region_document = json.loads(region_payload.decode("utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
            raise ValueError(
                "advertised window_region.json is missing or malformed") from error
        region_descriptor = artifacts["window_region.json"]
        if "sha256" in region_descriptor:
            region_digest = hashlib.sha256(region_payload).hexdigest()
            if region_digest != region_descriptor["sha256"]:
                raise ValueError("window_region.json content hash mismatch")
        window_region = validate_window_region_document(
            region_document,
            matched_frame_id=frame_id,
            source_width=source_width,
            source_height=source_height,
        )
    if input_region["mode"] == "window-region":
        if window_region is None:
            raise ValueError("window-region dump has no authenticated provenance")
        if input_region["semantic_rect"] != (
                window_region["left"], window_region["top"],
                window_region["right"], window_region["bottom"]):
            raise ValueError("depth input semantic rectangle disagrees with window provenance")
        authorization = input_region["authorization"]
        if authorization != {
                "authority_kind": window_region["authority_kind"],
                "observer_generation": window_region["generation"],
                "hwnd": window_region["hwnd"],
                "hwnd_text": window_region["hwnd_text"],
                "process_id": window_region["process_id"],
                "document_id": window_region["document_id"],
                "video_id": window_region["video_id"]}:
            raise ValueError("depth input authorization disagrees with window provenance")

    if fragment["window_region_observer_status"] == "ok-fullscreen":
        if window_region is None or window_region["authority_kind"] != "chromium-video":
            raise ValueError("ok-fullscreen dump has no matched Chromium provenance")
        if (window_region["left"], window_region["top"],
                window_region["right"], window_region["bottom"]) != (
                0, 0, source_width, source_height):
            raise ValueError(
                "ok-fullscreen window region is not the exact full source")
        if input_region["mode"] != "full-source":
            raise ValueError(
                "ok-fullscreen dump is not bound to the full-source analysis domain")

    subtitle_summary = _verify_subtitle_conditioning_artifacts(
        dump_dir,
        manifest,
        matched_frame_id=frame_id,
        analysis_generation=input_region["analysis_generation"],
        source_width=input_region["inference_width"],
        source_height=input_region["inference_height"],
        field_width=width,
        field_height=height,
        tensor_content=input_region["tensor_content_rect"],
        gpu_trace=gpu_trace,
        joint_plane_mode=v2_state["joint_plane_mode_bits"],
        requested_gain=v2_state_constant_float32(v2_state_document, "requested_gain"),
        v2_state=v2_state,
    )
    geometry_chain_fields = _GEOMETRY_CHAIN_FIELDS
    fields: Dict[str, Any] = {}
    for name in geometry_chain_fields:
        payload = _read_hashed_artifact(
            dump_dir, artifacts, name + ".f32")
        values = np.frombuffer(payload, dtype="<f4")
        if values.size != width * height:
            raise ValueError(f"{name}.f32 has {values.size} texels; expected {width * height}")
        if not np.isfinite(values).all():
            raise ValueError(f"{name}.f32 contains non-finite values")
        fields[name] = values.reshape(height, width)
    candidate = fields["v2_candidate_parallax"]
    if v2_state["frame_valid"] == 0.0 and (
            np.any(fields["v2_coordinate"] != np.float32(0.0)) or
            np.any(candidate != np.float32(0.0))):
        raise ValueError("unavailable geometry must publish exact zero coordinate and candidate")

    # Exact replicas of the production serial/Q30 branches (validated bitwise against the GPU
    # intermediates; see docs/host-sbs.md#cliff-conditioning).
    content_left, content_top, content_right, content_bottom = (
        input_region["tensor_content_rect"])
    content_width = content_right - content_left
    majorant, conditioned, final = _replay_v2_limiter_fields(candidate, content_width)

    recurrence_fields = [
        ("v2_vertical_majorant", majorant),
        ("v2_vertical_conditioned", conditioned),
    ]
    recurrence_fields.append(("v2_final_parallax", final))
    for name, recomputed in recurrence_fields:
        if not np.array_equal(fields[name], recomputed):
            mismatch = float(np.max(np.abs(fields[name] - recomputed)))
            raise ValueError(
                f"{name}.f32 is not the exact recurrence/serial-Q30 limiter replay of the dumped candidate field "
                f"(max abs diff {mismatch})")

    exterior_zero = None
    if input_region["mode"] == "window-region":
        exterior_zero = _verify_roi_exterior_zero_warp_map(
            dump_dir,
            manifest,
            input_region,
            fields["v2_final_parallax"],
        )

    return {
        "width": width,
        "height": height,
        "texels": width * height,
        "chain_fields_verified": list(geometry_chain_fields),
        "depth_input_region_verified": True,
        "depth_input_region": input_region,
        "roi_exterior_zero_evidence": exterior_zero,
        "window_region_verified": window_region is not None,
        "window_region": window_region,
        "subtitle_conditioning": subtitle_summary,
        "gpu_trace": gpu_trace,
        "final_parallax_verified": True,
    }


def generate_float_artifact_previews(
        dump_dir: Any, artifact_name: str, output_dir: Any) -> Dict[str, Any]:
    """Generate diagnostic PNGs from one authenticated schema-46 ``.f32`` artifact.

    Preview files are deliberately written outside the atomic package contract. Scalar tensors
    receive finite-p2/p98 grayscale and jet views; ``model_input.f32`` receives an RGB view by
    reversing its authenticated ImageNet normalization without applying another sRGB transfer.
    """

    import hashlib
    import json
    import os
    from pathlib import Path

    import numpy as np
    from PIL import Image

    if (not isinstance(artifact_name, str) or not artifact_name.endswith(".f32") or
            Path(artifact_name).name != artifact_name):
        raise ValueError("preview artifact must be one package-local .f32 filename")
    root = Path(os.fspath(dump_dir))
    destination = Path(os.fspath(output_dir))
    resolved_root = root.resolve()
    resolved_destination = destination.resolve()
    if (resolved_destination == resolved_root or
            resolved_root in resolved_destination.parents):
        raise ValueError("preview output directory must be outside the atomic dump package")
    try:
        manifest = json.loads((root / "dump_manifest.json").read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise ValueError("dump_manifest.json is missing or malformed") from error
    validate_v2_dump_manifest_document(manifest)
    # A preview is presented as derived from an authenticated package, so validate the entire
    # required geometry/state transaction before creating any output, not just the requested file.
    verify_v2_dump_geometry(root)
    descriptor = manifest["artifacts"].get(artifact_name)
    if (not isinstance(descriptor, dict) or descriptor.get("available") is not True or
            not _is_sha256_hex(descriptor.get("sha256"))):
        raise ValueError("requested float artifact is not authenticated by this dump")
    try:
        payload = (root / artifact_name).read_bytes()
    except OSError as error:
        raise ValueError(f"{artifact_name} is missing") from error
    if hashlib.sha256(payload).hexdigest() != descriptor["sha256"]:
        raise ValueError(f"{artifact_name} content hash mismatch")

    stem = artifact_name[:-4]
    extent = manifest["dimensions"].get(stem)
    if not isinstance(extent, dict):
        raise ValueError(f"dump manifest has no dimensions for {artifact_name}")
    width = _uint32(extent.get("width"), f"{artifact_name} width")
    height = _uint32(extent.get("height"), f"{artifact_name} height")
    if width == 0 or height == 0:
        raise ValueError(f"{artifact_name} has empty dimensions")
    values = np.frombuffer(payload, dtype="<f4")

    if artifact_name == "model_input.f32":
        if (extent.get("channels") != 3 or extent.get("layout") != "NCHW" or
                values.size != width * height * 3):
            raise ValueError("model_input.f32 dimensions/layout disagree")
        shape_descriptor = _required_hashed_artifact(
            manifest["artifacts"], "model_input_shape.json", "model-input shape")
        if shape_descriptor.get("stage") != "model-input contract":
            raise ValueError(
                "dump_manifest.json has an invalid model-input shape artifact descriptor")
        try:
            shape_payload = (root / "model_input_shape.json").read_bytes()
            if hashlib.sha256(shape_payload).hexdigest() != shape_descriptor["sha256"]:
                raise ValueError("model_input_shape.json content hash mismatch")
            shape = json.loads(shape_payload.decode("utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
            raise ValueError("model_input_shape.json is missing or malformed") from error
        means = np.asarray(shape.get("imagenet_mean"), dtype=np.float32)
        stds = np.asarray(shape.get("imagenet_std"), dtype=np.float32)
        if (shape.get("width") != width or shape.get("height") != height or
                shape.get("dtype") != "float32-le" or shape.get("layout") != "NCHW" or
                shape.get("channels") != ["R", "G", "B"] or
                means.shape != (3,) or stds.shape != (3,) or
                not np.isfinite(means).all() or not np.isfinite(stds).all() or
                not np.all(stds > 0.0)):
            raise ValueError("model_input_shape.json has invalid ImageNet normalization")
        planes = values.reshape(3, height, width)
        rgb = np.moveaxis(planes * stds[:, None, None] + means[:, None, None], 0, 2)
        nonfinite = ~np.isfinite(rgb).all(axis=2)
        encoded = np.rint(np.clip(rgb, 0.0, 1.0) * 255.0).astype(np.uint8)
        encoded[nonfinite] = np.asarray([255, 0, 255], dtype=np.uint8)
        destination.mkdir(parents=True, exist_ok=True)
        path = destination / "model_input.png"
        Image.fromarray(encoded, mode="RGB").save(path)
        return {
            "artifact": artifact_name,
            "width": width,
            "height": height,
            "files": [str(path)],
            "normalization": "channel * imagenet_std + imagenet_mean; clamped to [0,1]",
        }

    if values.size != width * height:
        raise ValueError(f"{artifact_name} byte size disagrees with manifest dimensions")
    field = values.reshape(height, width)
    finite = field[np.isfinite(field)]
    if finite.size == 0:
        raise ValueError(f"{artifact_name} has no finite values")
    low, high = np.percentile(finite, (2.0, 98.0)).astype(np.float32)
    if not float(high) > float(low):
        low = np.float32(np.min(finite))
        high = np.float32(np.max(finite))
    if float(high) > float(low):
        normalized = np.clip((field - low) / (high - low), 0.0, 1.0)
    else:
        normalized = np.full(field.shape, np.float32(0.5), dtype=np.float32)
    invalid = ~np.isfinite(field)
    preview_values = np.where(invalid, np.float32(0.0), normalized)
    gray_values = np.rint(preview_values * 255.0).astype(np.uint8)
    gray = np.repeat(gray_values[:, :, None], 3, axis=2)
    jet = np.empty_like(gray)
    jet[:, :, 0] = np.rint(
        np.clip(1.5 - np.abs(4.0 * preview_values - 3.0), 0.0, 1.0) * 255.0)
    jet[:, :, 1] = np.rint(
        np.clip(1.5 - np.abs(4.0 * preview_values - 2.0), 0.0, 1.0) * 255.0)
    jet[:, :, 2] = np.rint(
        np.clip(1.5 - np.abs(4.0 * preview_values - 1.0), 0.0, 1.0) * 255.0)
    gray[invalid] = jet[invalid] = np.asarray([255, 0, 255], dtype=np.uint8)
    destination.mkdir(parents=True, exist_ok=True)
    gray_path = destination / f"{stem}.png"
    heat_path = destination / f"{stem}_heat.png"
    Image.fromarray(gray, mode="RGB").save(gray_path)
    Image.fromarray(jet, mode="RGB").save(heat_path)
    return {
        "artifact": artifact_name,
        "width": width,
        "height": height,
        "files": [str(gray_path), str(heat_path)],
        "normalization": "finite p2-p98",
        "preview_low": float(low),
        "preview_high": float(high),
    }


__all__ = [
    "DEPTH_INPUT_REGION_SCHEMA",
    "DIAGNOSTIC_SOURCE_CLOSURE_SHA256",
    "DUMP_MANIFEST_SCHEMA",
    "GPU_TRACE_CAPACITY",
    "GPU_TRACE_CONTRACT_SCHEMA",
    "GPU_TRACE_DECODED_SCHEMA",
    "GPU_TRACE_HEADER_OFFSETS",
    "GPU_TRACE_HEADER_WORD_COUNT",
    "GPU_TRACE_RECORD_OFFSETS",
    "GPU_TRACE_RECORD_TAG",
    "GPU_TRACE_RECORD_WORD_COUNT",
    "GPU_TRACE_RING_BYTE_COUNT",
    "GPU_TRACE_RING_SCHEMA",
    "GPU_TRACE_RING_TAG",
    "GPU_TRACE_RING_WORD_COUNT",
    "GPU_TRACE_SOURCE_CLOSURE_SHA256",
    "GPU_TRACE_TRANSACTION_WORD_COUNT",
    "LIVE_RENDERER_SOURCE_CLOSURE_SHA256",
    "V2_FRAME_STATS_DUMP_SCHEMA",
    "V2_STATE_DUMP_SCHEMA",
    "WINDOW_REGION_AUTHORITY_KINDS",
    "WINDOW_REGION_SCHEMA",
    "camera_center_integrity_bits",
    "camera_center_integrity_for_state_values",
    "adaptation_semantics_for_mode",
    "display_budget_for_mode",
    "generate_float_artifact_previews",
    "v2_frame_valid_from_statistics",
    "v2_state_constant_float32",
    "fit_host_sbs_v2_depth_tensor_shape",
    "source_raster_within_budget",
    "expected_capture_grid_for_source",
    "capture_grid_relation_for_source",
    "validate_depth_input_region_document",
    "validate_composite_runtime_provenance",
    "validate_gpu_trace_contract_document",
    "validate_gpu_trace_ring",
    "SUBTITLE_IDENTITY_RECIPE",
    "SUBTITLE_IDENTITY_SCHEMA",
    "SUBTITLE_IDENTITY_TAG",
    "SUBTITLE_IDENTITY_WORD_COUNT",
    "validate_subtitle_identity_words",
    "validate_window_region_document",
    "validate_v2_dump_manifest_document",
    "validate_v2_frame_stats_document",
    "validate_v2_state_document",
    "validate_parallax_state_words",
    "verify_v2_dump_geometry",
]
