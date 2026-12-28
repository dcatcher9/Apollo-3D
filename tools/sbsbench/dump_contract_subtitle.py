"""Text identity, mask and protection rules of a depth-coordinate-v2 dump."""

from __future__ import annotations

import math
from typing import Any, Dict

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
    from . import host_sbs_shader_manifest as shader_manifest
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore
    import host_sbs_shader_manifest as shader_manifest  # type: ignore

try:
    from .dump_contract_schema import (
        PICTURE_FORMATS, SUBTITLE_IDENTITY_RECIPE, SUBTITLE_IDENTITY_SCHEMA, SUBTITLE_IDENTITY_TAG,
        SUBTITLE_IDENTITY_WORD_COUNT,
        _BACKGROUND_KINDS, _CONTRACT_TAG, _GAME_LAYER_ARTIFACTS, _GAME_LAYER_PROTECTIONS,
        _SUBTITLE_ARTIFACT_DIMENSIONS, _SUBTITLE_ARTIFACT_FILES, _SUBTITLE_ARTIFACT_STAGES,
        _SUBTITLE_BAND_MAX_EXTENT, _SUBTITLE_IDENTITY_MASK_COPY_WORD, _SUBTITLE_MASK_SHADER_SPECS,
        _SUBTITLE_MATTE_ARTIFACT, _SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK, _SUBTITLE_PROTECTION,
        _SUBTITLE_SIDECAR_STAGES, _TEXT_MASK_ARTIFACT_ONNX_SHA256, _TEXT_MASK_ASSET_PATH,
        _TEXT_MASK_CONTRACT_SCHEMA, _TEXT_MASK_CONVERSION_CALIBRATION_PROFILE, _TEXT_MASK_CONVERSION_RECIPE,
        _TEXT_MASK_CONVERSION_TOOL, _TEXT_MASK_CONVERSION_VERSION, _TEXT_MASK_ENGINE_RECIPE,
        _TEXT_MASK_MODEL_NAME, _TEXT_MASK_PICTURE_SHAPES, _TEXT_MASK_SHAPE_HOLD, _TEXT_MASK_SOURCE_ONNX_SHA256,
        _TEXT_MASK_SOURCE_URL, _is_sha256_hex, _uint32_words, _uint64, _uint64_words, require_artifact,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # type: ignore
        PICTURE_FORMATS, SUBTITLE_IDENTITY_RECIPE, SUBTITLE_IDENTITY_SCHEMA, SUBTITLE_IDENTITY_TAG,
        SUBTITLE_IDENTITY_WORD_COUNT,
        _BACKGROUND_KINDS, _CONTRACT_TAG, _GAME_LAYER_ARTIFACTS, _GAME_LAYER_PROTECTIONS,
        _SUBTITLE_ARTIFACT_DIMENSIONS, _SUBTITLE_ARTIFACT_FILES, _SUBTITLE_ARTIFACT_STAGES,
        _SUBTITLE_BAND_MAX_EXTENT, _SUBTITLE_IDENTITY_MASK_COPY_WORD, _SUBTITLE_MASK_SHADER_SPECS,
        _SUBTITLE_MATTE_ARTIFACT, _SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK, _SUBTITLE_PROTECTION,
        _SUBTITLE_SIDECAR_STAGES, _TEXT_MASK_ARTIFACT_ONNX_SHA256, _TEXT_MASK_ASSET_PATH,
        _TEXT_MASK_CONTRACT_SCHEMA, _TEXT_MASK_CONVERSION_CALIBRATION_PROFILE, _TEXT_MASK_CONVERSION_RECIPE,
        _TEXT_MASK_CONVERSION_TOOL, _TEXT_MASK_CONVERSION_VERSION, _TEXT_MASK_ENGINE_RECIPE,
        _TEXT_MASK_MODEL_NAME, _TEXT_MASK_PICTURE_SHAPES, _TEXT_MASK_SHAPE_HOLD, _TEXT_MASK_SOURCE_ONNX_SHA256,
        _TEXT_MASK_SOURCE_URL, _is_sha256_hex, _uint32_words, _uint64, _uint64_words, require_artifact,
    )


def _subtitle_tensor_content(
        field_width: int, field_height: int,
        tensor_content: tuple[int, int, int, int] | None
) -> tuple[int, int, int, int]:
    """Validate the real-source half-open rectangle inside one DAV2 tensor."""

    content = ((0, 0, field_width, field_height)
               if tensor_content is None else tensor_content)
    if (not isinstance(content, tuple) or len(content) != 4 or
            any(isinstance(value, bool) or not isinstance(value, int) for value in content)):
        raise ValueError("subtitle tensor content must be an integer half-open rectangle")
    left, top, right, bottom = content
    if (left < 0 or top < 0 or left >= right or top >= bottom or
            right > field_width or bottom > field_height):
        raise ValueError("subtitle tensor content is outside the DAV2 field")
    return content


