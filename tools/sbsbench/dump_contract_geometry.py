"""Final-parallax and warp-map manifest rules of a depth-coordinate-v2 dump, and the checks of its artifacts."""

from __future__ import annotations

from typing import Any, Dict, Tuple

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore

try:
    from .dump_contract_schema import (
        SUBTITLE_IDENTITY_WORD_COUNT, _BACKGROUND_KINDS, _CONTRACT_TAG, _DEFAULTS, _GAME_LAYER_ARTIFACTS,
        _GAME_LAYER_PROTECTIONS, _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX, _SUBTITLE_ARTIFACT_FILES,
        _SUBTITLE_MATTE_ARTIFACT, _SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK, _finite_number, _float32,
        _is_sha256_hex, _uint32, _uint32_words, _uint64_words,
    )
    from .dump_contract_subtitle import (
        _read_hashed_artifact, _subtitle_artifact_layouts, _subtitle_tensor_content, _validate_subtitle_mask_rows,
        validate_subtitle_identity_words,
    )
    from .dump_contract_gpu_trace import _gpu_trace_depth_owner
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # type: ignore
        SUBTITLE_IDENTITY_WORD_COUNT, _BACKGROUND_KINDS, _CONTRACT_TAG, _DEFAULTS, _GAME_LAYER_ARTIFACTS,
        _GAME_LAYER_PROTECTIONS, _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX, _SUBTITLE_ARTIFACT_FILES,
        _SUBTITLE_MATTE_ARTIFACT, _SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK, _finite_number, _float32,
        _is_sha256_hex, _uint32, _uint32_words, _uint64_words,
    )
    from dump_contract_subtitle import (  # type: ignore
        _read_hashed_artifact, _subtitle_artifact_layouts, _subtitle_tensor_content, _validate_subtitle_mask_rows,
        validate_subtitle_identity_words,
    )
    from dump_contract_gpu_trace import _gpu_trace_depth_owner  # type: ignore


def _validate_final_parallax_manifest(document: Dict[str, Any]) -> Dict[str, Any]:
    final = document.get("final_parallax")
    contract = coordinate_contract.FINAL_PARALLAX
    expected = {
        "contract_schema": contract.schema,
        "artifact": "v2_final_parallax.f32",
        "warp_input_artifact": "v2_final_parallax.f32",
        "authority": contract.authority,
        "publication_policy": contract.publication_policy,
        "reuse_policy": contract.reuse_policy,
        "invalid_policy": contract.invalid_policy,
        "current_rgb_policy": contract.current_rgb_policy,
        "warp_relation": "the scene's field the ordinary mapping reads; text is not in it",
    }
    if final != expected:
        raise ValueError("dump_manifest.json has an invalid final-parallax contract")
    return expected


