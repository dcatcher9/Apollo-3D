"""What a run of the harness (``sunshine --sbs-bench``) says about itself, checked as a whole.

``contract.json`` names the network, the depth setting, the shaders and the files of a run,
``warp_map_shape.json`` describes its maps of the places shown. The evaluator reads no picture and no
field before both say exactly what is expected here. ``src/sbs_bench_harness.cpp`` writes them.
"""

from __future__ import annotations

import concurrent.futures
import json
import math
import os
from typing import Any, Collection, Mapping, Sequence

import numpy as np

import depth_coordinate_v2_contract as coordinate_contract
import whole_clip_raw_contract
from dump_contract_geometry import validate_depth_fields, verify_warp_map
from dump_contract_schema import LIVE_RENDERER_SOURCE_CLOSURE_SHA256, V2_STATE_DUMP_SCHEMA
from dump_contract_state import validate_v2_state_document
from generate_depth_coordinate_v2_contract import PARALLAX_V2_SHADER_SPECS, shader_source_closure_sha256
from sbsbench_io import (SCENE_SAMPLE_POLICY, WARP_MAP_FORMAT, WARP_MAP_SHAPE_SCHEMA, indexed_files,
                         load_scene_taps, scene_field_layout)

# What the harness converts with when it gets neither option: stereo_depth::setting_t.
DEPTH_FRONT_DEFAULT = 5.0
DEPTH_BEHIND_DEFAULT = 0.0

# One file of each kind for every picture. The measures read the scored ones.
SCORED_FRAME_FILES = {
    "sbs_": ".png", "depth_": ".png", "warp_mask_": ".png", "warp_map_": ".f32", "base_parallax_": ".f32",
    "warp_taps_": ".bin",
    # The reset diagnostic reads the state even when both eyes are pixel-identical.
    "v2_state_": ".json",
}
# What the draw read of the scene, and the state it belongs to.
DRAWN_FIELD_FILES = {"base_parallax_": ".f32", "eye_shifts_": ".f32", "shown_rows_": ".f32", "v2_state_": ".json"}
FRAME_FILES = {**SCORED_FRAME_FILES, **DRAWN_FIELD_FILES, "raw_": ".f32"}
# How many pictures are checked side by side. More gain little.
_CHECKING_THREADS = 4

WARP_MASK = {
    "file_pattern": "warp_mask_<frame-id>.png",
    "red": "finite_boundary_extrapolation",
    "green": "letters",
}
_LIVE_SAMPLE = SCENE_SAMPLE_POLICY
WARP_MAPPING = {
    "file_pattern": "warp_map_<frame-id>.f32",
    "shape_contract": "warp_map_shape.json",
    **WARP_MAP_FORMAT,
    "live_sample": _LIVE_SAMPLE,
}
WARP_MAP_SHAPE_TEXTS = {
    "schema": WARP_MAP_SHAPE_SCHEMA,
    **WARP_MAP_FORMAT,
    "range": "0 to 1 over the source, outside of it beside the picture",
    "validity": {
        "content": "derive from content_scale_x/content_scale_y and packed output coordinate; 0, 0 outside",
        "beside_the_picture": "warp_mask_<frame-id>.png red == 1, where source_x left [0,1]",
    },
    "live_sample": _LIVE_SAMPLE,
}
_WARP_MAP_SIZES = ("width", "height", "eye_width", "eye_height", "source_width", "source_height")
_WARP_MAP_SCALES = ("content_scale_x", "content_scale_y")

# What the results of a run name themselves and its contract has to repeat.
RUN_IDENTITY_KEYS = ("model", "depth_step", "depth_reuse_interval", "depth_setting", "parallax_v2_live")


def requested_depth_setting(arguments: Sequence[str]) -> dict[str, float]:
    """The setting the harness converts with when it gets these arguments, as its contract names it."""
    percent = {"--depth-front": DEPTH_FRONT_DEFAULT, "--depth-behind": DEPTH_BEHIND_DEFAULT}
    for index, option in enumerate(arguments):
        if option not in percent:
            continue
        try:
            percent[option] = float(arguments[index + 1])
        except (IndexError, ValueError) as exc:
            raise ValueError(f"{option} needs a number") from exc
    # The harness keeps both as float32 numbers.
    front, behind = (float(np.float32(percent[option])) for option in ("--depth-front", "--depth-behind"))
    limits = coordinate_contract.FIELD_LIMITS
    if not (front >= 0.0 and 0.0 <= behind <= limits.setting_behind_maximum + 1.0e-4 and
            front + behind <= limits.setting_total_maximum + 1.0e-4):
        raise ValueError(
            "--depth-front and --depth-behind are percent of the picture's width: behind 0 to "
            f"{limits.setting_behind_maximum:.1f}, both together 0 to {limits.setting_total_maximum:.1f}")
    return {"in_front": front, "behind": behind}