def _subtitle_band_height(source_width: int, source_height: int) -> int:
    """Height of the band the mask network's input is cut from: the whole picture."""
    if not coordinate_contract.TEXT_MASK.source_crop_whole_picture:
        raise ValueError("the text mask contract's crop is not the whole picture")
    return source_height if source_width > 0 else 0


def _subtitle_mask_rows(
        source_width: int, source_height: int,
        given_rows: tuple[int, int] | None = None) -> tuple[int, int]:
    """First row and row count of the analysed picture that a text matte and its band cover.

    The mask network's matte covers the whole picture. A mask the host was given (a
    text game's own text) covers ``given_rows``, the text's own first row and row count.
    """
    if given_rows is None:
        band_height = _subtitle_band_height(source_width, source_height)
        return source_height - band_height, band_height
    top, count = given_rows
    if (any(type(value) is not int for value in (top, count)) or count <= 0 or top < 0 or
            top + count > source_height):
        raise ValueError("given text mask rows do not lie inside the analysed picture")
    return top, count


def validate_subtitle_identity_words(
        payload: Any, *, evidence_frame_id: int, analysis_generation: int,
        source_width: int, source_height: int, field_width: int, field_height: int,
        tensor_content: tuple[int, int, int, int] | None,
        observation_timestamp_us: int,
        given_rows: tuple[int, int] | None = None) -> Dict[str, Any]:
    """Check the 32 words (tag SCT6) that name the observation a text mask is of.

    Word 2 is one when the observation's mask is current (the mask network ran for it, or the
    host was given its mask); it can be one while nothing is protected. Word 23 repeats it.
    ``observation_timestamp_us`` is the time of the depth, words 20..21. Words 24..25 are the time
    of the observation itself. Word 26 is one with a usable depth, word 27 with text in a given mask.
    """
    words = _uint32_words(payload, SUBTITLE_IDENTITY_WORD_COUNT, "SCT6 identity")
    frame = _uint64(evidence_frame_id, "SCT6 frame")
    generation = _uint64(analysis_generation, "SCT6 analysis generation")
    timestamp = _uint64(observation_timestamp_us, "SCT6 observation time")
    content = _subtitle_tensor_content(field_width, field_height, tensor_content)
    if not frame or not timestamp or source_width <= 0 or source_height <= 0:
        raise ValueError("SCT6 identity has no frame, source time or source to name")
    band_top, band_height = _subtitle_mask_rows(source_width, source_height, given_rows)
    mask_current = words[2]
    expected = [0] * SUBTITLE_IDENTITY_WORD_COUNT
    expected[:4] = (SUBTITLE_IDENTITY_SCHEMA, SUBTITLE_IDENTITY_TAG, mask_current, 0)
    expected[4:8] = (frame & 0xFFFFFFFF, frame >> 32, generation & 0xFFFFFFFF, generation >> 32)
    expected[8:12] = (source_width, source_height, band_top, band_height)
    expected[12:16] = (field_width, field_height, 0, 0)
    expected[16:20] = content
    expected[20:23] = (timestamp & 0xFFFFFFFF, timestamp >> 32, SUBTITLE_IDENTITY_RECIPE)
    expected[_SUBTITLE_IDENTITY_MASK_COPY_WORD] = mask_current
    expected[24:28] = words[24:28]
    if (mask_current > 1 or list(words) != expected or words[26] > 1 or words[27] > 1
            or (words[27] and (not mask_current or given_rows is None))
            or not _uint64_words(*words[24:26])):
        raise ValueError("SCT6 identity differs from the observation it should name")
    if mask_current and max(source_width, source_height) > _SUBTITLE_BAND_MAX_EXTENT:
        raise ValueError("SCT6 identity claims a current mask for a picture too large to have one")
    return {
        "mask_current": mask_current == 1,
        "band_top": band_top, "band_height": band_height,
        "tensor_content_rect": content,
        "words": words,
    }


