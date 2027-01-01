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


def validate_depth_manifest(document: Dict[str, Any], observation_us: int) -> tuple[tuple[float, float], int]:
    """Check the setting, the depth's own time and the names of the fields. Returns the setting and that time."""
    setting = document["depth_setting"]
    if not isinstance(setting, dict) or set(setting) != {"in_front", "behind"}:
        raise ValueError("dump_manifest.json has an unknown depth_setting")
    values = validate_depth_setting(setting["in_front"], setting["behind"], "dump_manifest.json depth_setting")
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


def _between_middles(plane: Any, x: Any, y: Any, *, slopes=False) -> Any:
    """Linear sample with edge extension, optionally bounding each slope in the sampled cell."""
    import numpy as np

    height, width = plane.shape
    x, y = np.clip(x, 0.0, width - 1.0), np.clip(y, 0.0, height - 1.0)
    column = np.minimum(x.astype(np.int64), max(width - 2, 0))
    row = np.minimum(y.astype(np.int64), max(height - 2, 0))
    beside, below = np.minimum(column + 1, width - 1), np.minimum(row + 1, height - 1)
    share_x, share_y = x - column, y - row
    a, b = plane[row, column], plane[row, beside]
    c, d = plane[below, column], plane[below, beside]
    upper = a * (1.0 - share_x) + b * share_x
    lower = c * (1.0 - share_x) + d * share_x
    value = upper * (1.0 - share_y) + lower * share_y
    if slopes:
        return value, np.maximum(np.abs(b - a), np.abs(d - c)), np.maximum(np.abs(c - a), np.abs(d - b))
    return value


def _bounded_sample(shown, source, low, high, size):
    """VideoOrigin for one axis in desktop pixels, before the final texel clamp."""
    import numpy as np

    delta = source - shown
    room = np.where(delta < 0, shown - low, high - shown)
    inset = np.where(delta < 0, low > 0, high < size)
    t = np.clip(1 - room / np.maximum(3 * np.abs(delta), 1.e-7 * size), 0, 1)
    return source - np.where(inset, delta * t * t, 0)


