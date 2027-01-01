#!/usr/bin/env python3
"""Reader of a Dump 3D package. DUMP_FORMAT.md owns the format and lists what is checked here.

A package is the evidence of one picture. The reader accepts it only when its files are the ones
the host wrote, belong to the same frame, and keep the rules that hold for every picture. It does
not repeat the depth formula. The rules are in the ``dump_contract_*.py`` modules, by subject.
"""

from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
from typing import Any, Dict

try:
    from . import adaptive_state_contract
    from . import depth_coordinate_v2_contract as coordinate_contract
    from . import dump_contract_capture as region_rules
    from . import dump_contract_geometry as field_rules
    from . import dump_contract_gpu_trace as trace_rules
    from . import dump_contract_network as network_rules
    from . import dump_contract_schema as schema
    from . import dump_contract_state as state_rules
    from . import dump_contract_subtitle as text_rules
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import adaptive_state_contract  # type: ignore
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore
    import dump_contract_capture as region_rules  # type: ignore
    import dump_contract_geometry as field_rules  # type: ignore
    import dump_contract_gpu_trace as trace_rules  # type: ignore
    import dump_contract_network as network_rules  # type: ignore
    import dump_contract_schema as schema  # type: ignore
    import dump_contract_state as state_rules  # type: ignore
    import dump_contract_subtitle as text_rules  # type: ignore


_MANIFEST_KEYS = frozenset({
    "schema", "capture", "capture_status", "published_atomically", "host_sbs_mode", "trigger", "matched_frame_id",
    "matched_observation_timestamp_us", "depth_model", "depth_setting", "depth_state", "dimensions", "final_parallax",
    "warp_map_contract", "selected_map", "renderer", "raw_depth_statistics", "depth_input_region", "window_region",
    "subtitle_conditioning", "gpu_trace", "color_mode", "color_preview_transform", "hdr_preview", "float_previews",
    "cuda_graph_active", "config", "artifacts", "raw_model_provenance", "composite_runtime_provenance",
})
# How the PNG files of a colour mode were made: color_preview_transform and hdr_preview.
_TONE_MAP = "luminance-preserving diagnostic tone map then sRGB OETF"
_COLOR_PREVIEWS = {
    "srgb": ("none; values are already sRGB code values", "not applied"),
    "linear_sdr": ("sRGB OETF", "not applied"),
    "scrgb_hdr": (_TONE_MAP, _TONE_MAP),
}
# The files of every package: their stage, and whether the manifest gives their SHA-256.
_PACKAGE_FILES = {
    "source.png": ("captured color supplied to Host SBS", False),
    "sbs.png": ("packed Host-SBS output", False),
    "meta.txt": ("human-readable summary", False),
    "dump_manifest.json": ("package contract", False),
    "depth_input_region.json": ("depth analysis input region", True),
    "model_input.f32": ("exact neural-network input", True),
    "model_input_shape.json": ("model-input contract", True),
    "raw_depth.f32": ("exact model output", True),
    "base_parallax.f32": ("scene shift for one eye", True),
    "eye_shifts.f32": ("both eyes' shifts", True),
    "shown_rows.f32": ("rows shown", True),
    "v2_state.json": ("depth state", True),
    "subtitle_conditioning.json": ("subtitle protection descriptor", True),
}
_MAP_FILES = {
    "warp_map.f32": "place in the source",
    "warp_mask.png": "places beside the picture, and letters",
}
# What the draw had bound, and the pictures made of it. All of it is evidence only.
_DRAW_EVIDENCE = "actual_draw_evidence.json"
_DRAW_STAGE = "actual draw binding observation"
_DRAW_FILES = frozenset({
    "actual_draw_M.u32", "letter_map.u32", "letter_ink.u8", "letter_behind.bin", "letter_shifts.f32",
    "actual_geometry_constants.u32", "actual_subtitle_constants.u32", "focus_text_routes.u8",
    "focus_text_counts.u32", "game_original.bin", "game_ink.bin", "game_background_kind.u8",
})
_DRAW_PREVIEWS = {
    "focus_text.png": ("Focus subtitle sample decisions", "focus_text_routes.u8"),
    "game_original.png": ("game text separation", "game_original.bin"),
    "game_ink.png": ("game text separation", "game_ink.bin"),
}
_DRAW_EVIDENCE_KEYS = frozenset({
    "schema", "diagnostic_only", "captured", "unavailable_reason", "observation_point", "snapshot_order",
    "conversion_frame", "model_frame", "observation_us", "program", "pixel_shader_address", "pixel_shader_closure",
    "binding_roles", "letters_shader_sha256", "context_address", "colour_key", "actual_role_pointers",
    "analysis_source_rect", "analysis_source_rect_layout", "artifacts",
})