def _subtitle_artifact_layouts(
        source_width: int, source_height: int,
        given_rows: tuple[int, int] | None = None
) -> Dict[str, tuple[Dict[str, Any] | None, int]]:
    """Dimensions and byte lengths of the native text band and observation identity."""
    if any(type(value) is not int or not 0 < value <= 0xFFFFFFFF
           for value in (source_width, source_height)):
        raise ValueError("text band source extent is unsupported")
    # A picture too large for the mask has a one-pixel band.
    has_band = max(source_width, source_height) <= _SUBTITLE_BAND_MAX_EXTENT
    band_width, band_height = (
        (source_width, _subtitle_mask_rows(source_width, source_height, given_rows)[1])
        if has_band else (1, 1))

    def words(count: int) -> Dict[str, Any]:
        return {"word_count": count, "format": "uint32-le structured buffer"}

    return {
        "identity": (words(SUBTITLE_IDENTITY_WORD_COUNT), SUBTITLE_IDENTITY_WORD_COUNT * 4),
        "band": ({"width": band_width, "height": band_height, "format": "DXGI_FORMAT_R16G16B16A16_FLOAT",
                  "format_value": 10},
                 band_width * band_height * 8),
    }


def _subtitle_shader_contract(
        specs: tuple[tuple[str, str, str], ...]) -> Dict[str, Any]:
    shader = coordinate_contract.SHADER_IMPLEMENTATION
    return {
        "depth_coordinate_v2_schema": coordinate_contract.CONTRACT_SCHEMA,
        "depth_coordinate_v2_tag": _CONTRACT_TAG,
        "source_closure_schema": shader.source_closure_schema,
        "source_compile_flags": shader.source_compile_flags,
        "source_macro_count": shader.source_macro_count,
        "source_closure_sha256": shader.source_closure_sha256,
        "source_specs": [
            {
                "source_file": source_file,
                "entrypoint": entrypoint,
                "target": target,
            }
            for source_file, entrypoint, target in specs
        ],
    }


def _subtitle_mask_picture_shape(mask: Any) -> tuple[int, int] | None:
    """The (width, height) a dump says its frame was read at, when it is one of the network's shapes."""
    try:
        shape = mask["model"]["input"]["shape"]
        picture = (shape[3], shape[2])
    except (KeyError, IndexError, TypeError):
        return None
    return picture if picture in _TEXT_MASK_PICTURE_SHAPES else None


def _subtitle_mask_shape_fits(picture: tuple[int, int], width: int, height: int) -> bool:
    """A single dump can name any shape the host could have held for this analysis source."""
    ratio = math.log(width / height)

    def distance(shape: tuple[int, int]) -> float:
        return abs(math.log(shape[0] / shape[1]) - ratio)

    nearest = min(distance(shape) for shape in _TEXT_MASK_PICTURE_SHAPES)
    return distance(picture) <= nearest + _TEXT_MASK_SHAPE_HOLD


def _subtitle_mask_contract(picture: Any = None) -> Dict[str, Any]:
    """The text mask network, and the passes that make its input and its matte. `picture` is the (width, height)
    the frame was read at, one of the network's shapes; without it, the 16:9 one."""
    default = coordinate_contract.TEXT_MASK.input_shape
    width, height = picture or (default[3], default[2])
    return {
        "contract_schema": _TEXT_MASK_CONTRACT_SCHEMA,
        "model": {
            "name": _TEXT_MASK_MODEL_NAME,
            "asset_path": _TEXT_MASK_ASSET_PATH,
            "artifact_onnx_sha256": _TEXT_MASK_ARTIFACT_ONNX_SHA256,
            "source_url": _TEXT_MASK_SOURCE_URL,
            "source_onnx_sha256": _TEXT_MASK_SOURCE_ONNX_SHA256,
            "conversion_tool": _TEXT_MASK_CONVERSION_TOOL,
            "conversion_version": _TEXT_MASK_CONVERSION_VERSION,
            "conversion_recipe": _TEXT_MASK_CONVERSION_RECIPE,
            "conversion_calibration_profile": (
                _TEXT_MASK_CONVERSION_CALIBRATION_PROFILE),
            "engine_recipe": _TEXT_MASK_ENGINE_RECIPE,
            "preprocess_profile": coordinate_contract.TEXT_MASK.preprocess_profile,
            "source_crop": coordinate_contract.TEXT_MASK.source_crop,
            "input": {
                "name": coordinate_contract.TEXT_MASK.input_name,
                "dtype": coordinate_contract.TEXT_MASK.input_dtype,
                "layout": coordinate_contract.TEXT_MASK.input_layout,
                "shape": [*coordinate_contract.TEXT_MASK.input_shape[:2], height, width],
                "channels": list(coordinate_contract.TEXT_MASK.input_channels),
            },
            "output": {
                "name": coordinate_contract.TEXT_MASK.output_name,
                "dtype": coordinate_contract.TEXT_MASK.output_dtype,
                "layout": coordinate_contract.TEXT_MASK.output_layout,
                "shape": [*coordinate_contract.TEXT_MASK.output_shape[:2], height, width],
            },
        },
        "matte": {
            "format": ("R32_UINT at the band's native size; 1 where a pixel is protected as text, "
                       "2 only as a corner logo"),
            "artifact": _SUBTITLE_MATTE_ARTIFACT,
            "recorded_with": "actual_draw_evidence.json",
        },
        "shader_contract": _subtitle_shader_contract(_SUBTITLE_MASK_SHADER_SPECS),
    }


