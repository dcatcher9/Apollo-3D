"""Field, text and map rules of a depth-coordinate-v2 dump, and the checks of the files they are about."""

from __future__ import annotations

import io
from typing import Any, Dict, Mapping

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
    from .dump_contract_gpu_trace import gpu_trace_depth_owner
    from .dump_contract_schema import (
        FIELD_TOLERANCE, SUBTITLE_IDENTITY_WORD_COUNT, WARP_MAP_CONTRACT_SCHEMA, _BACKGROUND_KINDS, _FIELD_LIMITS,
        _GAME_LAYER_ARTIFACTS, _GAME_LAYER_PROTECTIONS, _SUBTITLE_ARTIFACT_FILES, _SUBTITLE_MATTE_ARTIFACT,
        _SUBTITLE_MODE_NONE, _float32, _uint32_words, _uint64_words,
    )
    from .dump_contract_state import validate_depth_setting
    from .dump_contract_subtitle import manifest_given_text_rows, validate_subtitle_identity_words
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore
    from dump_contract_gpu_trace import gpu_trace_depth_owner  # type: ignore
    from dump_contract_schema import (  # type: ignore
        FIELD_TOLERANCE, SUBTITLE_IDENTITY_WORD_COUNT, WARP_MAP_CONTRACT_SCHEMA, _BACKGROUND_KINDS, _FIELD_LIMITS,
        _GAME_LAYER_ARTIFACTS, _GAME_LAYER_PROTECTIONS, _SUBTITLE_ARTIFACT_FILES, _SUBTITLE_MATTE_ARTIFACT,
        _SUBTITLE_MODE_NONE, _float32, _uint32_words, _uint64_words,
    )
    from dump_contract_state import validate_depth_setting  # type: ignore
    from dump_contract_subtitle import manifest_given_text_rows, validate_subtitle_identity_words  # type: ignore

# How far the map may be from the place that the fields give, in pixels of the source. The GPU
# filters with weights of 1/256, and the map's shares are float32.
MAP_TOLERANCE_PX = 0.02
# The page beyond a window's reach is not looked up at all, so only the float32 shares are left.
PAGE_TOLERANCE_PX = 2.0e-3
# How near to the picture's side the shader's float32 shares decide, as a share of the picture.
_SIDE = 1.0e-6
# How near to the middle between two rows of a field they decide which of the two is the closer one.
_HALF_WAY = 1.0e-3


def validate_depth_manifest(document: Dict[str, Any], observation_us: int) -> tuple[tuple[float, float, float], int]:
    """Check the setting, the depth's own time and the names of the fields. Returns the setting and that time."""
    setting = document["depth_setting"]
    if not isinstance(setting, dict) or set(setting) != {"in_front", "behind", "window_multiplier"}:
        raise ValueError("dump_manifest.json has an unknown depth_setting")
    values = validate_depth_setting(
        setting["in_front"], setting["behind"], setting["window_multiplier"], "dump_manifest.json depth_setting")
    state = document["depth_state"]
    clock = state.get("observation_timestamp_us") if isinstance(state, dict) else None
    if (type(clock) is not int or not 0 < clock <= observation_us or
            state != {"artifact": "v2_state.json", "observation_timestamp_us": clock, "kept": clock != observation_us}):
        raise ValueError("dump_manifest.json has an invalid depth_state")
    contract = coordinate_contract.FINAL_PARALLAX
    if document["final_parallax"] != {
            "contract_schema": contract.schema,
            "artifact": "base_parallax.f32",
            "eyes_artifact": "eye_shifts.f32",
            "rows_artifact": "shown_rows.f32",
            "authority": contract.authority,
            "publication_policy": contract.publication_policy,
            "reuse_policy": contract.reuse_policy,
            "invalid_policy": contract.invalid_policy,
            "current_rgb_policy": contract.current_rgb_policy}:
        raise ValueError("dump_manifest.json has an invalid final-parallax contract")
    return values, clock