def _texture(width: int, height: int, name: str, value: int) -> Dict[str, Any]:
    return {"width": width, "height": height, "format": name, "format_value": value}


def _positive_extent(value: Any, keys: set[str], label: str) -> tuple[int, int]:
    if (not isinstance(value, dict) or set(value) != keys or
            any(type(value[key]) is not int or value[key] <= 0 for key in ("width", "height"))):
        raise ValueError(f"dump_manifest.json has invalid {label} dimensions")
    return value["width"], value["height"]


def _validate_dimensions(document: Dict[str, Any], window: bool, text: bool) -> None:
    """Check the sizes and formats that follow from the source, the field and the stereo picture."""
    dimensions = document["dimensions"]
    names = {"source", "analysis_source", "model_input", "raw_depth", "base_parallax", "eye_shifts", "shown_rows",
             "packed_sbs", "eye", "content_fit", "warp_map", "warp_mask"}
    if text:
        names |= {"render_source", "text_band", "text_identity"}
    if not isinstance(dimensions, dict) or set(dimensions) != names:
        raise ValueError("dump_manifest.json has unknown dimensions")
    texture = {"width", "height", "format", "format_value"}
    for name in ("source", "analysis_source"):
        if not region_rules.source_raster_within_budget(*_positive_extent(dimensions[name], texture, name)):
            raise ValueError(f"dump_manifest.json {name} dimensions exceed what Host SBS takes")
    source, analysis, packed = dimensions["source"], dimensions["analysis_source"], dimensions["packed_sbs"]
    formats = {(name, value) for name, (value, _) in schema.PICTURE_FORMATS.items()}
    source_format = source["format"], source["format_value"]
    if (source_format not in formats or (analysis["format"], analysis["format_value"]) != source_format or
            (not window and analysis != source)):
        raise ValueError("dump_manifest.json has an unknown source format")
    width, height = _positive_extent(dimensions["base_parallax"], texture, "base_parallax")
    _positive_extent(dimensions["shown_rows"], texture, "shown_rows")
    rows = dimensions["shown_rows"]
    if (dimensions["base_parallax"] != _texture(width, height, "DXGI_FORMAT_R32_FLOAT", 41) or
            dimensions["eye_shifts"] != _texture(width, 2 * height, "DXGI_FORMAT_R32_FLOAT", 41) or
            rows != _texture(rows["width"], rows["height"], "DXGI_FORMAT_R32_FLOAT", 41) or
            dimensions["model_input"] != {
                "width": width, "height": height, "channels": 3, "layout": "NCHW", "dtype": "float32-le"} or
            dimensions["raw_depth"] != {
                "width": width, "height": height, "format": "float32-le structured buffer"}):
        raise ValueError("dump_manifest.json field dimensions disagree")
    if text and not coordinate_contract.text_mask_field_is_calibrated(width, height):
        raise ValueError("active text protection requires a calibrated live field")
    eye_width, eye_height = _positive_extent(dimensions["eye"], {"width", "height"}, "eye")
    if (_positive_extent(packed, texture, "packed_sbs") != (2 * eye_width, eye_height) or
            (packed["format"], packed["format_value"]) not in formats):
        raise ValueError("dump_manifest.json eye and packed_sbs dimensions disagree")
    fit = field_rules.content_fit(source["width"], source["height"], eye_width, eye_height)
    if dimensions["content_fit"] != {"scale_x": fit[0], "scale_y": fit[1]}:
        raise ValueError("dump_manifest.json content_fit does not follow from the source and the eye")
    if field_rules.validate_warp_map_manifest(document, dimensions, window):
        maps = (_texture(2 * eye_width, eye_height, "DXGI_FORMAT_R32G32_FLOAT", 16),
                _texture(2 * eye_width, eye_height, "DXGI_FORMAT_B8G8R8A8_UNORM", 87))
    else:
        maps = None, None
    if (dimensions["warp_map"], dimensions["warp_mask"]) != maps:
        raise ValueError("dump_manifest.json warp-map dimensions disagree with its contract")