def _validate_warp_map_manifest(
        document: Dict[str, Any], artifacts: Dict[str, Any],
        dimensions: Dict[str, Any], input_mode: str,
        joint_plane_mode: int = 3) -> Dict[str, Any]:
    """Validate the manifest-resident replacement for ``warp_map_shape.json``."""
    if type(joint_plane_mode) is not int or joint_plane_mode != 3:
        raise ValueError("dump_manifest.json has an invalid joint plane mode")
    contract = document.get("warp_map_contract")
    map_descriptor = artifacts.get("warp_map.f32")
    mask_descriptor = artifacts.get("warp_mask.png")
    required = input_mode == "window-region"
    expected_schema = 3
    if not isinstance(contract, dict) or contract.get("schema") != expected_schema:
        raise ValueError("dump_manifest.json has an invalid warp-map contract")
    available = contract.get("available")
    if not isinstance(available, bool):
        raise ValueError("dump_manifest.json has an invalid warp-map availability flag")
    if not available:
        if (contract != {"available": False, "schema": 3, "artifact": None} or
                required or dimensions.get("warp_map") is not None or
                dimensions.get("warp_mask") is not None):
            raise ValueError("dump_manifest.json lacks required inverse-map evidence")
        for descriptor, stage in (
                (map_descriptor, "exact inverse-warp mapping"),
                (mask_descriptor, "V2 boundary-extrapolation mask")):
            if (not isinstance(descriptor, dict) or set(descriptor) != {
                    "available", "required", "stage", "description"} or
                    descriptor.get("available") is not False or
                    descriptor.get("required") is not False or
                    descriptor.get("stage") != stage or
                    not isinstance(descriptor.get("description"), str) or
                    not descriptor["description"]):
                raise ValueError("unavailable inverse-map evidence is not canonical")
        return {"available": False}

    expected_keys = {
        "available", "schema", "artifact", "width", "height", "eye_width",
        "eye_height", "source_width", "source_height", "content_scale_x",
        "content_scale_y", "dtype", "layout", "channels", "validity",
        "live_sample_source_u_normalized",
        "derived_inverse_displacement_output_eye_px",
        "derived_signed_binocular_disparity_px",
    }
    expected_validity = {
        "content": "derive from content_scale_x/content_scale_y and packed output coordinate",
        "inverse": (
            "pre-clamp U from crop-local ordinary Base inverse with depth_input_region embedding"
            if required else
            "pre-clamp U from ordinary Base inverse"),
        "mask": ("warp_mask.png red marks finite-source boundary extrapolation; V2 has no "
                 "internal owner or synthetic-fill path"),
    }
    expected_channel = "raw_reproject_source_u_normalized"
    expected_sampling = "clamp(raw_reproject_source_u_normalized, 0, 1)"
    expected_displacement = (
        "(raw_reproject_source_u_normalized - aspect_fitted_unwarped_source_u) * "
        "content_scale_x * eye_width")
    expected_disparity = (
        "invert both eye maps at common source-U samples; x_right - x_left")
    if (set(contract) != expected_keys or contract.get("artifact") != "warp_map.f32" or
            contract.get("dtype") != "float32-le" or
            contract.get("layout") != "row-major" or
            contract.get("channels") != [expected_channel] or
            contract.get("validity") != expected_validity or
            contract.get("live_sample_source_u_normalized") !=
            expected_sampling or
            contract.get("derived_inverse_displacement_output_eye_px") !=
            expected_displacement or
            contract.get("derived_signed_binocular_disparity_px") !=
            expected_disparity):
        raise ValueError("dump_manifest.json has unknown warp-map semantics")

    map_dimensions = dimensions.get("warp_map")
    mask_dimensions = dimensions.get("warp_mask")
    packed = dimensions.get("packed_sbs")
    eye = dimensions.get("eye")
    source = dimensions.get("source")
    if not all(isinstance(value, dict) for value in (
            map_dimensions, mask_dimensions, packed, eye, source)):
        raise ValueError("inverse-map evidence lacks output/source dimensions")
    width = _uint32(contract.get("width"), "warp-map width")
    height = _uint32(contract.get("height"), "warp-map height")
    eye_width = _uint32(contract.get("eye_width"), "warp-map eye width")
    eye_height = _uint32(contract.get("eye_height"), "warp-map eye height")
    source_width = _uint32(contract.get("source_width"), "warp-map source width")
    source_height = _uint32(contract.get("source_height"), "warp-map source height")
    scale_x = _finite_number(contract.get("content_scale_x"), "warp-map content scale x")
    scale_y = _finite_number(contract.get("content_scale_y"), "warp-map content scale y")
    content_fit = dimensions.get("content_fit")
    if (width == 0 or height == 0 or eye_width == 0 or eye_height == 0 or
            width != 2 * eye_width or height != eye_height or
            map_dimensions != {
                "width": width, "height": height,
                "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41} or
            mask_dimensions != {
                "width": width, "height": height,
                "format": "DXGI_FORMAT_B8G8R8A8_UNORM", "format_value": 87} or
            packed.get("width") != width or packed.get("height") != height or
            eye != {"width": eye_width, "height": eye_height} or
            source.get("width") != source_width or source.get("height") != source_height or
            not 0.0 < scale_x <= 1.0 or not 0.0 < scale_y <= 1.0 or
            not isinstance(content_fit, dict) or
            _finite_number(content_fit.get("scale_x"), "manifest content scale x") != scale_x or
            _finite_number(content_fit.get("scale_y"), "manifest content scale y") != scale_y):
        raise ValueError("inverse-map manifest geometry disagrees")

    for descriptor, stage in (
            (map_descriptor, "exact full-source inverse-warp mapping" if required else
             "exact inverse-warp mapping"),
            (mask_descriptor, "V2 boundary-extrapolation mask")):
        if (not isinstance(descriptor, dict) or set(descriptor) != {
                "available", "required", "stage", "description", "sha256"} or
                descriptor.get("available") is not True or
                descriptor.get("required") is not required or
                descriptor.get("stage") != stage or
                not isinstance(descriptor.get("description"), str) or
                not descriptor["description"] or
                not _is_sha256_hex(descriptor.get("sha256"))):
            raise ValueError("dump_manifest.json lacks authenticated inverse-map evidence")
    return {
        "available": True,
        "width": width,
        "height": height,
        "content_scale_x": scale_x,
        "content_scale_y": scale_y,
    }


_GEOMETRY_CHAIN_FIELDS = (
    "v2_coordinate",
    "v2_candidate_parallax",
    "v2_vertical_majorant",
    "v2_vertical_conditioned",
    "v2_final_parallax",
)


def _summarize_actual_matte(
    dump_dir: Any, artifacts: Dict[str, Any],
        band_layout: Dict[str, Any]) -> Dict[str, Any]:
    """Report actual matte coverage when recorded by the draw."""
    import numpy as np

    def available(name: str) -> bool:
        descriptor = artifacts.get(name)
        return isinstance(descriptor, dict) and descriptor.get("available") is True

    summary: Dict[str, Any] = {
        "available": False, "protected_pixels": None,
    }
    if not available(_SUBTITLE_MATTE_ARTIFACT):
        return summary
    payload = _read_hashed_artifact(dump_dir, artifacts, _SUBTITLE_MATTE_ARTIFACT)
    if len(payload) != band_layout["width"] * band_layout["height"] * 4:
        return summary
    matte = np.frombuffer(payload, dtype="<u4")
    if np.any(matte > 2):
        return summary
    summary["available"] = True
    summary["protected_pixels"] = int(np.count_nonzero(matte))
    return summary


def _verify_subtitle_conditioning_artifacts(
        dump_dir: Any, manifest: Dict[str, Any], *, matched_frame_id: int,
        analysis_generation: int, source_width: int, source_height: int,
        field_width: int, field_height: int,
        tensor_content: tuple[int, int, int, int],
        gpu_trace: Dict[str, Any], v2_state: Dict[str, Any],
        joint_plane_mode: int = 3, requested_gain: float | None = None) -> Dict[str, Any]:
    """Verify the current mask, its depth owner, and exact native band."""
    import json

    artifacts = manifest["artifacts"]
    metadata_payload = _read_hashed_artifact(dump_dir, artifacts, "subtitle_conditioning.json")
    try:
        metadata = json.loads(metadata_payload.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("subtitle_conditioning.json is malformed") from error
    if metadata != manifest.get("subtitle_conditioning"):
        raise ValueError("subtitle_conditioning.json disagrees with the manifest")
    if metadata.get("mode") not in (_SUBTITLE_MODE_TEXT_MASK, *_GAME_LAYER_PROTECTIONS):
        return {"mode": _SUBTITLE_MODE_NONE, "subtitle_evidence_verified": False}
    content = _subtitle_tensor_content(field_width, field_height, tensor_content)
    given_rows = _validate_subtitle_mask_rows(metadata.get("mask_rows"), source_width, source_height)
    evidence_frame_id = matched_frame_id
    publication_timestamp = manifest["matched_observation_timestamp_us"]
    matched_trace = gpu_trace.get("matched_record")
    # The text of a frame is observed whether its depth was inferred or kept. A committed reuse
    # is an observation of the completed frame's text made against the kept depth: the plane
    # state names the completed frame and its source time, while the scene's state keeps the
    # clock of the earlier frame the depth was inferred for.
    state_timestamp = _uint64_words(v2_state["gain_last_observation_low"],
                                    v2_state["gain_last_observation_high"])
    identity_payload = _read_hashed_artifact(dump_dir, artifacts, _SUBTITLE_ARTIFACT_FILES["identity"])
    identity_words = _uint32_words(identity_payload, SUBTITLE_IDENTITY_WORD_COUNT, "SCT6 identity")
    # Identity words 20..21 are the clock the draw compares with the scene's state: the
    # completed observation's own, or with a kept depth the earlier one the scene's state still
    # carries. The scene's state is in every package, so the earlier clock needs no trace; a
    # trace that holds the completion must call it a reuse.
    identity_clock = _uint64_words(identity_words[20], identity_words[21])
    kept_clock = 0 < identity_clock < publication_timestamp and identity_clock == state_timestamp
    traced_reuse = bool(matched_trace and matched_trace["depth_disposition"]["name"] == "reuse")
    if identity_clock != publication_timestamp and not (
            kept_clock and (matched_trace is None or traced_reuse)):
        raise ValueError(
            "SCT6 identity names a clock that is neither the completed observation's nor a "
            "reuse's kept scene state's")
    depth_kept = traced_reuse if matched_trace is not None else kept_clock
    identity = validate_subtitle_identity_words(
        identity_payload,
        evidence_frame_id=evidence_frame_id, analysis_generation=analysis_generation,
        source_width=source_width, source_height=source_height,
        field_width=field_width, field_height=field_height, tensor_content=content,
        observation_timestamp_us=identity_clock, given_rows=given_rows)
    # On a reuse the scene's state is the depth owner's. When the ring still holds that
    # completion, its source time is the kept clock.
    owner = _gpu_trace_depth_owner(gpu_trace["records"], matched_trace) if traced_reuse else None
    scene_ready = bool(
        v2_state["frame_valid"] == 1.0 and
        v2_state["renderer_authorization_bits"] == _CONTRACT_TAG and
        v2_state["joint_plane_mode_bits"] == 3 and
        identity_clock == state_timestamp and identity_clock != 0 and
        (owner is None or owner["observation_timestamp_us"] == state_timestamp) and
        v2_state["control_reserved_0"] == 0)
    if (_uint64_words(*identity_words[24:26]) != publication_timestamp or
            bool(identity_words[26]) != scene_ready):
        raise ValueError("Text observation differs from the publication or scene")
    if matched_trace and tuple(matched_trace["text_identity_words"]) != identity_words:
        raise ValueError("Text identity differs from the matched trace")
    band_layout, band_bytes = _subtitle_artifact_layouts(
        source_width, source_height, given_rows)["band"]
    if len(_read_hashed_artifact(dump_dir, artifacts, _SUBTITLE_ARTIFACT_FILES["band"])) != band_bytes:
        raise ValueError("text band has an invalid byte length")
    raw_source = _read_hashed_artifact(dump_dir, artifacts, "render_source.bin")
    source_layout = manifest["dimensions"]["render_source"]
    native_bpp = {87: 4, 88: 4, 28: 4, 10: 8}.get(source_layout.get("format_value"))
    if native_bpp is None or len(raw_source) != source_layout["width"] * source_layout["height"] * native_bpp:
        raise ValueError("exact rendered native source has invalid format or byte length")
    if metadata["mode"] in _GAME_LAYER_PROTECTIONS:
        for key in ("original", "premultiplied_ink", "background_kind"):
            name = _GAME_LAYER_ARTIFACTS[key]
            if artifacts[name]["available"]:
                data = _read_hashed_artifact(dump_dir, artifacts, name)
                if key == "background_kind":
                    counts = {label: data.count(int(value)) for value, label in _BACKGROUND_KINDS.items()}
                    if sum(counts.values()) != len(data):
                        raise ValueError("unknown game layer background kind")
                    del counts["unchanged"]
                    if counts != metadata["background_pixels"]:
                        raise ValueError("game layer background counts disagree with the GPU map")
    return {
        "mode": metadata["mode"], "subtitle_evidence_verified": True,
        "scene_ready": scene_ready, "publication_timestamp_us": publication_timestamp,
        "evidence_frame_id": evidence_frame_id, "depth_kept": depth_kept,
        "scene_observation_timestamp_us": state_timestamp,
        "mask_current": identity["mask_current"], "mask_given": given_rows is not None,
        "source_width": source_width, "source_height": source_height,
        "field_width": field_width, "field_height": field_height, "tensor_content_rect": content,
        "band_top": identity["band_top"], "band_height": identity["band_height"],
        "current_valid": scene_ready and identity["mask_current"],
        "matte": _summarize_actual_matte(dump_dir, artifacts, band_layout),
        "native_render_source_verified": True,
        "selected_map_contract": dict(coordinate_contract.SELECTED_MAP),
        "render_enabled": manifest["selected_map"]["render_enabled"],
    }


def _verify_roi_exterior_zero_warp_map(
        dump_dir: Any, manifest: Dict[str, Any], input_region: Dict[str, Any],
        final_parallax: Any) -> Dict[str, Any]:
    """Prove exact-zero exterior samples from the ordinary Base inverse map."""

    import hashlib
    import os

    import numpy as np

    artifacts = manifest["artifacts"]
    descriptor = artifacts["warp_map.f32"]
    map_path = os.path.join(os.fspath(dump_dir), "warp_map.f32")
    try:
        with open(map_path, "rb") as handle:
            payload = handle.read()
    except OSError as error:
        raise ValueError("authoritative ROI warp_map.f32 is missing") from error
    digest = hashlib.sha256(payload).hexdigest()
    if digest != descriptor["sha256"]:
        raise ValueError("warp_map.f32 content hash mismatch")

    dimensions = manifest["dimensions"]
    packed = dimensions.get("packed_sbs")
    eye = dimensions.get("eye")
    source = dimensions.get("source")
    warp_dimensions = dimensions.get("warp_map")
    shape = manifest.get("warp_map_contract")
    if not all(isinstance(value, dict) for value in (packed, eye, source, warp_dimensions)):
        raise ValueError("ROI warp-map evidence lacks full-source/output dimensions")
    map_width = _uint32(warp_dimensions.get("width"), "warp-map width")
    map_height = _uint32(warp_dimensions.get("height"), "warp-map height")
    eye_width = _uint32(eye.get("width"), "eye width")
    eye_height = _uint32(eye.get("height"), "eye height")
    source_width = input_region["source_width"]
    source_height = input_region["source_height"]
    if (not isinstance(shape, dict) or
            map_width == 0 or map_height == 0 or eye_width == 0 or eye_height == 0 or
            packed.get("width") != map_width or packed.get("height") != map_height or
            map_width != 2 * eye_width or map_height != eye_height or
            source.get("width") != source_width or source.get("height") != source_height or
            warp_dimensions.get("format") != "DXGI_FORMAT_R32_FLOAT" or
            warp_dimensions.get("format_value") != 41 or
            shape.get("schema") != 3 or shape.get("width") != map_width or
            shape.get("height") != map_height or shape.get("eye_width") != eye_width or
            shape.get("eye_height") != eye_height or
            shape.get("source_width") != source_width or
            shape.get("source_height") != source_height or
            shape.get("artifact") != "warp_map.f32"):
        raise ValueError("ROI warp-map dimensions/shape contract disagree")

    content_scale_x = _finite_number(shape.get("content_scale_x"), "content scale x")
    content_scale_y = _finite_number(shape.get("content_scale_y"), "content scale y")
    content_fit = dimensions.get("content_fit")
    source_aspect = _float32(
        _float32(float(source_width)) / _float32(float(source_height)))
    eye_aspect = _float32(
        _float32(float(eye_width)) / _float32(float(eye_height)))
    expected_scale_x = (_float32(source_aspect / eye_aspect)
                        if eye_aspect > source_aspect else _float32(1.0))
    expected_scale_y = (_float32(eye_aspect / source_aspect)
                        if eye_aspect < source_aspect else _float32(1.0))
    if (not 0.0 < content_scale_x <= 1.0 or not 0.0 < content_scale_y <= 1.0 or
            content_scale_x != expected_scale_x or content_scale_y != expected_scale_y or
            not isinstance(content_fit, dict) or
            _finite_number(content_fit.get("scale_x"), "manifest content scale x") !=
            expected_scale_x or
            _finite_number(content_fit.get("scale_y"), "manifest content scale y") !=
            expected_scale_y):
        raise ValueError("ROI warp-map content-fit contract disagrees")

    mask_path = os.path.join(os.fspath(dump_dir), "warp_mask.png")
    try:
        with open(mask_path, "rb") as handle:
            mask_payload = handle.read()
    except OSError as error:
        raise ValueError("authoritative ROI warp_mask.png is missing") from error
    mask_descriptor = artifacts["warp_mask.png"]
    if hashlib.sha256(mask_payload).hexdigest() != mask_descriptor["sha256"]:
        raise ValueError("warp_mask.png content hash mismatch")

    values = np.frombuffer(payload, dtype="<f4")
    if values.size != map_width * map_height:
        raise ValueError("warp_map.f32 size disagrees with full-source packed output")
    if not np.isfinite(values).all():
        raise ValueError("warp_map.f32 contains non-finite values")
    values = values.reshape(map_height, map_width)

    packed_u = ((np.arange(map_width, dtype=np.float32) + np.float32(0.5)) /
                np.float32(map_width)).astype(np.float32)
    right_eye = packed_u > np.float32(0.5)
    eye_u = np.where(
        right_eye,
        (packed_u - np.float32(0.5)) * np.float32(2.0),
        packed_u * np.float32(2.0),
    ).astype(np.float32)
    scale_x = np.float32(content_scale_x)
    scale_y = np.float32(content_scale_y)
    lo_x = np.float32(0.5) * (np.float32(1.0) - scale_x)
    hi_x = lo_x + scale_x
    valid_x = (eye_u >= lo_x) & (eye_u <= hi_x)
    unwarped_u = np.clip((eye_u - lo_x) / scale_x, 0.0, 1.0).astype(np.float32)

    left, top, right, bottom = input_region["inference_rect"]
    roi_left = np.float32(left) / np.float32(source_width)
    roi_top = np.float32(top) / np.float32(source_height)
    roi_right = np.float32(right) / np.float32(source_width)
    roi_bottom = np.float32(bottom) / np.float32(source_height)
    # Continuous ROI projection has no ownership or synthetic-fill mask channels.
    import io
    from PIL import Image

    with Image.open(io.BytesIO(mask_payload)) as image:
        mask = np.asarray(image.convert("RGB"), dtype=np.uint8)
    if mask.shape != (map_height, map_width, 3):
        raise ValueError("ROI boundary mask dimensions disagree")
    if np.any(mask[:, :, 1:] != 0) or np.any(~np.isin(mask[:, :, 0], (0, 255))):
        raise ValueError("continuous ROI boundary mask has noncanonical channels")

    outside_dx = np.maximum(
        np.maximum(roi_left - unwarped_u, np.float32(0.0)),
        np.maximum(unwarped_u - roi_right, np.float32(0.0)),
    ).astype(np.float32)
    maximum_embedded_magnitude = np.float32(
        np.float32(input_region["full_source_parallax_scale"]) *
        np.float32(np.max(np.abs(final_parallax))))
    horizontal_slope = np.float32(
        input_region["horizontal_slope_source_u_per_source_u"])
    vertical_slope = np.float32(
        input_region["vertical_slope_source_u_per_source_v"])
    # Keep the proof set strictly beyond the largest possible collar support. This margin is
    # wider than a few float32 ULPs but far below a visible output-pixel displacement.
    support_margin = np.float32(2.0e-6)

    sample_count = 0
    exterior_content_sample_count = 0
    maximum_error_px = 0.0
    lo_y = np.float32(0.5) * (np.float32(1.0) - scale_y)
    hi_y = lo_y + scale_y
    for row in range(map_height):
        eye_v = np.float32((row + 0.5) / map_height)
        if eye_v < lo_y or eye_v > hi_y:
            continue
        source_v = np.float32(np.clip((eye_v - lo_y) / scale_y, 0.0, 1.0))
        outside_dy = np.maximum(
            np.maximum(roi_top - source_v, np.float32(0.0)),
            np.maximum(source_v - roi_bottom, np.float32(0.0)),
        ).astype(np.float32)
        outside = (outside_dx > 0.0) | (outside_dy > 0.0)
        exterior_content_sample_count += int(np.count_nonzero(valid_x & outside))
        budget = horizontal_slope * outside_dx + vertical_slope * outside_dy
        proof_mask = valid_x & outside & (
            budget >= maximum_embedded_magnitude + support_margin)
        count = int(np.count_nonzero(proof_mask))
        if count == 0:
            continue
        error_px = np.abs(
            (values[row, proof_mask] - unwarped_u[proof_mask]) *
            np.float32(content_scale_x * eye_width))
        maximum_error_px = max(maximum_error_px, float(np.max(error_px)))
        sample_count += count

    if sample_count == 0:
        horizontal_collar_px = float(
            maximum_embedded_magnitude / horizontal_slope * source_width)
        vertical_collar_px = float(
            maximum_embedded_magnitude / vertical_slope * source_height)
        return {
            "applicable": False,
            "has_exterior_zero_plane": False,
            "sample_count": 0,
            "beyond_collar_sample_count": 0,
            "beyond_collar_fraction": 0.0,
            "exterior_content_sample_count": exterior_content_sample_count,
            "max_abs_output_eye_px": None,
            "max_abs_identity_error_output_eye_px": None,
            "max_embedded_parallax_source_u": float(maximum_embedded_magnitude),
            "max_horizontal_collar_source_px": horizontal_collar_px,
            "max_vertical_collar_source_px": vertical_collar_px,
            "tolerance_output_eye_px": _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX,
        }
    if maximum_error_px > _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX:
        raise ValueError(
            "ROI warp map is nonzero beyond conservative collar support "
            f"(max {maximum_error_px:.9g} output-eye px)")
    horizontal_collar_px = float(
        maximum_embedded_magnitude / horizontal_slope * source_width)
    vertical_collar_px = float(
        maximum_embedded_magnitude / vertical_slope * source_height)
    return {
        "applicable": True,
        "has_exterior_zero_plane": True,
        "sample_count": sample_count,
        "beyond_collar_sample_count": sample_count,
        "beyond_collar_fraction": sample_count / exterior_content_sample_count,
        "exterior_content_sample_count": exterior_content_sample_count,
        "max_abs_output_eye_px": maximum_error_px,
        "max_abs_identity_error_output_eye_px": maximum_error_px,
        "max_embedded_parallax_source_u": float(maximum_embedded_magnitude),
        "max_horizontal_collar_source_px": horizontal_collar_px,
        "max_vertical_collar_source_px": vertical_collar_px,
        "tolerance_output_eye_px": _ROI_EXTERIOR_ZERO_TOLERANCE_OUTPUT_EYE_PX,
    }


def _replay_v2_limiter_fields(candidate: Any, content_width: int) -> Tuple[Any, Any, Any]:
    """Replay the contract's serial/Q30 limiter branches exactly in NumPy."""

    import numpy as np

    values = np.asarray(candidate, dtype=np.float32)
    if values.ndim != 2 or values.size == 0 or content_width <= 0:
        raise ValueError("limiter replay requires a non-empty 2-D field and positive content width")
    height, width = values.shape
    vertical_step = np.float32(_DEFAULTS.max_vertical_shear / content_width)
    horizontal_step = np.float32(_DEFAULTS.max_horizontal_slope / content_width)
    share = np.float32(_DEFAULTS.vertical_majorant_share)
    share_complement = np.float32(1.0 - float(share))

    if height <= 32:
        majorant = values.copy()
        for row in range(1, height):
            majorant[row] = np.maximum(majorant[row], majorant[row - 1] - vertical_step)
        for row in range(height - 2, -1, -1):
            majorant[row] = np.maximum(majorant[row], majorant[row + 1] - vertical_step)
        minorant = values.copy()
        for row in range(1, height):
            minorant[row] = np.minimum(values[row], minorant[row - 1] + vertical_step)
        for row in range(height - 2, -1, -1):
            minorant[row] = np.minimum(minorant[row], minorant[row + 1] + vertical_step)
    else:
        q30_scale = np.float32(1073741824.0)
        limit = np.float32(_DEFAULTS.direct_container_limit)
        finite = np.where(np.isfinite(values), values, np.float32(0.0)).astype(np.float32)
        bounded = np.clip(finite, -limit, limit).astype(np.float32)
        upper_q30 = np.ceil(
            np.multiply(bounded, q30_scale, dtype=np.float32)
        ).astype(np.int64)
        lower_q30 = np.floor(
            np.multiply(bounded, q30_scale, dtype=np.float32)
        ).astype(np.int64)
        limit_q30 = int(np.ceil(np.float32(limit * q30_scale)))
        step_q30 = max(1, min(0x80000000 // content_width, 2 * limit_q30))

        majorant_q30 = upper_q30.copy()
        for row in range(1, height):
            majorant_q30[row] = np.maximum(
                upper_q30[row], majorant_q30[row - 1] - step_q30)
        for row in range(height - 2, -1, -1):
            majorant_q30[row] = np.maximum(
                majorant_q30[row], majorant_q30[row + 1] - step_q30)
        minorant_q30 = lower_q30.copy()
        for row in range(1, height):
            minorant_q30[row] = np.minimum(
                lower_q30[row], minorant_q30[row - 1] + step_q30)
        for row in range(height - 2, -1, -1):
            minorant_q30[row] = np.minimum(
                minorant_q30[row], minorant_q30[row + 1] + step_q30)
        majorant = np.divide(
            majorant_q30.astype(np.float32), q30_scale, dtype=np.float32)
        minorant = np.divide(
            minorant_q30.astype(np.float32), q30_scale, dtype=np.float32)

    conditioned = np.add(
        np.multiply(share, majorant, dtype=np.float32),
        np.multiply(share_complement, minorant, dtype=np.float32),
        dtype=np.float32,
    )
    conditioned = np.minimum(np.maximum(conditioned, minorant), majorant).astype(np.float32)

    if width <= 32:
        final = conditioned.copy()
        for column in range(1, width):
            final[:, column] = np.maximum(
                final[:, column], final[:, column - 1] - horizontal_step)
        for column in range(width - 2, -1, -1):
            final[:, column] = np.maximum(
                final[:, column], final[:, column + 1] - horizontal_step)
    else:
        q30_scale = np.float32(1073741824.0)
        limit = np.float32(_DEFAULTS.direct_container_limit)
        bounded = np.clip(conditioned, -limit, limit).astype(np.float32)
        candidate_q30 = np.ceil(
            np.multiply(bounded, q30_scale, dtype=np.float32)
        ).astype(np.int64)
        limit_q30 = int(np.ceil(np.float32(limit * q30_scale)))
        step_q30 = max(1, min(0x20000000 // content_width, 2 * limit_q30))
        final_q30 = candidate_q30.copy()
        for column in range(1, width):
            final_q30[:, column] = np.maximum(
                candidate_q30[:, column], final_q30[:, column - 1] - step_q30)
        for column in range(width - 2, -1, -1):
            final_q30[:, column] = np.maximum(
                final_q30[:, column], final_q30[:, column + 1] - step_q30)
        final = np.divide(
            final_q30.astype(np.float32), q30_scale, dtype=np.float32)

    return majorant, conditioned, final