def content_fit(source_width: int, source_height: int, eye_width: int, eye_height: int) -> tuple[float, float]:
    """The share of an eye's picture that the source fills, in the host's float32 steps."""
    source = _float32(source_width / source_height)
    eye = _float32(eye_width / eye_height)
    return (_float32(source / eye) if eye > source else 1.0,
            _float32(eye / source) if eye < source else 1.0)


def validate_warp_map_manifest(document: Dict[str, Any], dimensions: Dict[str, Any], window: bool) -> bool:
    """Check ``warp_map_contract`` against the sizes. Returns whether there is a map."""
    contract = document["warp_map_contract"]
    if contract == {"available": False, "schema": WARP_MAP_CONTRACT_SCHEMA, "artifact": None}:
        if window:
            raise ValueError("a package with a window needs the map of the draw")
        return False
    source, eye, fit = dimensions["source"], dimensions["eye"], dimensions["content_fit"]
    if contract != {
            "available": True,
            "schema": WARP_MAP_CONTRACT_SCHEMA,
            "artifact": "warp_map.f32",
            "width": 2 * eye["width"],
            "height": eye["height"],
            "eye_width": eye["width"],
            "eye_height": eye["height"],
            "source_width": source["width"],
            "source_height": source["height"],
            "content_scale_x": fit["scale_x"],
            "content_scale_y": fit["scale_y"],
            "dtype": "float32-le",
            "layout": "row-major",
            "channels": ["source_x", "source_y"]}:
        raise ValueError("dump_manifest.json has an invalid warp-map contract")
    return True