def _validate_draw_entries(artifacts: Dict[str, Any]) -> None:
    """Check the entries of the draw's evidence, which may say that a file could not be recorded."""
    listed = _DRAW_FILES & artifacts.keys()
    previews = _DRAW_PREVIEWS.keys() & artifacts.keys()
    if _DRAW_EVIDENCE not in artifacts:
        if listed or previews:
            raise ValueError("dump_manifest.json lists files of a draw without its evidence")
        return
    for name in (*listed, _DRAW_EVIDENCE):
        entry = artifacts[name]
        keys = {"available", "required", "stage", "description", "sha256", "unavailable_reason"}
        if name != _DRAW_EVIDENCE:
            keys.add("byte_count")
        if (not isinstance(entry, dict) or set(entry) - {"texture", "shape"} != keys or
                type(entry["available"]) is not bool or entry["required"] is not False or
                entry["stage"] != _DRAW_STAGE or
                (entry["unavailable_reason"] == "") is not entry["available"] or
                not (schema._is_sha256_hex(entry["sha256"]) if entry["available"] else
                     entry["sha256"] == "" and entry.get("byte_count", 0) == 0)):
            raise ValueError(f"dump_manifest.json has an invalid entry for {name}")
    for name in previews:
        stage, made_from = _DRAW_PREVIEWS[name]
        if made_from not in listed:
            raise ValueError(f"dump_manifest.json lists {name} without {made_from}")
        entry = artifacts[name]
        schema.require_artifact(
            artifacts, name, stage, required=False, hashed=False,
            available=isinstance(entry, dict) and entry.get("available") is True)


def _validate_file_list(document: Dict[str, Any], window: bool, text: bool) -> None:
    """Check that ``artifacts`` has an entry for every file of such a package, and no other."""
    artifacts = document["artifacts"]
    if not isinstance(artifacts, dict):
        raise ValueError("dump_manifest.json has no list of files")
    known = {*_PACKAGE_FILES, *_MAP_FILES, "depth_input_source.png", "adaptive_state.json", "window_region.json",
             "gpu_trace_ring.u32", "gpu_trace.json", "gpu_trace_contract.json",
             _DRAW_EVIDENCE, *_DRAW_FILES, *_DRAW_PREVIEWS}
    if text:
        known |= {schema._SUBTITLE_ARTIFACT_FILES["identity"], schema._SUBTITLE_ARTIFACT_FILES["band"],
                  *schema._SUBTITLE_SIDECAR_STAGES}
    for name in artifacts:
        if name not in known:
            raise ValueError(f"dump_manifest.json lists an unknown file {name}")
    for name, (stage, hashed) in _PACKAGE_FILES.items():
        schema.require_artifact(artifacts, name, stage, hashed=hashed)
    schema.require_artifact(
        artifacts, "depth_input_source.png", "model-depth input source preview", required=False, hashed=False)
    has_map = document["warp_map_contract"]["available"]
    for name, stage in _MAP_FILES.items():
        schema.require_artifact(artifacts, name, stage, required=window, available=has_map)
    health = artifacts.get("adaptive_state.json")
    schema.require_artifact(
        artifacts, "adaptive_state.json", "depth-health comparison state", required=False, hashed=False,
        available=isinstance(health, dict) and health.get("available") is True)
    _validate_draw_entries(artifacts)