def _verify_video_map(places, mask, shape, region, shifts, rows, straight_x, straight_y, inside_x, inside_y):
    """Reconstruct the untapered origin from the fields, then check the actual bounded lookup.

    Project every interval between adjacent depth cells into the eye. A collapsed or reversed
    interval need not have a unique inverse, so evaluate all intervals reaching a pixel rather
    than interpolating across a fold. Both coordinates must follow the same candidate origin.
    """
    import numpy as np

    w, h = shape["source_width"], shape["source_height"]
    left, top, right, bottom = region["video_picture_rect"]
    ax, ay, ar, ab = region["inference_rect"]
    sx, sy = ar - ax, ab - ay
    _, ny, nx = shifts.shape
    page = region["outside"]
    legacy = region.get("legacy_video_projection", False)
    px = w / (shape["eye_width"] * shape["content_scale_x"])
    py = h / (shape["height"] * shape["content_scale_y"])
    # A contact outside the player can still move into it. Extend just the
    # horizontal cell centres needed to span the maximum possible movement.
    pad = int(np.ceil((_FIELD_LIMITS.shift_limit + px / sx) * nx)) + 1
    cells = np.arange(-pad, nx + pad)
    u = (cells + .5) / nx
    loss = page["loss_per_rectangle_width"] * np.maximum(np.maximum(-u, u - 1), 0) if page else 0.
    columns = np.flatnonzero(inside_x)
    shown_x = straight_x[columns] * w
    source_x = ax + u * sx
    tol = MAP_TOLERANCE_PX

    def segments(shown, local_y, eye, margin):
        """All source segments reaching each requested column at this particular height."""
        step = _between_middles(shifts[eye], cells, local_y * ny - .5)
        if page:
            step = np.sign(step) * np.maximum(np.abs(step) - loss, 0)
        projected = source_x + (sx if eye == 0 else -sx) * step
        lo, hi = projected[:-1], projected[1:]
        first = np.searchsorted(shown, np.minimum(lo, hi) - margin)
        end = np.searchsorted(shown, np.maximum(lo, hi) + margin, side="right")
        count = end - first
        seg = np.repeat(np.arange(len(count)), count)
        j = first[seg] + np.arange(len(seg)) - np.repeat(np.cumsum(count) - count, count)
        span = hi[seg] - lo[seg]
        t = np.clip((shown[j] - lo[seg]) / np.where(span == 0, 1, span), 0, 1)
        return j, seg, lo[seg], span, source_x[seg] + t * (sx / nx)

    def video_source(shown, y, local_y, raw_x, interior, *, hardware_weights=False, dx=None):
        """Only the row field lookup is clamped for an exterior tap, never the projected point."""
        row_x = raw_x
        if np.any(interior):
            bounded = np.clip(_bounded_sample(shown, raw_x, left, right, w), left + .5, right - .5)
            row_x = np.where(interior, bounded, raw_x)
        row_u = np.clip((row_x - ax) / sx, 0, 1)
        col, line = row_u * nx / 4 - .5, local_y * ny / 4 - .5
        if hardware_weights:
            col, line = np.rint(col * 256) / 256, np.rint(line * 256) / 256
        if dx is None:
            lift = _between_middles(rows, col, line)
        else:
            lift, grad_x, grad_y = _between_middles(rows, col, line, slopes=True)
        raw_y = y + lift * sy
        if legacy:
            # Earlier draws saturated the vertical step and skipped it outside a cropped column.
            raw_y = y + (np.clip(local_y + lift, 0, 1) - local_y) * sy
            if page:
                raw_y = np.where((raw_x < ax) | (raw_x > ar), y, raw_y)
        if np.any(interior):
            bounded = np.clip(_bounded_sample(y, y + lift * sy, top, bottom, h), top + .5, bottom - .5)
            raw_y = np.where(interior, bounded, raw_y)
        if dx is None:
            return row_x, raw_y
        # Half a step of the sampler's 1/256 weights, and the horizontal
        # uncertainty of this tap, propagated through the local row field.
        dy = _SIDE * h + sy * ((grad_x + grad_y) / 512 + grad_x * dx * nx / (4 * sx))
        return row_x, raw_y, dy

    # Bound the search by the actual fields, independently of which pixels the mask marked.
    reachable_x = np.minimum(shown_x - left, right - shown_x) >= -np.abs(shifts).max() * sx - px
    reach_y = np.abs(rows).max() * sy + py

    def coverage(shown, y, eye, *, centre=False):
        """Bounds on the four-tap share, including float rounding and competing origins at a cut."""
        totals = np.zeros((2, len(shown)))
        taps = ((0, 0),) if centre else ((-.375, -.125), (.125, -.375), (.375, .125), (-.125, .375))
        for ox, oy in taps:
            tx, ty = shown + ox * px, y + oy * py
            local = np.clip((ty - ay) / sy, 0, 1)
            j, _, _, span, raw_x = segments(tx, local, eye, _SIDE * w)
            # With non-integral scaling a tap of an exterior pixel can itself be interior.
            inside = (tx[j] >= left) & (tx[j] < right) & (top <= ty < bottom)
            # A small output error can cover a whole source segment as its projection collapses.
            dx = (sx / nx) * (_SIDE * w / np.maximum(np.abs(span), _SIDE * w))
            x, v, dy = video_source(tx[j], ty, local, raw_x, inside, dx=dx)
            rx = np.minimum(x - left, right - x)
            ry = np.minimum(v - top, bottom - v)
            if centre:
                np.maximum.at(totals[1], j, (rx >= -dx) & (ry >= -dy))
                continue
            bounds = np.zeros_like(totals)
            for side, sign in enumerate((-1, 1)):
                weight = (np.clip(.5 + 4 * (rx + sign * dx) / px, 0, 1) *
                          np.clip(.5 + 4 * (ry + sign * dy) / py, 0, 1))
                if sign < 0:
                    bounds[side, j] = 1
                    np.minimum.at(bounds[side], j, weight)
                else:
                    np.maximum.at(bounds[side], j, weight)
            totals += bounds
        return totals / len(taps)

    pixels = plate_count = 0
    worst_x = worst_y = worst_plate = 0.
    for i in np.flatnonzero(inside_y):
        shown_y = straight_y[i] * h
        # SourcePlace extends the displacement at the last row into the page.
        local_y = np.clip((shown_y - ay) / sy, 0, 1)
        room = np.minimum(np.minimum(shown_x - left, right - shown_x) / w,
                          min(shown_y - top, bottom - shown_y) / h)
        # At an exact edge a rounded raster coordinate can select either branch.
        for eye in (0, 1):
            x, y = places[i, eye, columns].astype(np.float64).T
            x, y = x * w, y * h
            red, green, blue = mask[i, eye, columns].T
            if np.any(red) or np.any((room > _SIDE) & (blue != 0)) or np.any((room < -_SIDE) & (green != 0)):
                raise ValueError("warp_mask.png marks the wrong side of the video picture")
            still = np.maximum(np.abs(x - shown_x), np.abs(y - shown_y))
            exterior = (room < -_SIDE) | (blue != 0)
            candidates = np.flatnonzero(exterior & reachable_x & (min(shown_y - top, bottom - shown_y) >= -reach_y))
            lower, upper = np.zeros((2, len(x)))
            if candidates.size:
                lower[candidates], upper[candidates] = coverage(shown_x[candidates], shown_y, eye)
            if legacy:
                # Schema 5 could attenuate area by foreground eligibility. At a 2x2 quad
                # straddling the picture its derivatives could collapse all taps to the centre.
                lower.fill(0)
                quad_x = shown_x + np.where((columns + eye * shape["eye_width"]) % 2, -px, px)
                quad_y = shown_y + (-py if i % 2 else py)
                mixed = (((left <= shown_x) & (shown_x < right) | (left <= quad_x) & (quad_x < right)) &
                         (top <= shown_y < bottom or top <= quad_y < bottom))
                retry = np.flatnonzero(mixed & (blue - .5 > upper * 255))
                if retry.size:
                    upper[retry] = coverage(shown_x[retry], shown_y, eye, centre=True)[1]
            wrong = (blue - .5 > upper * 255) | (blue + .5 < lower * 255)
            if np.any(wrong):
                k = np.flatnonzero(wrong)[0]
                raise ValueError(f"warp_mask.png video coverage does not follow from the fields at row {i}, "
                                 f"eye {eye}, column {columns[k]} (blue {blue[k]}, expected "
                                 f"{lower[k] * 255:.2f} to {upper[k] * 255:.2f})")
            # The branch compares unquantized coverage. The two UNORM codes
            # adjoining one half can name either origin at the switch.
            plate = exterior & ((blue < 127) | (upper < .5) |
                                ((blue <= 128) & (lower <= .5) & (still <= PAGE_TOLERANCE_PX)))
            if np.any(still[plate] > PAGE_TOLERANCE_PX):
                raise ValueError("warp_map.f32 moves the zero-disparity video exterior")
            worst_plate = max(worst_plate, float(still[plate].max(initial=0)))
            plate_count += int(np.count_nonzero(plate))
            pixels += len(x)
            # Only a dominant projection stores the centre lookup. It can be
            # outside the picture even when several off-centre taps are inside.
            edge_plate = (np.abs(room) <= _SIDE) & (blue == 0) & (green == 0) & (still <= PAGE_TOLERANCE_PX)
            required = np.flatnonzero(~(plate | edge_plate))
            if not required.size:
                continue
            actual_x, actual_y = x[required], y[required]
            shown = shown_x[required]
            best = np.full(len(shown), np.inf)
            horizontal, vertical = np.zeros_like(best), np.zeros_like(best)
            j, seg, start, span, raw_x = segments(shown, local_y, eye, tol)
            # A nearly hidden segment can span many source pixels per output
            # pixel. Where the recorded X still identifies its exact origin,
            # test that point in output space, just as for a full-frame map.
            interior = ~exterior[required[j]]
            delta = actual_x[j] - shown[j]
            inset = np.where(delta < 0, left > 0, right < w)
            distance = np.where(delta < 0, shown[j] - left, right - shown[j])
            # Invert the interior taper. For a step s towards an inset edge
            # at distance d, the recorded magnitude beyond d/3 is 2d/3 - d²/(9s).
            gap = 2 * distance - 3 * np.abs(delta)
            tapered = interior & inset & (gap < distance) & (gap > 0)
            step = np.sign(delta) * distance**2 / (3 * np.where(tapered, gap, 1))
            measured = np.where(tapered, shown[j] + step, actual_x[j])
            at = (measured - source_x[seg]) * nx / sx
            residual = np.abs(start + at * span - shown[j])
            # Near the inset edge the taper itself can be nearly flat.
            # Prefer the direct comparison when it is better conditioned.
            direct = np.where(interior, _bounded_sample(shown[j], raw_x, left, right, w), raw_x)
            direct_error = np.abs(actual_x[j] - np.clip(direct, left + .5, right - .5))
            identified = ((actual_x[j] > left + .5) & (actual_x[j] < right - .5) & (at >= 0) & (at <= 1) &
                          (residual <= tol) & (residual < direct_error))
            raw_x = np.where(identified, measured, raw_x)
            row_x, predicted_y = video_source(shown[j], shown_y, local_y, raw_x, interior)
            dx = np.abs(actual_x[j] - np.clip(row_x, left + .5, right - .5))
            dy = np.abs(actual_y[j] - np.clip(predicted_y, top + .5, bottom - .5))
            # On a steep row gradient even a half-step of hardware filter weight can
            # exceed the map tolerance. Check the rounded sampler before rejecting it.
            retry = dy > tol
            if np.any(retry):
                _, sampled = video_source(shown[j[retry]], shown_y, local_y, raw_x[retry],
                                          interior[retry], hardware_weights=True)
                dy[retry] = np.minimum(dy[retry],
                                       np.abs(actual_y[j[retry]] - np.clip(sampled, top + .5, bottom - .5)))
            dx = np.maximum(dx, np.where(identified, residual, 0.))
            error = np.maximum(dx, dy)
            np.minimum.at(best, j, error)
            selected = error == best[j]
            horizontal[j[selected]] = dx[selected]
            vertical[j[selected]] = dy[selected]
            if np.any(best > tol):
                k = np.argmax(best)
                raise ValueError(f"warp_map.f32 video sample does not follow from the fields at row {i}, "
                                 f"eye {eye}, column {columns[required[k]]} ({best[k]:.4g} px)")
            worst_x = max(worst_x, float(horizontal.max()))
            worst_y = max(worst_y, float(vertical.max()))
    return {"pixels": pixels, "pixels_beyond_reach": plate_count,
            "worst_across_px": worst_x, "worst_down_px": worst_y,
            "worst_beyond_reach_px": worst_plate if plate_count else None}


