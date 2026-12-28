"""A small run of the harness for the tests, written the way ``src/sbs_bench_harness.cpp`` writes one.

``drawn_map`` is the draw itself, written here a second time and in another way than the evaluator
checks it: it searches for the place that a pixel shows.
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

import depth_coordinate_v2_contract as coordinate
import generate_depth_coordinate_v2_contract as generator
import host_sbs_shader_manifest as shader_manifest
import prod_zipdepth_convex2x as convex2x

# The source time of a picture, and the default setting: in front, behind, small window.
TIME = 1_000_001
SETTING = (5.0, 0.0, 1.0)


def write_json(path: Path, value: Any) -> None:
    path.write_text(json.dumps(value), encoding="utf-8")


def composite_provenance() -> dict[str, Any]:
    """The joined network that depth runs with."""
    contract = convex2x.load_contract()
    fused = contract["sources"]["fused_onnx"]
    model, recipe = fused["logical_model"], contract["tensorrt"]["engine_recipe"]
    return {
        "schema": contract["schema"],
        "runtime": "dav2_zipdepth_convex2x_composite",
        "model": model,
        "onnx_sha256": fused["sha256"],
        "embedded_dav2_onnx_sha256": contract["sources"]["dav2"]["onnx_sha256"],
        "zipdepth_checkpoint_sha256": contract["sources"]["zipdepth"]["checkpoint_sha256"],
        "guidance_preprocess_source_closure_sha256":
            coordinate.MODEL_CALIBRATIONS[0].preprocess.source_closure_sha256,
        "engine_recipe": recipe,
        "engine_artifact": f"{model}.{recipe}.cache-{'a' * 64}.engine",
        "active_engine_manifest": f"{model}.active-engine.json",
    }


def state_document(*, clock: int = TIME, setting: tuple[float, float, float] = SETTING) -> dict[str, Any]:
    """The record of a usable depth of the picture at ``clock``."""
    contract = coordinate.load_contract()
    tag = generator.contract_tag(contract)
    shader = coordinate.SHADER_IMPLEMENTATION
    values = {field["name"]: 0 if field["type"] == "uint32" else 0.0 for field in contract["v2_state"]["fields"]}
    in_front, behind, window = (float(np.float32(value)) for value in setting)
    values.update(tag=tag, authorised=tag, clock_low=clock & 0xFFFFFFFF, clock_high=clock >> 32, scale=0.5,
                  in_front=in_front, behind=behind, window=window)
    return {
        "schema": 21,
        "coordinate_contract": {
            "schema": coordinate.CONTRACT_SCHEMA, "tag": tag,
            "state_word_count": len(values),
            "source_closure_schema": shader.source_closure_schema,
            "source_compile_flags": shader.source_compile_flags,
            "source_macro_count": shader.source_macro_count,
            "source_closure_sha256": shader.source_closure_sha256},
        "source": contract["v2_state"]["source"],
        "capture": contract["v2_state"]["capture"],
        "named_values": values,
    }


def contract_document(
        width: int, height: int, *, content: tuple[int, int, int, int] | None = None,
        setting: tuple[float, float, float] = SETTING, **changes: Any) -> dict[str, Any]:
    """``contract.json`` of an evaluation whose network gives a depth of this size."""
    calibration = coordinate.MODEL_CALIBRATIONS[0]
    final = coordinate.FINAL_PARALLAX
    left, top, right, bottom = content = content or (0, 0, width, height)
    in_front, behind, window = (float(np.float32(value)) for value in setting)
    return {
        "schema": 23,
        "model": calibration.depth_model,
        "depth_step": "current-once",
        "depth_reuse_interval": 1,
        "depth_setting": {"in_front": in_front, "behind": behind, "window_multiplier": window},
        "raw_model_provenance": {
            "schema": 1,
            "model": calibration.depth_model,
            "depth_model_url": calibration.depth_model_url,
            "onnx_sha256": calibration.onnx_sha256,
            "preprocess_profile": calibration.preprocess.profile,
            "preprocess_source_closure_sha256": calibration.preprocess.source_closure_sha256,
            "raw_width": width,
            "raw_height": height,
        },
        "depth_fields": {
            "contract_schema": final.schema,
            "authority": final.authority,
            "publication_policy": final.publication_policy,
            "reuse_policy": final.reuse_policy,
            "invalid_policy": final.invalid_policy,
            "current_rgb_policy": final.current_rgb_policy,
            "dtype": "float32-le",
            "layout": "row-major",
            "content": list(content),
            "base_parallax": {
                "file_pattern": "base_parallax_<frame-id>.f32",
                "size": [width, height],
                "meaning": "the scene's shift for one eye"},
            "eye_shifts": {
                "file_pattern": "eye_shifts_<frame-id>.f32",
                "size": [width, 2 * height],
                "meaning": "how far each eye shows a thing beside its place, the left eye above the right one"},
            "shown_rows": {
                "file_pattern": "shown_rows_<frame-id>.f32",
                "size": [(right - left + 3) // 4, (bottom - top + 3) // 4],
                "meaning": "the row that is shown less the row it is shown at"},
            "v2_state": {"file_pattern": "v2_state_<frame-id>.json", "state_dump_schema": 21},
        },
        "parallax_v2_live": {
            "producer_source_closure_sha256": coordinate.SHADER_IMPLEMENTATION.source_closure_sha256,
            "renderer_source_closure_sha256":
                shader_manifest.PARALLAX_V2_LIVE_RENDERER_GROUP.source_closure_sha256,
            "contract_schema": coordinate.CONTRACT_SCHEMA,
        },
        "cuda_graph_captured": True,
        "warp_mask": {
            "file_pattern": "warp_mask_<frame-id>.png",
            "red": "finite_boundary_extrapolation",
            "green": "letters",
        },
        "warp_mapping": {
            "file_pattern": "warp_map_<frame-id>.f32",
            "shape_contract": "warp_map_shape.json",
            "format": "R32G32_FLOAT",
            "dtype": "float32-le",
            "layout": "row-major",
            "channels": 2,
            "channel_names": ["source_x", "source_y"],
            "live_sample": "clamp(source, 0, 1)",
        },
        **changes,
    }


def warp_map_shape(
        source: tuple[int, int], eye: tuple[int, int], fit: tuple[float, float] = (1.0, 1.0),
        **changes: Any) -> dict[str, Any]:
    """``warp_map_shape.json`` for a source and an eye of these sizes, the picture filling ``fit`` of the eye."""
    return {
        "schema": 2,
        "width": 2 * eye[0], "height": eye[1],
        "eye_width": eye[0], "eye_height": eye[1],
        "source_width": source[0], "source_height": source[1],
        "content_scale_x": fit[0], "content_scale_y": fit[1],
        "format": "R32G32_FLOAT", "dtype": "float32-le", "layout": "row-major",
        "channels": 2, "channel_names": ["source_x", "source_y"],
        "range": "0 to 1 over the source, outside of it beside the picture",
        "validity": {
            "content": "derive from content_scale_x/content_scale_y and packed output coordinate; 0, 0 outside",
            "beside_the_picture": "warp_mask_<frame-id>.png red == 1, where source_x left [0,1]",
        },
        "live_sample": "clamp(source, 0, 1)",
        **changes,
    }


def straight_between(plane: np.ndarray, x: np.ndarray, y: np.ndarray) -> np.ndarray:
    """``plane`` at places given in cells, middles at .5; its edge goes on outside."""
    height, width = plane.shape
    x, y = np.clip(x - .5, 0, width - 1), np.clip(y - .5, 0, height - 1)
    left, top = np.floor(x).astype(int), np.floor(y).astype(int)
    right, below = np.minimum(left + 1, width - 1), np.minimum(top + 1, height - 1)
    across, down = x - left, y - top
    return ((plane[top, left] * (1 - across) + plane[top, right] * across) * (1 - down) +
            (plane[below, left] * (1 - across) + plane[below, right] * across) * down)


def between_rows(plane: np.ndarray, x: np.ndarray, y: np.ndarray, even_cells: float, half_way: float) -> np.ndarray:
    """Like ``straight_between``, but only while two rows are at most ``even_cells`` cells apart.

    From twice as many on the closer row alone counts. ``half_way`` between them it is the upper one
    for 0 and the lower one for 1.
    """
    height, width = plane.shape
    x, y = np.clip(x - .5, 0, width - 1), np.clip(y - .5, 0, height - 1)
    left, top = np.floor(x).astype(int), np.floor(y).astype(int)
    right, below = np.minimum(left + 1, width - 1), np.minimum(top + 1, height - 1)
    across, down = x - left, y - top
    closest = np.select([down < .5 - 1e-9, down > .5 + 1e-9], [0., 1.], half_way)

    def column(at):
        upper, lower = plane[top, at], plane[below, at]
        even = np.interp(np.abs(upper - lower) * width, (even_cells, 2 * even_cells), (1., 0.))
        part = even * down + (1 - even) * closest
        return upper * (1 - part) + lower * part

    return column(left) * (1 - across) + column(right) * across


def drawn_map(
        eyes: np.ndarray, rows: np.ndarray, content: tuple[int, int, int, int], source: tuple[int, int],
        eye: tuple[int, int], fit: tuple[float, float], *, area: tuple[int, int, int, int] | None = None,
        page: dict[str, float] | None = None, even_cells: float = coordinate.FIELD_LIMITS.row_step_cells,
        half_way: float = 0.) -> tuple[np.ndarray, np.ndarray]:
    """The place in the source that each output pixel shows, found by going back step by step, and the mask.

    ``area`` is the analysed part of the source, its whole when there is none. ``page`` says how the
    shift is lost outside of that part. ``even_cells`` and ``half_way`` are those of ``between_rows``.
    """
    left, top, right, bottom = content
    cells_x, cells_y = right - left, bottom - top
    area = np.array(area or (0, 0, *source), dtype=float)
    origin, extent = area[:2], area[2:] - area[:2]
    column, line = np.meshgrid(((np.arange(eye[0]) + .5) / eye[0] - .5) / fit[0] + .5,
                               ((np.arange(eye[1]) + .5) / eye[1] - .5) / fit[1] + .5)
    shown = (column >= 0) & (column <= 1) & (line >= 0) & (line <= 1)
    out_x, out_y = ((column * source[0] - origin[0]) / extent[0], (line * source[1] - origin[1]) / extent[1])
    beyond_y = np.maximum(np.maximum(-out_y, out_y - 1), 0)

    def shift(field, x):
        inside = between_rows(field, x * cells_x, out_y * cells_y, even_cells, half_way)
        if page is None:
            return inside

        def at_middle(cell):
            beyond_x = np.maximum(np.maximum(-(cell + .5), cell + .5 - cells_x), 0) / cells_x
            loss = page["loss_per_rectangle_width"] * beyond_x + page["loss_per_rectangle_height"] * beyond_y
            edge = between_rows(field, cell + .5, out_y * cells_y, even_cells, half_way)
            return np.sign(edge) * np.maximum(np.abs(edge) - loss, 0)

        cell = np.floor(x * cells_x - .5)
        share = x * cells_x - .5 - cell
        lost = (page["loss_per_rectangle_width"] * np.maximum(np.maximum(-out_x, out_x - 1), 0) +
                page["loss_per_rectangle_height"] * beyond_y)
        return np.where(lost >= page["in_place_from_loss"], 0,
                        at_middle(cell) * (1 - share) + at_middle(cell + 1) * share)

    places = np.zeros((eye[1], 2, eye[0], 2), dtype="<f4")
    for index, sign in enumerate((1, -1)):
        field = eyes[index, top:bottom, left:right].astype(float)
        x, change = out_x.copy(), 1
        while change > 1e-10:
            x, before = out_x - sign * shift(field, x), x
            change = np.abs(x - before).max()
        lifted = np.clip(out_y + straight_between(
            rows.astype(float), np.clip(x, 0, 1) * cells_x / 4, out_y * cells_y / 4), 0, 1)
        if page is not None:
            lifted = np.where((x >= 0) & (x <= 1) & (out_y >= 0) & (out_y <= 1), lifted, out_y)
        places[:, index, :, 0] = np.where(shown, (x * extent[0] + origin[0]) / source[0], 0)
        places[:, index, :, 1] = np.where(shown, (lifted * extent[1] + origin[1]) / source[1], 0)
    beside = (places[..., 0] < 0) | (places[..., 0] > 1)
    mask = np.zeros((eye[1], 2, eye[0], 3), dtype=np.uint8)
    mask[..., 0] = np.where(beside, 255, 0)
    return places, mask.reshape(eye[1], 2 * eye[0], 3)


def write_drawn_frame(
        folder: Path, name: str, width: int, height: int, *, scene: Any = 0.0,
        content: tuple[int, int, int, int] | None = None, clock: int = TIME,
        setting: tuple[float, float, float] = SETTING, shape: dict[str, Any] | None = None) -> None:
    """What the picture ``name`` was drawn from: ``scene`` for both eyes, every row in its place.

    With ``shape``, a ``warp_map_shape``, its map and mask are written too.
    """
    left, top, right, bottom = content = content or (0, 0, width, height)
    base = np.broadcast_to(np.asarray(scene, "<f4"), (height, width))
    rows = np.zeros(((bottom - top + 3) // 4, (right - left + 3) // 4), "<f4")
    base.tofile(folder / f"base_parallax_{name}.f32")
    np.concatenate((base, base)).tofile(folder / f"eye_shifts_{name}.f32")
    rows.tofile(folder / f"shown_rows_{name}.f32")
    write_json(folder / f"v2_state_{name}.json", state_document(clock=clock, setting=setting))
    if shape is not None:
        places, mask = drawn_map(
            np.stack((base, base)), rows, content, (shape["source_width"], shape["source_height"]),
            (shape["eye_width"], shape["eye_height"]), (shape["content_scale_x"], shape["content_scale_y"]))
        places.tofile(folder / f"warp_map_{name}.f32")
        Image.fromarray(mask).save(folder / f"warp_mask_{name}.png")