def _validate_region_summaries(document: Dict[str, Any], window: bool) -> None:
    """Check the short forms of depth_input_region.json and window_region.json, and the latter's entry."""
    if document["depth_input_region"] != {
            "available": True, "artifact": "depth_input_region.json",
            "mode": "window-region" if window else "full-source",
            "geometry_authority": True, "renderer_authority": True}:
        raise ValueError("dump_manifest.json has an invalid depth_input_region")
    summary = document["window_region"]
    if not isinstance(summary, dict) or set(summary) != {
            "available", "artifact", "observer_status", "mapping_status", "geometry_authority",
            "renderer_authority"}:
        raise ValueError("dump_manifest.json has an unknown window_region")
    available, observer, mapping = summary["available"], summary["observer_status"], summary["mapping_status"]
    if (type(available) is not bool or
            summary["artifact"] != ("window_region.json" if available else None) or
            not isinstance(observer, str) or not observer or not isinstance(mapping, str) or not mapping or
            summary["geometry_authority"] is not False or summary["renderer_authority"] is not False or
            (window and (not available or observer != "ok" or mapping != "ok")) or
            (observer == "ok-fullscreen" and (window or not available or mapping != "ok"))):
        raise ValueError("dump_manifest.json has an inconsistent window_region")
    schema.require_artifact(
        document["artifacts"], "window_region.json", "matched-frame window region provenance",
        required=window, available=available, hashed=window)


def _validate_config(document: Dict[str, Any]) -> None:
    config = document["config"]
    field = document["dimensions"]["base_parallax"]
    active = document["cuda_graph_active"]
    if (not isinstance(config, dict) or set(config) != {"schema", "shared_configured", "live_effective"} or
            config["schema"] != schema.CONFIG_SCHEMA or type(active) is not bool):
        raise ValueError("dump_manifest.json has an unknown configuration")
    shared, live = config["shared_configured"], config["live_effective"]
    if (not isinstance(shared, dict) or set(shared) != {"max_packed_encode_width"} or
            type(shared["max_packed_encode_width"]) is not int or not isinstance(live, dict) or
            live != {
                "renderer": "depth-coordinate-v2", "depth_model": live.get("depth_model"),
                "depth_model_url": live.get("depth_model_url"), "model_input_width": field["width"],
                "model_input_height": field["height"], "cuda_graph_active": active}):
        raise ValueError("dump_manifest.json has an invalid configuration")


