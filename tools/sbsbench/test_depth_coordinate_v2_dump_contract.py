#!/usr/bin/env python3
"""Tests of the Dump 3D reader, on small packages that are made here after DUMP_FORMAT.md."""

import copy
import functools
import hashlib
import io
import itertools
import json
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

SCRIPT_DIR = Path(__file__).resolve().parent
REPO = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

import adaptive_state_contract  # noqa: E402
import depth_coordinate_v2_contract as coordinate  # noqa: E402
import depth_coordinate_v2_dump_contract as reader  # noqa: E402
import dump_contract_capture as regions  # noqa: E402
import dump_contract_geometry as fields  # noqa: E402
import dump_contract_gpu_trace as traces  # noqa: E402
import dump_contract_network as networks  # noqa: E402
import dump_contract_schema as schema  # noqa: E402
import dump_contract_state as states  # noqa: E402
import dump_contract_subtitle as texts  # noqa: E402
import generate_depth_coordinate_v2_contract as generator  # noqa: E402
import host_sbs_shader_manifest as shader_manifest  # noqa: E402
from harness_test_support import TIME, composite_provenance, drawn_map, state_document, warp_map_shape  # noqa: E402

FRAME = 41
LIMITS = coordinate.FIELD_LIMITS
WRITER = "\n".join(
    (REPO / "src/platform/windows" / name).read_text(encoding="utf-8")
    for name in ("sbs_debug_dump_package.cpp", "sbs_debug_dump_package.h"))
PRODUCTION_SOURCE_PROFILE_CASES = (
    (1920, 1080, 770, 434),
    (2560, 1080, 1022, 434),
    (3440, 1440, 1036, 434),
    (1080, 1920, 434, 770),
    (1080, 2560, 434, 1022),
    (1440, 3440, 434, 1036),
    (2048, 1536, 574, 434),
    (2388, 1668, 616, 434),
    (2360, 1640, 630, 434),
    (2266, 1488, 658, 434),
    (2560, 1600, 700, 434),
    (2160, 1080, 868, 434),
    (2340, 1080, 938, 434),
    (2400, 1080, 966, 434),
    (2520, 1120, 980, 434),
    (1536, 2048, 434, 574),
    (1668, 2388, 434, 616),
    (1640, 2360, 434, 630),
    (1488, 2266, 434, 658),
    (1600, 2560, 434, 700),
    (1080, 2160, 434, 868),
    (1080, 2340, 434, 938),
    (1080, 2400, 434, 966),
    (1120, 2520, 434, 980),
    (1080, 1080, 434, 434),
)


def digest(payload):
    return hashlib.sha256(payload).hexdigest()


def float32(value):
    return float(np.float32(value))


def packed_words(words):
    return struct.pack(f"<{len(words)}I", *words)


def low_high(value):
    return [value & 0xFFFFFFFF, value >> 32]


def rectangle(values):
    return dict(zip(("left", "top", "right", "bottom"), values))


def png(width, height, colour=(0, 0, 0)):
    stream = io.BytesIO()
    Image.new("RGB", (width, height), colour).save(stream, format="PNG")
    return stream.getvalue()


def picture_png(pixels):
    stream = io.BytesIO()
    Image.fromarray(pixels, mode="RGB").save(stream, format="PNG")
    return stream.getvalue()


def window_document(window, source, *, kind="chromium-video"):
    dom = (0, 0) if kind == "foreground-client" else (-7, -9)
    return {
        "schema": schema.WINDOW_REGION_SCHEMA,
        "capture": "same matched source/color/depth/render frame as the parent Dump 3D package",
        "role": "matched-window region provenance; no independent geometry or renderer authority",
        "authority_kind": kind,
        "matched_frame_id": FRAME,
        "coordinate_space": {
            "name": "matched-source-pixels",
            "rect_semantics": "half-open [left, top, right, bottom)",
            "source_extent_px": {"width": source[0], "height": source[1]},
            "capture_rect_px": rectangle(window)},
        "identity": {"hwnd": "0x1234", "process_id": 55, "document_id": dom[0], "video_id": dom[1], "generation": 3},
        "freshness": {
            "latest_observation_age_ms_at_capture": 120, "maximum_observation_age_ms": 1000,
            "geometry_continuity_ms_at_capture": 5000, "source_content_age_ms_at_capture": 1000,
            "fresh": True, "causal_geometry": True},
    }


def region_document(source, window=None, *, kind="chromium-video"):
    """depth_input_region.json of the whole source or of a window in it."""
    if window is None:
        field = regions.expected_capture_grid_for_source(*source, scale=2)
        content, padding = (0, 0, *field), 0.0
    else:
        field, content, padding = regions._plan_window_region(window, *source)
    space = {
        "name": "matched-source-pixels",
        "rect_semantics": "half-open [left, top, right, bottom)",
        "source_extent_px": {"width": source[0], "height": source[1]},
        "semantic_rect_px": window and rectangle(window),
        "inference_rect_px": rectangle(window or (0, 0, *source))}
    identity = window_document(window or (0, 0, *source), source, kind=kind)["identity"]
    return {
        "schema": schema.DEPTH_INPUT_REGION_SCHEMA,
        "capture": "same matched source/color/model/depth/render frame as the parent Dump 3D package",
        "role": "authoritative analysis-domain placement and live-render embedding contract",
        "matched_frame_id": FRAME,
        "mode": "window-region" if window else "full-source",
        "coordinate_space": space,
        "analysis": {
            "analysis_generation": 17 if window else 0,
            "tensor_extent_px": dict(zip(("width", "height"), field)),
            "tensor_content_rect_px": rectangle(content),
            "padded_area_fraction": padding,
            "fit_method": ("centered-integer-contain-with-edge-replicated-excluded-padding" if window else
                           "full-tensor"),
            "crop_method": "direct retained-source rectangle sampling" if window else "full-source",
            "scene_analysis_domain": "inference-rectangle-only" if window else "full-source",
            "input_domain_reset": bool(window)},
        "renderer": {
            "final_parallax_units": "roi-local-source-u" if window else "full-source-u",
            "full_source_parallax_scale": (
                regions._field_to_source_scale(window[0], window[2], source[0]) if window else 1.0),
            "inside_inference_rect": "no taper",
            "outside": regions._page_around_window(content) if window else None,
            "source_sampling": "full matched source; never clamp to inference rectangle",
            "inverse_iterations": 14},
        "authorization": window and {
            "authority_kind": kind, "observer_generation": identity["generation"], "hwnd": identity["hwnd"],
            "process_id": identity["process_id"], "document_id": identity["document_id"],
            "video_id": identity["video_id"]},
    }


def identity_words(*, frame=FRAME, generation=0, clock=TIME, time=TIME, source=(1920, 1080), field=(1540, 868),
                   content=None, current=True, given_rows=None, given_text=False):
    """The 32 words of text_identity.u32."""
    top, count = given_rows or (0, source[1])
    words = [
        schema.SUBTITLE_IDENTITY_SCHEMA, schema.SUBTITLE_IDENTITY_TAG, int(current), 0,
        *low_high(frame), *low_high(generation), *source, top, count, *field, 0, 0,
        *(content or (0, 0, *field)), *low_high(clock), schema.SUBTITLE_IDENTITY_RECIPE, int(current),
        *low_high(time), 1, int(given_text), 0, 0, 0, 0]
    assert len(words) == schema.SUBTITLE_IDENTITY_WORD_COUNT
    return words