def validate_depth_fields(base: Any, eyes: Any, rows: Any, content: tuple[int, int, int, int]) -> None:
    """Check what holds for the fields of every picture: DUMP_FORMAT.md, Fields.

    ``base`` is H x W, ``eyes`` is 2 x H x W with the left eye first, ``rows`` has one number for
    every 4 x 4 cells of the picture, and ``content`` is the picture's rectangle of cells in the field.
    """
    import numpy as np

    left, top, right, bottom = content
    width, height = right - left, bottom - top
    if (base.ndim != 2 or eyes.shape != (2, *base.shape) or
            rows.shape != ((height + 3) // 4, (width + 3) // 4)):
        raise ValueError("the depth fields do not have the sizes that belong together")
    for name, field in (("base_parallax.f32", base), ("eye_shifts.f32", eyes), ("shown_rows.f32", rows)):
        if not np.isfinite(field).all():
            raise ValueError(f"{name} contains non-finite values")
    for name, field in (("base_parallax.f32", base), ("eye_shifts.f32", eyes)):
        if np.abs(field).max() > _FIELD_LIMITS.shift_limit + FIELD_TOLERANCE:
            raise ValueError(f"{name} has a shift beyond the limit")
        margins = [(0, 0)] * (field.ndim - 2) + [(top, field.shape[-2] - bottom), (left, field.shape[-1] - right)]
        if not np.array_equal(np.pad(field[..., top:bottom, left:right], margins, mode="edge"), field):
            raise ValueError(f"{name} does not repeat the picture's edge in its padding")

    steps = np.diff(eyes[:, top:bottom, left:right].astype(np.float64), axis=2)
    steps[1] *= -1.0  # What falls for the left eye rises for the right one.
    if (steps.min() < -_FIELD_LIMITS.covered_slope / width - FIELD_TOLERANCE or
            steps.max() > _FIELD_LIMITS.seen_slope / width + FIELD_TOLERANCE):
        raise ValueError("eye_shifts.f32 changes too fast along a row")

    stands = np.minimum((4.0 * np.arange(rows.shape[0]) + 2.0) / height, 1.0 - 0.5 / height)
    shown = rows.astype(np.float64) + stands[:, None]
    margin = 0.5 / height - FIELD_TOLERANCE
    if shown.min() < margin or shown.max() > 1.0 - margin:
        raise ValueError("shown_rows.f32 leaves the picture")
    if np.diff(shown, axis=0).min(initial=0.0) < -FIELD_TOLERANCE:
        raise ValueError("shown_rows.f32 shows a row above the one before it")


def verify_subtitle_files(
        files: Dict[str, bytes], manifest: Dict[str, Any], region: Dict[str, Any],
        clock: int, trace: Dict[str, Any]) -> Dict[str, Any]:
    """Check that the text files are those of this frame, region and depth."""
    subtitle = manifest["subtitle_conditioning"]
    if subtitle["mode"] == _SUBTITLE_MODE_NONE:
        return {"mode": _SUBTITLE_MODE_NONE}
    observation_us = manifest["matched_observation_timestamp_us"]
    payload = files[_SUBTITLE_ARTIFACT_FILES["identity"]]
    given_rows = manifest_given_text_rows(manifest)
    identity = validate_subtitle_identity_words(
        payload,
        evidence_frame_id=manifest["matched_frame_id"],
        analysis_generation=region["analysis_generation"],
        source_width=region["inference_width"], source_height=region["inference_height"],
        field_width=region["tensor_width"], field_height=region["tensor_height"],
        tensor_content=region["tensor_content_rect"],
        observation_timestamp_us=clock,
        given_rows=given_rows)
    words = _uint32_words(payload, SUBTITLE_IDENTITY_WORD_COUNT, "SCT6 identity")
    if _uint64_words(*words[24:26]) != observation_us or words[26] != 1:
        raise ValueError("the text identity does not name this frame's time and a usable depth")
    if trace["available"] and tuple(trace["matched_record"]["text_identity_words"]) != words:
        raise ValueError("the text identity differs from the one in the GPU trace")
    if subtitle["mode"] in _GAME_LAYER_PROTECTIONS:
        kinds = files.get(_GAME_LAYER_ARTIFACTS["background_kind"])
        if kinds is not None:
            counts = {name: kinds.count(int(code)) for code, name in _BACKGROUND_KINDS.items()}
            if sum(counts.values()) != len(kinds):
                raise ValueError("game_background_kind.u8 has an unknown kind of background")
            del counts["unchanged"]
            if counts != subtitle["background_pixels"]:
                raise ValueError("background_pixels does not count game_background_kind.u8")
    marked = None
    if _SUBTITLE_MATTE_ARTIFACT in files:
        import numpy as np

        marked = int(np.count_nonzero(np.frombuffer(files[_SUBTITLE_MATTE_ARTIFACT], dtype="<u4")))
    return {
        "mode": subtitle["mode"],
        "mask_current": identity["mask_current"],
        "mask_given": given_rows is not None,
        "band_top": identity["band_top"],
        "band_height": identity["band_height"],
        "marked_pixels": marked,
    }


def verify_kept_depth(trace: Dict[str, Any], clock: int, kept: bool) -> None:
    """The trace's own record made or kept the depth as the manifest says, and a kept depth has its maker's time."""
    if not trace["available"]:
        return
    record = trace["matched_record"]
    if record["depth_disposition"]["name"] != ("reuse" if kept else "infer"):
        raise ValueError("depth_state disagrees with the GPU trace about a kept depth")
    owner = gpu_trace_depth_owner(trace["records"], record) if kept else None
    if owner is not None and owner["observation_timestamp_us"] != clock:
        raise ValueError("depth_state does not have the time of the depth that the GPU trace says was kept")


def _between_middles(plane: Any, x: Any, y: Any) -> Any:
    """``plane`` at fractional indices, straight between its numbers; its edge goes on outside."""
    import numpy as np

    height, width = plane.shape
    x, y = np.clip(x, 0.0, width - 1.0), np.clip(y, 0.0, height - 1.0)
    column = np.minimum(x.astype(np.int64), max(width - 2, 0))
    row = np.minimum(y.astype(np.int64), max(height - 2, 0))
    beside, below = np.minimum(column + 1, width - 1), np.minimum(row + 1, height - 1)
    share_x, share_y = x - column, y - row
    upper = plane[row, column] * (1.0 - share_x) + plane[row, beside] * share_x
    lower = plane[below, column] * (1.0 - share_x) + plane[below, beside] * share_x
    return upper * (1.0 - share_y) + lower * share_y


def _shift_between(plane: Any, x: Any, y: Any, half_way: float) -> Any:
    """The draw's shift: like ``_between_middles``, but of two rows far apart the closer one alone counts.

    Half way between them it is the upper one with ``half_way`` 0 and the lower one with 1.
    """
    import numpy as np

    height, width = plane.shape
    x, y = np.clip(x, 0.0, width - 1.0), np.clip(y, 0.0, height - 1.0)
    column = np.minimum(x.astype(np.int64), max(width - 2, 0))
    row = np.minimum(y.astype(np.int64), max(height - 2, 0))
    share = y - row
    closest = np.where(np.abs(share - 0.5) < _HALF_WAY, half_way, np.round(share))
    ends = []
    for at in (column, np.minimum(column + 1, width - 1)):
        upper, apart = plane[row, at], plane[np.minimum(row + 1, height - 1), at] - plane[row, at]
        closer = np.clip(np.abs(apart) * width / _FIELD_LIMITS.row_step_cells - 1.0, 0.0, 1.0)
        ends.append(upper + apart * (share + (closest - share) * closer))
    return ends[0] + (ends[1] - ends[0]) * (x - column)


def verify_warp_map(
        warp_map: bytes, warp_mask: bytes, shape: Mapping[str, Any], region: Mapping[str, Any], eyes: Any, rows: Any
) -> Dict[str, Any]:
    """Check that the map of the draw follows from the fields, and the mask's red from the map.

    A column that an eye shows, moved by the eye's shift there, is the column it is shown at. Every
    output pixel is put to this test; nothing is searched for, as the draw has to. ``shape`` has the
    sizes of the map, the eye and the source, ``region`` says which part of the source was analysed.
    """
    import numpy as np
    from PIL import Image

    eye_width, height = shape["eye_width"], shape["height"]
    places = np.frombuffer(warp_map, dtype="<f4")
    if places.size != height * 2 * eye_width * 2:
        raise ValueError("warp_map.f32 does not have two numbers for each output pixel")
    if not np.isfinite(places).all():
        raise ValueError("warp_map.f32 contains non-finite values")
    places = places.reshape(height, 2, eye_width, 2)
    with Image.open(io.BytesIO(warp_mask)) as image:
        mask = np.asarray(image.convert("RGB"), dtype=np.uint8)
    if mask.shape != (height, 2 * eye_width, 3):
        raise ValueError("warp_mask.png does not have the size of the map")
    mask = mask.reshape(height, 2, eye_width, 3)

    # Where an output pixel lies in the source, 0 to 1, when nothing is moved. A pixel whose middle
    # is on the picture's side itself is not judged: there the shader's rounding decides.
    straight_x = ((np.arange(eye_width) + 0.5) / eye_width - 0.5) / shape["content_scale_x"] + 0.5
    straight_y = ((np.arange(height) + 0.5) / height - 0.5) / shape["content_scale_y"] + 0.5
    inside_x, inside_y = (np.abs(straight - 0.5) < 0.5 - _SIDE for straight in (straight_x, straight_y))
    outside_x, outside_y = (np.abs(straight - 0.5) > 0.5 + _SIDE for straight in (straight_x, straight_y))
    outside = np.broadcast_to((outside_y[:, None] | outside_x[None])[:, None], (height, 2, eye_width))
    content = np.broadcast_to((inside_y[:, None] & inside_x[None])[:, None], (height, 2, eye_width))
    if np.any(places[outside] != 0.0) or np.any(mask[outside] != 0):
        raise ValueError("warp_map.f32 or warp_mask.png has something outside the picture")
    beside = (places[..., 0] < 0.0) | (places[..., 0] > 1.0)
    if np.any(mask[..., 2] != 0) or np.any((mask[..., 0] != np.where(beside, 255, 0))[content]):
        raise ValueError("warp_mask.png does not mark the places beside the picture")

    left, top, right, bottom = region["tensor_content_rect"]
    cells_x, cells_y = right - left, bottom - top
    area_left, area_top, area_right, area_bottom = region["inference_rect"]
    area_width, area_height = area_right - area_left, area_bottom - area_top
    source_width, source_height = shape["source_width"], shape["source_height"]
    shifts = eyes[:, top:bottom, left:right].astype(np.float64)
    rows = rows.astype(np.float64)
    page = region["outside"]
    # From here on places are shares of the analysed picture.
    columns = np.flatnonzero(inside_x)
    straight_x = (straight_x[columns] * source_width - area_left) / area_width
    straight_y = (straight_y * source_height - area_top) / area_height
    pixels = beyond_reach = 0
    worst_x = worst_y = worst_page = 0.0
    lines = np.flatnonzero(inside_y)
    for block in np.array_split(lines, max(1, lines.size // 128)):
        out_x, out_y = np.meshgrid(straight_x, straight_y[block])
        lost_down = (page["loss_per_rectangle_height"] * np.maximum(np.maximum(-out_y, out_y - 1.0), 0.0)
                     if page else 0.0)
        for eye in (0, 1):
            place = places[np.ix_(block, [eye], columns)][:, 0].astype(np.float64)
            x = (place[..., 0] * source_width - area_left) / area_width
            y = (place[..., 1] * source_height - area_top) / area_height
            line = out_y * cells_y - 0.5
            at = x * cells_x - 0.5
            still = np.zeros(x.shape, dtype=bool)
            if page:
                # The page around a window: the shift at the window's edge, less the loss.
                still = (page["loss_per_rectangle_width"] * np.maximum(np.maximum(-out_x, out_x - 1.0), 0.0) +
                         lost_down >= page["in_place_from_loss"])
            off_x = np.inf
            # A pixel half way between two rows may follow either of them: there rounding decides.
            for half_way in (0.0, 1.0) if np.any(np.abs(line % 1.0 - 0.5) < _HALF_WAY) else (0.0,):
                if page:
                    cell = np.floor(at)
                    ends = []
                    for middle in (cell, cell + 1.0):
                        lost = lost_down + page["loss_per_rectangle_width"] / cells_x * np.maximum(
                            np.maximum(-(middle + 0.5), middle + 0.5 - cells_x), 0.0)
                        shift = _shift_between(shifts[eye], middle, line, half_way)
                        ends.append(np.sign(shift) * np.maximum(np.abs(shift) - lost, 0.0))
                    shift = np.where(still, 0.0, ends[0] + (ends[1] - ends[0]) * (at - cell))
                else:
                    shift = _shift_between(shifts[eye], at, line, half_way)
                # The left eye shows column x at x + shift, the right eye at x - shift.
                off_x = np.minimum(off_x, np.abs(x + (shift if eye == 0 else -shift) - out_x) * area_width)
            lifted = np.clip(out_y + _between_middles(
                rows, np.clip(x, 0.0, 1.0) * cells_x / 4.0 - 0.5, out_y * cells_y / 4.0 - 0.5), 0.0, 1.0)
            off_y = np.abs(y - lifted) * area_height
            if page:
                # Rows move only inside the window. A place on its side may count as either.
                moved = np.abs(y - out_y) * area_height
                deep = np.minimum(np.minimum(x, 1.0 - x) * area_width, np.minimum(out_y, 1.0 - out_y) * area_height)
                off_y = np.where(deep > PAGE_TOLERANCE_PX, off_y,
                                 np.where(deep < -PAGE_TOLERANCE_PX, moved, np.minimum(off_y, moved)))
                if still.any():
                    worst_page = max(worst_page, float(np.maximum(off_x, moved)[still].max()))
            pixels += x.size
            beyond_reach += int(np.count_nonzero(still))
            worst_x, worst_y = max(worst_x, float(off_x.max())), max(worst_y, float(off_y.max()))
    if worst_page > PAGE_TOLERANCE_PX:
        raise ValueError(f"warp_map.f32 moves the page beyond the window's reach ({worst_page:.4g} px)")
    if max(worst_x, worst_y) > MAP_TOLERANCE_PX:
        raise ValueError(
            f"warp_map.f32 does not follow from the fields ({worst_x:.4g} px across, {worst_y:.4g} px down)")
    return {
        "pixels": pixels,
        "pixels_beyond_reach": beyond_reach,
        "worst_across_px": worst_x,
        "worst_down_px": worst_y,
        "worst_beyond_reach_px": worst_page if beyond_reach else None,
    }