def validate_v2_dump_manifest_document(document: Any) -> Dict[str, Any]:
    """Check everything that ``dump_manifest.json`` says by itself. Raises ValueError on the first fault."""
    if not isinstance(document, dict) or document.get("schema") != schema.DUMP_MANIFEST_SCHEMA:
        raise ValueError("dump_manifest.json is not of the current package schema")
    if set(document) != _MANIFEST_KEYS:
        raise ValueError(
            f"dump_manifest.json has missing or unknown keys: {sorted(set(document) ^ _MANIFEST_KEYS)}")
    if (document["capture_status"] != "complete" or document["published_atomically"] is not True or
            document["host_sbs_mode"] != "ai" or document["capture"] != "one matched, completed Host-SBS frame" or
            document["trigger"] not in ("button", "file", "button+file")):
        raise ValueError("dump_manifest.json is not a complete atomic publication of Host AI 3D")
    observation_us = schema._uint64(document["matched_observation_timestamp_us"], "matched observation timestamp")
    if schema._uint64(document["matched_frame_id"], "matched frame id") == 0 or observation_us == 0:
        raise ValueError("dump_manifest.json names no frame or no time")
    color_mode = document["color_mode"]
    if (not isinstance(color_mode, str) or
            _COLOR_PREVIEWS.get(color_mode) != (document["color_preview_transform"], document["hdr_preview"])):
        raise ValueError("dump_manifest.json has an unknown colour mode")
    if document["float_previews"] != {
            "packaged": False,
            "generator": "tools/sbsbench/generate_dump_previews.py",
            "normalization": "finite p2-p98 computed on demand"}:
        raise ValueError("dump_manifest.json has an invalid on-demand preview contract")
    selected = document["selected_map"]
    if (not isinstance(selected, dict) or type(selected.get("render_enabled")) is not bool or
            {key: value for key, value in selected.items() if key != "render_enabled"} !=
            coordinate_contract.SELECTED_MAP):
        raise ValueError("dump_manifest.json has an invalid selected-map contract")
    region_rules.require_current_draw_shaders(document)
    setting, clock = field_rules.validate_depth_manifest(document, observation_us)

    summary, subtitle = document["depth_input_region"], document["subtitle_conditioning"]
    window = isinstance(summary, dict) and summary.get("mode") == "window-region"
    text = not (isinstance(subtitle, dict) and subtitle.get("mode") == schema._SUBTITLE_MODE_NONE)
    _validate_dimensions(document, window, text)
    _validate_file_list(document, window, text)
    _validate_region_summaries(document, window)
    text_rules.validate_subtitle_conditioning_manifest(document, document["artifacts"])
    trace_rules.validate_gpu_trace_manifest(document, document["artifacts"])
    _validate_config(document)
    network_rules.validate_network_identity(document, document["artifacts"])
    return {"depth_setting": setting, "depth_observation_timestamp_us": clock}


def _manifest_bytes(root: Path) -> bytes:
    try:
        return (root / "dump_manifest.json").read_bytes()
    except OSError as error:
        raise ValueError("dump_manifest.json is missing") from error


def _read_files(root: Path, artifacts: Dict[str, Any]) -> Dict[str, bytes]:
    """Read every file that the manifest says is there, with the size and the SHA-256 it gives."""
    files = {}
    for name, entry in artifacts.items():
        if not entry["available"]:
            continue
        try:
            payload = (root / name).read_bytes()
        except OSError as error:
            raise ValueError(f"{name} is missing") from error
        if "byte_count" in entry and len(payload) != entry["byte_count"]:
            raise ValueError(f"{name} does not have the size that the manifest gives")
        if "sha256" in entry and hashlib.sha256(payload).hexdigest() != entry["sha256"]:
            raise ValueError(f"{name} content hash mismatch")
        files[name] = payload
    return files


def _json_file(files: Dict[str, bytes], name: str) -> Dict[str, Any]:
    try:
        document = json.loads(files[name].decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f"{name} is malformed") from error
    if not isinstance(document, dict):
        raise ValueError(f"{name} must contain a JSON object")
    return document


def _number_file(files: Dict[str, bytes], name: str, *shape: int) -> Any:
    import numpy as np

    values = np.frombuffer(files[name], dtype="<f4")
    if values.size != int(np.prod(shape)):
        raise ValueError(f"{name} has {values.size} numbers; expected {int(np.prod(shape))}")
    return values.reshape(shape)