def _subtitle_given_mask_contract() -> Dict[str, Any]:
    """A mask the host was given: where it comes from and the passes that make its matte."""
    group = shader_manifest.TEXT_GIVEN_MASK_GROUP
    return {
        "source": "the coverage of its own text that a Game 3D text game's helper reports",
        "matte": {
            "format": "R32_UINT at the size of the mask's rows; 1 where a pixel is protected (a given mask is text)",
            "artifact": _SUBTITLE_MATTE_ARTIFACT,
            "recorded_with": "actual_draw_evidence.json",
        },
        "shader_contract": {
            "source_closure_schema": shader_manifest.SOURCE_CLOSURE_SCHEMA,
            "source_compile_flags": shader_manifest.SHADER_COMPILE_FLAGS,
            "source_macro_count": shader_manifest.SOURCE_MACRO_COUNT,
            "source_closure_sha256": group.source_closure_sha256,
            "source_specs": [
                {
                    "source_file": spec.source_file,
                    "entrypoint": spec.source_entrypoint,
                    "target": spec.source_target,
                }
                for spec in group.specs
            ],
        },
    }


def _validate_subtitle_mask_rows(
        value: Any, source_width: Any, source_height: Any) -> tuple[int, int] | None:
    """Check the manifest's ``mask_rows`` and return a given mask's rows, or None.

    ``mask_rows`` is the first row (``top``) and the row count (``count``) of the analysed
    picture that the matte and the band cover, and whether those rows are the ones of a mask
    the host was ``given`` (a text game's own text) instead of the mask network's whole picture.
    """
    if any(type(extent) is not int or not 0 < extent <= 0xFFFFFFFF
           for extent in (source_width, source_height)):
        raise ValueError("text band source extent is unsupported")
    if (not isinstance(value, dict) or set(value) != {"top", "count", "given"} or
            type(value["given"]) is not bool or
            any(type(value[key]) is not int for key in ("top", "count"))):
        raise ValueError("active text protection does not say which rows its mask covers")
    if not value["given"]:
        if (value["top"], value["count"]) != _subtitle_mask_rows(source_width, source_height):
            raise ValueError("the mask network's rows are not the whole picture")
        return None
    # A given mask needs a band, so its picture is never too large to have one.
    if max(source_width, source_height) > _SUBTITLE_BAND_MAX_EXTENT:
        raise ValueError("given text mask rows name a picture too large to have a band")
    return _subtitle_mask_rows(source_width, source_height, (value["top"], value["count"]))


def manifest_given_text_rows(manifest: Dict[str, Any]) -> tuple[int, int] | None:
    """The rows of a given mask in an already validated manifest, or None."""
    subtitle = manifest.get("subtitle_conditioning")
    rows = subtitle.get("mask_rows") if isinstance(subtitle, dict) else None
    if not isinstance(rows, dict) or rows.get("given") is not True:
        return None
    return rows["top"], rows["count"]


def _validate_layer_inputs(subtitle: Dict[str, Any], artifacts: Dict[str, Any], native: Dict[str, Any]) -> None:
    """The files of a game's text layers, and how the scene behind the text was filled in."""
    counts = subtitle["background_pixels"]
    area = native["width"] * native["height"]
    if subtitle["background_kind_codes"] != _BACKGROUND_KINDS:
        raise ValueError("invalid game layer background kinds")
    if counts is not None and (
            not isinstance(counts, dict) or set(counts) != {"estimated", "unresolved"} or
            any(type(n) is not int or n < 0 for n in counts.values()) or
            sum(counts.values()) > area):
        raise ValueError("invalid game layer background counts")
    for key in ("original", "premultiplied_ink", "background_kind"):
        name = _GAME_LAYER_ARTIFACTS[key]
        record = artifacts.get(name)
        if (not isinstance(record, dict) or type(record.get("available")) is not bool or
                record.get("required") is not False or record.get("stage") != "actual draw binding observation"):
            raise ValueError(f"invalid game layer descriptor for {name}")
        if not record["available"]:
            continue
        is_kind = key == "background_kind"
        texture = dict(native, format="DXGI_FORMAT_R8_UINT", format_value=62) if is_kind else native
        size = area if is_kind else area * PICTURE_FORMATS[native["format"]][1]
        if (record.get("texture") != texture or record.get("byte_count") != size or
                not _is_sha256_hex(record.get("sha256")) or (is_kind and counts is None)):
            raise ValueError(f"invalid game layer layout for {name}")