def verify_warp_map(
        warp_map: bytes, warp_mask: bytes, shape: Mapping[str, Any], region: Mapping[str, Any], eyes: Any, rows: Any
) -> Dict[str, Any]:
    """Check the map against the fields, the mask's red against the map and its blue against video area.

    A column that an eye shows, moved by the eye's shift there, is the column it is shown at. Every
    ordinary output pixel is put to this test. Video uses the projected segments above. ``shape`` has the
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
    if np.any((mask[..., 0] != np.where(beside, 255, 0))[content]):
        raise ValueError("warp_mask.png does not mark the places beside the picture")

    left, top, right, bottom = region["tensor_content_rect"]
    cells_x, cells_y = right - left, bottom - top
    area_left, area_top, area_right, area_bottom = region["inference_rect"]
    area_width, area_height = area_right - area_left, area_bottom - area_top
    source_width, source_height = shape["source_width"], shape["source_height"]
    shifts = eyes[:, top:bottom, left:right].astype(np.float64)
    rows = rows.astype(np.float64)
    if "video_picture_rect" in region:
        return _verify_video_map(places, mask, shape, region, shifts, rows, straight_x, straight_y, inside_x, inside_y)
    if np.any(mask[..., 2] != 0):
        raise ValueError("warp_mask.png does not mark the places beside the picture")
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
                cell = np.floor(at)
                ends = []
                for middle in (cell, cell + 1.0):
                    lost = lost_down + page["loss_per_rectangle_width"] / cells_x * np.maximum(
                        np.maximum(-(middle + 0.5), middle + 0.5 - cells_x), 0.0)
                    shift = _between_middles(shifts[eye], middle, line)
                    ends.append(np.sign(shift) * np.maximum(np.abs(shift) - lost, 0.0))
                shift = np.where(still, 0.0, ends[0] + (ends[1] - ends[0]) * (at - cell))
            else:
                shift = _between_middles(shifts[eye], at, line)
            # The left eye shows column x at x + shift, the right eye at x - shift.
            off_x = np.abs(x + (shift if eye == 0 else -shift) - out_x) * area_width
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