def _verify_window_region(
        files: Dict[str, bytes], manifest: Dict[str, Any], region: Dict[str, Any]) -> Dict[str, Any] | None:
    """Check window_region.json, and that a window is the one that depth_input_region.json names."""
    if "window_region.json" not in files:
        return None
    found = region_rules.validate_window_region_document(
        _json_file(files, "window_region.json"), matched_frame_id=manifest["matched_frame_id"],
        source_width=region["source_width"], source_height=region["source_height"])
    rectangle = found["left"], found["top"], found["right"], found["bottom"]
    if region["mode"] == "window-region":
        if region["inference_rect"] != rectangle:
            raise ValueError("depth input rectangle disagrees with window provenance")
        if region["authorization"] != {
                "authority_kind": found["authority_kind"], "observer_generation": found["generation"],
                "hwnd": found["hwnd"], "hwnd_text": found["hwnd_text"], "process_id": found["process_id"],
                "document_id": found["document_id"], "video_id": found["video_id"]}:
            raise ValueError("depth input authorization disagrees with window provenance")
    elif manifest["window_region"]["observer_status"] == "ok-fullscreen" and (
            found["authority_kind"] != "chromium-video" or
            rectangle != (0, 0, region["source_width"], region["source_height"])):
        raise ValueError("ok-fullscreen names something else than a Chromium video on the whole source")
    return found


def _verify_raw_depth(raw: Any, statistics: Any) -> None:
    import numpy as np

    finite = raw[np.isfinite(raw)]
    if finite.size == 0:
        raise ValueError("raw_depth.f32 has no finite number")
    if statistics != {
            "finite_count": finite.size, "sample_count": raw.size, "finite_fraction": finite.size / raw.size,
            "minimum": float(finite.min()), "maximum": float(finite.max())}:
        raise ValueError("raw_depth_statistics does not describe raw_depth.f32")


def _verify_adaptive_state(files: Dict[str, bytes], manifest: Dict[str, Any]) -> None:
    """Check that the record of the network's health is this frame's, by the names of its contract."""
    if "adaptive_state.json" not in files:
        return
    state = _json_file(files, "adaptive_state.json")
    values = state.get("named_values")
    if (state.get("schema") != adaptive_state_contract.TRACE_SCHEMA or
            state.get("source") != adaptive_state_contract.TRACE_SOURCE or
            state.get("capture") != adaptive_state_contract.TRACE_CAPTURE or
            not isinstance(values, dict) or set(values) != set(adaptive_state_contract.FIELD_NAMES) or
            state.get("matched_frame_id") != manifest["matched_frame_id"] or
            state.get("depth_model") != manifest["depth_model"]):
        raise ValueError("adaptive_state.json is not this frame's record")


def _verify_draw_evidence(files: Dict[str, bytes], manifest: Dict[str, Any]) -> Dict[str, Any] | None:
    """Check that the evidence lists the draw's files as the manifest does. What was drawn is not judged."""
    if _DRAW_EVIDENCE not in files:
        return None
    evidence = _json_file(files, _DRAW_EVIDENCE)
    current = evidence.get("schema") == schema.ACTUAL_DRAW_EVIDENCE_SCHEMA
    expected = _DRAW_EVIDENCE_KEYS | {"soft_edges"} if current else _DRAW_EVIDENCE_KEYS
    if (set(evidence) - {"game_text_layers", "focus"} != expected or
            (not current and evidence["schema"] != 4) or evidence["diagnostic_only"] is not True or
            type(evidence["captured"]) is not bool or
            (evidence["unavailable_reason"] == "") is not evidence["captured"]):
        raise ValueError(f"{_DRAW_EVIDENCE} has an unknown layout")
    if evidence["artifacts"] != {
            name: entry for name, entry in manifest["artifacts"].items() if name in _DRAW_FILES}:
        raise ValueError(f"{_DRAW_EVIDENCE} lists other files than the manifest")
    result = {"captured": evidence["captured"], "program": evidence["program"]}
    if current:
        edges = evidence["soft_edges"]
        if not evidence["captured"]:
            if edges is not None:
                raise ValueError("soft_edges cannot describe an unobserved draw")
        else:
            if (not isinstance(edges, dict) or
                    set(edges) != {"t12_bound", "width", "height", "mip_levels", "white_nits"} or
                    type(edges["t12_bound"]) is not bool):
                raise ValueError("invalid soft_edges layout")
            bound = edges["t12_bound"]
            for key in ("width", "height", "mip_levels"):
                size = edges[key]
                if type(size) is not int or (size <= 0 if bound else size != 0):
                    raise ValueError(f"invalid soft_edges {key}")
            if edges["white_nits"] is not None and (
                    not bound or schema._finite_number(edges["white_nits"], "soft_edges white") <= 0):
                raise ValueError("invalid soft_edges white level")
        result["soft_edges"] = edges
    return result