def validate_subtitle_conditioning_manifest(document: Dict[str, Any], artifacts: Dict[str, Any]) -> None:
    """Check the manifest's description of what protects text in the frame, and the text files' entries."""
    subtitle = document["subtitle_conditioning"]
    mode = subtitle.get("mode") if isinstance(subtitle, dict) else None
    if mode not in (_SUBTITLE_MODE_NONE, _SUBTITLE_MODE_TEXT_MASK, *_GAME_LAYER_PROTECTIONS):
        raise ValueError("unsupported subtitle-protection authority")
    if mode == _SUBTITLE_MODE_NONE:
        if subtitle != {"mode": mode, "protection": None, "mask_rows": None, "mask": None, "artifacts": {}}:
            raise ValueError("inactive subtitle protection is not canonical")
        if any(name in artifacts for name in (
                _SUBTITLE_ARTIFACT_FILES["identity"], _SUBTITLE_ARTIFACT_FILES["band"], *_SUBTITLE_SIDECAR_STAGES)):
            raise ValueError("inactive subtitle protection exposes text-protection artifacts")
        return
    layers = mode in _GAME_LAYER_PROTECTIONS
    expected_keys = {"mode", "protection", "mask_rows", "mask", "artifacts"}
    if layers:
        expected_keys |= {"background_kind_codes", "background_pixels"}
    if set(subtitle) != expected_keys:
        raise ValueError("dump_manifest.json has an invalid subtitle-protection contract")
    if subtitle["protection"] != (_GAME_LAYER_PROTECTIONS[mode] if layers else _SUBTITLE_PROTECTION):
        raise ValueError("active text protection does not say what it protects")
    dimensions = document["dimensions"]
    source_shape = dimensions["analysis_source"]
    given_rows = _validate_subtitle_mask_rows(
        subtitle["mask_rows"], source_shape["width"], source_shape["height"])
    # The mask's maker: the mask network and its passes, or the passes of a given mask.
    if given_rows is not None and subtitle["mask"] != _subtitle_given_mask_contract():
        raise ValueError("active text protection has unknown given-mask provenance")
    if given_rows is None:
        if layers:
            raise ValueError("game layers require a given mask")
        picture = _subtitle_mask_picture_shape(subtitle["mask"])
        if picture is None or subtitle["mask"] != _subtitle_mask_contract(picture):
            raise ValueError("active text protection has unknown mask-network provenance")
        if not _subtitle_mask_shape_fits(picture, source_shape["width"], source_shape["height"]):
            raise ValueError("mask-network shape does not fit analysis_source")
    if subtitle["artifacts"] != (
            _SUBTITLE_ARTIFACT_FILES | _GAME_LAYER_ARTIFACTS if layers else _SUBTITLE_ARTIFACT_FILES):
        raise ValueError("active text protection has unknown artifact roles")
    layouts = _subtitle_artifact_layouts(source_shape["width"], source_shape["height"], given_rows)
    for role, (layout, byte_count) in layouts.items():
        name = _SUBTITLE_ARTIFACT_FILES[role]
        require_artifact(artifacts, name, _SUBTITLE_ARTIFACT_STAGES[role], byte_count=byte_count)
        if dimensions.get(_SUBTITLE_ARTIFACT_DIMENSIONS[role]) != layout:
            raise ValueError(f"dump_manifest.json text-protection dimensions disagree for {role}")
    native = dimensions["source"]
    if dimensions.get("render_source") != native:
        raise ValueError("native rendered source dimensions disagree with source")
    for name, stage in _SUBTITLE_SIDECAR_STAGES.items():
        require_artifact(
            artifacts, name, stage,
            byte_count=native["width"] * native["height"] * PICTURE_FORMATS[native["format"]][1])
    if layers:
        _validate_layer_inputs(subtitle, artifacts, native)