def live_shader_identity() -> dict[str, Any]:
    """The depth field's and the draw's shaders in this source tree, as a run of its build names them."""
    return {
        "producer_source_closure_sha256": shader_source_closure_sha256(specs=PARALLAX_V2_SHADER_SPECS),
        "renderer_source_closure_sha256": LIVE_RENDERER_SOURCE_CLOSURE_SHA256,
        "contract_schema": coordinate_contract.CONTRACT_SCHEMA,
    }


def depth_field_layout(contract: Mapping[str, Any]) -> tuple[int, int, tuple[int, int, int, int]]:
    """Check what the contract says about the drawn fields and return the layout of ``base_parallax``."""
    width, height, content = scene_field_layout(contract)
    left, top, right, bottom = content
    network = contract.get("raw_model_provenance")
    if not isinstance(network, dict) or (network.get("raw_width"), network.get("raw_height")) != (width, height):
        raise ValueError("base_parallax has not the size of the network's depth")
    final = coordinate_contract.FINAL_PARALLAX
    sizes = {
        "base_parallax": [width, height],
        "eye_shifts": [width, 2 * height],
        "shown_rows": [(right - left + 3) // 4, (bottom - top + 3) // 4],
    }
    expected = {
        "contract_schema": final.schema,
        "authority": final.authority,
        "publication_policy": final.publication_policy,
        "reuse_policy": final.reuse_policy,
        "invalid_policy": final.invalid_policy,
        "current_rgb_policy": final.current_rgb_policy,
        "dtype": "float32-le",
        "layout": "row-major",
        "content": list(content),
        **{name: {"file_pattern": f"{name}_<frame-id>.f32", "size": size} for name, size in sizes.items()},
        "v2_state": {"file_pattern": "v2_state_<frame-id>.json", "state_dump_schema": V2_STATE_DUMP_SCHEMA},
    }
    # Each field also carries a sentence for people.
    written = {
        key: {name: item for name, item in value.items() if name != "meaning"} if key in sizes else value
        for key, value in contract["depth_fields"].items()
    }
    if written != expected:
        different = sorted(key for key in set(expected) | set(written) if expected.get(key) != written.get(key))
        raise ValueError(f"contract.json describes other depth fields: {', '.join(different)}")
    return width, height, content


def validate_evaluation_contract(contract: Any, run_meta: Mapping[str, Any]) -> None:
    """The run is an ordinary evaluation, made with what its results name.

    Its identity is compared with the results of the same run and not with this source tree, so that a
    report can compare the pictures of two builds.
    """
    if not isinstance(contract, dict):
        raise ValueError("harness contract must be an object")
    missing = [key for key in RUN_IDENTITY_KEYS if key not in run_meta]
    if missing:
        raise ValueError(f"results do not name the run's {', '.join(missing)}")
    expected = {
        "schema": whole_clip_raw_contract.HARNESS_CONTRACT_SCHEMA,
        **{key: run_meta[key] for key in RUN_IDENTITY_KEYS},
        "warp_mask": WARP_MASK,
        "warp_mapping": WARP_MAPPING,
    }
    mismatched = {key: (value, contract.get(key)) for key, value in expected.items()
                  if key not in contract or contract[key] != value}
    if mismatched:
        raise ValueError(f"harness contract mismatch (expected, written): {mismatched}")
    # The time of a conversion says nothing when the network ran without its joined graph.
    if contract.get("cuda_graph_captured") is not True:
        raise ValueError("the harness did not run the network as one captured CUDA graph")
    depth_field_layout(contract)


def _check_drawn_frame(
        files: Mapping[str, Mapping[int, str]], frame_id: int, contract: Mapping[str, Any],
        map_shape: Mapping[str, Any], depth_observation_us: int) -> None:
    width, height, content = scene_field_layout(contract)
    left, top, right, bottom = content
    shapes = {
        "base_parallax_": (height, width),
        "eye_shifts_": (2, height, width),
        "shown_rows_": ((bottom - top + 3) // 4, (right - left + 3) // 4),
    }
    try:
        fields = {}
        for prefix, shape in shapes.items():
            path = files[prefix][frame_id]
            if os.path.getsize(path) != 4 * math.prod(shape):
                raise ValueError(f"{os.path.basename(path)} has not the size of its field")
            fields[prefix] = np.fromfile(path, dtype="<f4").reshape(shape)
        validate_depth_fields(
            fields["base_parallax_"], fields["eye_shifts_"], fields["shown_rows_"], content)
        with open(files["v2_state_"][frame_id], encoding="utf-8") as stream:
            state = validate_v2_state_document(json.load(stream))
        setting = contract["depth_setting"]
        if state["setting"] != (setting["in_front"], setting["behind"]):
            raise ValueError(f"the depth was made with the setting {state['setting']}")
        if state["observation_timestamp_us"] != depth_observation_us:
            raise ValueError(f"the depth is of the picture at {state['observation_timestamp_us']} us, "
                             f"not of the one at {depth_observation_us} us")
        with open(files["warp_map_"][frame_id], "rb") as warp_map, open(files["warp_mask_"][frame_id], "rb") as mask:
            packed = warp_map.read()
            verify_warp_map(
                packed, mask.read(), map_shape,
                # The harness analyses whole pictures.
                {"tensor_content_rect": content, "outside": None,
                 "inference_rect": (0, 0, map_shape["source_width"], map_shape["source_height"])},
                fields["eye_shifts_"], fields["shown_rows_"])
            load_scene_taps(files["warp_taps_"][frame_id], map_shape, frame_id,
                            centre_map=np.frombuffer(packed, dtype="<f4"))
    except (OSError, ValueError) as exc:
        raise ValueError(f"frame {frame_id}: {exc}") from exc


def check_drawn_frames(
        files: Mapping[str, Mapping[int, str]], contract: Mapping[str, Any], map_shape: Mapping[str, Any],
        depth_observations: Mapping[int, int]) -> None:
    """Check what the pictures of a run were drawn from, and their maps, like those of a dump.

    ``map_shape`` is what ``validate_warp_map_shape`` accepted. ``depth_observations`` has for each
    picture the source time of the one its depth was made of: its own, or that of an earlier picture
    whose depth was kept.
    """
    with concurrent.futures.ThreadPoolExecutor(_CHECKING_THREADS) as pool:
        checks = [pool.submit(_check_drawn_frame, files, frame_id, contract, map_shape, observation_us)
                  for frame_id, observation_us in sorted(depth_observations.items())]
        try:
            for check in checks:
                check.result()
        finally:
            for check in checks:
                check.cancel()


def validate_warp_map_shape(
        shape: Any, source_sizes: Collection[tuple[int, int]], sbs_sizes: Collection[tuple[int, int]],
        mask_sizes: Collection[tuple[int, int]]) -> None:
    """``warp_map_shape.json`` describes maps the evaluator can read, of pictures with these decoded sizes."""
    if not isinstance(shape, dict):
        raise ValueError("warp_map_shape.json must be an object")
    texts = {key: value for key, value in shape.items() if key not in (*_WARP_MAP_SIZES, *_WARP_MAP_SCALES)}
    if texts != WARP_MAP_SHAPE_TEXTS:
        different = sorted(key for key in set(texts) | set(WARP_MAP_SHAPE_TEXTS)
                           if texts.get(key) != WARP_MAP_SHAPE_TEXTS.get(key))
        raise ValueError(f"warp_map_shape.json describes another map: {', '.join(different)}")
    if any(type(shape.get(key)) is not int or shape[key] <= 0 for key in _WARP_MAP_SIZES):
        raise ValueError("warp_map_shape.json has an invalid size")
    width, height, eye_width, eye_height, source_width, source_height = (
        shape[key] for key in _WARP_MAP_SIZES)
    if (eye_width * 2, eye_height) != (width, height):
        raise ValueError("warp_map_shape.json does not describe two eyes side by side")
    if set(source_sizes) != {(source_width, source_height)}:
        raise ValueError(f"the maps are of a source of {source_width}x{source_height}, not {sorted(source_sizes)}")
    if set(sbs_sizes) != {(width, height)} or set(mask_sizes) != {(width, height)}:
        raise ValueError(f"the maps are of an output of {width}x{height}, not {sorted(sbs_sizes)} "
                         f"with masks of {sorted(mask_sizes)}")
    # The whole picture fits into an eye and keeps its shape.
    source_aspect, eye_aspect = source_width / source_height, eye_width / eye_height
    for key, expected in zip(_WARP_MAP_SCALES, (min(1.0, source_aspect / eye_aspect),
                                                min(1.0, eye_aspect / source_aspect))):
        scale = shape.get(key)
        if type(scale) not in (int, float) or not abs(scale - expected) <= 1.0e-5:
            raise ValueError(f"warp_map_shape.json has {key} {scale!r}, not {expected!r}")


def frame_files(
        directory: str | os.PathLike[str], kinds: Mapping[str, str],
        frame_ids: Collection[int]) -> dict[str, dict[int, str]]:
    """The files of a run by kind and picture. Each kind has one file for every picture and no other."""
    found = {}
    for prefix, suffix in kinds.items():
        files = indexed_files(os.path.join(directory, f"{prefix}*{suffix}"), prefix)
        if set(files) != set(frame_ids):
            raise ValueError(
                f"{prefix}*{suffix}/source frame-id mismatch: missing={sorted(set(frame_ids) - set(files))}, "
                f"extra={sorted(set(files) - set(frame_ids))}")
        found[prefix] = files
    return found