def _verify_pictures(files: Dict[str, bytes], manifest: Dict[str, Any]) -> None:
    """Check that the PNG files open and have the size of what they show."""
    from PIL import Image

    dimensions = manifest["dimensions"]
    for name, of in {"source.png": "source", "depth_input_source.png": "analysis_source", "sbs.png": "packed_sbs",
                     "warp_mask.png": "packed_sbs", "focus_text.png": "packed_sbs", "game_original.png": "source",
                     "game_ink.png": "source"}.items():
        if name not in files:
            continue
        try:
            with Image.open(io.BytesIO(files[name])) as image:
                size = image.size
        except (OSError, Image.DecompressionBombError) as error:
            raise ValueError(f"{name} is not a picture") from error
        if size != (dimensions[of]["width"], dimensions[of]["height"]):
            raise ValueError(f"{name} does not have the size of {of}")


def verify_v2_dump_geometry(dump_dir: Any) -> Dict[str, Any]:
    """Check a package as DUMP_FORMAT.md, What the reader checks, describes.

    Returns what a caller may want to know about it. Raises ValueError on the first fault.
    """
    root = Path(dump_dir)
    manifest = _json_file({"dump_manifest.json": _manifest_bytes(root)}, "dump_manifest.json")
    checked = validate_v2_dump_manifest_document(manifest)
    files = _read_files(root, manifest["artifacts"])
    dimensions, clock = manifest["dimensions"], checked["depth_observation_timestamp_us"]
    width, height = dimensions["base_parallax"]["width"], dimensions["base_parallax"]["height"]

    state = state_rules.validate_v2_state_document(_json_file(files, "v2_state.json"))
    if state["setting"] != checked["depth_setting"] or state["observation_timestamp_us"] != clock:
        raise ValueError("v2_state.json has another setting or time than the manifest")
    region = region_rules.validate_depth_input_region_document(
        _json_file(files, "depth_input_region.json"), matched_frame_id=manifest["matched_frame_id"],
        source_width=dimensions["source"]["width"], source_height=dimensions["source"]["height"],
        tensor_width=width, tensor_height=height)
    if region["mode"] != manifest["depth_input_region"]["mode"] or (
            region["inference_width"], region["inference_height"]) != (
            dimensions["analysis_source"]["width"], dimensions["analysis_source"]["height"]):
        raise ValueError("depth_input_region.json disagrees with the manifest")
    if "actual_geometry_constants.u32" in files:
        region_rules.verify_geometry_constants(files["actual_geometry_constants.u32"], region, dimensions["content_fit"])
    window = _verify_window_region(files, manifest, region)
    network_rules.validate_model_input_shape_document(_json_file(files, "model_input_shape.json"), width, height)
    if _json_file(files, "subtitle_conditioning.json") != manifest["subtitle_conditioning"]:
        raise ValueError("subtitle_conditioning.json disagrees with the manifest")
    trace = trace_rules.verify_gpu_trace_files(files, manifest, region)
    field_rules.verify_kept_depth(trace, clock, manifest["depth_state"]["kept"])
    text = field_rules.verify_subtitle_files(files, manifest, region, clock, trace)
    _verify_adaptive_state(files, manifest)
    draw = _verify_draw_evidence(files, manifest)
    _verify_pictures(files, manifest)

    _number_file(files, "model_input.f32", 3, height, width)
    _verify_raw_depth(_number_file(files, "raw_depth.f32", height, width), manifest["raw_depth_statistics"])
    base = _number_file(files, "base_parallax.f32", height, width)
    eyes = _number_file(files, "eye_shifts.f32", 2, height, width)
    grid = dimensions["shown_rows"]
    rows = _number_file(files, "shown_rows.f32", grid["height"], grid["width"])
    field_rules.validate_depth_fields(base, eyes, rows, region["tensor_content_rect"])
    warp_map = (field_rules.verify_warp_map(
        files["warp_map.f32"], files["warp_mask.png"], manifest["warp_map_contract"], region, eyes, rows)
                if manifest["warp_map_contract"]["available"] else None)
    return {
        "width": width,
        "height": height,
        "depth_setting": manifest["depth_setting"],
        "depth_state": manifest["depth_state"],
        "depth_input_region": region,
        "window_region": window,
        "text": text,
        "gpu_trace": trace,
        "draw": draw,
        "warp_map": warp_map,
    }