def make_fields(size, content):
    """Fields that keep every rule: a wave across the picture, another one for the right eye."""
    left, top, right, bottom = content
    cells_x, cells_y = right - left, bottom - top
    x, y = np.meshgrid((np.arange(cells_x) + .5) / cells_x, (np.arange(cells_y) + .5) / cells_y)
    margins = ((top, size[1] - bottom), (left, size[0] - right))

    def field(phase):
        wave = .012 + .02 * np.sin(2 * np.pi * (x + .3 * y) + phase)
        return np.pad(wave, margins, mode="edge").astype("<f4")

    points_x = np.minimum((4 * np.arange((cells_x + 3) // 4) + 2) / cells_x, 1)
    points_y = np.minimum((4 * np.arange((cells_y + 3) // 4) + 2) / cells_y, 1 - .5 / cells_y)
    across, down = np.meshgrid(points_x, points_y)
    rows = (.004 * np.sin(np.pi * down) ** 2 * np.cos(2 * np.pi * across)).astype("<f4")
    return field(0.), np.stack((field(.1), field(-.1))), rows


def make_map(eyes, rows, region, source, eye, fit):
    """The map and the mask of a draw with this region."""
    return drawn_map(
        eyes, rows, tuple(region["analysis"]["tensor_content_rect_px"].values()), source, eye, fit,
        area=tuple(region["coordinate_space"]["inference_rect_px"].values()), page=region["renderer"]["outside"])


def texture(width, height, name="DXGI_FORMAT_R32_FLOAT", value=41):
    return {"width": width, "height": height, "format": name, "format_value": value}


def file_entry(stage, *, required=True, available=True, hashed=True, **more):
    entry = {"available": available, "required": required, "stage": stage, "description": "made by the test"}
    if available and hashed:
        entry["sha256"] = "0" * 64
    return {**entry, **more}


def draw_entry(payload=None, **more):
    """An entry of the draw's evidence: of a file, or of one that could not be recorded."""
    return file_entry("actual draw binding observation", required=False, available=payload is not None, hashed=False,
                      sha256=digest(payload) if payload is not None else "",
                      byte_count=len(payload) if payload is not None else 0,
                      unavailable_reason="" if payload is not None else "the draw did not bind it", **more)


class Package:
    """One package in memory. The picture is small; its fields are not, there is no size below 868 x 868."""

    def __init__(self, source=(448, 448), eye=(512, 448), window=None, *, kind="chromium-video"):
        region = region_document(source, window, kind=kind)
        size = tuple(region["analysis"]["tensor_extent_px"].values())
        content = tuple(region["analysis"]["tensor_content_rect_px"].values())
        base, eyes, rows = make_fields(size, content)
        fit = fields.content_fit(*source, *eye)
        places, mask = make_map(eyes, rows, region, source, eye, fit)
        analysed = (window[2] - window[0], window[3] - window[1]) if window else source
        raw = np.linspace(2, 9, size[0] * size[1], dtype="<f4").tobytes()
        preprocess = coordinate.MODEL_CALIBRATIONS[0].preprocess
        shape = {
            "schema": preprocess.model_input_schema, "stage": preprocess.stage, "dtype": preprocess.dtype,
            "layout": preprocess.layout, "channels": list(preprocess.channels), "width": size[0], "height": size[1],
            "imagenet_mean": [float32(value) for value in preprocess.imagenet_mean],
            "imagenet_std": [float32(value) for value in preprocess.imagenet_std]}
        subtitle = {"mode": "none", "protection": None, "mask_rows": None, "mask": None, "artifacts": {}}
        self.region, self.size, self.content, self.analysed = region, size, content, analysed
        self.fields = {"base_parallax.f32": base, "eye_shifts.f32": eyes, "shown_rows.f32": rows}
        self.places, self.mask = places, mask
        self.files = {
            "source.png": png(*source), "depth_input_source.png": png(*analysed),
            "sbs.png": png(2 * eye[0], eye[1]), "meta.txt": b"depth_model=x\n",
            "depth_input_region.json": json.dumps(region).encode(),
            "model_input.f32": np.zeros((3, size[1], size[0]), dtype="<f4").tobytes(),
            "model_input_shape.json": json.dumps(shape).encode(),
            "raw_depth.f32": raw,
            "base_parallax.f32": base.tobytes(), "eye_shifts.f32": eyes.tobytes(), "shown_rows.f32": rows.tobytes(),
            "v2_state.json": json.dumps(state_document()).encode(),
            "subtitle_conditioning.json": json.dumps(subtitle).encode(),
            "warp_map.f32": places.tobytes(), "warp_mask.png": picture_png(mask),
        }
        source_format = "DXGI_FORMAT_B8G8R8A8_UNORM", 87
        calibration = coordinate.MODEL_CALIBRATIONS[0]
        final = coordinate.FINAL_PARALLAX
        artifacts = {name: file_entry(stage, hashed=hashed)
                     for name, (stage, hashed) in reader._PACKAGE_FILES.items()}
        artifacts["depth_input_source.png"] = file_entry(
            "model-depth input source preview", required=False, hashed=False)
        artifacts["adaptive_state.json"] = file_entry(
            "depth-health comparison state", required=False, available=False)
        artifacts["window_region.json"] = file_entry(
            "matched-frame window region provenance", required=window is not None, available=window is not None)
        for name, stage in reader._MAP_FILES.items():
            artifacts[name] = file_entry(stage, required=window is not None)
        for name, stage in traces._GPU_TRACE_ARTIFACTS.items():
            artifacts[name] = file_entry(stage, required=False, available=False)
        if window is not None:
            self.files["window_region.json"] = json.dumps(window_document(window, source, kind=kind)).encode()
        self.manifest = {
            "schema": 57,
            "capture": "one matched, completed Host-SBS frame",
            "capture_status": "complete",
            "published_atomically": True,
            "host_sbs_mode": "ai",
            "trigger": "button",
            "matched_frame_id": FRAME,
            "matched_observation_timestamp_us": TIME,
            "depth_model": calibration.depth_model,
            "depth_setting": {"in_front": 5.0, "behind": 0.0},
            "depth_state": {"artifact": "v2_state.json", "observation_timestamp_us": TIME, "kept": False},
            "dimensions": {
                "source": texture(*source, *source_format),
                "analysis_source": texture(*analysed, *source_format),
                "model_input": {"width": size[0], "height": size[1], "channels": 3, "layout": "NCHW",
                                "dtype": "float32-le"},
                "raw_depth": {"width": size[0], "height": size[1], "format": "float32-le structured buffer"},
                "base_parallax": texture(*size),
                "eye_shifts": texture(size[0], 2 * size[1]),
                "shown_rows": texture(rows.shape[1], rows.shape[0]),
                "packed_sbs": texture(2 * eye[0], eye[1], *source_format),
                "eye": {"width": eye[0], "height": eye[1]},
                "content_fit": {"scale_x": fit[0], "scale_y": fit[1]},
                "warp_map": texture(2 * eye[0], eye[1], "DXGI_FORMAT_R32G32_FLOAT", 16),
                "warp_mask": texture(2 * eye[0], eye[1], *source_format)},
            "final_parallax": {
                "contract_schema": final.schema, "artifact": "base_parallax.f32", "eyes_artifact": "eye_shifts.f32",
                "rows_artifact": "shown_rows.f32", "authority": final.authority,
                "publication_policy": final.publication_policy, "reuse_policy": final.reuse_policy,
                "invalid_policy": final.invalid_policy, "current_rgb_policy": final.current_rgb_policy},
            "warp_map_contract": {
                "available": True, "schema": 4, "artifact": "warp_map.f32", "width": 2 * eye[0], "height": eye[1],
                "eye_width": eye[0], "eye_height": eye[1], "source_width": source[0], "source_height": source[1],
                "content_scale_x": fit[0], "content_scale_y": fit[1], "dtype": "float32-le", "layout": "row-major",
                "channels": ["source_x", "source_y"]},
            "selected_map": {**coordinate.SELECTED_MAP, "render_enabled": True},
            "renderer": {"live_shader_source": regions._draw_shaders(
                schema.LIVE_RENDERER_SOURCE_CLOSURE_SHA256, schema.DIAGNOSTIC_SOURCE_CLOSURE_SHA256)},
            "raw_depth_statistics": {
                "finite_count": size[0] * size[1], "sample_count": size[0] * size[1], "finite_fraction": 1.0,
                "minimum": 2.0, "maximum": 9.0},
            "depth_input_region": {
                "available": True, "artifact": "depth_input_region.json", "mode": region["mode"],
                "geometry_authority": True, "renderer_authority": True},
            "window_region": {
                "available": window is not None, "artifact": "window_region.json" if window else None,
                "observer_status": "ok" if window else "not-observed",
                "mapping_status": "ok" if window else "not-mapped",
                "geometry_authority": False, "renderer_authority": False},
            "subtitle_conditioning": subtitle,
            "gpu_trace": {
                "available": False, "required": False, "rendering_authority": False, "raw_artifact": None,
                "decoded_artifact": None, "contract_artifact": None},
            "color_mode": "srgb",
            "color_preview_transform": "none; values are already sRGB code values",
            "hdr_preview": "not applied",
            "float_previews": {
                "packaged": False, "generator": "tools/sbsbench/generate_dump_previews.py",
                "normalization": "finite p2-p98 computed on demand"},
            "cuda_graph_active": True,
            "config": {
                "schema": 4, "shared_configured": {"max_packed_encode_width": 8192},
                "live_effective": {
                    "renderer": "depth-coordinate-v2", "depth_model": calibration.depth_model,
                    "depth_model_url": calibration.depth_model_url, "model_input_width": size[0],
                    "model_input_height": size[1], "cuda_graph_active": True}},
            "artifacts": artifacts,
            "raw_model_provenance": {
                "schema": coordinate.CAPTURE_PROVENANCE_SCHEMA, "binding": coordinate.CAPTURE_PROVENANCE_BINDING,
                "depth_model": calibration.depth_model, "depth_model_url": calibration.depth_model_url,
                "onnx_sha256": calibration.onnx_sha256, "preprocess_profile": calibration.preprocess.profile,
                "preprocess_source_closure_sha256": calibration.preprocess.source_closure_sha256,
                **{key: digest(self.files[name]) for key, name in networks._NETWORK_FILES.items()}},
            "composite_runtime_provenance": composite_provenance(),
        }
        for name, payload in self.files.items():
            self.put(name, payload)

    def copy(self):
        other = copy.copy(self)
        other.files, other.manifest = dict(self.files), copy.deepcopy(self.manifest)
        return other

    def put(self, name, payload):
        """Give the package this file, and the manifest its digest and size."""
        self.files[name] = payload
        entry = self.manifest["artifacts"][name]
        if "sha256" in entry:
            entry["sha256"] = digest(payload)
        if "byte_count" in entry:
            entry["byte_count"] = len(payload)
        for key, of in networks._NETWORK_FILES.items():
            if of == name:
                self.manifest["raw_model_provenance"][key] = digest(payload)
        return self

    def put_json(self, name, document):
        return self.put(name, json.dumps(document).encode())

    def document(self, name):
        return json.loads(self.files[name])

    def keep_depth(self, clock):
        """The package's depth is that of an earlier picture."""
        self.manifest["depth_state"].update(observation_timestamp_us=clock, kept=clock != TIME)
        return self.put_json("v2_state.json", state_document(clock=clock))

    def write(self, root):
        for name, payload in self.files.items():
            (root / name).write_bytes(payload)
        (root / "dump_manifest.json").write_text(json.dumps(self.manifest), encoding="utf-8")
        return root

    def read(self):
        """What the reader says about this package."""
        with tempfile.TemporaryDirectory() as temporary:
            return reader.verify_v2_dump_geometry(self.write(Path(temporary)))

    def add_text(self, *, current=True, given_rows=None, given_text=False, clock=None):
        """The text files of a picture that was looked at for text."""
        width, height = self.analysed
        top, count = texts._subtitle_mask_rows(width, height, given_rows)
        subtitle = {
            "mode": "text-letters-v1",
            "protection": schema._SUBTITLE_PROTECTION,
            "mask_rows": {"top": top, "count": count, "given": given_rows is not None},
            "mask": (texts._subtitle_given_mask_contract() if given_rows else
                     texts._subtitle_mask_contract(self.mask_picture())),
            "artifacts": dict(schema._SUBTITLE_ARTIFACT_FILES),
        }
        dimensions, artifacts = self.manifest["dimensions"], self.manifest["artifacts"]
        dimensions["text_identity"] = {"word_count": 32, "format": "uint32-le structured buffer"}
        dimensions["text_band"] = texture(width, count, "DXGI_FORMAT_R16G16B16A16_FLOAT", 10)
        dimensions["render_source"] = dict(dimensions["source"])
        for name, stage in (("text_identity.u32", "text mask identity"), ("text_band.rgba16f", "text band"),
                            ("render_source.bin", "native colour source")):
            artifacts[name] = file_entry(stage, byte_count=0)
        source = dimensions["source"]
        self.identity = identity_words(
            generation=self.region["analysis"]["analysis_generation"],
            clock=clock or self.manifest["depth_state"]["observation_timestamp_us"], source=(width, height),
            field=self.size, content=self.content, current=current, given_rows=given_rows, given_text=given_text)
        self.put("text_identity.u32", packed_words(self.identity))
        self.put("text_band.rgba16f", bytes(8 * width * count))
        self.put("render_source.bin", bytes(source["width"] * source["height"] * 4))
        return self.describe_text(subtitle)

    def mask_picture(self):
        """The network's shape that is nearest to the analysed picture."""
        ratio = np.log(self.analysed[0] / self.analysed[1])
        return min(coordinate.TEXT_MASK.picture_shapes, key=lambda shape: abs(np.log(shape[0] / shape[1]) - ratio))

    def describe_text(self, subtitle):
        self.manifest["subtitle_conditioning"] = subtitle
        return self.put_json("subtitle_conditioning.json", subtitle)

    def add_draw(self, **payloads):
        """The evidence of the draw, with these files."""
        artifacts = self.manifest["artifacts"]
        for name, payload in payloads.items():
            name = name.replace("__", ".")
            artifacts[name] = payload if isinstance(payload, dict) else draw_entry(payload)
            if not isinstance(payload, dict):
                self.files[name] = payload
        evidence = dict.fromkeys(reader._DRAW_EVIDENCE_KEYS)
        evidence.update(schema=4, diagnostic_only=True, captured=True, unavailable_reason="", program="ordinary-v2",
                        artifacts={name: entry for name, entry in artifacts.items() if name in reader._DRAW_FILES})
        entry = draw_entry(b"")
        del entry["byte_count"]
        artifacts["actual_draw_evidence.json"] = entry
        return self.put_json("actual_draw_evidence.json", evidence)

    def add_trace(self, words=None, **ring):
        """A trace, by default one record of a depth that was made for this frame."""
        region = regions.validate_depth_input_region_document(self.region)
        tag = traces._gpu_trace_domain_tag(region, self.manifest["color_mode"], *self.size)
        words = words or trace_words(region, tag, **ring)
        given = texts.manifest_given_text_rows(self.manifest) is not None
        decoded = traces.validate_gpu_trace_ring(
            packed_words(words), matched_frame_id=FRAME, analysis_generation=region["analysis_generation"],
            source_width=region["inference_width"], source_height=region["inference_height"],
            field_width=self.size[0], field_height=self.size[1], expected_domain_tag=tag,
            input_domain_reset=region["input_domain_reset"], matched_text_given=given)
        for name, stage in traces._GPU_TRACE_ARTIFACTS.items():
            self.manifest["artifacts"][name] = file_entry(stage, required=False)
        self.put("gpu_trace_ring.u32", packed_words(words))
        self.put_json("gpu_trace.json", decoded["decoded"])
        self.put_json("gpu_trace_contract.json", trace_contract_document())
        self.manifest["gpu_trace"] = {
            "available": True, "required": False, "rendering_authority": False,
            "raw_artifact": "gpu_trace_ring.u32", "decoded_artifact": "gpu_trace.json",
            "contract_artifact": "gpu_trace_contract.json",
            **{key: decoded[key] for key in (
                "record_count", "oldest_sequence", "next_sequence", "matched_sequence")},
            "source_closure_sha256": schema.GPU_TRACE_SOURCE_CLOSURE_SHA256}
        return self


RECORD = schema.GPU_TRACE_RECORD_OFFSETS
RECORD_WORDS = schema.GPU_TRACE_RECORD_WORD_COUNT
FIRST_RECORD = schema.GPU_TRACE_HEADER_WORD_COUNT
LAST_RECORD = FIRST_RECORD + (schema.GPU_TRACE_CAPACITY - 1) * RECORD_WORDS
WORK_MASK = schema.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK
WORK_OBSERVATION = schema.GPU_TRACE_WORK_SUBTITLE_OBSERVATION


def trace_words(region, tag, *, sequence=1, work=WORK_OBSERVATION, forced_by_dump=False, identity=None):
    """A ring with one record in its first slot: a request that had to make depth for this frame."""
    token = 0x1020304050607080
    low, high = low_high(token)
    transaction = [0] * schema.GPU_TRACE_TRANSACTION_WORD_COUNT
    transaction[:16] = [
        1, 1 ^ schema.GPU_TRACE_DECISION_COOKIE, low, high, low ^ schema.GPU_TRACE_TOKEN_LOW_COOKIE,
        high ^ schema.GPU_TRACE_TOKEN_HIGH_COOKIE, schema.GPU_TRACE_RECEIPT_MAGIC, 0,
        low, high, low ^ schema.GPU_TRACE_TOKEN_LOW_COOKIE, high ^ schema.GPU_TRACE_TOKEN_HIGH_COOKIE,
        schema.GPU_TRACE_REQUEST_MAGIC, work, work ^ schema.GPU_TRACE_WORK_FLAGS_COOKIE, 0]
    source = region["inference_width"], region["inference_height"]
    field = region["tensor_width"], region["tensor_height"]
    flags = schema.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED
    if region["input_domain_reset"]:
        flags |= schema.GPU_TRACE_FLAG_INPUT_DOMAIN_RESET
    if forced_by_dump:
        flags |= schema.GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE
    record = [
        schema.GPU_TRACE_RING_SCHEMA, schema.GPU_TRACE_RECORD_TAG, *low_high(sequence), *low_high(FRAME),
        *low_high(region["analysis_generation"]), *low_high(tag), low, high, 1, 2, work, 2, flags, 1, *source, *field,
        schema.GPU_TRACE_TRANSACTION_WORD_COUNT, 0, *transaction,
        *(identity or identity_words(
            generation=region["analysis_generation"], source=source, field=field,
            content=region["tensor_content_rect"], current=False)),
        *low_high(TIME)]
    assert len(record) == RECORD_WORDS
    ring = [0] * schema.GPU_TRACE_RING_WORD_COUNT
    ring[:8] = [schema.GPU_TRACE_RING_SCHEMA, schema.GPU_TRACE_RING_TAG, schema.GPU_TRACE_CAPACITY, RECORD_WORDS,
                *low_high(sequence + 1), 1, 1]
    ring[FIRST_RECORD:FIRST_RECORD + RECORD_WORDS] = record
    return ring


def add_earlier_record(words, *, frame=FRAME - 1, time=TIME - 1):
    """Put a copy of the ring's record before it, as an earlier one that made depth, in the last slot."""
    words[LAST_RECORD:LAST_RECORD + RECORD_WORDS] = words[FIRST_RECORD:FIRST_RECORD + RECORD_WORDS]
    sequence = words[FIRST_RECORD + RECORD["sequence_low"]]
    words[LAST_RECORD + 2:LAST_RECORD + 6] = [sequence - 1, 0, frame, 0]
    identity = LAST_RECORD + RECORD["identity_begin"]
    words[identity + 4] = frame
    words[identity + 20] = words[identity + 24] = words[LAST_RECORD + RECORD["observation_timestamp_low"]] = time
    words[4:8] = [sequence + 1, 0, 1, 2]


def make_reuse(words, *, work, outcome=1, mask_ran=False):
    """Turn the ring's record into a request whose depth the GPU decided to keep."""
    flags = words[FIRST_RECORD + RECORD["flags"]] & ~(
        schema.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED | schema.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED |
        schema.GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED)
    if work == schema.GPU_TRACE_WORK_NONE:
        flags, text = flags | schema.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED, 0
    else:
        flags, text = flags | schema.GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED, 1 if mask_ran else 2
    for name, value in (("submission_class", 2), ("depth_disposition", 1), ("expected_work", work),
                        ("subtitle_disposition", text), ("flags", flags), ("host_subtitle_outcome", outcome)):
        words[FIRST_RECORD + RECORD[name]] = value
    marker = schema.GPU_TRACE_OPTIONAL_RECEIPT_MAGIC if mask_ran else 0
    transaction = FIRST_RECORD + RECORD["transaction_begin"]
    words[transaction:transaction + 2] = [0, schema.GPU_TRACE_DECISION_COOKIE ^ marker]
    words[transaction + 7] = marker
    words[transaction + 13:transaction + 15] = [work, work and work ^ schema.GPU_TRACE_WORK_FLAGS_COOKIE]


def trace_contract_document():
    return json.loads(json.dumps({
        "schema": schema.GPU_TRACE_CONTRACT_SCHEMA,
        "role": "diagnostic-only accepted-root completion history; never rendering authority",
        "byte_order": "little-endian", **traces._gpu_trace_contract_expected_sections()}))


@functools.cache
def sound_package(*arguments, **options):
    return Package(*arguments, **options)


class ReaderTestCase(unittest.TestCase):
    """The packages that the tests change copies of."""

    @classmethod
    def setUpClass(cls):
        cls.whole = sound_package()
        cls.window = sound_package((640, 480), (320, 240), (100, 60, 300, 250))

    def assertManifestFails(self, manifest, text):
        with self.assertRaisesRegex(ValueError, text):
            reader.validate_v2_dump_manifest_document(manifest)

    def assertPackageFails(self, package, text):
        with self.assertRaisesRegex(ValueError, text):
            package.read()


class WriterAgreementTests(unittest.TestCase):
    """The reader asks for what the host's own source writes."""

    def test_schema_numbers(self):
        number = re.search(r'nlohmann::json manifest \{\s*\{"schema", (\d+)\}', WRITER)
        self.assertEqual(int(number.group(1)), schema.DUMP_MANIFEST_SCHEMA)
        map_contract = WRITER.split("nlohmann::json warp_map_contract", 1)[1].split("auto selected_map", 1)[0]
        self.assertEqual(re.findall(r'\{"schema", (\d+)\}', map_contract), 2 * [str(schema.WARP_MAP_CONTRACT_SCHEMA)])
        for function, expected in (
                ("depth_input_region_document(", schema.DEPTH_INPUT_REGION_SCHEMA),
                ("nlohmann::json config_json(", schema.CONFIG_SCHEMA),
                ("void write_actual_draw_evidence(", schema.ACTUAL_DRAW_EVIDENCE_SCHEMA)):
            with self.subTest(function=function):
                body = next(part for part in WRITER.split(function)[1:] if '{"schema"' in part)
                self.assertEqual(int(re.search(r'\{"schema", (\d+)u?\}', body).group(1)), expected)
        document = (REPO / "src/depth_coordinate_v2.h").read_text(encoding="utf-8")
        self.assertIn(f"v2_state_dump_schema = {schema.V2_STATE_DUMP_SCHEMA}u;", document)

    def test_inverse_read_bound_follows_the_shader(self):
        shader = REPO / "src_assets/windows/assets/shaders/directx/include/sbs_reprojection_v2_common.hlsl"
        lookup = shader.read_text(encoding="utf-8").split("float OriginAcross(", 1)[1]
        reads = int(re.search(r"for \(int read = 0; read < (\d+);", lookup).group(1))
        self.assertIn(f'{{"inverse_iterations", {reads}}}', WRITER)
        self.assertEqual(reads, region_document((1920, 1080))["renderer"]["inverse_iterations"])

    def test_names_and_texts(self):
        given, mask = texts._subtitle_given_mask_contract(), texts._subtitle_mask_contract()
        sections = traces._gpu_trace_contract_expected_sections()["record_sections"]
        page = regions._page_around_window((0, 0, 868, 868))
        required = {
            *(reader._MANIFEST_KEYS - {coordinate.CAPTURE_PROVENANCE_KEY}),
            *reader._PACKAGE_FILES, *(stage for stage, _ in reader._PACKAGE_FILES.values()),
            *reader._MAP_FILES, *reader._MAP_FILES.values(),
            *reader._DRAW_FILES, reader._DRAW_EVIDENCE, reader._DRAW_STAGE, *reader._DRAW_EVIDENCE_KEYS,
            *reader._DRAW_PREVIEWS, *(stage for stage, _ in reader._DRAW_PREVIEWS.values()),
            *reader._COLOR_PREVIEWS, *itertools.chain(*reader._COLOR_PREVIEWS.values()),
            *traces._GPU_TRACE_ARTIFACTS, *traces._GPU_TRACE_ARTIFACTS.values(),
            *schema._SUBTITLE_ARTIFACT_FILES, *schema._SUBTITLE_ARTIFACT_FILES.values(),
            *schema._SUBTITLE_ARTIFACT_STAGES.values(),
            *schema._SUBTITLE_SIDECAR_STAGES, *schema._SUBTITLE_SIDECAR_STAGES.values(),
            schema._SUBTITLE_MODE_TEXT_MASK, schema._SUBTITLE_MODE_NONE,
            *schema._GAME_LAYER_PROTECTIONS, *schema._GAME_LAYER_PROTECTIONS.values(),
            *schema._GAME_LAYER_ARTIFACTS, *schema._GAME_LAYER_ARTIFACTS.values(),
            *schema._BACKGROUND_KINDS, *schema._BACKGROUND_KINDS.values(),
            *mask["matte"], *mask["matte"].values(), *given["matte"].values(), given["source"],
            "mask_rows", "top", "count", "given",
            sections["text_identity"]["validity"], "retired_subtitle_disposition_values",
            *page, page["construction"], *regions._draw_shaders("", ""),
        }
        for text in sorted(required):
            with self.subTest(text=text):
                self.assertIn(json.dumps(text), WRITER)

    def test_the_mask_networks_passes_are_named_in_the_closures_order(self):
        body = WRITER.split("nlohmann::json subtitle_mask_contract_json(", 1)[1].split("\n    }\n", 1)[0]
        specs = [getattr(shader_manifest, name.upper())
                 for name in re.findall(r"shader_spec_json\(shaders::(\w+)\)", body)]
        self.assertEqual(tuple((spec.source_file, spec.source_entrypoint, spec.source_target) for spec in specs),
                         schema._SUBTITLE_MASK_SHADER_SPECS)

    def test_shader_closures_are_the_authenticated_ones(self):
        pins = generator.validate_renderer_source_closure_pins()
        self.assertEqual(schema.LIVE_RENDERER_SOURCE_CLOSURE_SHA256,
                         pins["parallax_v2_live_renderer_source_closure_sha256"])
        self.assertEqual(
            schema.DIAGNOSTIC_SOURCE_CLOSURE_SHA256,
            generator.shader_manifest_generator.computed_group_pins(
                generator.SHADER_MANIFEST, names=("parallax_v2_live_diagnostic",))["parallax_v2_live_diagnostic"])


class ManifestTests(ReaderTestCase):
    def test_a_complete_manifest_is_accepted_and_says_the_setting_and_the_depths_time(self):
        for package in (self.whole, self.window, self.whole.copy().add_text(), self.whole.copy().add_trace()):
            with self.subTest(mode=package.manifest["depth_input_region"]["mode"]):
                self.assertEqual(reader.validate_v2_dump_manifest_document(package.manifest), {
                    "depth_setting": (5.0, 0.0), "depth_observation_timestamp_us": TIME})

    def test_another_schema_is_refused_whatever_else_it_says(self):
        for number in (schema.DUMP_MANIFEST_SCHEMA - 1, schema.DUMP_MANIFEST_SCHEMA + 1, None, "57"):
            with self.subTest(number=number):
                self.assertManifestFails({**self.whole.manifest, "schema": number}, "not of the current package schema")
        self.assertManifestFails([], "not of the current package schema")

    def test_missing_and_unknown_keys_are_refused(self):
        for key in self.whole.manifest:
            changed = copy.deepcopy(self.whole.manifest)
            if key != "schema":
                del changed[key]
                with self.subTest(missing=key):
                    self.assertManifestFails(changed, f"missing or unknown keys.*{key}")
        self.assertManifestFails({**self.whole.manifest, "pop": 1}, "missing or unknown keys.*pop")

    def test_the_head_is_that_of_a_complete_package(self):
        for key, value, text in (
                ("capture_status", "partial", "complete atomic publication"),
                ("published_atomically", False, "complete atomic publication"),
                ("published_atomically", 1, "complete atomic publication"),
                ("host_sbs_mode", "game", "complete atomic publication"),
                ("capture", "two frames", "complete atomic publication"),
                ("trigger", "timer", "complete atomic publication"),
                ("matched_frame_id", 0, "names no frame or no time"),
                ("matched_observation_timestamp_us", 0, "names no frame or no time"),
                *(("matched_observation_timestamp_us", value, "timestamp must be a uint64")
                  for value in (None, -1, True, 1.0, 1 << 64))):
            with self.subTest(key=key, value=value):
                self.assertManifestFails({**self.whole.manifest, key: value}, text)

    def test_every_colour_mode_has_its_own_previews(self):
        tone_map = "luminance-preserving diagnostic tone map then sRGB OETF"
        for mode, transform, hdr in (("srgb", "none; values are already sRGB code values", "not applied"),
                                     ("linear_sdr", "sRGB OETF", "not applied"), ("scrgb_hdr", tone_map, tone_map)):
            with self.subTest(mode=mode):
                manifest = {**self.whole.manifest, "color_mode": mode, "color_preview_transform": transform,
                            "hdr_preview": hdr}
                reader.validate_v2_dump_manifest_document(manifest)
                self.assertManifestFails({**manifest, "hdr_preview": "other"}, "unknown colour mode")
        self.assertManifestFails({**self.whole.manifest, "color_mode": "linear_sdr"}, "unknown colour mode")
        self.assertManifestFails({**self.whole.manifest, "color_mode": ["srgb"]}, "unknown colour mode")

    def test_the_source_has_one_of_the_formats_that_the_host_captures(self):
        for name, value in (("DXGI_FORMAT_B8G8R8A8_UNORM", 87), ("DXGI_FORMAT_B8G8R8X8_UNORM", 88),
                            ("DXGI_FORMAT_R8G8B8A8_UNORM", 28), ("DXGI_FORMAT_R16G16B16A16_FLOAT", 10)):
            changed = copy.deepcopy(self.whole.manifest)
            for key in ("source", "analysis_source"):
                changed["dimensions"][key].update(format=name, format_value=value)
            with self.subTest(name=name):
                reader.validate_v2_dump_manifest_document(changed)
                changed["dimensions"]["analysis_source"].update(format="DXGI_FORMAT_R8G8B8A8_UNORM", format_value=27)
                self.assertManifestFails(changed, "unknown source format")
        changed = copy.deepcopy(self.whole.manifest)
        for key in ("source", "analysis_source"):
            changed["dimensions"][key].update(format="DXGI_FORMAT_R10G10B10A2_UNORM", format_value=24)
        self.assertManifestFails(changed, "unknown source format")

    def test_one_change_of_a_size_or_format_is_noticed(self):
        for name in self.whole.manifest["dimensions"]:
            for key, value in self.whole.manifest["dimensions"][name].items():
                changed = copy.deepcopy(self.whole.manifest)
                changed["dimensions"][name][key] = value + 1 if isinstance(value, (int, float)) else "other"
                if name == "shown_rows" and key in ("width", "height"):
                    continue  # Its size is compared with the picture's cells, when the package is read.
                with self.subTest(name=name, key=key):
                    self.assertManifestFails(changed, "dimensions|source format|content_fit|warp-map|configuration")
            changed = copy.deepcopy(self.whole.manifest)
            del changed["dimensions"][name]
            with self.subTest(missing=name):
                self.assertManifestFails(changed, "unknown dimensions")
        for name in ("source", "base_parallax", "shown_rows", "eye", "packed_sbs"):
            for value in (0, -1, 448.0, True, None):
                changed = copy.deepcopy(self.whole.manifest)
                changed["dimensions"][name]["width"] = value
                with self.subTest(name=name, value=value):
                    self.assertManifestFails(changed, f"invalid {name} dimensions")
        # Of two sources of the same size as the analysed part only one can be too large.
        changed = copy.deepcopy(self.whole.manifest)
        changed["dimensions"]["source"]["width"] = 5121
        self.assertManifestFails(changed, "exceed what Host SBS takes")

    def test_text_needs_a_calibrated_field(self):
        changed = self.whole.copy().add_text().manifest
        for name in ("base_parallax", "model_input", "raw_depth"):
            changed["dimensions"][name].update(width=896)
        changed["dimensions"]["eye_shifts"].update(width=896)
        self.assertManifestFails(changed, "requires a calibrated live field")

    def test_the_setting_stays_in_its_range(self):
        def manifest(in_front, behind):
            return {**self.whole.manifest, "depth_setting": {"in_front": in_front, "behind": behind}}

        for setting in ((0.0, 0.0), (12.0, 0.0), (float32(8.9), float32(3.1))):
            with self.subTest(setting=setting):
                checked = reader.validate_v2_dump_manifest_document(manifest(*setting))
                self.assertEqual(checked["depth_setting"], setting)
        for setting in ((-0.5, 0.0), (0.0, -0.5), (12.5, 0.0), (0.0, 3.25), (10.0, 2.5)):
            with self.subTest(setting=setting):
                self.assertManifestFails(manifest(*setting), "outside the range of the depth setting")
        self.assertManifestFails(manifest(3.1, 0.0), "must be a float32 written out in full")
        self.assertManifestFails(manifest(True, 0.0), "must be a finite number")
        self.assertManifestFails(manifest(float("nan"), 0.0), "must be a finite number")
        self.assertManifestFails({**self.whole.manifest, "depth_setting": {"in_front": 5.0}}, "unknown depth_setting")

    def test_the_depths_time_and_whether_it_was_kept_belong_together(self):
        kept = {"artifact": "v2_state.json", "observation_timestamp_us": TIME - 1, "kept": True}
        checked = reader.validate_v2_dump_manifest_document({**self.whole.manifest, "depth_state": kept})
        self.assertEqual(checked["depth_observation_timestamp_us"], TIME - 1)
        for change in ({"kept": False}, {"observation_timestamp_us": TIME}, {"observation_timestamp_us": TIME + 1},
                       {"observation_timestamp_us": 0}, {"observation_timestamp_us": 1.0}, {"artifact": "other"},
                       {"more": 1}):
            with self.subTest(change=change):
                self.assertManifestFails({**self.whole.manifest, "depth_state": {**kept, **change}},
                                         "invalid depth_state")
        self.assertManifestFails({**self.whole.manifest, "depth_state": None}, "invalid depth_state")

    def test_one_change_in_a_contract_is_noticed(self):
        for section, text in (("final_parallax", "final-parallax"), ("selected_map", "selected-map"),
                              ("float_previews", "on-demand preview"), ("warp_map_contract", "warp-map contract"),
                              ("depth_input_region", "depth_input_region"), ("window_region", "window_region"),
                              ("gpu_trace", "GPU trace")):
            for key in self.whole.manifest[section]:
                for value in ("other", None if self.whole.manifest[section][key] is not None else 1):
                    changed = copy.deepcopy(self.whole.manifest)
                    changed[section][key] = value
                    if section == "window_region" and key.endswith("_status") and value:
                        continue  # Without a window the observer may say anything.
                    with self.subTest(section=section, key=key, value=value):
                        self.assertManifestFails(changed, text)
            changed = copy.deepcopy(self.whole.manifest)
            changed[section]["more"] = 1
            with self.subTest(section=section, more=True):
                self.assertManifestFails(changed, text)

    def test_the_draw_may_have_been_forbidden_to_use_text(self):
        changed = copy.deepcopy(self.whole.manifest)
        changed["selected_map"]["render_enabled"] = False
        reader.validate_v2_dump_manifest_document(changed)
        changed["selected_map"]["render_enabled"] = 0
        self.assertManifestFails(changed, "selected-map")

    def test_only_the_current_draw_shaders_are_accepted(self):
        for key in self.whole.manifest["renderer"]["live_shader_source"]:
            changed = copy.deepcopy(self.whole.manifest)
            changed["renderer"]["live_shader_source"][key] = "a" * 64
            with self.subTest(key=key):
                self.assertManifestFails(changed, "does not name the current draw shaders")
        changed = copy.deepcopy(self.whole.manifest)
        changed["renderer"]["actual_draw_renderer"] = {}
        self.assertManifestFails(changed, "does not name the current draw shaders")

    def test_the_configuration_names_the_network_and_its_size(self):
        for path, value in ((("schema",), 3), (("shared_configured", "max_packed_encode_width"), None),
                            (("shared_configured", "pop_strength"), 1.0), (("live_effective", "renderer"), "other"),
                            (("live_effective", "model_input_width"), 1), (("live_effective", "model_input_height"), 1),
                            (("live_effective", "cuda_graph_active"), False), (("live_effective", "more"), 1)):
            changed = copy.deepcopy(self.whole.manifest)
            where = changed["config"]
            for key in path[:-1]:
                where = where[key]
            where[path[-1]] = value
            with self.subTest(path=path):
                self.assertManifestFails(changed, "configuration")
        self.assertManifestFails({**self.whole.manifest, "cuda_graph_active": 1}, "configuration")

    def test_the_list_of_files_is_complete_and_has_no_strangers(self):
        artifacts = self.whole.manifest["artifacts"]
        for name in artifacts:
            changed = copy.deepcopy(self.whole.manifest)
            del changed["artifacts"][name]
            with self.subTest(missing=name):
                self.assertManifestFails(changed, f"invalid entry for {re.escape(name)}")
            for key, value in (("stage", "other"), ("required", not artifacts[name]["required"]),
                               ("description", ""), ("sha256", "not a digest"), ("more", 1)):
                changed = copy.deepcopy(self.whole.manifest)
                changed["artifacts"][name][key] = value
                with self.subTest(name=name, key=key):
                    self.assertManifestFails(changed, "invalid entry for|raw_model_provenance")
        for name in ("v2_final_parallax.f32", "ema_mask.png", "text_identity.u32", "../elsewhere.f32"):
            changed = copy.deepcopy(self.whole.manifest)
            changed["artifacts"][name] = file_entry("other")
            with self.subTest(unknown=name):
                self.assertManifestFails(changed, f"lists an unknown file {re.escape(name)}")
        self.assertManifestFails({**self.whole.manifest, "artifacts": []}, "has no list of files")

    def test_a_missing_digest_is_noticed(self):
        for name, entry in self.whole.manifest["artifacts"].items():
            if "sha256" in entry:
                changed = copy.deepcopy(self.whole.manifest)
                del changed["artifacts"][name]["sha256"]
                with self.subTest(name=name):
                    self.assertManifestFails(changed, f"invalid entry for {re.escape(name)}")

    def test_the_map_may_be_missing_but_not_for_a_window(self):
        def without_map(manifest):
            changed = copy.deepcopy(manifest)
            changed["warp_map_contract"] = {"available": False, "schema": 4, "artifact": None}
            for name in ("warp_map", "warp_mask"):
                changed["dimensions"][name] = None
            for name, stage in reader._MAP_FILES.items():
                changed["artifacts"][name] = file_entry(stage, required=False, available=False)
            return changed

        changed = without_map(self.whole.manifest)
        reader.validate_v2_dump_manifest_document(changed)
        changed["dimensions"]["warp_map"] = self.whole.manifest["dimensions"]["warp_map"]
        self.assertManifestFails(changed, "warp-map dimensions disagree")
        changed = without_map(self.whole.manifest)
        changed["dimensions"]["content_fit"]["scale_x"] = 1.0
        self.assertManifestFails(changed, "content_fit does not follow from the source and the eye")
        changed = without_map(self.whole.manifest)
        changed["artifacts"]["warp_mask.png"] = self.whole.manifest["artifacts"]["warp_mask.png"]
        self.assertManifestFails(changed, "invalid entry for warp_mask.png")
        self.assertManifestFails(without_map(self.window.manifest), "a window needs the map")

    def test_the_window_must_have_been_observed(self):
        for changes in ({"available": False, "artifact": None}, {"observer_status": "stale"},
                        {"mapping_status": "outside"}, {"observer_status": "ok-fullscreen"}):
            changed = copy.deepcopy(self.window.manifest)
            changed["window_region"].update(changes)
            with self.subTest(changes=changes):
                self.assertManifestFails(changed, "inconsistent window_region")
        for key, value in (("sha256", None), ("required", False), ("available", False)):
            changed = copy.deepcopy(self.window.manifest)
            changed["artifacts"]["window_region.json"][key] = value
            with self.subTest(key=key):
                self.assertManifestFails(changed, "invalid entry for window_region.json")
        # For the whole source the window's file is for information, and has no digest.
        changed = copy.deepcopy(self.whole.manifest)
        changed["window_region"].update(available=True, artifact="window_region.json", observer_status="desktop",
                                        mapping_status="outside-capture-monitor")
        self.assertManifestFails(changed, "invalid entry for window_region.json")
        changed["artifacts"]["window_region.json"] = file_entry(
            "matched-frame window region provenance", required=False, hashed=False)
        reader.validate_v2_dump_manifest_document(changed)
        changed["window_region"]["observer_status"] = "ok-fullscreen"
        self.assertManifestFails(changed, "inconsistent window_region")

    def test_the_draws_evidence_may_miss_files_but_not_itself(self):
        package = self.whole.copy().add_draw(
            actual_draw_M__u32=draw_entry(), letter_map__u32=b"abcd", letter_shifts__f32=draw_entry(
                b"12", shape={"width": 4, "height": 1}))
        reader.validate_v2_dump_manifest_document(package.manifest)
        for name, change in (
                ("letter_map.u32", {"byte_count": None}), ("letter_map.u32", {"sha256": ""}),
                ("letter_map.u32", {"unavailable_reason": "none"}), ("letter_map.u32", {"required": True}),
                ("letter_map.u32", {"stage": "other"}), ("letter_map.u32", {"more": 1}),
                ("actual_draw_M.u32", {"sha256": "a" * 64}), ("actual_draw_M.u32", {"byte_count": 4}),
                ("actual_draw_M.u32", {"unavailable_reason": ""}), ("actual_draw_evidence.json", {"byte_count": 4})):
            changed = copy.deepcopy(package.manifest)
            changed["artifacts"][name].update(change)
            if change == {"byte_count": None}:
                del changed["artifacts"][name]["byte_count"]
            with self.subTest(name=name, change=change):
                self.assertManifestFails(changed, f"invalid entry for {re.escape(name)}")
        del package.manifest["artifacts"]["actual_draw_evidence.json"]
        self.assertManifestFails(package.manifest, "files of a draw without its evidence")

    def test_a_preview_of_the_draw_needs_what_it_was_made_from(self):
        preview = file_entry("Focus subtitle sample decisions", required=False, hashed=False)
        changed = copy.deepcopy(self.whole.manifest)
        changed["artifacts"]["focus_text.png"] = preview
        self.assertManifestFails(changed, "files of a draw without its evidence")
        package = self.whole.copy().add_draw()
        package.manifest["artifacts"]["focus_text.png"] = preview
        self.assertManifestFails(package.manifest, "lists focus_text.png without focus_text_routes.u8")
        package = self.whole.copy().add_draw(focus_text_routes__u8=b"1", focus_text_counts__u32=b"1234")
        package.manifest["artifacts"]["focus_text.png"] = preview
        reader.validate_v2_dump_manifest_document(package.manifest)
        package.manifest["artifacts"]["focus_text.png"] = {**preview, "stage": "other"}
        self.assertManifestFails(package.manifest, "invalid entry for focus_text.png")


class NetworkIdentityTests(ReaderTestCase):
    def test_every_part_of_the_proof_counts(self):
        for key in self.whole.manifest["raw_model_provenance"]:
            for value in ("different", None):
                changed = copy.deepcopy(self.whole.manifest)
                changed["raw_model_provenance"][key] = value
                with self.subTest(key=key, value=value):
                    self.assertManifestFails(changed, "raw_model_provenance")
            changed = copy.deepcopy(self.whole.manifest)
            del changed["raw_model_provenance"][key]
            with self.subTest(missing=key):
                self.assertManifestFails(changed, "unknown raw_model_provenance")
        self.assertManifestFails({**self.whole.manifest, "raw_model_provenance": None}, "unknown raw_model_provenance")

    def test_a_name_and_an_address_do_not_make_a_network(self):
        changed = copy.deepcopy(self.whole.manifest)
        changed["raw_model_provenance"]["onnx_sha256"] = "a" * 64
        self.assertManifestFails(changed, "names no calibrated network")
        changed = copy.deepcopy(self.whole.manifest)
        changed["raw_model_provenance"]["preprocess_source_closure_sha256"] = "c" * 64
        self.assertManifestFails(changed, "names no calibrated preprocessing")
        changed = copy.deepcopy(self.whole.manifest)
        changed["depth_model"] = "different"
        self.assertManifestFails(changed, "names another network than the configuration")

    def test_the_digests_are_those_of_the_networks_files(self):
        for key, name in networks._NETWORK_FILES.items():
            changed = copy.deepcopy(self.whole.manifest)
            changed["raw_model_provenance"][key] = "b" * 64
            with self.subTest(name=name):
                self.assertManifestFails(changed, f"does not bind {re.escape(name)}")

    def test_the_joined_network_is_the_frozen_one(self):
        for key in composite_provenance():
            changed = copy.deepcopy(self.whole.manifest)
            changed["composite_runtime_provenance"][key] = "0" * 64
            with self.subTest(key=key):
                self.assertManifestFails(changed, "unauthenticated schema-2 fused composite")
            del changed["composite_runtime_provenance"][key]
            with self.subTest(missing=key):
                self.assertManifestFails(changed, "lacks exact schema-2 fused composite")
        self.assertManifestFails({**self.whole.manifest, "composite_runtime_provenance": None},
                                 "lacks exact schema-2 fused composite")

    def test_the_joined_network_belongs_to_the_calibrated_one(self):
        proof = composite_provenance()
        self.assertEqual(networks.validate_composite_runtime_provenance(proof), proof)
        with self.assertRaisesRegex(ValueError, "does not embed the captured DAV2 model"):
            networks.validate_composite_runtime_provenance(proof, expected_dav2_onnx_sha256="0" * 64)
        with self.assertRaisesRegex(ValueError, "does not bind the captured preprocess closure"):
            networks.validate_composite_runtime_provenance(proof, expected_preprocess_source_closure_sha256="0" * 64)

    def test_an_engine_has_one_form_of_name(self):
        good = f"network.recipe.cache-{'0a' * 32}.engine"
        self.assertTrue(networks.composite_engine_filename_matches(good, "network", "recipe"))
        for name in (None, good.upper(), "folder/" + good, good + ".tmp", good.replace("0a", "0A"),
                     good.replace("network", "networks"), f"network.recipe.trt10.sm89.gpu1.onnx{'0' * 64}.engine"):
            with self.subTest(name=name):
                self.assertFalse(networks.composite_engine_filename_matches(name, "network", "recipe"))

    def test_the_networks_input_is_that_of_the_calibrated_preprocessing(self):
        document = self.whole.document("model_input_shape.json")
        networks.validate_model_input_shape_document(document, *self.whole.size)
        for key in document:
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "not the calibrated input of this size"):
                networks.validate_model_input_shape_document({**document, key: 13}, *self.whole.size)
        with self.assertRaisesRegex(ValueError, "not the calibrated input of this size"):
            networks.validate_model_input_shape_document(document, 1540, 868)


class GridTests(unittest.TestCase):
    def test_every_source_shape_has_its_calibrated_size_and_a_field_of_twice_that(self):
        self.assertEqual(tuple(case[2:] for case in PRODUCTION_SOURCE_PROFILE_CASES),
                         coordinate.MODEL_CALIBRATIONS[0].calibrated_input_shapes)
        for *source, width, height in PRODUCTION_SOURCE_PROFILE_CASES:
            with self.subTest(source=source):
                self.assertEqual(regions.fit_host_sbs_v2_depth_tensor_shape(*source), (width, height))
                self.assertEqual(regions.expected_capture_grid_for_source(*source, scale=1), (width, height))
                self.assertEqual(regions.expected_capture_grid_for_source(*source, scale=2), (2 * width, 2 * height))
        self.assertEqual(regions.fit_host_sbs_v2_depth_tensor_shape(1160, 496), (1008, 434))
        self.assertEqual(regions.fit_host_sbs_v2_depth_tensor_shape(496, 872), (434, 756))

    def test_other_sources_have_no_field(self):
        for source in ((1160, 496), (5121, 1080), (True, 1080), (0, 1080), (1920.0, 1080), (5120, 5120)):
            for scale in (1, 2):
                with self.subTest(source=source, scale=scale):
                    self.assertIsNone(regions.expected_capture_grid_for_source(*source, scale=scale))
        for scale in (True, 0, 3, 2.0):
            with self.subTest(scale=scale), self.assertRaisesRegex(ValueError, "scale must be exactly 1 or 2"):
                regions.expected_capture_grid_for_source(1920, 1080, scale=scale)


class RegionTests(unittest.TestCase):
    WINDOW, SOURCE = (277, 415, 2813, 1842), (3840, 2160)
    VIDEO_SAMPLING = "video texel centres with four-tap projected video coverage over the stationary desktop"

    def assertRefused(self, document, text):
        with self.assertRaisesRegex(ValueError, text):
            regions.validate_depth_input_region_document(document)

    def test_video_picture_is_a_whole_pixel_subset_of_the_inference_rectangle(self):
        for window, picture in ((self.WINDOW, (277, 585, 2811, 1672)), (None, (0, 257, 3840, 1905))):
            doc = region_document(self.SOURCE, window)
            renderer = doc["renderer"]
            uv = [float32(p / s) for p, s in zip(picture, self.SOURCE * 2)]
            renderer["video_picture_uv"] = uv
            self.assertRefused(doc, "unknown renderer semantics")
            renderer.update(inside_inference_rect="bounded video samples", source_sampling=self.VIDEO_SAMPLING)
            found = regions.validate_depth_input_region_document(doc)
            self.assertEqual(found["video_picture_rect"], picture)
            self.assertNotIn("legacy_video_projection", found)
            self.assertEqual(found["inference_rect"], window or (0, 0, *self.SOURCE))
            for bad in (None, [], uv[:3], [0, 0, 1, 1], [True, *uv[1:]], [uv[2], *uv[1:]],
                        [float32(.125 / 3840), *uv[1:]], [*uv[:3], 2], [*uv[:3], float("nan")]):
                renderer["video_picture_uv"] = bad
                self.assertRefused(doc, "video_picture_uv")
            if window:
                renderer["video_picture_uv"] = [0, *uv[1:]]
                self.assertRefused(doc, "video_picture_uv")
            del renderer["video_picture_uv"]
            self.assertRefused(doc, "unknown renderer semantics")

    def test_video_metadata_keeps_the_previous_schema_and_its_labels_together(self):
        doc = region_document(self.SOURCE)
        renderer = doc["renderer"]
        renderer.update(inside_inference_rect="bounded video samples", video_picture_uv=[.25, .125, .75, .875],
                        source_sampling=self.VIDEO_SAMPLING)
        self.assertIn(json.dumps(self.VIDEO_SAMPLING), WRITER)
        for count in (13, 14.0, 15):
            renderer["inverse_iterations"] = count
            self.assertRefused(doc, "unknown renderer semantics")
        renderer["inverse_iterations"] = 14
        renderer["source_sampling"] = "video texel centres; zero-disparity exterior with projected foreground"
        self.assertRefused(doc, "unknown renderer semantics")
        doc["schema"] = 5
        self.assertRefused(doc, "unknown renderer semantics")
        renderer["inverse_iterations"] = 13
        self.assertTrue(regions.validate_depth_input_region_document(doc)["legacy_video_projection"])
        renderer["source_sampling"] = self.VIDEO_SAMPLING
        self.assertRefused(doc, "unknown renderer semantics")

    def test_the_bound_picture_must_match_all_four_edges(self):
        doc = region_document(self.SOURCE, self.WINDOW)
        uv = [.125, .25, .625, .75]
        doc["renderer"].update(inside_inference_rect="bounded video samples", source_sampling=self.VIDEO_SAMPLING,
                               video_picture_uv=uv)
        region = regions.validate_depth_input_region_document(doc)
        fit = dict(scale_x=1., scale_y=.75)
        roi = [p / s for p, s in zip(self.WINDOW, self.SOURCE * 2)]
        first = struct.pack("<8f4I", 1., .75, 1., 0., *roi, *region["tensor_content_rect"])
        constants = first + struct.pack("<4f", *uv)
        regions.verify_geometry_constants(constants, region, fit)
        for word in range(16):
            changed = bytearray(constants)
            changed[4 * word] ^= 1
            with self.subTest(word=word), self.assertRaisesRegex(ValueError, "actual_geometry_constants"):
                regions.verify_geometry_constants(changed, region, fit)
        with self.assertRaisesRegex(ValueError, "actual_geometry_constants"):
            regions.verify_geometry_constants(first, region, fit)

    def test_the_size_that_a_window_fills_best_is_taken(self):
        def plan(window, source):
            found = regions._plan_window_region(window, *source)
            return found and found[0]

        for _, _, width, height in PRODUCTION_SOURCE_PROFILE_CASES:
            # A window of exactly this many pixels fills it, whatever the shape of the whole source.
            window = (1, 1, 1 + width, 1 + height)
            with self.subTest(profile=(width, height)):
                self.assertEqual(regions._plan_window_region(window, 1920, 1080),
                                 ((2 * width, 2 * height), (0, 0, 2 * width, 2 * height), 0.0))
        for source in ((1920, 1080), (1536, 2048)):
            self.assertEqual(plan((20, 10, 532, 522), source), (868, 868))
        # A strip of one row takes one row of every wide size. Of equal ones the whole source's size
        # wins, and the first of the calibration when that is a tall one.
        self.assertEqual(plan((1, 2, 1401, 3), (2048, 1536)), (1148, 868))
        self.assertEqual(plan((1, 2, 1401, 3), (1536, 2048)), (1540, 868))
        # No window: a source without a field, the whole source, and a rectangle that leaves it.
        self.assertIsNone(plan((0, 0, 400, 400), (1160, 496)))
        self.assertIsNone(plan((0, 0, 1920, 1080), (1920, 1080)))
        self.assertIsNone(plan((-1, 0, 449, 800), (1920, 1080)))

    def test_a_window_is_fitted_in_whole_cells_of_the_small_size_and_doubled(self):
        field, content, padding = regions._plan_window_region(self.WINDOW, *self.SOURCE)
        # 770 * 1427 / 2536 = 433.28 rows: one of 434 is left over, below.
        self.assertEqual((field, content), ((1540, 868), (0, 0, 1540, 866)))
        self.assertEqual(padding, float32(1 / 434))
        # Fitted anew into the doubled size it would have 866.55, so 866 rows, but centred.
        self.assertEqual(regions._window_content(2536, 1427, 1540, 868), (0, 1, 1540, 867))

    def test_a_window_is_described_word_for_word(self):
        for kind in ("chromium-video", "foreground-client"):
            document = region_document(self.SOURCE, self.WINDOW, kind=kind)
            with self.subTest(kind=kind):
                region = regions.validate_depth_input_region_document(
                    document, matched_frame_id=FRAME, source_width=3840, source_height=2160,
                    tensor_width=1540, tensor_height=868)
                self.assertEqual(region["mode"], "window-region")
                self.assertEqual((region["inference_width"], region["inference_height"]), (2536, 1427))
                self.assertEqual(region["tensor_content_rect"], (0, 0, 1540, 866))
                self.assertEqual(region["analysis_generation"], 17)
                self.assertEqual(region["authorization"]["authority_kind"], kind)
                self.assertEqual(region["authorization"]["observer_generation"], 3)
        self.assertEqual(region["authorization"]["document_id"], 0)

    def test_the_page_loses_half_a_width_for_each_width_and_three_cells_for_each_row_of_cells(self):
        page = regions._page_around_window((0, 0, 1540, 866))
        self.assertEqual(page["loss_per_rectangle_width"], LIMITS.seen_slope)
        self.assertAlmostEqual(page["loss_per_rectangle_height"], LIMITS.vertical_shift_cells * 866 / 1540, 6)
        self.assertEqual(page["in_place_from_loss"], LIMITS.shift_limit)

    def test_one_change_in_the_description_is_refused(self):
        def paths(value, path=()):
            if isinstance(value, dict):
                for key, inner in value.items():
                    yield from paths(inner, (*path, key))
            else:
                yield path, value

        # What the document alone cannot tell: it is compared with the package's other files.
        free = {("analysis", "analysis_generation"), ("analysis", "input_domain_reset"), ("matched_frame_id",),
                ("authorization", "observer_generation"), ("authorization", "process_id"),
                ("authorization", "document_id"), ("authorization", "video_id"),
                ("coordinate_space", "source_extent_px", "height")}
        for window in (None, self.WINDOW):
            valid = region_document(self.SOURCE, window)
            for path, value in paths(valid):
                if path in free:
                    continue
                changed = copy.deepcopy(valid)
                where = changed
                for key in path[:-1]:
                    where = where[key]
                where[path[-1]] = (value + 1 if type(value) is int else value + 1e-5 if type(value) is float else
                                   "0xabcdef")
                with self.subTest(window=window, path=path):
                    self.assertRefused(changed, "depth_input_region.json|depth input")
            for path in {(), *(path[:-1] for path, _ in paths(valid))}:
                changed = copy.deepcopy(valid)
                where = changed
                for key in path:
                    where = where[key]
                where["future"] = 1
                with self.subTest(window=window, unknown_key_in=path):
                    self.assertRefused(changed, "unknown .*layout|must be a|by another rule")

    def test_the_region_belongs_to_this_frame_source_and_field(self):
        document = region_document(self.SOURCE, self.WINDOW)
        for key, value, text in (("matched_frame_id", 40, "parent frame"), ("source_width", 1920, "source extent"),
                                 ("source_height", 1080, "source extent"), ("tensor_width", 868, "tensor extent"),
                                 ("tensor_height", 1540, "tensor extent")):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, text):
                regions.validate_depth_input_region_document(document, **{key: value})

    def test_a_window_has_a_generation_and_the_whole_source_has_none(self):
        document = region_document(self.SOURCE, self.WINDOW)
        document["analysis"]["input_domain_reset"] = 1
        self.assertRefused(document, "input_domain_reset must be boolean")
        document = region_document(self.SOURCE, self.WINDOW)
        document["analysis"]["analysis_generation"] = 0
        self.assertRefused(document, "did not analyse the window")
        document = region_document(self.SOURCE)
        document["analysis"]["analysis_generation"] = 1
        self.assertRefused(document, "names a window for the whole source")
        document = region_document(self.SOURCE)
        document["authorization"] = region_document(self.SOURCE, self.WINDOW)["authorization"]
        self.assertRefused(document, "names a window for the whole source")

    def test_who_named_the_window_must_be_complete(self):
        for kind, key, value, text in (
                ("chromium-video", "document_id", 0, "incomplete Chromium identity"),
                ("chromium-video", "video_id", 0, "incomplete Chromium identity"),
                ("chromium-video", "process_id", 0, "incomplete window identity"),
                ("chromium-video", "observer_generation", 0, "incomplete window identity"),
                ("chromium-video", "authority_kind", "desktop", "unknown authority kind"),
                ("foreground-client", "video_id", -9, "foreground authority carries DOM identity")):
            document = region_document(self.SOURCE, self.WINDOW, kind=kind)
            document["authorization"][key] = value
            with self.subTest(kind=kind, key=key):
                self.assertRefused(document, text)


class WindowDocumentTests(unittest.TestCase):
    def setUp(self):
        self.document = window_document((320, 180, 3520, 1980), (3840, 2160))

    def assertRefused(self, text, **expected):
        with self.assertRaisesRegex(ValueError, text):
            regions.validate_window_region_document(self.document, **expected)

    def test_a_window_belongs_to_its_frame_and_source(self):
        found = regions.validate_window_region_document(
            self.document, matched_frame_id=FRAME, source_width=3840, source_height=2160)
        self.assertEqual((found["left"], found["top"], found["right"], found["bottom"]), (320, 180, 3520, 1980))
        self.assertEqual((found["authority_kind"], found["hwnd"]), ("chromium-video", 0x1234))
        self.assertRefused("parent frame", matched_frame_id=40)
        self.assertRefused("source extent", source_width=1920, source_height=1080)
        self.document["coordinate_space"]["capture_rect_px"]["right"] = 3841
        self.assertRefused("out of bounds")

    def test_a_stale_or_half_known_window_is_refused(self):
        for section, key, value, text in (
                ("identity", "video_id", 0, "incomplete Chromium identity"),
                ("identity", "generation", 0, "incomplete identity"),
                ("freshness", "latest_observation_age_ms_at_capture", 1001, "stale"),
                ("freshness", "fresh", False, "stale"),
                ("freshness", "geometry_continuity_ms_at_capture", 999, "postdates"),
                ("freshness", "causal_geometry", False, "postdates")):
            self.setUp()
            self.document[section][key] = value
            with self.subTest(key=key):
                self.assertRefused(text)

    def test_unknown_words_and_claims_are_refused(self):
        for key, value, text in (
                ("normalized_rect", [0.0, 0.0, 1.0, 1.0], "unknown layout"),
                ("schema", schema.WINDOW_REGION_SCHEMA - 1, "unknown serialization schema"),
                ("capture", "another frame", "unknown capture semantics"),
                ("role", "renderer authority", "claims unknown authority"),
                ("authority_kind", "desktop", "unknown authority kind"),
                ("freshness", {"fresh": True, "causal_geometry": True}, "unknown freshness layout")):
            self.setUp()
            self.document[key] = value
            with self.subTest(key=key):
                self.assertRefused(text)

    def test_the_program_in_front_has_no_document_and_no_video(self):
        self.document = window_document((320, 180, 3520, 1980), (3840, 2160), kind="foreground-client")
        found = regions.validate_window_region_document(self.document)
        self.assertEqual((found["document_id"], found["video_id"]), (0, 0))
        self.document["identity"]["document_id"] = -7
        self.assertRefused("foreground authority carries DOM identity")


class StateTests(unittest.TestCase):
    def assertRefused(self, document, text):
        with self.assertRaisesRegex(ValueError, text):
            states.validate_v2_state_document(document)

    def test_the_record_gives_the_setting_and_the_depths_time(self):
        state = states.validate_v2_state_document(state_document(clock=(3 << 32) + 7, setting=(4.5, 3.0)))
        self.assertEqual((state["setting"], state["observation_timestamp_us"]), ((4.5, 3.0), (3 << 32) + 7))

    def test_it_is_the_current_contracts(self):
        valid = state_document()
        for key in valid["coordinate_contract"]:
            changed = copy.deepcopy(valid)
            changed["coordinate_contract"][key] = 13
            with self.subTest(key=key):
                self.assertRefused(changed, "does not bind the current")
        for key, value, text in (("schema", 21, "unknown serialization schema"),
                                 ("source", "other", "unknown capture semantics"),
                                 ("capture", "other", "unknown capture semantics"), ("more", 1, "unknown layout")):
            with self.subTest(key=key):
                self.assertRefused({**valid, key: value}, text)

    def test_every_word_has_its_type(self):
        for field in coordinate.load_contract()["v2_state"]["fields"]:
            name = field["name"]
            for value in ((1.5, -1, True) if field["type"] == "uint32" else (0.1, float("inf"), "1", False)):
                changed = state_document()
                changed["named_values"][name] = value
                with self.subTest(name=name, value=value):
                    self.assertRefused(changed, f"v2_state.json {name} must be a")
            changed = state_document()
            del changed["named_values"][name]
            with self.subTest(missing=name):
                self.assertRefused(changed, "does not hold the contract's state words")

    def test_it_is_the_record_of_a_usable_depth(self):
        for changes in ({"tag": 1}, {"authorised": 0}, {"clock_low": 0}, {"scale": 0.0}, {"scale": -1.0}):
            changed = state_document()
            changed["named_values"].update(changes)
            with self.subTest(changes=changes):
                self.assertRefused(changed, "not the record of a usable depth")
        self.assertRefused(state_document(setting=(10.0, 2.5)), "outside the range of the depth setting")


class TextTests(ReaderTestCase):
    def test_the_mask_networks_text_covers_the_whole_picture(self):
        manifest = self.whole.copy().add_text().manifest
        reader.validate_v2_dump_manifest_document(manifest)
        self.assertEqual(manifest["subtitle_conditioning"]["mask_rows"], {"top": 0, "count": 448, "given": False})
        self.assertEqual(manifest["artifacts"]["text_identity.u32"]["byte_count"], 128)
        self.assertEqual(manifest["artifacts"]["text_band.rgba16f"]["byte_count"], 448 * 448 * 8)
        self.assertEqual(manifest["artifacts"]["render_source.bin"]["byte_count"], 448 * 448 * 4)

    def test_a_given_mask_covers_its_own_rows(self):
        valid = self.whole.copy().add_text(given_rows=(300, 96)).manifest
        reader.validate_v2_dump_manifest_document(valid)
        self.assertEqual(valid["dimensions"]["text_band"]["height"], 96)

        def rows(**values):
            return lambda changed: changed["subtitle_conditioning"]["mask_rows"].update(values)

        def whole_band(changed):
            changed["dimensions"]["text_band"]["height"] = 448
            changed["artifacts"]["text_band.rgba16f"]["byte_count"] = 448 * 448 * 8

        for name, mutate, text in (
                ("the band of the whole picture", whole_band, "invalid entry for text_band"),
                ("another height of the band", lambda changed: changed["dimensions"]["text_band"].update(height=448),
                 "dimensions disagree"),
                ("below the picture", rows(top=448 - 95), "inside the analysed picture"),
                ("no rows", rows(count=0), "inside the analysed picture"),
                ("above the picture", rows(top=-1), "inside the analysed picture"),
                ("not given", rows(given=False), "whole picture"),
                ("given is a number", rows(given=1), "which rows its mask covers"),
                ("rows are no integers", rows(count=96.0), "which rows its mask covers"),
                ("another key", rows(more=96), "which rows its mask covers"),
                ("nothing", lambda changed: changed["subtitle_conditioning"].update(mask_rows=None),
                 "which rows its mask covers"),
                ("the network's mask", lambda changed: changed["subtitle_conditioning"].update(
                    mask=texts._subtitle_mask_contract((512, 512))), "unknown given-mask provenance")):
            changed = copy.deepcopy(valid)
            mutate(changed)
            with self.subTest(name=name):
                self.assertManifestFails(changed, text)
        # A picture too large for a band is never given a mask.
        self.assertEqual(texts._validate_subtitle_mask_rows({"top": 0, "count": 16, "given": True}, 5120, 1080),
                         (0, 16))
        with self.assertRaisesRegex(ValueError, "too large to have a band"):
            texts._validate_subtitle_mask_rows({"top": 0, "count": 16, "given": True}, 5121, 1080)

    def test_one_change_in_the_text_section_is_refused(self):
        valid = self.whole.copy().add_text().manifest
        subtitle = "subtitle_conditioning"
        for path, value, text in (
                ((subtitle, "mode"), "text-groups-v1", "unsupported subtitle-protection authority"),
                ((subtitle, "protection"), "the rectangles of the lines found", "what it protects"),
                ((subtitle, "more"), True, "invalid subtitle-protection contract"),
                ((subtitle, "mask_rows", "top"), 1, "whole picture"),
                ((subtitle, "mask", "model", "artifact_onnx_sha256"), "0" * 64, "mask-network provenance"),
                ((subtitle, "mask", "model", "input", "shape"), [1, 3, 13, 13], "mask-network provenance"),
                ((subtitle, "mask", "matte", "artifact"), "other.u32", "mask-network provenance"),
                ((subtitle, "mask", "shader_contract", "source_specs"), [], "mask-network provenance"),
                ((subtitle, "artifacts", "identity"), "other.u32", "artifact roles"),
                (("artifacts", "text_identity.u32", "stage"), "diagnostic only", "invalid entry for text_identity"),
                (("artifacts", "text_identity.u32", "byte_count"), 164, "invalid entry for text_identity"),
                (("artifacts", "text_band.rgba16f", "byte_count"), 448 * 448 * 4, "invalid entry for text_band"),
                (("artifacts", "render_source.bin", "byte_count"), 1, "invalid entry for render_source"),
                (("dimensions", "text_band", "height"), 319, "dimensions disagree"),
                (("dimensions", "text_identity", "word_count"), 31, "dimensions disagree"),
                (("dimensions", "render_source", "width"), 1, "rendered source dimensions")):
            changed = copy.deepcopy(valid)
            where = changed
            for key in path[:-1]:
                where = where[key]
            where[path[-1]] = value
            with self.subTest(path=path):
                self.assertManifestFails(changed, text)
        # A shape of the network that the host does not take for a square picture.
        changed = copy.deepcopy(valid)
        widest = max(coordinate.TEXT_MASK.picture_shapes, key=lambda shape: shape[0] / shape[1])
        changed[subtitle]["mask"] = texts._subtitle_mask_contract(widest)
        self.assertManifestFails(changed, "shape does not fit analysis_source")

    def test_a_picture_that_was_not_looked_at_has_no_text_files(self):
        for key, value in (("protection", "none"), ("mask", {}),
                           ("mask_rows", {"top": 0, "count": 448, "given": False}),
                           ("artifacts", {"identity": "text_identity.u32"})):
            changed = copy.deepcopy(self.whole.manifest)
            changed["subtitle_conditioning"][key] = value
            with self.subTest(key=key):
                self.assertManifestFails(changed, "not canonical")
        active = self.whole.copy().add_text().manifest
        for name in ("text_identity.u32", "text_band.rgba16f", "render_source.bin"):
            changed = copy.deepcopy(self.whole.manifest)
            changed["artifacts"][name] = active["artifacts"][name]
            with self.subTest(name=name):
                self.assertManifestFails(changed, "lists an unknown file")

    def test_the_band_is_as_large_as_the_masks_rows(self):
        layouts = texts._subtitle_artifact_layouts(1920, 1080)
        self.assertEqual((layouts["identity"][1], layouts["band"][0]["height"]), (128, 1080))
        self.assertEqual(texts._subtitle_artifact_layouts(1280, 200)["band"][0]["height"], 200)
        self.assertEqual(texts._subtitle_artifact_layouts(1080, 1920)["band"][0]["height"], 1920)
        given = texts._subtitle_artifact_layouts(1920, 1080, (640, 96))["band"]
        self.assertEqual((given[0]["width"], given[0]["height"], given[1]), (1920, 96, 1920 * 96 * 8))
        with self.assertRaisesRegex(ValueError, "inside the analysed picture"):
            texts._subtitle_artifact_layouts(1920, 1080, (1000, 96))
        too_large = texts._subtitle_artifact_layouts(5121, 1080)["band"]
        self.assertEqual((too_large[0]["width"], too_large[0]["height"], too_large[1]), (1, 1, 8))
        for extent in ((0, 1080), (1920, 0), (1920.0, 1080), (True, 1080), (None, None)):
            with self.subTest(extent=extent), self.assertRaisesRegex(ValueError, "source extent"):
                texts._subtitle_artifact_layouts(*extent)

    @staticmethod
    def check_identity(words, **changes):
        context = {
            "evidence_frame_id": FRAME, "analysis_generation": 17, "source_width": 1920, "source_height": 1080,
            "field_width": 1540, "field_height": 868, "tensor_content": (0, 0, 1540, 868),
            "observation_timestamp_us": TIME, **changes}
        return texts.validate_subtitle_identity_words(packed_words(words), **context)

    def test_the_identity_names_the_observation_word_for_word(self):
        good = identity_words(generation=17)
        identity = self.check_identity(good)
        self.assertTrue(identity["mask_current"])
        self.assertEqual((identity["band_top"], identity["band_height"], identity["words"]), (0, 1080, tuple(good)))
        for index in range(32):
            if index in (24, 25, 26):
                continue  # Compared with the package's own time and depth when it is read.
            changed = good.copy()
            changed[index] ^= 1
            with self.subTest(word=index), self.assertRaisesRegex(ValueError, "SCT6 identity"):
                self.check_identity(changed)
        for bad in (good[:-1], [*good, 0]):
            with self.subTest(length=len(bad)), self.assertRaises(ValueError):
                self.check_identity(bad)
        for key, value in (("evidence_frame_id", 40), ("analysis_generation", 18), ("source_width", 1921),
                           ("observation_timestamp_us", TIME + 1), ("source_height", 1081), ("field_width", 1541),
                           ("tensor_content", (1, 0, 1540, 868))):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "SCT6 identity"):
                self.check_identity(good, **{key: value})
        for key in ("evidence_frame_id", "observation_timestamp_us"):
            with self.subTest(zero=key), self.assertRaisesRegex(ValueError, "no frame, source time"):
                self.check_identity(good, **{key: 0})

    def test_the_identity_of_a_given_mask_names_the_given_rows(self):
        given = identity_words(generation=17, given_rows=(640, 96), given_text=True)
        identity = self.check_identity(given, given_rows=(640, 96))
        self.assertEqual((identity["band_top"], identity["band_height"]), (640, 96))
        for rows in (None, (640, 112)):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, "SCT6 identity"):
                self.check_identity(given, given_rows=rows)
        with self.assertRaisesRegex(ValueError, "SCT6 identity"):
            self.check_identity(identity_words(generation=17), given_rows=(640, 96))
        with self.assertRaisesRegex(ValueError, "inside the analysed picture"):
            self.check_identity(given, given_rows=(1000, 96))
        # Only a given mask can say that it has text.
        with self.assertRaisesRegex(ValueError, "SCT6 identity"):
            self.check_identity(identity_words(generation=17, given_text=True))

    def test_a_mask_can_be_missing_but_not_half_there(self):
        absent = identity_words(generation=17, current=False)
        self.assertFalse(self.check_identity(absent)["mask_current"])
        for first, repeated in ((1, 0), (0, 1), (2, 2)):
            changed = absent.copy()
            changed[2], changed[23] = first, repeated
            with self.subTest(words=(first, repeated)), self.assertRaisesRegex(ValueError, "SCT6 identity"):
                self.check_identity(changed)
        large = identity_words(generation=17, source=(5121, 1080), current=False)
        self.check_identity(large, source_width=5121)
        with self.assertRaisesRegex(ValueError, "too large"):
            self.check_identity(identity_words(generation=17, source=(5121, 1080)), source_width=5121)


class GpuTraceTests(unittest.TestCase):
    def setUp(self):
        self.region = regions.validate_depth_input_region_document(region_document((1920, 1080)))
        self.tag = traces._gpu_trace_domain_tag(self.region, "srgb", 1540, 868)
        self.words = trace_words(self.region, self.tag)

    def decode(self, **expected):
        return traces.validate_gpu_trace_ring(packed_words(self.words), **{
            "matched_frame_id": FRAME, "analysis_generation": 0, "source_width": 1920, "source_height": 1080,
            "field_width": 1540, "field_height": 868, "expected_domain_tag": self.tag, "input_domain_reset": False,
            **expected})

    def assertRefused(self, text, **expected):
        with self.assertRaisesRegex(ValueError, text):
            self.decode(**expected)

    def set_record(self, name, value, *, base=FIRST_RECORD):
        self.words[base + RECORD[name]] = value

    def test_the_contract_document_is_the_current_one(self):
        contract = trace_contract_document()
        self.assertEqual(traces.validate_gpu_trace_contract_document(contract), {
            "schema": 8, "capacity": 300, "record_words": 122,
            "source_closure_sha256": schema.GPU_TRACE_SOURCE_CLOSURE_SHA256})
        self.assertEqual((schema.GPU_TRACE_RING_SCHEMA, schema.GPU_TRACE_DECODED_SCHEMA), (6, 10))
        self.assertEqual((RECORD["identity_begin"], RECORD["observation_timestamp_low"],
                          RECORD["observation_timestamp_high"]), (88, 120, 121))
        # The number 5 stays out of use, and the others keep theirs.
        self.assertEqual(contract["enums"]["subtitle_disposition"],
                         {"suppressed": 0, "optional_text_mask": 1, "abstention": 2, "invalid": 6})
        self.assertEqual(contract["enums"]["retired_subtitle_disposition_values"], [5])
        contract["enums"]["subtitle_disposition"]["held_with_depth"] = 5
        with self.assertRaisesRegex(ValueError, "stale enums"):
            traces.validate_gpu_trace_contract_document(contract)
        for number in (7, 9):
            with self.subTest(schema=number), self.assertRaisesRegex(ValueError, "unknown layout"):
                traces.validate_gpu_trace_contract_document({**trace_contract_document(), "schema": number})

    def test_a_ring_that_went_round_is_read_in_the_order_of_time(self):
        self.words = trace_words(self.region, self.tag, sequence=501)
        add_earlier_record(self.words)
        for name, value in (("expected_work", 0), ("subtitle_disposition", 0), ("host_subtitle_outcome", 0),
                            ("flags", schema.GPU_TRACE_FLAG_INPUT_DOMAIN_RESET |
                             schema.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED)):
            self.set_record(name, value, base=LAST_RECORD)
        transaction = LAST_RECORD + RECORD["transaction_begin"]
        self.words[transaction + 13:transaction + 15] = [0, 0]
        # The words of a suppressed text identity mean nothing.
        identity = LAST_RECORD + RECORD["identity_begin"]
        self.words[identity:identity + 32] = [0xFFFFFFFF] * 32
        decoded = self.decode()
        self.assertEqual((decoded["record_count"], decoded["oldest_sequence"], decoded["next_sequence"],
                          decoded["matched_sequence"]), (2, 500, 502, 501))
        earlier, matched = decoded["decoded"]["records"]
        self.assertEqual((earlier["ring_slot"], matched["ring_slot"]), (299, 0))
        self.assertTrue(earlier["flags"]["subtitle_suppressed"])
        self.assertTrue(earlier["flags"]["input_domain_reset"])
        self.assertFalse(matched["flags"]["dump_forced_at_enqueue"])
        self.assertEqual(matched["depth_disposition"]["name"], "infer")
        self.assertEqual(matched["subtitle_disposition"]["name"], "abstention")

    def test_a_kept_depth_can_come_without_text_work(self):
        make_reuse(self.words, work=schema.GPU_TRACE_WORK_NONE, outcome=0)
        record = self.decode()["decoded"]["records"][0]
        self.assertEqual((record["depth_disposition"]["name"], record["subtitle_disposition"]["name"]),
                         ("reuse", "suppressed"))

    def test_a_kept_depth_has_its_own_look_at_the_text(self):
        for work, mask_ran, name in ((WORK_MASK, True, "optional-text-mask"), (WORK_MASK, False, "abstention"),
                                     (WORK_OBSERVATION, False, "abstention")):
            self.setUp()
            make_reuse(self.words, work=work, mask_ran=mask_ran)
            with self.subTest(work=work, mask_ran=mask_ran):
                record = self.decode()["decoded"]["records"][0]
                self.assertEqual((record["depth_disposition"]["name"], record["subtitle_disposition"]["name"]),
                                 ("reuse", name))
                self.assertTrue(record["flags"]["subtitle_branch_gated"])
                self.assertEqual(record["text_identity_words"][4], FRAME)
                self.assertEqual(record["text_identity_words"][24], record["observation_timestamp_us"])

    def test_text_that_was_held_from_an_earlier_frame_is_refused(self):
        for work in (WORK_MASK, WORK_OBSERVATION):
            self.setUp()
            make_reuse(self.words, work=work)
            identity = FIRST_RECORD + RECORD["identity_begin"]
            self.words[identity + 4] -= 1
            self.words[identity + 20] -= 1
            self.words[identity + 24] -= 1
            with self.subTest(work=work):
                self.set_record("subtitle_disposition", 5)
                self.assertRefused("retired held disposition")
                # The disposition that the receipt proves does not make another frame's text this one's.
                self.set_record("subtitle_disposition", 2)
                self.assertRefused("stale or unauthorized text observation")
                self.words[identity + 4] = FRAME
                self.assertRefused("stale or unauthorized text observation")

    def test_unknown_work_and_a_marker_without_its_work_are_refused(self):
        for work in (4, 8, 16):
            self.setUp()
            make_reuse(self.words, work=work)
            with self.subTest(work=work):
                self.assertRefused("depth disposition disagrees")
        self.setUp()
        make_reuse(self.words, work=WORK_OBSERVATION, mask_ran=True)
        self.assertRefused("depth disposition disagrees")

    def test_a_kept_depth_is_sorted_like_a_made_one(self):
        sort = traces._gpu_trace_subtitle_disposition
        gated, submitted = (schema.GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED,
                            schema.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED)
        for depth in (1, 2):
            with self.subTest(depth=depth):
                self.assertEqual(sort(WORK_MASK, 1, depth, True, True, gated), 1)
                self.assertEqual(sort(WORK_MASK, 1, depth, True, False, gated), 2)
                self.assertEqual(sort(WORK_OBSERVATION, 1, depth, True, False, gated), 2)
        # Only the GPU decides to keep depth: what the host published itself cannot be a kept one.
        for work in (WORK_MASK, WORK_OBSERVATION):
            with self.subTest(work=work):
                self.assertEqual(sort(work, 1, 1, True, False, submitted), 6)
        for arguments in itertools.product((0, 1, 2), (0, 1), (0, 1, 2), (False, True), (False, True), range(64)):
            self.assertNotEqual(sort(*arguments), 5, arguments)

    def test_times_are_not_zero_and_do_not_run_back(self):
        time = FIRST_RECORD + RECORD["observation_timestamp_low"]
        self.words[time] = 0
        self.assertRefused("observation timestamp")
        self.words = trace_words(self.region, self.tag, sequence=2)
        add_earlier_record(self.words, time=TIME + 1)
        self.assertRefused("observation timestamp")

    def test_a_forced_request_cannot_have_kept_its_depth(self):
        transaction = FIRST_RECORD + RECORD["transaction_begin"]
        self.words[transaction:transaction + 2] = [0, schema.GPU_TRACE_DECISION_COOKIE]
        self.set_record("depth_disposition", 0)
        record = self.decode()["decoded"]["records"][0]
        self.assertEqual((record["depth_disposition"]["name"], record["subtitle_disposition"]["name"]),
                         ("invalid", "abstention"))
        self.set_record("flags", 0)
        self.assertRefused("subtitle disposition disagrees")
        self.set_record("flags", schema.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED)
        self.set_record("subtitle_disposition", 6)
        self.assertRefused("subtitle disposition disagrees")

    def test_a_torn_ring_and_a_ring_of_another_package_are_refused(self):
        for name, index, value, text in (
                ("the ring's tag", 1, 0, "invalid committed header"),
                ("a slot beyond the ring", 6, schema.GPU_TRACE_CAPACITY, "impossible cursor state"),
                ("no record", 7, 0, "impossible cursor state"),
                ("a picture without a size", FIRST_RECORD + RECORD["source_width"], 0, "empty identity or dimensions"),
                ("the record's tag", FIRST_RECORD + RECORD["commit_tag"], 0, "invalid committed record"),
                ("a gap in the numbers", FIRST_RECORD + RECORD["sequence_low"], 9, "invalid committed record"),
                ("the receipt", FIRST_RECORD + RECORD["transaction_begin"] + 1, 0, "depth disposition disagrees"),
                ("the region", FIRST_RECORD + RECORD["domain_tag_low"], 9, "disagrees with the dump domain"),
                ("the reset", FIRST_RECORD + RECORD["flags"], 5, "disagrees with the dump domain")):
            self.setUp()
            self.words[index] = value
            with self.subTest(name=name):
                self.assertRefused(text)
        self.setUp()
        self.assertRefused("does not contain the dump's matched frame", matched_frame_id=FRAME + 1)
        with self.assertRaisesRegex(ValueError, "exactly 36616 uint32 words"):
            traces.validate_gpu_trace_ring(
                packed_words(self.words[:-1]), matched_frame_id=FRAME, analysis_generation=0, source_width=1920,
                source_height=1080, field_width=1540, field_height=868, expected_domain_tag=self.tag,
                input_domain_reset=False)

    def test_the_earlier_record_that_made_a_kept_depth_is_found(self):
        self.words = trace_words(self.region, self.tag, sequence=2)
        add_earlier_record(self.words)
        make_reuse(self.words, work=WORK_OBSERVATION)
        records = self.decode()["decoded"]["records"]
        self.assertEqual(traces.gpu_trace_depth_owner(records, records[1])["frame_id"], FRAME - 1)
        # A ring that no longer has it, and one of another region, prove nothing.
        self.assertIsNone(traces.gpu_trace_depth_owner(records[1:], records[1]))
        self.assertIsNone(traces.gpu_trace_depth_owner([{**records[0], "domain_tag": 1}, records[1]], records[1]))


class PackageTests(ReaderTestCase):
    """Whole packages, written to a folder and read."""

    def test_sound_packages_are_accepted(self):
        whole = self.whole.read()
        self.assertEqual((whole["width"], whole["height"]), (868, 868))
        self.assertEqual(whole["depth_input_region"]["mode"], "full-source")
        self.assertIsNone(whole["window_region"])
        self.assertEqual(whole["text"], {"mode": "none"})
        self.assertEqual(whole["gpu_trace"], {"available": False})
        # The eye is wider than the source, so 64 of its 512 columns show no picture.
        self.assertEqual(whole["warp_map"]["pixels"], 2 * 448 * 448)
        self.assertEqual(whole["warp_map"]["pixels_beyond_reach"], 0)
        self.assertLess(max(whole["warp_map"]["worst_across_px"], whole["warp_map"]["worst_down_px"]), 1e-3)

        window = self.window.read()
        self.assertEqual(window["depth_input_region"]["tensor_content_rect"], (0, 22, 868, 846))
        self.assertEqual(window["window_region"]["authority_kind"], "chromium-video")
        self.assertGreater(window["warp_map"]["pixels_beyond_reach"], 320 * 240)
        self.assertLess(window["warp_map"]["worst_beyond_reach_px"], 1e-3)

    def test_the_program_in_front_is_a_window_too(self):
        found = Package((640, 480), (320, 240), (100, 60, 300, 250), kind="foreground-client").read()
        self.assertEqual(found["window_region"]["authority_kind"], "foreground-client")
        self.assertEqual(found["depth_input_region"]["authorization"]["document_id"], 0)

    def test_every_file_is_read_and_compared_with_the_manifest(self):
        package = self.whole.copy().add_text()
        with tempfile.TemporaryDirectory() as temporary:
            root = package.write(Path(temporary))
            reader.verify_v2_dump_geometry(root)
            for name, payload in package.files.items():
                (root / name).unlink()
                with self.subTest(missing=name), self.assertRaisesRegex(ValueError, f"{re.escape(name)} is missing"):
                    reader.verify_v2_dump_geometry(root)
                entry = package.manifest["artifacts"][name]
                if "sha256" in entry:
                    (root / name).write_bytes(payload[:-1] + bytes([payload[-1] ^ 1]))
                    with self.subTest(changed=name), self.assertRaisesRegex(
                            ValueError, f"{re.escape(name)} content hash mismatch"):
                        reader.verify_v2_dump_geometry(root)
                if "byte_count" in entry:
                    (root / name).write_bytes(payload[:-1])
                    with self.subTest(cut=name), self.assertRaisesRegex(
                            ValueError, f"{re.escape(name)} does not have the size"):
                        reader.verify_v2_dump_geometry(root)
                (root / name).write_bytes(payload)
            (root / "dump_manifest.json").write_text("{", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "dump_manifest.json is malformed"):
                reader.verify_v2_dump_geometry(root)
            (root / "dump_manifest.json").unlink()
            with self.assertRaisesRegex(ValueError, "dump_manifest.json is missing"):
                reader.verify_v2_dump_geometry(root)

    def test_a_file_with_a_digest_can_still_have_the_wrong_size(self):
        for name, text in (("model_input.f32", "has .* numbers"), ("raw_depth.f32", "has .* numbers"),
                           ("base_parallax.f32", "has .* numbers"), ("eye_shifts.f32", "has .* numbers"),
                           ("shown_rows.f32", "has .* numbers"), ("warp_map.f32", "two numbers for each output pixel")):
            with self.subTest(name=name):
                self.assertPackageFails(self.whole.copy().put(name, self.whole.files[name][:-4]), text)

    def test_a_document_is_an_object(self):
        for payload, text in ((b"[]", "must contain a JSON object"), (b"{", "is malformed")):
            with self.subTest(payload=payload):
                self.assertPackageFails(self.whole.copy().put("v2_state.json", payload), f"v2_state.json {text}")

    def test_the_pictures_have_the_size_of_what_they_show(self):
        for name in ("source.png", "depth_input_source.png", "sbs.png", "warp_mask.png"):
            with self.subTest(name=name):
                self.assertPackageFails(self.whole.copy().put(name, png(16, 16)),
                                        f"{re.escape(name)} does not have the size")
                self.assertPackageFails(self.whole.copy().put(name, b"no picture"),
                                        f"{re.escape(name)} is not a picture")

    def test_the_state_is_the_one_that_the_manifest_names(self):
        for document in (state_document(clock=TIME - 1), state_document(setting=(4.0, 0.0)),
                         state_document(setting=(5.0, 0.5))):
            with self.subTest(values=document["named_values"]["in_front"]):
                self.assertPackageFails(self.whole.copy().put_json("v2_state.json", document),
                                        "another setting or time than the manifest")

    def test_the_networks_answer_is_described_by_the_manifest(self):
        raw = np.frombuffer(self.whole.files["raw_depth.f32"], dtype="<f4").copy()
        raw[0] = 1
        self.assertPackageFails(self.whole.copy().put("raw_depth.f32", raw.tobytes()), "does not describe raw_depth")
        # Some numbers may be missing, as long as the manifest says so.
        raw[:2] = np.nan, np.inf
        package = self.whole.copy().put("raw_depth.f32", raw.tobytes())
        package.manifest["raw_depth_statistics"].update(
            finite_count=raw.size - 2, finite_fraction=(raw.size - 2) / raw.size, minimum=float(raw[2]))
        package.read()
        self.assertPackageFails(self.whole.copy().put("raw_depth.f32", np.full(raw.size, np.nan, "<f4").tobytes()),
                                "has no finite number")

    def test_the_region_is_the_one_of_the_manifest(self):
        document = self.whole.document("depth_input_region.json")
        document["matched_frame_id"] = FRAME + 1
        self.assertPackageFails(self.whole.copy().put_json("depth_input_region.json", document), "parent frame")
        # Another window of the same shape in the same place of the list is still another window.
        moved = region_document((640, 480), (101, 60, 301, 250))
        self.assertPackageFails(self.window.copy().put_json("depth_input_region.json", moved),
                                "rectangle disagrees with window provenance")
        package = self.window.copy()
        package.manifest["dimensions"]["analysis_source"]["width"] += 1
        self.assertPackageFails(package, "depth_input_region.json disagrees with the manifest")

    def test_the_window_is_the_one_that_was_observed(self):
        document = self.window.document("window_region.json")
        changed = copy.deepcopy(document)
        changed["identity"]["generation"] += 1
        self.assertPackageFails(self.window.copy().put_json("window_region.json", changed),
                                "authorization disagrees with window provenance")
        changed = copy.deepcopy(document)
        changed["coordinate_space"]["capture_rect_px"]["right"] -= 1
        self.assertPackageFails(self.window.copy().put_json("window_region.json", changed),
                                "rectangle disagrees with window provenance")

    def test_with_the_whole_source_a_window_is_only_told(self):
        def package(document, observer="desktop-or-unsupported-client", mapping="ok"):
            changed = self.whole.copy()
            changed.manifest["artifacts"]["window_region.json"] = file_entry(
                "matched-frame window region provenance", required=False, hashed=False)
            changed.manifest["window_region"].update(
                available=True, artifact="window_region.json", observer_status=observer, mapping_status=mapping)
            return changed.put_json("window_region.json", document)

        found = package(window_document((10, 20, 200, 100), (448, 448)), mapping="outside-capture-monitor").read()
        self.assertEqual(found["depth_input_region"]["mode"], "full-source")
        self.assertEqual(found["window_region"]["right"], 200)
        self.assertPackageFails(package(window_document((10, 20, 200, 100), (640, 480))), "source extent")
        # A film on the whole screen is a Chromium video of the source's size.
        full = window_document((0, 0, 448, 448), (448, 448))
        self.assertEqual(package(full, "ok-fullscreen").read()["window_region"]["right"], 448)
        for document in (window_document((0, 0, 448, 448), (448, 448), kind="foreground-client"),
                         window_document((0, 0, 448, 440), (448, 448))):
            with self.subTest(kind=document["authority_kind"]):
                self.assertPackageFails(package(document, "ok-fullscreen"), "ok-fullscreen names something else")

    def test_a_window_file_that_is_not_listed_counts_for_nothing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = self.whole.write(Path(temporary))
            (root / "window_region.json").write_text("{", encoding="utf-8")
            self.assertIsNone(reader.verify_v2_dump_geometry(root)["window_region"])

    def test_the_health_record_is_this_frames(self):
        def package(**changes):
            changed = self.whole.copy()
            changed.manifest["artifacts"]["adaptive_state.json"] = file_entry(
                "depth-health comparison state", required=False, hashed=False)
            return changed.put_json("adaptive_state.json", {
                "schema": adaptive_state_contract.TRACE_SCHEMA, "source": adaptive_state_contract.TRACE_SOURCE,
                "capture": adaptive_state_contract.TRACE_CAPTURE, "matched_frame_id": FRAME,
                "depth_model": changed.manifest["depth_model"],
                "named_values": dict.fromkeys(adaptive_state_contract.FIELD_NAMES, 0), **changes})

        package().read()
        for changes in ({"schema": 0}, {"matched_frame_id": 40}, {"depth_model": "other"}, {"named_values": {}}):
            with self.subTest(changes=changes):
                self.assertPackageFails(package(**changes), "adaptive_state.json is not this frame's record")

    def test_the_evidence_lists_the_files_that_the_manifest_lists(self):
        package = self.whole.copy().add_draw(actual_draw_M__u32=draw_entry(), letter_map__u32=b"abcd")
        self.assertEqual(package.read()["draw"], {"captured": True, "program": "ordinary-v2"})
        evidence = package.document("actual_draw_evidence.json")
        for changes, text in (({"artifacts": {}}, "lists other files than the manifest"),
                              ({"schema": 3}, "unknown layout"), ({"diagnostic_only": False}, "unknown layout"),
                              ({"unavailable_reason": "none"}, "unknown layout"), ({"more": 1}, "unknown layout")):
            with self.subTest(changes=changes):
                self.assertPackageFails(package.copy().put_json("actual_draw_evidence.json", {**evidence, **changes}),
                                        text)
        # What was drawn is evidence. It is told, not judged.
        other = {**evidence, "program": "other-observed-draw", "focus": {"requested": True}}
        self.assertEqual(package.copy().put_json("actual_draw_evidence.json", other).read()["draw"]["program"],
                         "other-observed-draw")

    def test_optional_b2_observation_follows_the_region_schema(self):
        fit = self.whole.manifest["dimensions"]["content_fit"]
        constants = struct.pack("<8f4I", fit["scale_x"], fit["scale_y"], 0., 0., 0., 0., 1., 1., 0, 0, 0, 0)
        current = self.whole.copy()
        current.add_draw(actual_geometry_constants__u32=constants + bytes(16)).read()
        self.assertPackageFails(current.add_draw(actual_geometry_constants__u32=constants), "actual_geometry_constants")
        legacy = self.whole.copy()
        region = legacy.document("depth_input_region.json")
        region["schema"] = 5
        region["renderer"]["inverse_iterations"] = 13
        legacy.put_json("depth_input_region.json", region)
        legacy.copy().add_draw(actual_geometry_constants__u32=constants).read()
        legacy.add_draw(actual_geometry_constants__u32=draw_entry()).read()

    def test_soft_edges_report_observed_binding_and_verified_white(self):
        package = self.whole.copy().add_draw(actual_draw_M__u32=draw_entry())
        name = "actual_draw_evidence.json"
        evidence = {**package.document(name), "schema": 5}
        edges = dict(t12_bound=True, width=640, height=384, mip_levels=10, white_nits=248.0)
        def read(value):
            return package.copy().put_json(name, {**evidence, "soft_edges": value})
        self.assertEqual(read(edges).read()["draw"]["soft_edges"], edges)
        empty = dict(t12_bound=False, width=0, height=0, mip_levels=0, white_nits=None)
        self.assertEqual(read(empty).read()["draw"]["soft_edges"], empty)
        for changes in ({"t12_bound": False}, {"width": 0}, {"white_nits": -1}, {"mip_levels": True}):
            self.assertPackageFails(read({**edges, **changes}), "soft_edges")


class FieldTests(ReaderTestCase):
    def changed(self, package, name, change):
        """The package with one changed field. ``change`` gets the field's own numbers."""
        values = package.fields[name].copy()
        change(values)
        return package.copy().put(name, values.astype("<f4").tobytes())

    def test_every_rule_of_the_fields_is_checked(self):
        across, seen, covered = 1 / 868, LIMITS.seen_slope, LIMITS.covered_slope

        def set_at(index, value):
            return lambda values: values.__setitem__(index, value)

        def step(eye, amount):
            # A step between columns 400 and 401 that is one cell high, so nothing else breaks.
            def change(values):
                values[eye, 300, 401:] = values[eye, 300, 400] + amount * across
                values[eye, 300, :401] = values[eye, 300, 400]
            return change

        for name, change, text in (
                ("base_parallax.f32", set_at((5, 5), np.nan), "base_parallax.f32 contains non-finite values"),
                ("eye_shifts.f32", set_at((1, 5, 5), np.inf), "eye_shifts.f32 contains non-finite values"),
                ("shown_rows.f32", set_at((5, 5), np.nan), "shown_rows.f32 contains non-finite values"),
                ("base_parallax.f32", set_at((5, 5), .1801), "base_parallax.f32 has a shift beyond the limit"),
                ("eye_shifts.f32", set_at((0, 5, 5), -.1801), "eye_shifts.f32 has a shift beyond the limit"),
                ("eye_shifts.f32", step(0, seen * 1.01), "changes too fast along a row"),
                ("eye_shifts.f32", step(0, -covered * 1.01), "changes too fast along a row"),
                ("eye_shifts.f32", step(1, covered * 1.01), "changes too fast along a row"),
                ("eye_shifts.f32", step(1, -seen * 1.01), "changes too fast along a row"),
                ("shown_rows.f32", set_at((0, 5), -2 / 868), "shown_rows.f32 leaves the picture"),
                ("shown_rows.f32", set_at((216, 5), 2 / 868), "shown_rows.f32 leaves the picture"),
                ("shown_rows.f32", set_at((100, 5), -5 / 868), "shows a row above the one before it")):
            with self.subTest(name=name, text=text):
                self.assertPackageFails(self.changed(self.whole, name, change), text)

    def test_a_step_as_large_as_allowed_is_accepted(self):
        across = 1 / 868
        for eye, amount in ((0, LIMITS.seen_slope), (0, -LIMITS.covered_slope), (1, LIMITS.covered_slope),
                            (1, -LIMITS.seen_slope)):
            values = self.whole.fields["eye_shifts.f32"].copy()
            values[eye, 300, 401:] = values[eye, 300, 400] + amount * across
            values[eye, 300, :401] = values[eye, 300, 400]
            with self.subTest(eye=eye, amount=amount):
                fields.validate_depth_fields(
                    self.whole.fields["base_parallax.f32"], values, self.whole.fields["shown_rows.f32"],
                    self.whole.content)

    def test_the_padding_repeats_the_pictures_edge(self):
        for name, index in (("base_parallax.f32", (0, 5)), ("base_parallax.f32", (867, 5)),
                            ("eye_shifts.f32", (1, 21, 5))):
            with self.subTest(name=name, index=index):
                self.assertPackageFails(self.changed(self.window, name, lambda values: values.__setitem__(index, 0)),
                                        "does not repeat the picture's edge in its padding")

    def test_fields_have_the_sizes_that_belong_together(self):
        base, eyes, rows = self.whole.fields.values()
        for arguments in ((base[:-1], eyes, rows), (base, eyes[0], rows), (base, eyes, rows[:-1])):
            with self.subTest(shapes=[value.shape for value in arguments]), self.assertRaisesRegex(
                    ValueError, "sizes that belong together"):
                fields.validate_depth_fields(*arguments, self.whole.content)


class MapTests(ReaderTestCase):
    def changed(self, package, change=lambda places: None, paint=lambda mask: None):
        places, mask = package.places.copy(), package.mask.copy()
        change(places)
        paint(mask)
        return package.copy().put("warp_map.f32", places.tobytes()).put("warp_mask.png", picture_png(mask))

    def test_video_exterior_is_stationary_except_where_a_projected_point_reaches_it(self):
        # A uniform four-pixel displacement makes the bounded lookup analytic.
        size = (64, 32)
        eyes = np.full((2, 32, 64), 4 / 64, "<f4")
        rows = np.zeros((8, 16), "<f4")
        shape = warp_map_shape(size, size)
        region = {"tensor_content_rect": (0, 0, *size), "inference_rect": (0, 0, *size),
                  "outside": None, "video_picture_rect": (8, 2, 56, 30)}
        places = np.empty((32, 2, 64, 2), "<f4")
        places[..., 1] = ((np.arange(32) + .5) / 32)[:, None, None]
        x = np.arange(64) + .5
        places[..., 0] = x / 64
        mask = np.zeros((32, 128, 3), dtype=np.uint8)
        for e in range(2):
            room = x - 8 if e == 0 else 56 - x
            # For room below 12 the full four-pixel motion is reduced.
            delta = np.where(room < 12, room * (24 - room) / 36, 4.)
            bounded = np.clip(x + (2 * e - 1) * delta, 8.5, 55.5)
            places[2:30, e, 8:56, 0] = bounded[8:56] / 64
            strip = slice(56, 60) if e == 0 else slice(4, 8)
            places[2:30, e, strip, 0] = (x[strip] + (2 * e - 1) * 4) / 64
            mask.reshape(32, 2, 64, 3)[2:30, e, strip, 2] = 255

        def check():
            return fields.verify_warp_map(places.tobytes(), picture_png(mask), shape, region, eyes, rows)

        self.assertLess(check()["worst_across_px"], .001)
        for j, value in ((8, 7.5), (13, 9.5), (27, 23.55), (57, 57.5), (58, 54.55), (62, 62.51)):
            saved = places[12, 0, j, 0]
            places[12, 0, j, 0] = value / 64
            with self.subTest(j=j), self.assertRaisesRegex(ValueError, "warp_map"):
                check()
            places[12, 0, j, 0] = saved
        for index in ((12, 10, 2), (12, 60, 2), (12, 60, 1)):
            mask[index] = 42
            with self.subTest(index=index), self.assertRaisesRegex(ValueError, "warp_mask|warp_map"):
                check()
            mask[index] = 0
        # Even a self-consistent stationary map cannot erase a covered pixel.
        places[12, 0, 57, 0] = 57.5 / 64
        mask[12, 57, 2] = 0
        with self.assertRaisesRegex(ValueError, "warp_mask.png video coverage"):
            check()
        # A schema-5 draw could have attenuated or suppressed the same area.
        region["legacy_video_projection"] = True
        check()

    def test_video_area_and_dominant_map_use_different_samples(self):
        # At a cropped edge a quarter-pixel shift dies away between the
        # two cell centres. Just one rotated tap lands on the edge, giving
        # 1/2 of 1/4 of a pixel (blue 32). The centre is outside the video.
        content, box = (0, 0, 64, 32), (16, 8, 80, 40)
        region = {"tensor_content_rect": content, "inference_rect": box,
                  "outside": regions._page_around_window(content), "video_picture_rect": box}
        shape = warp_map_shape((96, 48), (96, 48))
        eyes = np.full((2, 32, 64), .25 / 64, "<f4")
        rows = np.zeros((8, 16), "<f4")
        mask = np.zeros((48, 2, 96, 3), dtype=np.uint8)
        places = np.empty((48, 2, 96, 2), "<f4")
        x = np.arange(96) + .5
        places[..., 0] = x / 96
        places[..., 1] = ((np.arange(48) + .5) / 48)[:, None, None]
        for eye, column in enumerate((80, 15)):
            mask[8:40, eye, column, 2] = 32
            places[8:40, eye, 16:80, 0] = np.clip(x[16:80] + (2 * eye - 1) * .25, 16.5, 79.5) / 96

        def check():
            return fields.verify_warp_map(
                places.tobytes(), picture_png(mask.reshape(48, 192, 3)), shape, region, eyes, rows)

        check()
        for blue in (0, 31, 64, 255):
            mask[16, 0, 80, 2] = blue
            with self.subTest(blue=blue), self.assertRaisesRegex(ValueError, "video coverage"):
                check()
        mask[16, 0, 80, 2] = 32
        places[16, 0, 80, 0] = 79.5 / 96
        with self.assertRaisesRegex(ValueError, "moves the zero-disparity"):
            check()

        # With a full analysis and a half-pixel shift, exactly two taps
        # project. Either adjacent UNORM code and centre branch can occur.
        region.update(inference_rect=(0, 0, 96, 48), outside=None)
        eyes.fill(.5 / 96)
        for eye, column in enumerate((80, 15)):
            mask[8:40, eye, column, 2] = 127 + eye
            places[8:40, eye, 16:80, 0] = np.clip(x[16:80] + (2 * eye - 1) * .5, 16.5, 79.5) / 96
        for blue, origin in itertools.product((127, 128), (79.5, 80.5)):
            mask[16, 0, 80, 2] = blue
            places[16, 0, 80, 0] = origin / 96
            with self.subTest(blue=blue, origin=origin):
                check()
        places[16, 0, 80, 0] = 78.5 / 96
        with self.assertRaisesRegex(ValueError, "warp_map"):
            check()
        # The same code 128 cannot justify the stationary map when the
        # measured area lies entirely above half, even after rounding.
        eyes[0].fill(.501 / 96)
        places[8:40, 0, 80, 0] = 79.5 / 96
        mask[8:40, 0, 80, 2] = 128
        check()
        places[16, 0, 80, 0] = 80.5 / 96
        with self.assertRaisesRegex(ValueError, "warp_map"):
            check()

        # The old derivative-based diagnostics could lose the tap footprint
        # in a quad crossing an odd boundary. The current format must reject it.
        region["video_picture_rect"] = (16, 8, 81, 40)
        places[8:40, 0, 80, 0] = 80 / 96
        places[8:40, 0, 81, 0] = 80.5 / 96
        places[8:40, 1, 79:81, 0] = np.array([80, 80.5]) / 96
        mask[8:40, 0, 80, 2] = 0
        mask[8:40, 0, 81, 2] = 255
        with self.assertRaisesRegex(ValueError, "video coverage"):
            check()
        region["legacy_video_projection"] = True
        check()

    def test_cropped_video_lift_follows_the_visible_column_even_at_an_edge(self):
        # The player fills its analysis area. Horizontal shifts continue into
        # the page with the ordinary loss, while lift grows across the player.
        shape = warp_map_shape((96, 48), (96, 48))
        content, box = (0, 0, 64, 32), (16, 8, 80, 40)
        page = regions._page_around_window(content)
        region = {"tensor_content_rect": content, "inference_rect": box,
                  "outside": page, "video_picture_rect": box}
        eyes = np.full((2, 32, 64), 8 / 64, "<f4")
        rows = np.tile((3 + np.arange(16) / 8) / 32, (8, 1)).astype("<f4")
        mask = np.zeros((48, 2, 96, 3), dtype=np.uint8)
        places = np.empty((48, 2, 96, 2), "<f4")
        places[..., 0] = (np.arange(96) + .5) / 96
        places[..., 1] = ((np.arange(48) + .5) / 48)[:, None, None]
        src = np.arange(4, 92) + .5
        lost = np.maximum(0, np.maximum(16 - src, src - 80)) * page["loss_per_rectangle_width"]
        x = np.arange(16, 80) + .5
        y = (np.arange(8, 40) + .5)[:, None]
        for eye, sign in enumerate((-1, 1)):
            raw = np.interp(x, src - sign * (8 - lost), src)
            room = x - 16 if eye == 0 else 80 - x
            step = np.minimum(room / 3, np.abs(raw - x))
            bounded = np.clip(x + sign * step * (2 - step / np.abs(raw - x)), 16.5, 79.5)
            lift = np.interp(bounded, 18 + 4 * np.arange(16), rows[0] * 32)
            step = np.minimum((40 - y) / 3, lift)
            places[8:40, eye, 16:80, 0] = bounded / 96
            places[8:40, eye, 16:80, 1] = np.minimum(y + step * (2 - step / lift), 39.5) / 48

            # The field is constant down each column, so a single forward
            # polyline gives the entire exterior, including its corners.
            across = np.arange(96) + .5
            down = (np.arange(48) + .5)[:, None]
            outside = (across < 16) | (across >= 80) | (down < 8) | (down >= 40)
            alpha = np.zeros_like(outside, dtype=float)
            for ox, oy in ((-.375, -.125), (.125, -.375), (.375, .125), (-.125, .375)):
                u = np.interp(across + ox, src - sign * (8 - lost), src)
                v = down + oy + np.interp(u, 18 + 4 * np.arange(16), rows[0] * 32)
                alpha += (np.clip(.5 + 4 * np.minimum(u - 16, 80 - u), 0, 1) *
                          np.clip(.5 + 4 * np.minimum(v - 8, 40 - v), 0, 1)) / 4
            mask[:, eye, :, 2] = np.rint(np.where(outside, 255 * alpha, 0))
            projected = outside & (alpha >= .5)
            u = np.interp(across, src - sign * (8 - lost), src)
            v = down + np.interp(u, 18 + 4 * np.arange(16), rows[0] * 32)
            places[:, eye, :, 0] = np.where(projected, np.clip(u, 16.5, 79.5) / 96, places[:, eye, :, 0])
            places[:, eye, :, 1] = np.where(projected, np.clip(v, 8.5, 39.5) / 48, places[:, eye, :, 1])

        def check():
            return fields.verify_warp_map(
                places.tobytes(), picture_png(mask.reshape(48, 192, 3)), shape, region, eyes, rows)

        self.assertLess(check()["worst_down_px"], .001)
        # Dropped lift in just one eye and a prematurely clipped vertical step.
        for y0, eye, x0, old_y in ((18, 0, 17, 18.5), (18, 1, 78, 18.5),
                                   (37, 0, 45, 37.5 + 2.5 * 5 / 9)):
            saved = places[y0, eye, x0, 1]
            places[y0, eye, x0, 1] = old_y / 48
            with self.subTest(y=y0, eye=eye, x=x0), self.assertRaisesRegex(ValueError, "warp_map"):
                check()
            places[y0, eye, x0, 1] = saved
        self.assertEqual(mask[18, 0, 87, 2], 223)
        # Saturating Y at the analysis edge used to leave half a tap or more here.
        for eye, column, blue in ((0, 81, 127), (1, 14, 127), (0, 87, 32), (1, 8, 32)):
            self.assertEqual(mask[39, eye, column, 2], 0)
            mask[39, eye, column, 2] = blue
            with self.subTest(eye=eye, x=column), self.assertRaisesRegex(ValueError, "video coverage"):
                check()
            mask[39, eye, column, 2] = 0

    def test_video_taper_on_a_nearly_hidden_segment_is_checked_in_output_space(self):
        size = 64, 8
        shape = warp_map_shape(size, size)
        region = {"tensor_content_rect": (0, 0, *size), "inference_rect": (0, 0, *size),
                  "outside": None, "video_picture_rect": (8, 0, 56, 8)}
        eyes = np.zeros((2, 8, 64), "<f4")
        rows = np.zeros((2, 16), "<f4")
        x = np.arange(64) + .5
        # Source 13.5..14.5 projects to just 17.5..17.5012 in the left eye.
        shift = np.maximum(0, np.minimum(.5 * (x - 5.5), 4 - .9988 * (x - 13.5)))
        eyes[0] = shift / 64
        places = np.empty((8, 2, 64, 2), "<f4")
        places[..., 0] = x / 64
        places[..., 1] = ((np.arange(8) + .5) / 8)[:, None, None]
        s = x - np.interp(x, x + shift, x)
        limited = np.minimum(s, (x - 8) / 3)
        step = limited * (2 - limited / np.where(s > 0, s, 1))
        places[:, 0, 8:56, 0] = np.clip(x - step, 8.5, 55.5)[8:56] / 64
        mask = png(128, 8)
        # A 0.00006 px output difference here can move the tapered lookup
        # by over 0.03 px. Crossing into the previous visible segment cannot.
        for origin, valid in ((13.55, True), (13.4, False)):
            places[3, 0, 17, 0] = (17.5 - 2 * 9.5 / 3 + 9.5**2 / (9 * (17.5 - origin))) / 64
            if valid:
                fields.verify_warp_map(places.tobytes(), mask, shape, region, eyes, rows)
            else:
                with self.assertRaisesRegex(ValueError, "warp_map"):
                    fields.verify_warp_map(places.tobytes(), mask, shape, region, eyes, rows)

    def test_video_lift_accepts_the_hardware_row_weight_on_a_steep_gradient(self):
        size = 64, 100
        shape = warp_map_shape(size, size)
        region = {"tensor_content_rect": (0, 0, 64, 8), "inference_rect": (0, 0, *size),
                  "outside": None, "video_picture_rect": (8, 0, 56, 100)}
        eyes = np.zeros((2, 8, 64), "<f4")
        rows = np.zeros((2, 16), "<f4")
        rows[1] = .18
        places = np.empty((100, 2, 64, 2), "<f4")
        places[..., 0] = (np.arange(64) + .5) / 64
        y = (np.arange(100) + .5)[:, None, None]
        places[..., 1] = y / 100
        weight = np.clip(y / 50 - .5, 0, 1)
        lift = 18 * np.rint(weight * 256) / 256
        self.assertGreater(np.abs(lift - 18 * weight).max(), fields.MAP_TOLERANCE_PX)
        places[:, :, 8:56, 1] = np.minimum(y + lift, 99.5) / 100
        mask = png(128, 100)
        fields.verify_warp_map(places.tobytes(), mask, shape, region, eyes, rows)
        places[32, 0, 24, 1] += .1 / 100
        with self.assertRaisesRegex(ValueError, "warp_map"):
            fields.verify_warp_map(places.tobytes(), mask, shape, region, eyes, rows)

    def test_the_map_follows_from_the_fields(self):
        def move(pixels, axis, where=(200, 0, 256)):
            return lambda places: places.__setitem__((*where, axis), places[(*where, axis)] + pixels / 448)

        self.changed(self.whole, move(.005, 0)).read()
        for name, change in (("across", move(.05, 0)), ("down", move(.05, 1)),
                             ("right eye", move(-.05, 0, (9, 1, 99)))):
            with self.subTest(name=name):
                self.assertPackageFails(self.changed(self.whole, change), "does not follow from the fields")
        # The map of the other eye, or of fields without their rows, is not this draw's.
        self.assertPackageFails(self.changed(self.whole, lambda places: places.__setitem__(
            slice(None), places[:, ::-1].copy())), "does not follow from the fields|places beside the picture")
        rows = np.zeros_like(self.whole.fields["shown_rows.f32"])
        self.assertPackageFails(self.whole.copy().put("shown_rows.f32", rows.tobytes()),
                                "does not follow from the fields")

    def test_even_a_large_step_between_rows_is_interpolated(self):
        # A jump of 12 cells puts the middle scanline exactly six cells in front in each eye.
        cells, source, eye = (160, 6), (1280, 720), (320, 45)
        eyes, rows = np.zeros((2, 6, 160), "<f4"), np.zeros((2, 40), "<f4")
        eyes[:, 3:] = 12 / 160
        for mode in ("whole", "window", "video"):
            area = (320, 80, 960, 640) if mode == "window" else (0, 0, *source)
            page = {"loss_per_rectangle_width": .5, "loss_per_rectangle_height": 3 * 6 / 160,
                    "in_place_from_loss": .1125} if mode == "window" else None
            region = {"tensor_content_rect": (0, 0, *cells), "inference_rect": area, "outside": page}
            places, mask = drawn_map(eyes, rows, (0, 0, *cells), source, eye, (1., 1.), area=area, page=page)
            if mode == "video":
                region["video_picture_rect"] = area
                places[..., 0] = np.clip(places[..., 0], .5 / source[0], 1 - .5 / source[0])
                mask[..., 0] = 0

            def check():
                return fields.verify_warp_map(
                    places.tobytes(), picture_png(mask), warp_map_shape(source, eye), region, eyes, rows)

            center = 160.5 / eye[0]
            cell = (area[2] - area[0]) / (cells[0] * source[0])
            with self.subTest(mode=mode):
                np.testing.assert_allclose(places[22, :, 160, 0], center + np.array([-6, 6]) * cell)
                self.assertLess(check()["worst_across_px"], .01)
            # Snapping to either endpoint used to be accepted at the midpoint.
            for snapped in (0, 12):
                places[22, :, 160, 0] = center + np.array([-1, 1]) * snapped * cell
                with self.subTest(mode=mode, snapped=snapped), self.assertRaisesRegex(
                        ValueError, "does not follow from the fields"):
                    check()

    def test_unequal_steps_share_linear_weights_and_keep_disparity_in_front(self):
        cells, source = (192, 16), (192, 32)
        eyes = np.full((2, 16, 192), .25 / 192, "<f4")
        eyes[0, 8:] = 8.25 / 192
        eyes[1, 8:] = -3.75 / 192
        rows = np.zeros((4, 48), "<f4")
        region = {"tensor_content_rect": (0, 0, *cells), "inference_rect": (0, 0, *source), "outside": None}
        places, mask = drawn_map(eyes, rows, (0, 0, *cells), source, source, (1., 1.))

        def check():
            return fields.verify_warp_map(
                places.tobytes(), picture_png(mask), warp_map_shape(source, source), region, eyes, rows)

        self.assertLess(check()["worst_across_px"], .01)
        # At 1/4 and 3/4 of the step both eyes have the same weight despite opposite changes in shift.
        origins = places[15:17, :, 96, 0] * 192
        np.testing.assert_allclose(origins, [[94.25, 95.75], [90.25, 93.75]], atol=1e-5)
        np.testing.assert_allclose(origins[:, 1] - origins[:, 0], [1.5, 3.5], atol=1e-5)
        # Snapping only the left eye to the upper row would turn the first disparity negative.
        places[15, 0, 96, 0] = (96.5 - .25) / 192
        with self.assertRaisesRegex(ValueError, "does not follow from the fields"):
            check()

    def test_the_page_beyond_the_windows_reach_stays_in_place(self):
        still = (5, 0, 5)
        self.assertEqual(self.window.places[still][0], np.float32(5.5 / 320))
        self.assertPackageFails(
            self.changed(self.window, lambda places: places.__setitem__((*still, 0), 5.6 / 320)),
            "moves the page beyond the window's reach")
        # The page beside the window follows its edge, and rows move only inside of it.
        beside = (77, 0, 47)
        self.assertGreater(abs(self.window.places[beside][0] - 47.5 / 320) * 640, .1)
        self.assertEqual(self.window.places[beside][1], np.float32(77.5 / 240))
        for axis, straight in enumerate((47.5 / 320, 78 / 240)):
            with self.subTest(axis=axis):
                self.assertPackageFails(
                    self.changed(self.window, lambda places: places.__setitem__((*beside, axis), straight)),
                    "does not follow from the fields")

    def test_nothing_is_shown_outside_the_picture(self):
        self.assertPackageFails(self.changed(self.whole, lambda places: places.__setitem__((5, 0, 5, 1), .5)),
                                "something outside the picture")
        self.assertPackageFails(self.changed(self.whole, paint=lambda mask: mask.__setitem__((5, 5, 1), 9)),
                                "something outside the picture")

    def test_the_mask_marks_the_places_beside_the_picture_and_the_letters(self):
        beside = np.argwhere(self.whole.mask[..., 0] == 255)
        self.assertGreater(len(beside), 0)
        places = self.whole.places[..., 0].reshape(448, 1024)
        self.assertTrue(np.all((places[tuple(beside.T)] < 0) | (places[tuple(beside.T)] > 1)))
        row, column = beside[0]
        for name, index, value in (("unmarked", (row, column, 0), 0), ("half marked", (row, column, 0), 128),
                                   ("marked inside", (200, 256, 0), 255), ("blue", (200, 256, 2), 1)):
            with self.subTest(name=name):
                self.assertPackageFails(self.changed(self.whole, paint=lambda mask: mask.__setitem__(index, value)),
                                        "does not mark the places beside the picture")
        # Green says how much of a pixel is letter. The map does not know about letters.
        self.changed(self.whole, paint=lambda mask: mask.__setitem__((200, 256, 1), 170)).read()

    def test_a_map_has_only_finite_numbers(self):
        self.assertPackageFails(self.changed(self.whole, lambda places: places.__setitem__((200, 0, 256, 0), np.nan)),
                                "warp_map.f32 contains non-finite values")

    def test_the_picture_fills_the_eye_as_the_hosts_float32_steps_say(self):
        self.assertEqual(fields.content_fit(1920, 1080, 1920, 1080), (1.0, 1.0))
        self.assertEqual(fields.content_fit(448, 448, 512, 448), (float32(1 / float32(512 / 448)), 1.0))
        self.assertEqual(fields.content_fit(1920, 800, 1920, 1080), (1.0, float32(float32(16 / 9) / float32(2.4))))


class TextPackageTests(ReaderTestCase):
    def test_a_mask_can_be_current_and_mark_nothing(self):
        self.assertEqual(self.whole.copy().add_text().read()["text"], {
            "mode": "text-letters-v1", "mask_current": True, "mask_given": False, "band_top": 0, "band_height": 448,
            "marked_pixels": None})
        self.assertFalse(self.whole.copy().add_text(current=False).read()["text"]["mask_current"])
        found = self.window.copy().add_text().read()["text"]
        self.assertEqual(found["band_height"], 190)

    def test_the_marked_pixels_of_the_draw_are_counted(self):
        mask = np.zeros((448, 448), dtype="<u4")
        mask[5, 10:13], mask[6, 10] = 1, 2
        package = self.whole.copy().add_text().add_draw(actual_draw_M__u32=mask.tobytes())
        self.assertEqual(package.read()["text"]["marked_pixels"], 4)

    def test_the_text_files_belong_to_this_frame_region_and_depth(self):
        for name, index, value, text in (
                ("time", 24, TIME + 1, "does not name this frame's time"),
                ("usable depth", 26, 0, "does not name this frame's time and a usable depth"),
                ("reserved", 3, 3, "SCT6 identity"), ("frame", 4, FRAME + 1, "SCT6 identity"),
                ("generation", 6, 1, "SCT6 identity"), ("band", 11, 319, "SCT6 identity"),
                ("field", 12, 1540, "SCT6 identity"), ("depth's time", 20, TIME - 1, "SCT6 identity"),
                ("recipe", 22, 26, "SCT6 identity")):
            package = self.whole.copy().add_text()
            words = list(package.identity)
            words[index] = value
            with self.subTest(name=name):
                self.assertPackageFails(package.put("text_identity.u32", packed_words(words)), text)

    def test_a_kept_depth_has_the_time_of_the_picture_it_was_made_for(self):
        package = self.whole.copy().keep_depth(TIME - 1).add_text()
        found = package.read()
        self.assertTrue(found["depth_state"]["kept"])
        self.assertEqual(found["depth_state"]["observation_timestamp_us"], TIME - 1)
        # The text is this frame's own; only the depth is the earlier one's.
        self.assertPackageFails(
            package.copy().put("text_identity.u32", packed_words(identity_words(
                source=(448, 448), field=(868, 868), clock=TIME))), "SCT6 identity")
        self.assertPackageFails(package.copy().put_json("v2_state.json", state_document()),
                                "another setting or time than the manifest")

    def test_a_given_mask_is_the_ordinary_package_over_the_given_rows(self):
        rows = (300, 96)
        mask = np.zeros((96, 448), dtype="<u4")
        mask[5, 10] = 1
        package = self.whole.copy().add_text(given_rows=rows, given_text=True).add_draw(
            actual_draw_M__u32=mask.tobytes())
        self.assertEqual(package.read()["text"], {
            "mode": "text-letters-v1", "mask_current": True, "mask_given": True, "band_top": 300, "band_height": 96,
            "marked_pixels": 1})
        # Its request looked at the text without the mask network, and holds the given text.
        record = package.copy().add_trace(identity=package.identity).read()["gpu_trace"]["matched_record"]
        self.assertEqual((record["expected_work"]["name"], record["subtitle_disposition"]["name"],
                          record["text_identity_words"][27]), ("subtitle-observation", "abstention", 1))
        with self.assertRaisesRegex(ValueError, "asked for the mask network on a given mask"):
            package.copy().add_trace(identity=package.identity, work=WORK_MASK)
        # The band and the identity are those of the rows, not of the whole picture.
        self.assertPackageFails(package.copy().put("text_band.rgba16f", bytes(448 * 448 * 8)),
                                "invalid entry for text_band")
        words = list(package.identity)
        words[10:12] = [0, 448]
        self.assertPackageFails(package.copy().put("text_identity.u32", packed_words(words)), "SCT6 identity")

    def layers(self, kinds=b"\x03\x01\x03"):
        """A game's text that was taken out of the picture."""
        package = self.whole.copy().add_text(given_rows=(300, 96), given_text=True)
        source, area = package.manifest["dimensions"]["source"], 448 * 448
        package.add_draw(
            game_original__bin=draw_entry(bytes(4 * area), texture=source),
            game_ink__bin=draw_entry(bytes(4 * area), texture=source),
            game_background_kind__u8=draw_entry(
                kinds + bytes(area - len(kinds)), texture={**source, "format": "DXGI_FORMAT_R8_UINT",
                                                           "format_value": 62}))
        package.files.update({"game_original.bin": bytes(4 * area), "game_ink.bin": bytes(4 * area),
                              "game_background_kind.u8": kinds + bytes(area - len(kinds))})
        subtitle = package.manifest["subtitle_conditioning"]
        subtitle.update(mode="game-text-layers-v2", protection="ink-p95-overlay",
                        background_kind_codes={"0": "unchanged", "1": "estimated", "3": "unresolved"},
                        background_pixels={"estimated": 1, "unresolved": 2})
        subtitle["artifacts"].update(schema._GAME_LAYER_ARTIFACTS)
        return package.describe_text(subtitle)

    def test_a_games_text_that_was_taken_out(self):
        self.assertEqual(self.layers().read()["text"]["mode"], "game-text-layers-v2")
        self.assertPackageFails(self.layers(b"\x03\x01"), "does not count game_background_kind.u8")
        self.assertPackageFails(self.layers(b"\x03\x01\x02"), "unknown kind of background")
        for change, text in (
                ({"mode": "game-text-layers-v1"}, "unsupported subtitle-protection authority"),
                ({"protection": "screen-plane-overlay"}, "what it protects"),
                ({"background_kind_codes": {"0": "unchanged", "2": "native"}}, "background kinds"),
                ({"background_pixels": {"estimated": 1}}, "background counts"),
                ({"background_pixels": {"estimated": 448 * 448, "unresolved": 1}}, "background counts"),
                ({"background_pixels": None}, "invalid game layer layout for game_background_kind"),
                ({"mask_rows": {"top": 0, "count": 448, "given": False}}, "layers require a given mask")):
            package = self.layers()
            with self.subTest(change=change):
                self.assertPackageFails(
                    package.describe_text({**package.manifest["subtitle_conditioning"], **change}), text)
        package = self.layers()
        package.manifest["artifacts"]["game_ink.bin"]["byte_count"] = 1
        self.assertPackageFails(package, "invalid game layer layout for game_ink")
        package = self.layers()
        del package.manifest["artifacts"]["game_ink.bin"]
        self.assertPackageFails(package, "invalid game layer descriptor for game_ink")

    def test_the_text_section_is_the_same_in_its_file_and_in_the_manifest(self):
        package = self.whole.copy().add_text()
        subtitle = copy.deepcopy(package.manifest["subtitle_conditioning"])
        subtitle["mask_rows"]["count"] = 1
        self.assertPackageFails(package.put_json("subtitle_conditioning.json", subtitle),
                                "subtitle_conditioning.json disagrees with the manifest")


class TracePackageTests(ReaderTestCase):
    def test_a_trace_belongs_to_the_package(self):
        found = self.whole.copy().add_trace().read()["gpu_trace"]
        self.assertEqual((found["record_count"], found["matched_sequence"]), (1, 1))
        self.assertTrue(self.window.copy().add_trace().read()["gpu_trace"]["available"])
        # The identity that the draw read is the one that the ring recorded.
        package = self.whole.copy().add_text(current=False)
        package.copy().add_trace(identity=package.identity).read()
        words = list(package.identity)
        words[26] = 0
        self.assertPackageFails(package.copy().add_trace(identity=words), "differs from the one in the GPU trace")

    def test_a_trace_is_complete_and_was_decoded_from_its_ring(self):
        def change_json(name, *path, value):
            def change(package):
                document = package.document(name)
                where = document
                for key in path[:-1]:
                    where = where[key]
                where[path[-1]] = value
                package.put_json(name, document)
            return change

        def change_word(index, value):
            def change(package):
                words = list(struct.unpack(
                    f"<{schema.GPU_TRACE_RING_WORD_COUNT}I", package.files["gpu_trace_ring.u32"]))
                words[index] = value
                package.put("gpu_trace_ring.u32", packed_words(words))
            return change

        for name, change, text in (
                ("receipt", change_word(FIRST_RECORD + RECORD["transaction_begin"] + 1, 0), "depth disposition"),
                ("region", change_word(FIRST_RECORD + RECORD["domain_tag_low"], 1), "disagrees with the dump domain"),
                ("torn", change_word(FIRST_RECORD + RECORD["commit_tag"], 0), "invalid committed record"),
                ("decoded", change_json("gpu_trace.json", "records", 0, "depth_disposition", "name", value="reuse"),
                 "disagrees with the authenticated raw ring"),
                ("contract", change_json("gpu_trace_contract.json", "record_word_offsets", "identity_begin", value=89),
                 "stale record_word_offsets"),
                ("summary", lambda package: package.manifest["gpu_trace"].update(
                    oldest_sequence=2, next_sequence=3, matched_sequence=2), "summary disagrees with the raw ring"),
                ("impossible summary", lambda package: package.manifest["gpu_trace"].update(record_count=2),
                 "impossible chronology"),
                ("authority", lambda package: package.manifest["gpu_trace"].update(rendering_authority=True),
                 "summary is not canonical"),
                ("no document", lambda package: package.put("gpu_trace.json", b"{"), "JSON artifact is malformed"),
                ("a file is missing", lambda package: package.manifest["artifacts"].update(
                    {"gpu_trace.json": file_entry("decoded diagnostic GPU history", required=False, available=False)}),
                 "invalid entry for gpu_trace.json")):
            package = self.whole.copy().add_trace()
            change(package)
            with self.subTest(name=name):
                self.assertPackageFails(package, text)

    def test_the_matched_record_has_the_pictures_time(self):
        package = self.whole.copy()
        region = regions.validate_depth_input_region_document(package.region)
        tag = traces._gpu_trace_domain_tag(region, "srgb", *package.size)
        words = trace_words(region, tag, identity=identity_words(
            clock=TIME + 1, time=TIME + 1, source=(448, 448), field=package.size, current=False))
        words[FIRST_RECORD + RECORD["observation_timestamp_low"]] = TIME + 1
        self.assertPackageFails(package.add_trace(words), "matched source observation timestamp disagrees with dump")

    def reuse(self, *, clock=TIME - 1, kept=True):
        """A package whose trace says that the depth of the frame before was kept."""
        package = self.whole.copy()
        if kept:
            package.keep_depth(clock)
        package.add_text(current=False)
        region = regions.validate_depth_input_region_document(package.region)
        tag = traces._gpu_trace_domain_tag(region, "srgb", *package.size)
        words = trace_words(region, tag, sequence=2)
        add_earlier_record(words)
        make_reuse(words, work=WORK_OBSERVATION)
        words[FIRST_RECORD + RECORD["identity_begin"]:FIRST_RECORD + RECORD["identity_begin"] + 32] = package.identity
        return package.add_trace(words)

    def test_the_trace_says_whose_depth_was_kept(self):
        found = self.reuse().read()
        self.assertEqual([(row["frame_id"], row["depth_disposition"]["name"]) for row in found["gpu_trace"]["records"]],
                         [(FRAME - 1, "infer"), (FRAME, "reuse")])
        self.assertPackageFails(self.reuse(clock=TIME - 2), "does not have the time of the depth")
        self.assertPackageFails(self.reuse(kept=False), "disagrees with the GPU trace about a kept depth")
        self.assertPackageFails(self.whole.copy().keep_depth(TIME - 1).add_trace(),
                                "disagrees with the GPU trace about a kept depth")

    def test_the_mask_networks_abstention_has_no_text(self):
        package = self.whole.copy().add_text()
        with self.assertRaisesRegex(ValueError, "stale or unauthorized text observation"):
            package.add_trace(identity=package.identity)


class PreviewTests(ReaderTestCase):
    def test_pictures_of_a_field_are_made_outside_of_the_package(self):
        with tempfile.TemporaryDirectory() as temporary:
            root, out = Path(temporary) / "dump", Path(temporary) / "previews"
            root.mkdir()
            self.whole.write(root)
            for name, size in (("raw_depth.f32", (868, 868)), ("base_parallax.f32", (868, 868)),
                               ("eye_shifts.f32", (868, 1736)), ("shown_rows.f32", (217, 217))):
                with self.subTest(name=name):
                    summary = reader.generate_float_artifact_previews(root, name, out)
                    self.assertEqual((summary["width"], summary["height"]), size)
                    self.assertEqual([Path(file).name for file in summary["files"]],
                                     [name[:-4] + ".png", name[:-4] + "_heat.png"])
                    for file in summary["files"]:
                        with Image.open(file) as image:
                            self.assertEqual(image.size, size)
            for name in ("warp_map.f32", "sbs.png", "base_parallax", None):
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, "no pictures can be made"):
                    reader.generate_float_artifact_previews(root, name, out)
            for inside in (root, root / "previews"):
                with self.subTest(inside=inside.name), self.assertRaisesRegex(ValueError, "outside the dump package"):
                    reader.generate_float_artifact_previews(root, "base_parallax.f32", inside)

    def test_the_networks_input_is_shown_in_its_own_colours(self):
        with tempfile.TemporaryDirectory() as temporary:
            root, out = Path(temporary) / "dump", Path(temporary) / "previews"
            root.mkdir()
            package = self.whole.copy()
            planes = np.zeros((3, 868, 868), dtype="<f4")
            planes[:, 0, 0] = np.nan
            package.put("model_input.f32", planes.tobytes()).write(root)
            summary = reader.generate_float_artifact_previews(root, "model_input.f32", out)
            self.assertEqual(summary["normalization"], "channel * imagenet_std + imagenet_mean; clamped to [0,1]")
            with Image.open(summary["files"][0]) as image:
                self.assertEqual(image.size, (868, 868))
                self.assertEqual(image.getpixel((0, 0)), (255, 0, 255))
                self.assertEqual(image.getpixel((9, 9)), (124, 116, 104))

    def test_nothing_is_made_of_a_damaged_package(self):
        with tempfile.TemporaryDirectory() as temporary:
            root, out = Path(temporary) / "dump", Path(temporary) / "previews"
            root.mkdir()
            self.whole.write(root)
            payload = self.whole.files["eye_shifts.f32"]
            (root / "eye_shifts.f32").write_bytes(bytes([payload[0] ^ 1]) + payload[1:])
            with self.assertRaisesRegex(ValueError, "eye_shifts.f32 content hash mismatch"):
                reader.generate_float_artifact_previews(root, "base_parallax.f32", out)
            self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