def generate_float_artifact_previews(
        dump_dir: Any, artifact_name: str, output_dir: Any) -> Dict[str, Any]:
    """Make PNG pictures of one ``.f32`` file of a package that passes every check.

    They are written outside of the package. A field of single numbers gives a gray and a coloured
    picture of its values between their 2 % and 98 % points. ``model_input.f32`` gives the picture
    that the network was shown, by reversing the normalization in ``model_input_shape.json``.
    """
    import numpy as np
    from PIL import Image

    root, destination = Path(dump_dir), Path(output_dir)
    if root.resolve() in (destination.resolve(), *destination.resolve().parents):
        raise ValueError("preview output directory must be outside the dump package")
    # A preview is shown as derived from a sound package, so check all of it before writing.
    verify_v2_dump_geometry(root)
    manifest = json.loads(_manifest_bytes(root))
    stem = artifact_name[:-4] if isinstance(artifact_name, str) and artifact_name.endswith(".f32") else None
    if stem not in ("model_input", "raw_depth", "base_parallax", "eye_shifts", "shown_rows"):
        raise ValueError("no pictures can be made of this file")
    extent = manifest["dimensions"][stem]
    width, height = extent["width"], extent["height"]
    files = _read_files(root, {
        name: manifest["artifacts"][name] for name in (artifact_name, "model_input_shape.json")})

    if stem == "model_input":
        shape = _json_file(files, "model_input_shape.json")
        means = np.asarray(shape["imagenet_mean"], dtype=np.float32)
        stds = np.asarray(shape["imagenet_std"], dtype=np.float32)
        planes = _number_file(files, artifact_name, 3, height, width)
        rgb = np.moveaxis(planes * stds[:, None, None] + means[:, None, None], 0, 2)
        nonfinite = ~np.isfinite(rgb).all(axis=2)
        encoded = np.rint(np.clip(np.nan_to_num(rgb), 0.0, 1.0) * 255.0).astype(np.uint8)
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

    field = _number_file(files, artifact_name, height, width)
    invalid = ~np.isfinite(field)
    finite = field[~invalid]
    low, high = np.percentile(finite, (2.0, 98.0)).astype(np.float32)
    if not float(high) > float(low):
        low = np.float32(np.min(finite))
        high = np.float32(np.max(finite))
    if float(high) > float(low):
        normalized = np.clip((np.where(invalid, low, field) - low) / (high - low), 0.0, 1.0)
    else:
        normalized = np.full(field.shape, np.float32(0.5), dtype=np.float32)
    gray = np.repeat(np.rint(normalized * 255.0).astype(np.uint8)[:, :, None], 3, axis=2)
    jet = np.empty_like(gray)
    for channel, middle in enumerate((3.0, 2.0, 1.0)):
        jet[:, :, channel] = np.rint(
            np.clip(1.5 - np.abs(4.0 * normalized - middle), 0.0, 1.0) * 255.0)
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
    "generate_float_artifact_previews",
    "validate_v2_dump_manifest_document",
    "verify_v2_dump_geometry",
]
