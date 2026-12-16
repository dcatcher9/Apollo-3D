#!/usr/bin/env python3
"""Strict JSON-dump tests for the generated algorithm and independent dump schemas."""

import copy
import hashlib
import json
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


SCRIPT_DIR = Path(__file__).resolve().parent
REPO = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

import depth_coordinate_v2_contract as coordinate  # noqa: E402
import depth_coordinate_v2_dump_contract as dump_contract  # noqa: E402
import generate_depth_coordinate_v2_contract as generator  # noqa: E402
from replay_depth_mapping_v2 import (  # noqa: E402
    _authenticate_replay_coordinate_scale,
    _inspect_optional_shadow_state,
    _inspect_optional_v2_dump_manifest,
    _require_supported_replay_domain,
)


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


class DepthCoordinateV2DumpContractTests(unittest.TestCase):
    def test_shared_warp_attribution_keeps_legacy_maps_diagnostic(self):
        import shared_ui_pin_dump as pin
        changed = copy.deepcopy(self.manifest)
        closure = pin._expected_closure(pin.COMPLETED_KIND)
        changed["renderer"]["actual_draw_renderer"] = {
            "schema": 2, "kind": pin.COMPLETED_KIND, "source_closure_sha256": closure,
            "mapping_role": pin.SHARED_ROLE, "evidence_artifact": pin.EVIDENCE}
        summary = dump_contract.validate_v2_dump_manifest_document(changed)
        self.assertTrue(summary["actual_draw_renderer"]["shared_pin_selected"])
        self.assertFalse(summary["mapping_artifacts_match_selected_renderer"])
        changed["renderer"]["mapping_artifacts_match_selected_renderer"] = True
        with self.assertRaisesRegex(ValueError, "legacy analytic map"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    @staticmethod
    def _native_contract_body(function):
        source = (REPO / "src/platform/windows/sbs_debug_dump_package.cpp").read_text()
        return source.split("nlohmann::json " + function + "(", 1)[1].split("\n    }\n", 1)[0]

    def test_live_dump_lists_the_producer_subtitle_passes_in_closure_order(self):
        import host_sbs_shader_manifest as shader_manifest

        for function, expected in (
                ("subtitle_mask_contract_json", dump_contract._SUBTITLE_MASK_SHADER_SPECS),
                ("subtitle_plane_contract_json", dump_contract._SUBTITLE_PLANE_SHADER_SPECS)):
            names = re.findall(r"shader_spec_json\(shaders::(\w+)\)",
                               self._native_contract_body(function))
            specs = [getattr(shader_manifest, name.upper()) for name in names]
            native = tuple((spec.source_file, spec.source_entrypoint, spec.source_target)
                           for spec in specs)
            with self.subTest(function=function):
                self.assertEqual(native, expected)
        # The mask's two passes and the plane's three are the producer's own subtitle passes.
        subtitle_passes = (dump_contract._SUBTITLE_MASK_SHADER_SPECS +
                           dump_contract._SUBTITLE_PLANE_SHADER_SPECS)
        self.assertEqual(
            sorted(subtitle_passes, key=coordinate.SHADER_SOURCE_SPECS.index),
            [spec for spec in coordinate.SHADER_SOURCE_SPECS if spec[0].startswith("host_sbs_")])
        self.assertEqual(len(subtitle_passes), 5)

    def test_live_dump_plane_rule_and_schema_match_the_canonical_reader(self):
        body = self._native_contract_body("subtitle_plane_contract_json")
        rule = dump_contract._subtitle_plane_contract()["rule"]
        for field in ("clearance_per_eye_source_pixels", "behind_text_divisor",
                      "behind_picture_divisor"):
            with self.subTest(field=field):
                literals = re.findall(r'\{"' + field + r'",\s*(\d+)u\}', body)
                self.assertEqual(len(literals), 1, "native rule number missing or repeated")
                self.assertEqual(int(literals[0]), rule[field])
        for field in ("units", "clock", "first_visible", "new_line"):
            with self.subTest(field=field):
                literals = re.findall(r'\{"' + field + r'",\s*("[^"]*")\}', body)
                self.assertEqual(len(literals), 1, "native rule text missing or repeated")
                self.assertEqual(json.loads(literals[0]), rule[field])
        source = (REPO / "src/platform/windows/sbs_debug_dump_package.cpp").read_text()
        schema = re.search(r'nlohmann::json manifest \{\s*\{"schema", (\d+)\}', source)
        self.assertIsNotNone(schema)
        self.assertEqual(int(schema.group(1)), dump_contract.DUMP_MANIFEST_SCHEMA)
        self.assertIn('{"mode", "' + dump_contract._SUBTITLE_MODE_TEXT_MASK + '"}', source)
        self.assertIn(json.dumps(dump_contract._SUBTITLE_PROTECTION), source)

    def test_live_dump_writes_the_names_and_texts_the_canonical_reader_requires(self):
        source = (REPO / "src/platform/windows/sbs_debug_dump_package.cpp").read_text()
        sections = dump_contract._gpu_trace_contract_expected_sections()["record_sections"]
        plane = dump_contract._subtitle_plane_contract()
        mask = dump_contract._subtitle_mask_contract()
        required = [
            *dump_contract._SUBTITLE_ARTIFACT_FILES.values(),
            *dump_contract._SUBTITLE_ARTIFACT_STAGES.values(),
            *dump_contract._SUBTITLE_SIDECAR_STAGES,
            *dump_contract._SUBTITLE_SIDECAR_STAGES.values(),
            *dump_contract._SUBTITLE_ARTIFACT_FILES,
            "subtitle protection descriptor",
            "parallax-v2 final displacement field of the scene",
            "the scene's field the ordinary mapping reads; text is not in it",
            "the scene's field keeps its slope bounds; text is never in a field: the draw's "
            "shared pin field holds the protected pixels at their plane",
            sections["subtitle_plane"]["validity"],
            sections["subtitle_condition"]["validity"],
            "retired_subtitle_disposition_values",
            # The rows the mask covers, and that a host-given mask has rows of its own.
            "mask_rows", "top", "count", "given",
            plane["state"]["count_unit"], plane["state"]["count_area"],
            *(key for block in ("state", "condition", "identity", "rule") for key in plane[block]),
            *mask["matte"], *mask["matte"].values(),
        ]
        for text in required:
            with self.subTest(text=text):
                self.assertIn(json.dumps(text), source)

    def test_renderer_closure_constants_match_native_authenticated_pins(self):
        pins = generator.validate_renderer_source_closure_pins()
        self.assertEqual(
            dump_contract.LIVE_RENDERER_SOURCE_CLOSURE_SHA256,
            pins["parallax_v2_live_renderer_source_closure_sha256"],
        )
        shader_generator = generator.shader_manifest_generator
        self.assertEqual(
            dump_contract.DIAGNOSTIC_SOURCE_CLOSURE_SHA256,
            shader_generator.computed_group_pins(
                generator.SHADER_MANIFEST, names=("parallax_v2_live_diagnostic",)
            )["parallax_v2_live_diagnostic"],
        )

    @staticmethod
    def _set_state_word(document, name, value):
        document["named_values"][name] = value
        field = next(item for item in document["fields"] if item["name"] == name)
        field["value"] = value

    @classmethod
    def _seal_camera_center(cls, document):
        checksum = dump_contract.camera_center_integrity_for_state_values(
            document["named_values"])
        cls._set_state_word(document, "camera_center_integrity_bits", checksum)
        document["decoded"]["camera_center_integrity_bits"] = checksum
        authorization = (document["decoded"]["contract_tag"]
                         if document["named_values"]["frame_valid"] > 0.5 else 0)
        cls._set_state_word(document, "renderer_authorization_bits", authorization)
        document["decoded"]["renderer_authorization_bits"] = authorization


    @staticmethod
    def _state_words(document):
        return [struct.unpack("<I", struct.pack("<f", field["value"]))[0]
                if field["type"] == "float32" else field["value"]
                for field in document["fields"]]

    def _host_adapter_state(self):
        document = copy.deepcopy(self.state)
        self._set_state_word(document, "joint_plane_mode_bits", 3)
        changes = {
            "gain_last_observation_low": 1000001, "gain_clock_armed": 1,
            "gain_seed_count": 1, "gain_target_zero": document["named_values"]["center"],
            "gain_target_inverse_scale": document["named_values"]["inverse_scale"],
            "gain_target_nearest": document["decoded"]["latched_scale"],
            "gain_display_limit": dump_contract._float32(0.04),
            "gain_seed_first_low": 1000001, "gain_seed_last_low": 1000001,
            "gain_seed_mean_nearest": document["decoded"]["latched_scale"],
            "gain_seed_mean_zero": document["named_values"]["center"],
        }
        for name, value in changes.items():
            self._set_state_word(document, name, value)
        document["decoded"]["joint_plane_mode"] = 3
        document["adaptation_semantics"] = dump_contract.adaptation_semantics_for_mode(3)
        document["units"]["gain"] = "one-eye source-U per coordinate unit"
        self._seal_camera_center(document)
        return document

    @staticmethod
    def _set_manifest_capture_grid(manifest, width, height):
        for name in (
                "shadow_coordinate", "shadow_candidate_parallax",
                "shadow_vertical_majorant",
                "shadow_vertical_conditioned", "shadow_final_parallax"):
            manifest["dimensions"][name].update({"width": width, "height": height})
        manifest["dimensions"]["model_input"].update({"width": width, "height": height})
        manifest["dimensions"]["raw_depth"].update({"width": width, "height": height})

    @staticmethod
    def _composite_runtime_provenance():
        contract = dump_contract.convex2x_contract.load_contract()
        fused = contract["sources"]["fused_onnx"]
        model = fused["logical_model"]
        onnx_sha256 = fused["sha256"]
        recipe = contract["tensorrt"]["engine_recipe"]
        return {
            "schema": contract["schema"],
            "runtime": "dav2_zipdepth_convex2x_composite",
            "model": model,
            "onnx_sha256": onnx_sha256,
            "embedded_dav2_onnx_sha256":
                contract["sources"]["dav2"]["onnx_sha256"],
            "zipdepth_checkpoint_sha256":
                contract["sources"]["zipdepth"]["checkpoint_sha256"],
            "guidance_preprocess_source_closure_sha256":
                coordinate.MODEL_CALIBRATIONS[0].preprocess.source_closure_sha256,
            "engine_recipe": recipe,
            "engine_artifact": f"{model}.{recipe}.cache-{'a' * 64}.engine",
            "active_engine_manifest": f"{model}.active-engine.json",
        }

    def setUp(self):
        # Production readers reject every non-calibrated tensor extent. Arithmetic/byte-chain
        # tests keep their historical 16x12 payloads through this private test-only monkeypatch;
        # no production validation entry point accepts a fixture-mode flag.
        self.production_capture_grid_relation = dump_contract._capture_grid_relation
        self.production_source_capture_grid_relation = (
            dump_contract.capture_grid_relation_for_source)

        def fixture_capture_grid_relation(width, height):
            if (width, height) == (16, 12):
                return "test-only-fixture", 1, width, height
            return self.production_capture_grid_relation(width, height)

        patcher = mock.patch.object(
            dump_contract, "_capture_grid_relation",
            side_effect=fixture_capture_grid_relation)
        patcher.start()
        self.addCleanup(patcher.stop)

        def fixture_source_capture_grid_relation(
                source_width, source_height, width, height):
            if (width, height) == (16, 12):
                return "test-only-fixture", 1, width, height
            return self.production_source_capture_grid_relation(
                source_width, source_height, width, height)

        source_patcher = mock.patch.object(
            dump_contract, "capture_grid_relation_for_source",
            side_effect=fixture_source_capture_grid_relation)
        source_patcher.start()
        self.addCleanup(source_patcher.stop)

        manifest = coordinate.load_contract()
        tag = generator.contract_tag(manifest)
        defaults = coordinate.CALIBRATED_DEFAULTS
        calibration = coordinate.MODEL_CALIBRATIONS[0]
        width, height = calibration.calibrated_input_shapes[0]
        raw_scale = calibration.raw_coordinate_scale
        texel_count = width * height
        values = {
            "center": 2.0,
            "inverse_scale": 1.0 / raw_scale,
            "convergence_curve": 0.0,
            "container_scale": 1.0,
            "calibration_revision": 4,
            "frame_valid": 1.0,
            "control_reserved_0": 0,
            "contract_tag_bits": tag,
            "camera_center_integrity_bits": 0,
            "renderer_authorization_bits": tag,
            "joint_plane_mode_bits": 3,
            "mapping_state_reserved_2": 0,
        }
        for descriptor in manifest["shadow_state"]["fields"][12:]:
            values[descriptor["name"]] = (0.0 if descriptor["gpu_encoding"] == "float" else 0)
        values.update({
            "gain_last_observation_low": 1000001, "gain_clock_armed": 1,
            "gain_seed_count": 1, "gain_target_zero": values["center"],
            "gain_target_inverse_scale": values["inverse_scale"],
            "gain_target_nearest": raw_scale,
            "gain_display_limit": dump_contract._float32(defaults.direct_container_limit),
            "gain_seed_first_low": 1000001, "gain_seed_last_low": 1000001,
            "gain_seed_mean_nearest": raw_scale, "gain_seed_mean_zero": values["center"],
        })
        values["camera_center_integrity_bits"] = (
            dump_contract.camera_center_integrity_for_state_values(values))
        fields = []
        for descriptor in manifest["shadow_state"]["fields"]:
            name = descriptor["name"]
            fields.append({
                "index": descriptor["index"],
                "name": name,
                "type": ("float32" if descriptor["gpu_encoding"] == "float"
                         else "uint32-bitcast"),
                "value": values[name],
            })
        shader = coordinate.SHADER_IMPLEMENTATION
        coordinate_binding = {
            "schema": coordinate.CONTRACT_SCHEMA,
            "tag": tag,
            "source_closure_schema": shader.source_closure_schema,
            "source_compile_flags": shader.source_compile_flags,
            "source_macro_count": shader.source_macro_count,
            "source_closure_sha256": shader.source_closure_sha256,
        }
        requested_pop = 1.0
        requested_gain = defaults.gain_per_pop * requested_pop
        constants = {
            "raw_coordinate_scale": raw_scale,
            "collapse_abs_epsilon": defaults.collapse_abs_epsilon,
            "gain_per_pop": defaults.gain_per_pop,
            "reference_pop_strength": defaults.reference_pop_strength,
            "reference_gain_at_reference_pop":
                defaults.gain_per_pop * defaults.reference_pop_strength,
            "requested_gain": requested_gain,
            "requested_pop_strength": requested_pop,
            "direct_container_limit": defaults.direct_container_limit,
            "max_horizontal_slope": defaults.max_horizontal_slope,
            "max_vertical_shear": defaults.max_vertical_shear,
            "vertical_majorant_share": defaults.vertical_majorant_share,
            "convergence_curve_default": defaults.convergence_curve_default,
        }
        self.state = {
            "schema": dump_contract.SHADOW_STATE_DUMP_SCHEMA,
            "coordinate_contract": {
                **coordinate_binding,
                "state_word_count": len(fields),
            },
            "source": manifest["shadow_state"]["source"],
            "capture": manifest["shadow_state"]["capture"],
            "rendered_output_selected": False,
            "wire_contract":
                "experimental diagnostic shadow; not selected by the renderer or client",
            "units": {
                "coordinate": "dimensionless canonical coordinate derived from raw depth",
                "gain": "one-eye source-U per coordinate unit",
                "parallax": "signed one-eye source-U",
            },
            "constants": constants,
            "fields": fields,
            "named_values": values,
            "decoded": {
                "joint_plane_mode": 3,
                "frame_valid": True,
                "camera_valid": True,
                "calibration_revision": values["calibration_revision"],
                "contract_tag": tag,
                "requested_gain": constants["requested_gain"],
                "requested_pop_strength": constants["requested_pop_strength"],
                "latched_scale": raw_scale,
                "convergence_curve": values["convergence_curve"],
                "container_scale": values["container_scale"],
                "effective_gain": requested_gain,
                "camera_center_integrity_bits":
                    values["camera_center_integrity_bits"],
                "renderer_authorization_bits": values["renderer_authorization_bits"],
            },
            "adaptation_semantics": dump_contract.adaptation_semantics_for_mode(3),
        }
        self.live_state = copy.deepcopy(self.state)
        self.live_state["rendered_output_selected"] = True
        self.live_state["wire_contract"] = (
            "authenticated live Host-SBS renderer input; not a client wire contract")
        self.live_state["units"] = {
            "coordinate": "dimensionless canonical coordinate derived from raw depth",
            "gain": "one-eye full-source-U per coordinate unit",
            "parallax": "signed one-eye full-source-U",
        }
        stats = {
            "mean": 2.0,
            "population_std": 0.5,
            "minimum": 1.0,
            "maximum": 3.0,
            "valid_count": float(texel_count),
            "texel_count": float(texel_count),
            "valid": 1.0,
            "reserved": 0.0,
            "percentile_low": 1.1,
            "percentile_high": 2.9,
            "percentile_valid": 1.0,
            "percentile_bin_width": 2.0 / 2048.0,
        }
        self.frame_stats = {
            "schema": dump_contract.SHADOW_FRAME_STATS_DUMP_SCHEMA,
            "coordinate_contract": {
                **coordinate_binding,
                "frame_stats_word_count": len(stats),
            },
            "source": manifest["frame_stats"]["source"],
            "named_values": stats,
        }
        vertical_descriptions = {
            "shadow_coordinate.f32":
                ("parallax-v2 canonical coordinate diagnostic", True),
            "shadow_candidate_parallax.f32":
                ("parallax-v2 pre-limiter candidate displacement", True),
            "shadow_vertical_majorant.f32":
                ("parallax-v2 vertical shear-limiter intermediate", False),
            "shadow_vertical_conditioned.f32":
                ("parallax-v2 orientation-selective vertical conditioner", False),
            "shadow_final_parallax.f32":
                ("parallax-v2 final displacement field of the scene", True),
        }
        subtitle_none = {
            "mode": "none",
            "protection": None,
            "mask_rows": None,
            "mask": None,
            "plane": None,
            "artifacts": {},
        }
        self.manifest = {
            "schema": dump_contract.DUMP_MANIFEST_SCHEMA,
            "capture_status": "complete",
            "published_atomically": True,
            "matched_frame_id": 41,
            "matched_observation_timestamp_us": 1000001,
            "color_mode": "srgb",
            "float_previews": {
                "packaged": False,
                "generator": "tools/sbsbench/generate_dump_previews.py",
                "normalization": "finite p2-p98 computed on demand",
            },
            "subtitle_conditioning": subtitle_none,
            "renderer": {
                "authority":
                    "authenticated-ordinary-base-inverse",
                "parallax_v2_render_requested": True,
                "parallax_v2_render_selected": True,
                "mapping_artifacts_match_selected_renderer": False,
                "actual_draw_renderer": {"schema": 2, "kind": "ordinary-base-v1",
                    "source_closure_sha256": "", "mapping_role": "authenticated Base inverse diagnostic",
                    "evidence_artifact": "actual_draw_evidence.json"},
                "parallax_v2_position_field": 'ordinary Base inverse',
                "parallax_v2_coordinate_role":
                    "shadow_coordinate is diagnostic only; it has no renderer authority",
                "parallax_v2_vertical_majorant_role":
                    "least column-wise upper envelope v+ >= candidate with "
                    "adjacent-row source-U change <= max_vertical_shear/content_width; "
                    "diagnostic evidence only",
                "parallax_v2_vertical_conditioned_role":
                    "fixed 75/25 share of column upper/lower envelopes; may raise or lower "
                    "candidate and feeds the row majorant",
                "parallax_v2_conditioner_role":
                    "the scene's field keeps its slope bounds; text is never in a field: the draw's shared pin field holds the protected pixels at their plane",
                "parallax_v2_inverse":
                    "at-most-11-step authenticated Base inverse; no subtitle selector or synthetic fill",
                "collar_defocus": {
                    "enabled": False,
                    "role": ("disabled after live hand-boundary halo regression; live color "
                             "uses one linear sample at the inverse-warped coordinate"),
                    "kernel": "none",
                    "hdr": ("native source sample; no clamp, tone map, or gamma "
                            "conversion"),
                },
                "live_shader_source": {
                    "source_closure_schema": generator.SOURCE_CLOSURE_SCHEMA,
                    "source_compile_flags": generator.SHADER_COMPILE_FLAGS,
                    "source_macro_count": 0,
                    "source_closure_sha256":
                        dump_contract.LIVE_RENDERER_SOURCE_CLOSURE_SHA256,
                    "source_file": "sbs_reprojection_v2_live_ps.hlsl",
                    "entrypoint": "main_ps",
                    "target": "ps_5_0",
                    "diagnostic_source_closure_sha256":
                        dump_contract.DIAGNOSTIC_SOURCE_CLOSURE_SHA256,
                    "mapping_source_file": "sbs_reprojection_v2_diagnostics_ps.hlsl",
                    "mapping_entrypoint": "mapping_ps",
                    "mask_source_file": "sbs_reprojection_v2_diagnostics_ps.hlsl",
                    "mask_entrypoint": "mask_ps",
                },
            },
            "parallax_v2_shadow": {
                "requested": False,
                "active": True,
                "rendered_output_selected": True,
                "shader_source": {
                    "source_closure_schema": shader.source_closure_schema,
                    "source_compile_flags": shader.source_compile_flags,
                    "source_macro_count": shader.source_macro_count,
                    "source_closure_sha256": shader.source_closure_sha256,
                },
                "state": {
                    **copy.deepcopy(self.live_state["decoded"]),
                    "raw_coordinate_scale": raw_scale,
                    "rendered_output_selected": True,
                },
            },
            "dimensions": {
                "source": {
                    "width": 1920, "height": 1080,
                    "format": "DXGI_FORMAT_B8G8R8A8_UNORM", "format_value": 87,
                },
                "analysis_source": {
                    "width": 1920, "height": 1080,
                    "format": "DXGI_FORMAT_B8G8R8A8_UNORM", "format_value": 87,
                },
                "model_input": {
                    "width": 770, "height": 434, "channels": 3,
                    "layout": "NCHW", "dtype": "float32-le",
                },
                "raw_depth": {
                    "width": 770, "height": 434,
                    "format": "float32-le structured buffer",
                },
                "shadow_coordinate": {
                    "width": 770, "height": 434,
                    "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41,
                },
                "shadow_candidate_parallax": {
                    "width": 770, "height": 434,
                    "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41,
                },
                "shadow_vertical_majorant": {
                    "width": 770, "height": 434,
                    "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41,
                },
                "shadow_vertical_conditioned": {
                    "width": 770, "height": 434,
                    "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41,
                },
                "shadow_final_parallax": {
                    "width": 770, "height": 434,
                    "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41,
                },
            },
            "artifacts": {
                name: {
                    "available": True,
                    "required": required,
                    "stage": stage,
                    "description": "authenticated test artifact",
                    **({"sha256": "0" * 64} if name.endswith(".f32") else {}),
                }
                for name, (stage, required) in vertical_descriptions.items()
            },
            "depth_input_region": {
                "available": True,
                "artifact": "depth_input_region.json",
                "mode": "full-source",
                "geometry_authority": True,
                "renderer_authority": True,
            },
            "window_region": {
                "available": False,
                "artifact": None,
                "observer_status": "not-observed",
                "mapping_status": "not-mapped",
                "geometry_authority": False,
                "renderer_authority": False,
            },
            "gpu_trace": {
                "available": False,
                "required": False,
                "rendering_authority": False,
                "raw_artifact": None,
                "decoded_artifact": None,
                "contract_artifact": None,
            },
            "final_parallax": {
                "contract_schema": coordinate.FINAL_PARALLAX.schema,
                "artifact": "shadow_final_parallax.f32",
                "warp_input_artifact": "shadow_final_parallax.f32",
                "authority": coordinate.FINAL_PARALLAX.authority,
                "publication_policy": coordinate.FINAL_PARALLAX.publication_policy,
                "reuse_policy": coordinate.FINAL_PARALLAX.reuse_policy,
                "invalid_policy": coordinate.FINAL_PARALLAX.invalid_policy,
                "current_rgb_policy": coordinate.FINAL_PARALLAX.current_rgb_policy,
                "warp_relation": "the scene's field the ordinary mapping reads; text is not in it",
            },
            "selected_map": dict(coordinate.SELECTED_MAP, render_enabled=True),
            "warp_map_contract": {
                "available": False,
                "schema": 3,
                "artifact": None,
            },
        }
        self.manifest["artifacts"].update({
            "subtitle_conditioning.json": {
                "available": True,
                "required": True,
                "stage": "subtitle protection descriptor",
                "description": "canonical current-schema descriptor of a frame that protects no text",
                "sha256": hashlib.sha256(
                    json.dumps(subtitle_none).encode("utf-8")).hexdigest(),
            },
            "depth_input_region.json": {
                "available": True,
                "required": True,
                "stage": "depth analysis input region",
                "description": "authoritative test input-region artifact",
                "sha256": "0" * 64,
            },
            "depth_input_source.png": {
                "available": True,
                "required": False,
                "stage": "model-depth input source preview",
                "description": (
                    "Spatially exact full-source preview or post-completion reconstruction of "
                    "the logical ROI source. Live ROI preprocessing samples the retained full "
                    "matched texture directly; this transfer-aware PNG is diagnostic only, "
                    "while model_input.f32 is numeric authority."),
            },
            "shadow_state.json": {
                "available": True,
                "required": True,
                "stage": "parallax-v2 shot calibration and attenuation state",
                "description": "authenticated test V2 state",
                "sha256": "0" * 64,
            },
            "shadow_frame_stats.json": {
                "available": True,
                "required": True,
                "stage": "parallax-v2 current-frame moments",
                "description": "authenticated test V2 frame statistics",
                "sha256": "0" * 64,
            },
            "window_region.json": {
                "available": False,
                "required": False,
                "stage": "matched-frame window region provenance",
                "description": "diagnostic test artifact",
            },
            "gpu_trace_ring.u32": {
                "available": False,
                "required": False,
                "stage": "diagnostic GPU accepted-root completion history",
                "description": "optional diagnostic test artifact",
            },
            "gpu_trace.json": {
                "available": False,
                "required": False,
                "stage": "decoded diagnostic GPU history",
                "description": "optional diagnostic test artifact",
            },
            "gpu_trace_contract.json": {
                "available": False,
                "required": False,
                "stage": "diagnostic GPU trace wire contract",
                "description": "optional diagnostic test artifact",
            },
            "warp_map.f32": {
                "available": False,
                "required": False,
                "stage": "exact inverse-warp mapping",
                "description": "optional diagnostic test artifact",
            },
            "warp_mask.png": {
                "available": False,
                "required": False,
                "stage": "V2 boundary-extrapolation mask",
                "description": "optional diagnostic test artifact",
            },
        })
        self.depth_input_region = {
            "schema": dump_contract.DEPTH_INPUT_REGION_SCHEMA,
            "capture":
                "same matched source/color/model/depth/render frame as the parent Dump 3D package",
            "role":
                "authoritative analysis-domain placement and live-render embedding contract",
            "matched_frame_id": 41,
            "mode": "full-source",
            "authorization": None,
            "coordinate_space": {
                "name": "matched-source-pixels",
                "rect_semantics": "half-open [left, top, right, bottom)",
                "source_extent_px": {"width": 1920, "height": 1080},
                "semantic_rect_px": None,
                "inference_rect_px": {
                    "left": 0, "top": 0, "right": 1920, "bottom": 1080,
                },
            },
            "analysis": {
                "analysis_generation": 0,
                "input_domain_reset": False,
                "tensor_extent_px": {"width": 770, "height": 434},
                "tensor_content_rect_px": {
                    "left": 0, "top": 0, "right": 770, "bottom": 434,
                },
                "padded_area_fraction": 0.0,
                "fit_method": "full-tensor",
                "crop_method": "full-source",
                "scene_analysis_domain": "full-source",
            },
            "renderer": {
                "final_parallax_units": "full-source-u",
                "full_source_parallax_scale": 1.0,
                "inside_inference_rect": "no taper",
                "outside": None,
                "source_sampling":
                    "full matched source; never clamp to inference rectangle",
                "inverse_iterations": 11,
            },
        }

    def test_valid_state_and_frame_stats_are_accepted(self):
        decoded = dump_contract.validate_shadow_state_document(self.state)
        self.assertEqual(decoded["calibration_revision"], 4)
        self.assertEqual(decoded["convergence_curve"], 0.0)
        self.assertEqual(set(decoded), {
            descriptor["name"] for descriptor in coordinate.load_contract()["shadow_state"]["fields"]})
        stats = dump_contract.validate_shadow_frame_stats_document(self.frame_stats)
        self.assertEqual(stats["valid"], 1.0)

    def test_current_manifest_attributes_vertical_share_and_row_majorant(self):
        decoded = dump_contract.validate_v2_dump_manifest_document(self.manifest)
        self.assertTrue(decoded["active"])
        self.assertTrue(decoded["rendered_output_selected"])
        self.assertTrue(decoded["vertical_majorant_available"])
        self.assertTrue(decoded["vertical_conditioned_available"])
        self.assertEqual(decoded["position_field"], "ordinary Base inverse")
        self.assertFalse(decoded["mapping_artifacts_match_selected_renderer"])

    def test_current_manifest_rejects_retired_render_only_legacy_mask(self):
        changed = copy.deepcopy(self.manifest)
        changed["artifacts"]["actual_original_legacy_M.u32"] = {"available": False}
        with self.assertRaisesRegex(ValueError, "retired render-only legacy t8"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_manifest_accepts_exact_native_capture_color_format_allowlist(self):
        for name, value in (
                ("DXGI_FORMAT_B8G8R8A8_UNORM", 87),
                ("DXGI_FORMAT_B8G8R8X8_UNORM", 88),
                ("DXGI_FORMAT_R8G8B8A8_UNORM", 28),
                ("DXGI_FORMAT_R16G16B16A16_FLOAT", 10)):
            changed = copy.deepcopy(self.manifest)
            for key in ("source", "analysis_source"):
                changed["dimensions"][key]["format"] = name
                changed["dimensions"][key]["format_value"] = value
            with self.subTest(name=name):
                dump_contract.validate_v2_dump_manifest_document(changed)

        unsupported = copy.deepcopy(self.manifest)
        for key in ("source", "analysis_source"):
            unsupported["dimensions"][key]["format"] = "DXGI_FORMAT_UNKNOWN_24"
            unsupported["dimensions"][key]["format_value"] = 24
        with self.assertRaisesRegex(ValueError, "analysis-source dimensions"):
            dump_contract.validate_v2_dump_manifest_document(unsupported)

    def test_reader_rejects_previous_schema_without_a_compatibility_path(self):
        retired = copy.deepcopy(self.manifest)
        retired["schema"] = dump_contract.DUMP_MANIFEST_SCHEMA - 1
        with self.assertRaisesRegex(ValueError, "unknown serialization schema"):
            dump_contract.validate_v2_dump_manifest_document(retired)

    def test_reader_requires_complete_atomic_publication(self):
        for key, forged in (
                ("capture_status", "partial"),
                ("published_atomically", False)):
            manifest = copy.deepcopy(self.manifest)
            manifest[key] = forged
            with self.subTest(key=key), self.assertRaisesRegex(
                    ValueError, "complete atomic publication"):
                dump_contract.validate_v2_dump_manifest_document(manifest)
        missing = copy.deepcopy(self.manifest)
        missing.pop("published_atomically")
        with self.assertRaisesRegex(ValueError, "complete atomic publication"):
            dump_contract.validate_v2_dump_manifest_document(missing)

    def test_manifest_requires_exact_selected_v2_shadow_attribution(self):
        mutations = {
            "unknown-key": lambda value: value.update({"future": 1}),
            "requested-shadow": lambda value: value.update({"requested": True}),
            "inactive-shadow": lambda value: value.update({"active": False}),
            "unselected-shadow": lambda value: value.update(
                {"rendered_output_selected": False}),
            "shader-drift": lambda value: value["shader_source"].update(
                {"source_closure_sha256": "0" * 64}),
        }
        for name, mutate in mutations.items():
            changed = copy.deepcopy(self.manifest)
            mutate(changed["parallax_v2_shadow"])
            with self.subTest(name=name), self.assertRaisesRegex(
                    ValueError, "shadow attribution"):
                dump_contract.validate_v2_dump_manifest_document(changed)

        for name, mutate in {
                "unknown-key": lambda value: value.update({"future": 1}),
                "invalid-frame": lambda value: value.update({"frame_valid": False}),
                "wrong-contract": lambda value: value.update({"contract_tag": 0}),
                "unselected-state": lambda value: value.update(
                    {"rendered_output_selected": False}),
        }.items():
            changed = copy.deepcopy(self.manifest)
            mutate(changed["parallax_v2_shadow"]["state"])
            with self.subTest(name=name), self.assertRaisesRegex(
                    ValueError, "state summary"):
                dump_contract.validate_v2_dump_manifest_document(changed)

    def test_manifest_requires_hashed_v2_state_artifacts_with_exact_roles(self):
        for artifact in ("shadow_state.json", "shadow_frame_stats.json"):
            for field, replacement in (
                    ("sha256", "not-a-hash"),
                    ("required", False)):
                changed = copy.deepcopy(self.manifest)
                changed["artifacts"][artifact][field] = replacement
                with self.subTest(artifact=artifact, field=field), self.assertRaisesRegex(
                        ValueError, "artifact descriptor"):
                    dump_contract.validate_v2_dump_manifest_document(changed)

            changed = copy.deepcopy(self.manifest)
            changed["artifacts"][artifact]["stage"] = "wrong-stage"
            with self.subTest(artifact=artifact, field="stage"), self.assertRaisesRegex(
                    ValueError, "state artifact attribution"):
                dump_contract.validate_v2_dump_manifest_document(changed)


    def test_a_renderer_of_another_generation_is_not_a_current_capture(self):
        # The reader knows one generation: its own schema, shaders and fused model.
        other = copy.deepcopy(self.manifest)
        live = other["renderer"]["live_shader_source"]
        live["source_closure_sha256"], live["diagnostic_source_closure_sha256"] = "a" * 64, "b" * 64
        with self.assertRaisesRegex(ValueError, "unknown V2 conditioner attribution"):
            dump_contract.validate_v2_dump_manifest_document(other)
        other = copy.deepcopy(self.manifest)
        other["renderer"]["actual_draw_renderer"]["source_closure_sha256"] = "c" * 64
        with self.assertRaisesRegex(ValueError, "unknown source or map attribution"):
            dump_contract.validate_v2_dump_manifest_document(other)
        other = copy.deepcopy(self.manifest)
        other["schema"] = 52
        with self.assertRaisesRegex(ValueError, "unknown serialization schema"):
            dump_contract.validate_v2_dump_manifest_document(other)
        proof = self._composite_runtime_provenance()
        proof["onnx_sha256"] = "d" * 64
        with self.assertRaisesRegex(ValueError, "unauthenticated.*composite"):
            dump_contract.validate_composite_runtime_provenance(proof)

    def test_schema46_accepts_exact_single_high_grid_and_rejects_split_or_arbitrary_high(self):
        high = copy.deepcopy(self.manifest)
        self._set_manifest_capture_grid(high, 1540, 868)
        high["composite_runtime_provenance"] = self._composite_runtime_provenance()
        summary = dump_contract.validate_v2_dump_manifest_document(high)
        self.assertEqual(summary["capture_grid_kind"], "single-high-convex2x")
        self.assertEqual(summary["capture_grid_scale"], 2)
        self.assertEqual(
            (summary["embedded_dav2_width"], summary["embedded_dav2_height"]),
            (770, 434))
        subtitle_high = self._active_text_mask_manifest(high)
        self.assertTrue(dump_contract.validate_v2_dump_manifest_document(
            subtitle_high)["subtitle_conditioning"]["live"])

        split = copy.deepcopy(high)
        split["dimensions"]["raw_depth"].update({"width": 770, "height": 434})
        with self.assertRaisesRegex(ValueError, "tensor dimensions disagree"):
            dump_contract.validate_v2_dump_manifest_document(split)

        for width, height in ((1568, 868), (1008, 800)):
            with self.subTest(arbitrary_shape=(width, height)):
                arbitrary = copy.deepcopy(self.manifest)
                self._set_manifest_capture_grid(arbitrary, width, height)
                with self.assertRaisesRegex(ValueError, "neither calibrated DAV2 nor an exact"):
                    dump_contract.validate_v2_dump_manifest_document(arbitrary)

        missing = copy.deepcopy(high)
        del missing["composite_runtime_provenance"]
        with self.assertRaisesRegex(ValueError, "schema-2 fused composite"):
            dump_contract.validate_v2_dump_manifest_document(missing)

        stale = copy.deepcopy(high)
        stale["composite_runtime_provenance"]["onnx_sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "unauthenticated schema-2 fused composite"):
            dump_contract.validate_v2_dump_manifest_document(stale)

        legacy_claim = copy.deepcopy(self.manifest)
        legacy_claim["composite_runtime_provenance"] = (
            self._composite_runtime_provenance())
        with self.assertRaisesRegex(ValueError, "legacy DAV2 dump"):
            dump_contract.validate_v2_dump_manifest_document(legacy_claim)

    def test_source_fitter_binds_all_exact_coarse_and_high_profiles(self):
        cases = PRODUCTION_SOURCE_PROFILE_CASES
        self.assertEqual(
            tuple((width, height) for _, _, width, height in cases),
            coordinate.MODEL_CALIBRATIONS[0].calibrated_input_shapes)
        for source_width, source_height, coarse_width, coarse_height in cases:
            with self.subTest(source=(source_width, source_height), scale=1):
                self.assertEqual(
                    dump_contract.fit_host_sbs_v2_depth_tensor_shape(
                        source_width, source_height),
                    (coarse_width, coarse_height))
                self.assertEqual(
                    dump_contract.expected_capture_grid_for_source(
                        source_width, source_height, scale=1),
                    (coarse_width, coarse_height))
                coarse = copy.deepcopy(self.manifest)
                for name in ("source", "analysis_source"):
                    coarse["dimensions"][name].update({
                        "width": source_width, "height": source_height})
                self._set_manifest_capture_grid(
                    coarse, coarse_width, coarse_height)
                summary = dump_contract.validate_v2_dump_manifest_document(coarse)
                self.assertEqual(summary["capture_grid_kind"], "legacy-dav2")

            high_width, high_height = 2 * coarse_width, 2 * coarse_height
            with self.subTest(source=(source_width, source_height), scale=2):
                self.assertEqual(
                    dump_contract.expected_capture_grid_for_source(
                        source_width, source_height, scale=2),
                    (high_width, high_height))
                high = copy.deepcopy(coarse)
                self._set_manifest_capture_grid(high, high_width, high_height)
                high["composite_runtime_provenance"] = (
                    self._composite_runtime_provenance())
                summary = dump_contract.validate_v2_dump_manifest_document(high)
                self.assertEqual(summary["capture_grid_kind"], "single-high-convex2x")
                self.assertEqual(
                    (summary["embedded_dav2_width"], summary["embedded_dav2_height"]),
                    (coarse_width, coarse_height))

    def test_manifest_rejects_a_different_supported_profile_for_the_source(self):
        for width, height, composite in (
                (1022, 434, False),
                (2044, 868, True),
                (868, 1540, True),
                (574, 434, False),
                (1148, 868, True),
                (868, 1960, True)):
            with self.subTest(grid=(width, height)):
                changed = copy.deepcopy(self.manifest)
                self._set_manifest_capture_grid(changed, width, height)
                if composite:
                    changed["composite_runtime_provenance"] = (
                        self._composite_runtime_provenance())
                with self.assertRaisesRegex(ValueError, "exact source-derived production profile"):
                    dump_contract.validate_v2_dump_manifest_document(changed)

    def test_expected_capture_grid_rejects_unsupported_source_and_scale_types(self):
        self.assertIsNone(dump_contract.expected_capture_grid_for_source(
            1160, 496, scale=1))
        self.assertIsNone(dump_contract.expected_capture_grid_for_source(
            1160, 496, scale=2))
        self.assertIsNone(dump_contract.expected_capture_grid_for_source(
            5121, 1080, scale=1))
        self.assertIsNone(dump_contract.expected_capture_grid_for_source(
            True, 1080, scale=1))
        for scale in (True, 0, 3, 2.0):
            with self.subTest(scale=scale), self.assertRaisesRegex(
                    ValueError, "scale must be exactly 1 or 2"):
                dump_contract.expected_capture_grid_for_source(
                    1920, 1080, scale=scale)

    def test_production_readers_reject_subcalibration_fixture_grid(self):
        document = copy.deepcopy(self.depth_input_region)
        document["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        document["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12,
        }
        with mock.patch.object(
                dump_contract, "_capture_grid_relation",
                self.production_capture_grid_relation), mock.patch.object(
                    dump_contract, "capture_grid_relation_for_source",
                    self.production_source_capture_grid_relation):
            with self.assertRaisesRegex(ValueError, "exact source-derived"):
                dump_contract.validate_depth_input_region_document(document)

            manifest = copy.deepcopy(self.manifest)
            self._set_manifest_capture_grid(manifest, 16, 12)
            with self.assertRaisesRegex(ValueError, "neither calibrated DAV2"):
                dump_contract.validate_v2_dump_manifest_document(manifest)


    @staticmethod
    def _pack_uint32_words(words):
        return struct.pack(f"<{len(words)}I", *words)

    def _active_text_mask_manifest(self, base_manifest=None, *, given_rows=None, mask_picture=None):
        """A manifest whose frame protects text: the mask, the plane and their artifacts.

        ``given_rows`` (first row, row count) makes the mask one the host was given, a text
        game's own text, in place of the mask network's whole picture.
        """
        manifest = copy.deepcopy(
            self.manifest if base_manifest is None else base_manifest)
        analysed = manifest["dimensions"]["analysis_source"]
        top, count = dump_contract._subtitle_mask_rows(
            analysed["width"], analysed["height"], given_rows)
        subtitle = {
            "mode": "text-mask-v1",
            "protection": dump_contract._SUBTITLE_PROTECTION,
            "mask_rows": {"top": top, "count": count, "given": given_rows is not None},
            "mask": (dump_contract._subtitle_mask_contract(mask_picture) if given_rows is None else
                     dump_contract._subtitle_given_mask_contract()),
            "plane": dump_contract._subtitle_plane_contract(),
            "artifacts": dict(dump_contract._SUBTITLE_ARTIFACT_FILES),
        }
        manifest["subtitle_conditioning"] = subtitle
        layouts = dump_contract._subtitle_artifact_layouts(
            analysed["width"], analysed["height"], given_rows)
        for role, (layout, byte_count) in layouts.items():
            if layout is not None:
                manifest["dimensions"][dump_contract._SUBTITLE_ARTIFACT_DIMENSIONS[role]] = layout
            manifest["artifacts"][dump_contract._SUBTITLE_ARTIFACT_FILES[role]] = {
                "available": True, "required": True,
                "stage": dump_contract._SUBTITLE_ARTIFACT_STAGES[role],
                "description": "authored test text-protection record",
                "sha256": "0" * 64, "byte_count": byte_count,
            }
        native = manifest["dimensions"]["source"]
        manifest["dimensions"]["render_source"] = dict(native)
        sidecar_bytes = {
            "subtitle_condition_params.json": len(json.dumps(
                dump_contract._subtitle_condition_metadata()).encode("utf-8")),
            "render_source.bin": (native["width"] * native["height"] *
                                  (8 if native["format_value"] == 10 else 4)),
        }
        for name, stage in dump_contract._SUBTITLE_SIDECAR_STAGES.items():
            manifest["artifacts"][name] = {
                "available": True, "required": True, "stage": stage,
                "description": "authored selected-map metadata", "sha256": "0" * 64,
                "byte_count": sidecar_bytes[name]}
        payload = json.dumps(subtitle).encode("utf-8")
        manifest["artifacts"]["subtitle_conditioning.json"]["sha256"] = (
            hashlib.sha256(payload).hexdigest())
        return manifest

    def test_text_mask_manifest_is_accepted_and_names_no_line_artifact(self):
        manifest = self._active_text_mask_manifest()
        summary = dump_contract.validate_v2_dump_manifest_document(manifest)
        subtitle = summary["subtitle_conditioning"]
        self.assertEqual(subtitle["mode"], "text-mask-v1")
        self.assertTrue(subtitle["live"])
        self.assertTrue(subtitle["subtitle_evidence_complete"])
        self.assertFalse(subtitle["mask_given"])
        self.assertEqual(subtitle["mask_rows"], {"top": 0, "count": 1080, "given": False})
        self.assertEqual(subtitle["artifact_files"], {
            "plane_state": "subtitle_plane_state.u32",
            "condition": "subtitle_condition_params.u32",
            "identity": "text_identity.u32",
            "band": "text_band.rgba16f",
            "scene_field": "shadow_final_parallax.f32",
        })
        self.assertEqual(manifest["dimensions"]["text_band"], {
            "width": 1920, "height": 1080,
            "format": "DXGI_FORMAT_R16G16B16A16_FLOAT", "format_value": 10})
        self.assertEqual(manifest["artifacts"]["subtitle_plane_state.u32"]["byte_count"], 160)
        self.assertEqual(manifest["artifacts"]["subtitle_condition_params.u32"]["byte_count"], 24)
        self.assertEqual(manifest["artifacts"]["text_identity.u32"]["byte_count"], 128)
        self.assertEqual(manifest["artifacts"]["text_band.rgba16f"]["byte_count"], 1920 * 1080 * 8)
        self.assertEqual(summary["position_authority"], [
            "shadow_final_parallax", "text_band", "subtitle_condition_params",
            "text_identity", "render_source"])
        matte = manifest["subtitle_conditioning"]["mask"]["matte"]
        self.assertEqual(matte["artifact"], "actual_draw_M.u32")
        self.assertNotIn("receipt_artifact", matte)

    def test_given_mask_rows_are_recorded_by_the_manifest_and_size_the_band(self):
        manifest = self._active_text_mask_manifest(given_rows=(640, 96))
        self.assertEqual(manifest["subtitle_conditioning"]["mask_rows"],
                         {"top": 640, "count": 96, "given": True})
        subtitle = dump_contract.validate_v2_dump_manifest_document(manifest)[
            "subtitle_conditioning"]
        self.assertTrue(subtitle["mask_given"])
        self.assertEqual(subtitle["mask_rows"], {"top": 640, "count": 96, "given": True})
        self.assertEqual(manifest["dimensions"]["text_band"]["height"], 96)
        self.assertEqual(manifest["artifacts"]["text_band.rgba16f"]["byte_count"], 1920 * 96 * 8)

        def set_rows(**rows):
            return lambda changed: changed["subtitle_conditioning"]["mask_rows"].update(rows)

        def network_band_sized(changed):
            # The band of a given mask has the given rows, never the whole picture's 1080.
            changed["dimensions"]["text_band"]["height"] = 1080
            changed["artifacts"]["text_band.rgba16f"]["byte_count"] = 1920 * 1080 * 8

        mutations = {
            "network-band-sized": (network_band_sized, "byte_count"),
            "network-band-dimension": (
                lambda changed: changed["dimensions"]["text_band"].update({"height": 1080}),
                "dimensions disagree"),
            "below-the-picture": (set_rows(top=1080 - 95), "inside the analysed picture"),
            "no-rows": (set_rows(count=0), "inside the analysed picture"),
            "negative-top": (set_rows(top=-1), "inside the analysed picture"),
            "not-given-elsewhere": (set_rows(given=False), "whole picture"),
            "given-not-boolean": (set_rows(given=1), "which rows its mask covers"),
            "float-rows": (set_rows(count=96.0), "which rows its mask covers"),
            "extra-key": (set_rows(text_rows_given=96), "which rows its mask covers"),
            "missing": (
                lambda changed: changed["subtitle_conditioning"].update({"mask_rows": None}),
                "which rows its mask covers"),
        }
        for name, (mutate, error) in mutations.items():
            with self.subTest(name=name):
                changed = self._active_text_mask_manifest(given_rows=(640, 96))
                mutate(changed)
                with self.assertRaisesRegex(ValueError, error):
                    dump_contract.validate_v2_dump_manifest_document(changed)
        # The mask network's rows are the whole picture and nothing else.
        network = self._active_text_mask_manifest()
        network["subtitle_conditioning"]["mask_rows"]["top"] = 1
        with self.assertRaisesRegex(ValueError, "whole picture"):
            dump_contract.validate_v2_dump_manifest_document(network)
        # A picture too large for a band is never given a mask.
        self.assertEqual(dump_contract._validate_subtitle_mask_rows(
            {"top": 0, "count": 16, "given": True}, 5120, 1080), (0, 16))
        with self.assertRaisesRegex(ValueError, "too large to have a band"):
            dump_contract._validate_subtitle_mask_rows(
                {"top": 0, "count": 16, "given": True}, 5121, 1080)

    def test_text_mask_manifest_rejects_provenance_role_and_layout_drift(self):
        def drop_first_mask_pass(manifest):
            del manifest["subtitle_conditioning"]["mask"]["shader_contract"]["source_specs"][0]

        def reorder_plane_passes(manifest):
            manifest["subtitle_conditioning"]["plane"]["shader_contract"]["source_specs"].reverse()

        mutations = {
            "retired-mode": (
                lambda manifest: manifest["subtitle_conditioning"].update(
                    {"mode": "subtitle-contours-v1"}),
                "unsupported subtitle-protection authority"),
            "protection": (
                lambda manifest: manifest["subtitle_conditioning"].update(
                    {"protection": "the rectangles of the lines found"}),
                "what it protects"),
            "extra-key": (
                lambda manifest: manifest["subtitle_conditioning"].update({"request": True}),
                "invalid subtitle-protection contract"),
            "model": (
                lambda manifest: manifest["subtitle_conditioning"]["mask"]["model"].update(
                    {"artifact_onnx_sha256": "0" * 64}),
                "mask-network provenance"),
            "matte": (
                lambda manifest: manifest["subtitle_conditioning"]["mask"]["matte"].update(
                    {"artifact": "subtitle_glyph_matte.u32"}),
                "mask-network provenance"),
            "mask-passes": (drop_first_mask_pass, "mask-network provenance"),
            "plane-state": (
                lambda manifest: manifest["subtitle_conditioning"]["plane"]["state"].update(
                    {"tag": 0}),
                "plane provenance"),
            "plane-counts": (
                lambda manifest: manifest["subtitle_conditioning"]["plane"]["state"].update(
                    {"count_area": "field content cells"}),
                "plane provenance"),
            "plane-rule": (
                lambda manifest: manifest["subtitle_conditioning"]["plane"]["rule"].update(
                    {"behind_text_divisor": 4}),
                "plane provenance"),
            "plane-passes": (reorder_plane_passes, "plane provenance"),
            "artifact-role": (
                lambda manifest: manifest["subtitle_conditioning"]["artifacts"].update(
                    {"plane_state": "wrong.u32"}),
                "artifact roles"),
            "artifact-stage": (
                lambda manifest: manifest["artifacts"]["subtitle_plane_state.u32"].update(
                    {"stage": "diagnostic only"}),
                "misattributes"),
            "state-bytes": (
                lambda manifest: manifest["artifacts"]["subtitle_plane_state.u32"].update(
                    {"byte_count": 164}),
                "byte_count"),
            "band-dimension": (
                lambda manifest: manifest["dimensions"]["text_band"].update({"height": 319}),
                "dimensions disagree"),
            "band-bytes": (
                lambda manifest: manifest["artifacts"]["text_band.rgba16f"].update(
                    {"byte_count": 1920 * 1080 * 4}),
                "byte_count"),
            "identity-words": (
                lambda manifest: manifest["dimensions"]["text_identity"].update(
                    {"word_count": 31}),
                "dimensions disagree"),
            "missing-sidecar": (
                lambda manifest: manifest["artifacts"].pop("render_source.bin"),
                "artifact descriptor"),
            "render-source": (
                lambda manifest: manifest["dimensions"]["render_source"].update({"width": 1}),
                "rendered source dimensions"),
            "second-field": (
                lambda manifest: manifest["dimensions"].update({
                    "shadow_base_final_parallax": dict(
                        manifest["dimensions"]["shadow_final_parallax"])}),
                "second scene field"),
            "retired-preview": (
                lambda manifest: manifest["artifacts"].update({
                    "shadow_final_parallax.png": {
                        "available": True, "required": False,
                        "stage": "retired preview", "description": "retired"}}),
                "retired schema-38 artifact"),
        }
        for name, (mutate, error) in mutations.items():
            with self.subTest(name=name):
                manifest = self._active_text_mask_manifest()
                mutate(manifest)
                with self.assertRaisesRegex(ValueError, error):
                    dump_contract.validate_v2_dump_manifest_document(manifest)

    def test_frame_without_text_protection_is_canonical_and_exposes_no_record(self):
        summary = dump_contract.validate_v2_dump_manifest_document(self.manifest)
        self.assertEqual(summary["subtitle_conditioning"], {
            "mode": "none", "live": False, "artifact_files": {},
            "subtitle_evidence_complete": False})
        self.assertEqual(summary["position_authority"], ["shadow_final_parallax"])
        for key, value in (("protection", "none"), ("mask", {}), ("plane", {}),
                           ("mask_rows", {"top": 0, "count": 1080, "given": False}),
                           ("artifacts", {"plane_state": "subtitle_plane_state.u32"})):
            changed = copy.deepcopy(self.manifest)
            changed["subtitle_conditioning"][key] = value
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "not canonical"):
                dump_contract.validate_v2_dump_manifest_document(changed)
        active = self._active_text_mask_manifest()
        for name in ("subtitle_plane_state.u32", "subtitle_condition_params.u32",
                     "text_identity.u32", "text_band.rgba16f",
                     "subtitle_condition_params.json", "render_source.bin"):
            changed = copy.deepcopy(self.manifest)
            changed["artifacts"][name] = active["artifacts"][name]
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "exposes text-protection"):
                dump_contract.validate_v2_dump_manifest_document(changed)
        misattributed = copy.deepcopy(self.manifest)
        misattributed["artifacts"]["subtitle_conditioning.json"]["stage"] = "subtitle conditioning authority"
        with self.assertRaisesRegex(ValueError, "misattributes subtitle_conditioning.json"):
            dump_contract.validate_v2_dump_manifest_document(misattributed)

    def test_band_layout_is_native_display_colour_or_one_pixel(self):
        layouts = dump_contract._subtitle_artifact_layouts(1920, 1080)
        self.assertEqual(set(layouts), {"plane_state", "condition", "identity", "band"})
        self.assertEqual(layouts["plane_state"], (None, 160))
        self.assertEqual(layouts["band"][0]["height"], 1080)
        # Every source's band is the whole picture, whatever its shape.
        self.assertEqual(dump_contract._subtitle_artifact_layouts(1280, 200)["band"][0]["height"], 200)
        self.assertEqual(dump_contract._subtitle_artifact_layouts(1080, 1920)["band"][0]["height"], 1920)
        # A mask the host was given has a band of its own rows.
        given = dump_contract._subtitle_artifact_layouts(1920, 1080, (640, 96))["band"]
        self.assertEqual((given[0]["width"], given[0]["height"], given[1]), (1920, 96, 1920 * 96 * 8))
        with self.assertRaisesRegex(ValueError, "inside the analysed picture"):
            dump_contract._subtitle_artifact_layouts(1920, 1080, (1000, 96))
        too_large = dump_contract._subtitle_artifact_layouts(5121, 1080)["band"]
        self.assertEqual((too_large[0]["width"], too_large[0]["height"], too_large[1]), (1, 1, 8))
        for extent in ((0, 1080), (1920, 0), (1920.0, 1080), (True, 1080), (None, None)):
            with self.subTest(extent=extent), self.assertRaisesRegex(ValueError, "source extent"):
                dump_contract._subtitle_artifact_layouts(*extent)

    @staticmethod
    def _valid_plane_state_words(*, frame=41, generation=17, timestamp=1000001,
                                 source=(1920, 1080), field=(770, 434), content=None,
                                 protected=True, usable=True, invalid_probe=0, covered=None):
        """The 40 words of a text plane's state.

        ``usable`` says the observation's mask and depth are both usable; ``protected`` that
        at least one pixel is protected and held at the plane.
        """
        content = (0, 0, *field) if content is None else content
        protected = bool(protected and usable)
        # A plane can stay above a goal of zero while it follows it. A usable observation
        # that protects nothing has no plane at all.
        target = struct.unpack("<I", struct.pack("<f", 0.0 if usable and not protected else 0.00075))[0]
        limit = struct.unpack("<I", struct.pack("<f", 0.04))[0]
        covered = max(int(protected), invalid_probe) if covered is None else covered
        words = [dump_contract.SUBTITLE_PLANE_STATE_SCHEMA, dump_contract.SUBTITLE_PLANE_STATE_TAG,
                 int(usable), int(protected), frame & 0xffffffff, frame >> 32,
                 generation & 0xffffffff, generation >> 32, timestamp & 0xffffffff, timestamp >> 32,
                 *source, *field, 0, 0, *content, 0, 0, 0, 0,
                 1, 8, 0, target, timestamp & 0xffffffff, timestamp >> 32, 0, 0, 0, 0,
                 0, 0, limit, covered, 0, invalid_probe]
        assert len(words) == 40
        return words

    @staticmethod
    def _plane_context(*, source=(1920, 1080), field=(770, 434), content=None):
        return {"matched_frame_id": 41, "analysis_generation": 17,
                "source_width": source[0], "source_height": source[1],
                "field_width": field[0], "field_height": field[1],
                "tensor_content": (0, 0, *field) if content is None else content,
                "expected_observation_timestamp_us": 1000001}

    @staticmethod
    def _valid_identity_words(*, frame=41, generation=17, timestamp=1000001,
                              source=(1920, 1080), field=(770, 434), content=None,
                              mask_current=True, given_rows=None):
        """The 32 words that name the observation a text mask is of.

        Words 10..11 are the rows the mask covers: the whole picture, or ``given_rows``.
        """
        content = (0, 0, *field) if content is None else content
        band_top, band_height = given_rows or (0, source[1])
        words = [dump_contract.SUBTITLE_IDENTITY_SCHEMA, dump_contract.SUBTITLE_IDENTITY_TAG,
                 int(mask_current), 0, frame & 0xffffffff, frame >> 32,
                 generation & 0xffffffff, generation >> 32,
                 *source, band_top, band_height, *field, 0, 0, *content,
                 timestamp & 0xffffffff, timestamp >> 32, dump_contract.SUBTITLE_IDENTITY_RECIPE,
                 int(mask_current), *([0] * 8)]
        assert len(words) == 32
        return words

    @staticmethod
    def _identity_context(*, source=(1920, 1080), field=(770, 434), content=None):
        return {"evidence_frame_id": 41, "analysis_generation": 17,
                "source_width": source[0], "source_height": source[1],
                "field_width": field[0], "field_height": field[1],
                "tensor_content": (0, 0, *field) if content is None else content,
                "observation_timestamp_us": 1000001}

    def test_plane_state_says_whether_pixels_are_protected_and_names_no_line(self):
        state = dump_contract.validate_subtitle_plane_snapshot(
            self._pack_uint32_words(self._valid_plane_state_words()), **self._plane_context())
        self.assertTrue(state["current_valid"])
        self.assertTrue(state["protected"])
        self.assertEqual((state["current_slot_mask"], state["current_count"]), (1, 1))
        self.assertEqual(state["adaptive"]["covered_count"], 1)
        for retired in ("current_rectangles", "current_ribbon_mask", "cover_geometry_verified",
                        "history_reset_mask", "warmup_packed", "warmup_remaining"):
            self.assertNotIn(retired, state)
        nothing = dump_contract.validate_subtitle_plane_snapshot(
            self._pack_uint32_words(self._valid_plane_state_words(protected=False)),
            **self._plane_context())
        self.assertTrue(nothing["current_valid"])
        self.assertFalse(nothing["protected"])
        self.assertEqual(nothing["current_count"], 0)
        unusable = dump_contract.validate_subtitle_plane_snapshot(
            self._pack_uint32_words(self._valid_plane_state_words(usable=False)),
            **self._plane_context())
        self.assertFalse(unusable["current_valid"])
        self.assertFalse(unusable["protected"])

    def test_plane_state_header_names_its_exact_observation_and_keeps_reserved_words_zero(self):
        good = self._valid_plane_state_words()
        for index in (0, 1, *range(4, 24)):
            changed = good.copy()
            changed[index] ^= 1
            with self.subTest(word=index), self.assertRaises(ValueError):
                dump_contract.validate_subtitle_plane_snapshot(
                    self._pack_uint32_words(changed), **self._plane_context())
        for index in (20, 21, 22, 23):
            for value in (1, 2, 8, 0xffffffff):
                changed = good.copy()
                changed[index] = value
                with self.subTest(word=index, value=value), self.assertRaisesRegex(ValueError, "reserved words"):
                    dump_contract.validate_subtitle_plane_snapshot(
                        self._pack_uint32_words(changed), **self._plane_context())
        payload = self._pack_uint32_words(good)
        for bad in (payload[:-4], payload + bytes(4), list(good)):
            with self.subTest(kind=type(bad).__name__, length=len(bad)), self.assertRaises(ValueError):
                dump_contract.validate_subtitle_plane_snapshot(bad, **self._plane_context())
        for key, value in (("matched_frame_id", 42), ("analysis_generation", 18),
                           ("source_width", 1921), ("field_height", 433),
                           ("tensor_content", (1, 0, 770, 434)),
                           ("expected_observation_timestamp_us", 1000002)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                dump_contract.validate_subtitle_plane_snapshot(
                    payload, **{**self._plane_context(), key: value})

    def test_plane_state_rejects_unknown_flags_and_more_than_one_protected_word(self):
        for flags, protected in ((2, 1), (3, 1), (0, 1), (1, 2), (1, 3), (1, 255), (1, 0xffffffff)):
            words = self._valid_plane_state_words()
            words[2:4] = [flags, protected]
            with self.subTest(flags=flags, protected=protected), self.assertRaisesRegex(
                    ValueError, "flags/protected word"):
                dump_contract.validate_subtitle_plane_snapshot(
                    self._pack_uint32_words(words), **self._plane_context())

    def test_plane_state_accepts_independent_held_or_disarmed_plane_clock(self):
        for accepted_clock, flags in ((999900, 8), (0, 0)):
            words = self._valid_plane_state_words()
            words[25], words[28], words[29] = flags, accepted_clock, 0
            state = dump_contract.validate_subtitle_plane_snapshot(
                self._pack_uint32_words(words), **self._plane_context())
            self.assertEqual(state["observation_timestamp_us"], 1000001)
            self.assertEqual(state["adaptive"]["accepted_observation_timestamp_us"], accepted_clock)
            self.assertEqual(state["current_count"], 1)

    def test_plane_presented_flag_survives_a_dropped_clock_but_is_not_an_empty_state(self):
        for flags, clock in ((24, 999900), (16, 0)):
            words = self._valid_plane_state_words()
            words[25], words[28], words[29] = flags, clock, 0
            state = dump_contract.validate_subtitle_plane_snapshot(
                self._pack_uint32_words(words), **self._plane_context())
            self.assertTrue(state["adaptive"]["presented_active"])
        words = self._valid_plane_state_words(protected=False)
        self.assertTrue(dump_contract._subtitle_ui_empty_has_no_hidden_plane(tuple(words)))
        words[25] |= coordinate.TEXT_MASK.plane_adaptive_presented_flag
        self.assertFalse(dump_contract._subtitle_ui_empty_has_no_hidden_plane(tuple(words)))

    def test_plane_tail_flags_clocks_levels_and_counts_are_canonical(self):
        float_bits = lambda value: struct.unpack("<I", struct.pack("<f", value))[0]
        faults = ((24, 2), (25, 16), (25, 1), (25, 9), (25, 3), (26, 21), (27, 0x7fc00000),
                  (27, float_bits(-0.001)), (27, float_bits(0.05)), (28, 0),
                  (30, 1), (31, 1), (32, 1), (34, 1), (34, 21), (35, 21), (36, float_bits(0.039)),
                  (37, 1920 * 1080 + 1), (38, 2), (39, 2), (25, 12))
        for index, value in faults:
            words = self._valid_plane_state_words()
            words[index] = value
            with self.subTest(word=index, value=value), self.assertRaisesRegex(ValueError, "adaptive UI"):
                dump_contract.validate_subtitle_plane_snapshot(
                    self._pack_uint32_words(words), **self._plane_context())
        for flagged, offset in ((10, 32),):
            words = self._valid_plane_state_words()
            words[25], words[offset] = flagged, 1000002
            with self.subTest(flags=flagged), self.assertRaisesRegex(ValueError, "adaptive UI"):
                dump_contract.validate_subtitle_plane_snapshot(
                    self._pack_uint32_words(words), **self._plane_context())

    def test_plane_counts_are_source_pixels_of_the_whole_picture(self):
        field_cells, source_pixels = 770 * 434, 1920 * 1080

        def validate(covered, conflicts=0, invalid=0, capped=False):
            words = self._valid_plane_state_words(covered=covered)
            words[38], words[39] = conflicts, invalid
            if capped:
                words[25] |= 4
            return dump_contract.validate_subtitle_plane_snapshot(
                self._pack_uint32_words(words), **self._plane_context())

        # More protected pixels than the field has cells, up to every pixel of the picture.
        self.assertEqual(validate(field_cells + 1)["adaptive"]["covered_count"], field_cells + 1)
        validate(source_pixels)
        with self.assertRaisesRegex(ValueError, "adaptive UI range, clock, or count"):
            validate(source_pixels + 1)
        # No plane level clears more than a fifth of the text: the capped flag follows.
        validate(1000, conflicts=200)
        with self.assertRaisesRegex(ValueError, "capped-conflict"):
            validate(1000, conflicts=201)
        validate(1000, conflicts=201, capped=True)
        with self.assertRaisesRegex(ValueError, "capped-conflict"):
            validate(1000, conflicts=200, capped=True)
        # Or more than a fiftieth of the picture's source pixels.
        validate(source_pixels, conflicts=source_pixels // 50)
        with self.assertRaisesRegex(ValueError, "capped-conflict"):
            validate(source_pixels, conflicts=source_pixels // 50 + 1)
        validate(source_pixels, conflicts=source_pixels // 50 + 1, capped=True)
        # A fiftieth of the field's cells is not the limit.
        validate(source_pixels // 5, conflicts=field_cells // 50 + 1)
        validate(1000, invalid=1000)
        with self.assertRaisesRegex(ValueError, "adaptive UI range, clock, or count"):
            validate(1000, invalid=1001)
        with self.assertRaisesRegex(ValueError, "adaptive UI range, clock, or count"):
            validate(1000, conflicts=1001, capped=True)

    def test_plane_contract_describes_the_rule_and_the_three_records(self):
        plane = dump_contract._subtitle_plane_contract()
        self.assertEqual(set(plane), {"state", "condition", "identity", "rule", "shader_contract"})
        state = plane["state"]
        self.assertEqual((state["word_count"], state["tail_offset"], state["tail_word_count"]),
                         (40, 24, 16))
        self.assertEqual(state["tail_known_flags"], 28)
        self.assertEqual(state["count_unit"], "protected source pixels")
        self.assertEqual(state["count_area"], "source width times source height")
        self.assertEqual((plane["condition"]["word_count"], plane["condition"]["active_value"]), (6, 2))
        self.assertEqual((plane["identity"]["schema"], plane["identity"]["word_count"],
                          plane["identity"]["recipe"]), (5, 32, 27))
        self.assertEqual(plane["identity"]["tag"], 0x35544353)
        rule = plane["rule"]
        self.assertEqual(rule["maximum_plane_source_u"], dump_contract._float32(0.04))
        self.assertEqual((rule["clearance_per_eye_source_pixels"], rule["behind_text_divisor"],
                          rule["behind_picture_divisor"]), (2, 5, 50))
        self.assertEqual((rule["smoothing_time_constant_ms"],
                          rule["slew_per_eye_source_pixels_per_second"],
                          rule["longest_tick_ms"]), (100, 30, 50))
        self.assertEqual(rule["first_visible"], "takes its goal at once")
        self.assertEqual(rule["new_line"], "under seven tenths of its text pixels within a pixel of a text pixel "
                         "of the observation before, or of that observation's within a pixel of one of its own "
                         "(a logo's only when neither has text), takes its goal at once")
        self.assertEqual([spec["entrypoint"] for spec in plane["shader_contract"]["source_specs"]],
                         ["begin_main", "count_main", "resolve_main"])
        mask = dump_contract._subtitle_mask_contract()
        self.assertEqual(set(mask), {"contract_schema", "model", "matte", "shader_contract"})
        self.assertEqual(mask["model"]["name"], coordinate.TEXT_MASK.logical_model)
        self.assertEqual([spec["source_file"] for spec in mask["shader_contract"]["source_specs"]],
                         ["host_sbs_text_mask_preprocess_cs.hlsl", "host_sbs_text_mask_cs.hlsl"])

    def test_mask_record_names_the_shape_its_frame_was_read_at(self):
        # A frame read at another of the network's shapes is recorded at that shape; a shape it does
        # not have is no known record.
        default = dump_contract._subtitle_mask_contract()
        self.assertEqual(default["model"]["input"]["shape"][2:], [544, 960])
        portrait = dump_contract._subtitle_mask_contract((832, 608))
        self.assertEqual(portrait["model"]["input"]["shape"][2:], [608, 832])
        self.assertEqual(portrait["model"]["output"]["shape"][2:], [608, 832])
        self.assertEqual(dump_contract._subtitle_mask_picture_shape(portrait), (832, 608))
        odd = dump_contract._subtitle_mask_contract((800, 600))
        self.assertIsNone(dump_contract._subtitle_mask_picture_shape(odd))
        self.assertNotEqual(odd, dump_contract._subtitle_mask_contract(
            dump_contract._subtitle_mask_picture_shape(odd)))

    def test_mask_shape_follows_the_portrait_window_on_a_landscape_desktop(self):
        with tempfile.TemporaryDirectory() as temporary:
            base, _, _ = self._write_synthetic_roi_geometry_dump(Path(temporary), fused=True)
        # The desktop is 960x540, but the network reads the 300x434 window.
        window = self._active_text_mask_manifest(base, mask_picture=(608, 832))
        dump_contract.validate_v2_dump_manifest_document(window)
        desktop = self._active_text_mask_manifest(base, mask_picture=(960, 544))
        with self.assertRaisesRegex(ValueError, "mask-network shape does not fit analysis_source"):
            dump_contract.validate_v2_dump_manifest_document(desktop)
        given = self._active_text_mask_manifest(base, given_rows=(300, 96))
        dump_contract.validate_v2_dump_manifest_document(given)

    def test_mask_shape_hold_matches_the_host(self):
        header = (REPO / "src/model_manager.h").read_text(encoding="utf-8")
        hold = re.search(r"\btext_mask_shape_hold\s*=\s*([0-9.]+)\s*;", header)
        self.assertIsNotNone(hold)
        self.assertEqual(dump_contract._TEXT_MASK_SHAPE_HOLD, float(hold.group(1)))

    def test_mask_shape_hold_expires_at_the_log_distance_boundary(self):
        # Both widths favour 960x544. The 832x608 hold expires between them.
        self.assertTrue(dump_contract._subtitle_mask_shape_fits((832, 608), 1569, 1000))
        self.assertFalse(dump_contract._subtitle_mask_shape_fits((832, 608), 1570, 1000))
        self.assertTrue(dump_contract._subtitle_mask_shape_fits((960, 544), 1570, 1000))

    def test_plane_goal_is_not_an_instantaneous_floor_of_the_applied_plane(self):
        for width, height, lower_bits in ((854, 480, 0x3c197ae7),
                                           (2536, 1427, 0x3b4ebcf8),
                                           (1920, 1080, 0x3b888888)):
            words = self._valid_plane_state_words(source=(width, height))
            words[26], words[27] = 2, lower_bits
            context = self._plane_context(source=(width, height))
            decoded = dump_contract.validate_subtitle_plane_snapshot(
                self._pack_uint32_words(words), **context)
            self.assertEqual(decoded["adaptive"]["current_entry_requirement_level"], 2)
            self.assertNotIn("retreat_time_constant_ms", decoded["adaptive"])
            words[27] -= 1
            # Text that stays may be below its current goal while the plane follows it.
            dump_contract.validate_subtitle_plane_snapshot(self._pack_uint32_words(words), **context)
            words[26] = (width + 99) // 100
            words[27] = struct.unpack("<I", struct.pack("<f", .04))[0]
            dump_contract.validate_subtitle_plane_snapshot(self._pack_uint32_words(words), **context)
            words[27] -= 1
            dump_contract.validate_subtitle_plane_snapshot(self._pack_uint32_words(words), **context)
            words[27] = struct.unpack("<I", struct.pack("<f", .05))[0]
            with self.assertRaisesRegex(ValueError, "adaptive UI range"):
                dump_contract.validate_subtitle_plane_snapshot(self._pack_uint32_words(words), **context)

    def test_plane_state_without_a_tail_is_zero_and_protects_nothing(self):
        words = self._valid_plane_state_words(protected=False)
        words[24:] = [0] * 16
        dump_contract.validate_subtitle_plane_snapshot(
            self._pack_uint32_words(words), **self._plane_context())
        for index in range(25, 40):
            changed = words.copy()
            changed[index] = 1
            with self.subTest(word=index), self.assertRaisesRegex(ValueError, "inactive adaptive"):
                dump_contract.validate_subtitle_plane_snapshot(
                    self._pack_uint32_words(changed), **self._plane_context())
        words[3] = 1
        with self.assertRaisesRegex(ValueError, "active adaptive UI tail"):
            dump_contract.validate_subtitle_plane_snapshot(
                self._pack_uint32_words(words), **self._plane_context())

    def test_condition_holds_text_at_the_applied_plane_with_count_one_and_no_kind(self):
        plane = dump_contract.validate_subtitle_plane_snapshot(
            self._pack_uint32_words(self._valid_plane_state_words()), **self._plane_context())
        params = [4, coordinate.TEXT_MASK.condition_param_tag, 1, 0, 2, plane["target_bits"]]
        self.assertEqual(dump_contract.validate_subtitle_condition_words(
            self._pack_uint32_words(params), plane_state=plane, geometry_ready=True), tuple(params))
        for index, value in ((0, 3), (1, 0), (2, 0), (2, 2), (3, 1), (3, 2),
                             (4, 1), (4, 3), (5, plane["target_bits"] ^ 1)):
            changed = params.copy()
            changed[index] = value
            with self.subTest(word=index), self.assertRaisesRegex(ValueError, "SCP4"):
                dump_contract.validate_subtitle_condition_words(
                    self._pack_uint32_words(changed), plane_state=plane, geometry_ready=True)
        with self.assertRaisesRegex(ValueError, "positive zero"):
            dump_contract.validate_subtitle_condition_words(
                self._pack_uint32_words(params), plane_state=plane, geometry_ready=False)

    def test_condition_is_fresh_tagged_positive_zero_when_nothing_is_held(self):
        inactive = [4, coordinate.TEXT_MASK.condition_param_tag, 0, 0, 0, 0]
        states = {
            "nothing-protected": self._valid_plane_state_words(protected=False),
            "unusable": self._valid_plane_state_words(usable=False),
            "sample-not-a-number": self._valid_plane_state_words(invalid_probe=1),
        }
        for name, words in states.items():
            plane = dump_contract.validate_subtitle_plane_snapshot(
                self._pack_uint32_words(words), **self._plane_context())
            with self.subTest(state=name):
                dump_contract.validate_subtitle_condition_words(
                    self._pack_uint32_words(inactive), plane_state=plane, geometry_ready=True)
                for index in range(2, 6):
                    for value in (1, 0x80000000):
                        changed = inactive.copy()
                        changed[index] = value
                        with self.assertRaisesRegex(ValueError, "positive zero"):
                            dump_contract.validate_subtitle_condition_words(
                                self._pack_uint32_words(changed), plane_state=plane,
                                geometry_ready=True)
                with self.assertRaisesRegex(ValueError, "schema/tag"):
                    dump_contract.validate_subtitle_condition_words(
                        bytes(24), plane_state=plane, geometry_ready=True)

    def test_plane_and_identity_cover_all_calibrated_source_shapes_and_native_grids(self):
        for source_width, source_height, logical_width, logical_height in PRODUCTION_SOURCE_PROFILE_CASES:
            for multiplier in (1, 2):
                source = (source_width, source_height)
                field = (logical_width * multiplier, logical_height * multiplier)
                with self.subTest(source=source, field=field):
                    plane_words = self._valid_plane_state_words(source=source, field=field, protected=False)
                    state = dump_contract.validate_subtitle_plane_snapshot(
                        self._pack_uint32_words(plane_words),
                        **self._plane_context(source=source, field=field))
                    self.assertEqual((state["field_width"], state["field_height"]), field)
                    self.assertNotIn("roi_top", state)
                    identity_words = self._valid_identity_words(source=source, field=field)
                    identity = dump_contract.validate_subtitle_identity_words(
                        self._pack_uint32_words(identity_words),
                        **self._identity_context(source=source, field=field))
                    self.assertNotIn("roi_top", identity)
                    self.assertEqual(identity["band_top"] + identity["band_height"], source_height)
                    # The two words after the field extent are reserved: no row interval of
                    # the field is accepted in them.
                    for word in (14, 15):
                        for value in (1, field[1]):
                            changed = plane_words.copy()
                            changed[word] = value
                            with self.assertRaisesRegex(ValueError, "reserved identity"):
                                dump_contract.validate_subtitle_plane_snapshot(
                                    self._pack_uint32_words(changed),
                                    **self._plane_context(source=source, field=field))
                            changed = identity_words.copy()
                            changed[word] = value
                            with self.assertRaisesRegex(ValueError, "SCT5 identity"):
                                dump_contract.validate_subtitle_identity_words(
                                    self._pack_uint32_words(changed),
                                    **self._identity_context(source=source, field=field))

    def test_identity_names_the_observation_word_for_word(self):
        good = self._valid_identity_words()
        identity = dump_contract.validate_subtitle_identity_words(
            self._pack_uint32_words(good), **self._identity_context())
        self.assertTrue(identity["mask_current"])
        self.assertEqual((identity["band_top"], identity["band_height"]), (0, 1080))
        self.assertEqual(identity["words"], tuple(good))
        for index in range(32):
            changed = good.copy()
            changed[index] ^= 1
            with self.subTest(word=index), self.assertRaisesRegex(ValueError, "SCT5 identity"):
                dump_contract.validate_subtitle_identity_words(
                    self._pack_uint32_words(changed), **self._identity_context())
        payload = self._pack_uint32_words(good)
        for bad in (payload[:-4], payload + bytes(4), list(good)):
            with self.subTest(kind=type(bad).__name__, length=len(bad)), self.assertRaises(ValueError):
                dump_contract.validate_subtitle_identity_words(bad, **self._identity_context())
        for key, value in (("evidence_frame_id", 40), ("analysis_generation", 18),
                           ("observation_timestamp_us", 1000002), ("source_width", 1921),
                           ("source_height", 1081), ("field_width", 771),
                           ("tensor_content", (1, 0, 770, 434))):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "SCT5 identity"):
                dump_contract.validate_subtitle_identity_words(
                    payload, **{**self._identity_context(), key: value})
        for key in ("evidence_frame_id", "observation_timestamp_us"):
            with self.subTest(zero=key), self.assertRaisesRegex(ValueError, "no frame, source time"):
                dump_contract.validate_subtitle_identity_words(
                    payload, **{**self._identity_context(), key: 0})

    def test_identity_names_the_rows_of_a_given_mask(self):
        given = self._valid_identity_words(given_rows=(640, 96))
        self.assertEqual(given[10:12], [640, 96])
        identity = dump_contract.validate_subtitle_identity_words(
            self._pack_uint32_words(given), **self._identity_context(), given_rows=(640, 96))
        self.assertEqual((identity["band_top"], identity["band_height"]), (640, 96))
        # The rows are the given ones exactly: neither the whole picture nor other rows.
        with self.assertRaisesRegex(ValueError, "SCT5 identity"):
            dump_contract.validate_subtitle_identity_words(
                self._pack_uint32_words(given), **self._identity_context())
        with self.assertRaisesRegex(ValueError, "SCT5 identity"):
            dump_contract.validate_subtitle_identity_words(
                self._pack_uint32_words(self._valid_identity_words()),
                **self._identity_context(), given_rows=(640, 96))
        with self.assertRaisesRegex(ValueError, "SCT5 identity"):
            dump_contract.validate_subtitle_identity_words(
                self._pack_uint32_words(given), **self._identity_context(), given_rows=(640, 112))
        with self.assertRaisesRegex(ValueError, "inside the analysed picture"):
            dump_contract.validate_subtitle_identity_words(
                self._pack_uint32_words(given), **self._identity_context(), given_rows=(1000, 96))

    def test_identity_mask_word_says_only_that_the_mask_is_current(self):
        absent = self._valid_identity_words(mask_current=False)
        identity = dump_contract.validate_subtitle_identity_words(
            self._pack_uint32_words(absent), **self._identity_context())
        self.assertFalse(identity["mask_current"])
        for first, copy_word in ((1, 0), (0, 1), (2, 2)):
            changed = absent.copy()
            changed[2], changed[23] = first, copy_word
            with self.subTest(word2=first, word23=copy_word), self.assertRaisesRegex(
                    ValueError, "SCT5 identity"):
                dump_contract.validate_subtitle_identity_words(
                    self._pack_uint32_words(changed), **self._identity_context())
        # A picture too large for the mask cannot have a current one.
        large = {"source": (5121, 1080)}
        dump_contract.validate_subtitle_identity_words(
            self._pack_uint32_words(self._valid_identity_words(mask_current=False, **large)),
            **self._identity_context(**large))
        with self.assertRaisesRegex(ValueError, "too large"):
            dump_contract.validate_subtitle_identity_words(
                self._pack_uint32_words(self._valid_identity_words(**large)),
                **self._identity_context(**large))

    def test_production_plane_state_cannot_inherit_a_tail_of_another_mode(self):
        words = self._valid_plane_state_words()
        with self.assertRaisesRegex(ValueError, "invalid joint plane mode"):
            dump_contract._validate_adaptive_ui_tail(
                tuple(words), 1920, 1080, joint_plane_mode=0)


    def test_window_profile_selection_is_exact_and_has_stable_ties(self):
        plan = dump_contract._plan_host_sbs_v2_window_region
        for _, _, cw, ch in PRODUCTION_SOURCE_PROFILE_CASES:
            # Every coarse aspect fits exactly on this desktop, including portrait profiles.
            rect = (1, 1, 1 + cw, 1 + ch)
            with self.subTest(profile=(cw, ch)):
                self.assertEqual(plan(rect, 1920, 1080, 2 * cw, 2 * ch),
                                 (rect, (0, 0, 2 * cw, 2 * ch), 0.0))
        square = (20, 10, 532, 522)
        for desktop in ((1920, 1080), (1536, 2048)):
            self.assertEqual(plan(square, *desktop, 868, 868),
                             (square, (0, 0, 868, 868), 0.0))
            self.assertIsNone(plan(square, *desktop, 1148, 868))
            self.assertIsNone(plan(square, *desktop, 868, 1148))
        # A one-row region uses exactly one row on every landscape profile. Prefer
        # the desktop on a tie, then calibration order if the desktop is portrait.
        strip = (1, 2, 1401, 3)
        self.assertIsNotNone(plan(strip, 2048, 1536, 1148, 868))
        self.assertIsNone(plan(strip, 2048, 1536, 1540, 868))
        self.assertIsNotNone(plan(strip, 1536, 2048, 1540, 868))
        self.assertIsNone(plan(strip, 1536, 2048, 1148, 868))
        self.assertIsNone(plan((0, 0, 400, 400), 1160, 496, 868, 868))
        self.assertIsNone(plan((0, 0, 1920, 1080), 1920, 1080, 1540, 868))
        self.assertIsNone(plan((-1, 0, 449, 800), 1920, 1080, 868, 1540))

    def test_depth_input_region_accepts_real_integer_floor_roi_and_float32_fitter(self):
        region = copy.deepcopy(self.depth_input_region)
        region["mode"] = "window-region"
        region["authorization"] = {
            "authority_kind": "chromium-video",
            "observer_generation": 901,
            "hwnd": "0x60736",
            "process_id": 34056,
            "document_id": -28681,
            "video_id": -28624,
        }
        coordinate_space = region["coordinate_space"]
        coordinate_space["source_extent_px"] = {"width": 3840, "height": 2160}
        coordinate_space["semantic_rect_px"] = {
            "left": 277, "top": 415, "right": 2813, "bottom": 1842,
        }
        coordinate_space["inference_rect_px"] = {
            "left": 277, "top": 415, "right": 2813, "bottom": 1842,
        }
        plan = dump_contract._plan_host_sbs_v2_window_region(
            (277, 415, 2813, 1842), 3840, 2160, 770, 434)
        self.assertIsNotNone(plan)
        _, content, padding = plan
        region["analysis"].update({
            "analysis_generation": 17,
            "input_domain_reset": True,
            "tensor_content_rect_px": dict(zip(
                ("left", "top", "right", "bottom"), content)),
            "padded_area_fraction": padding,
            "fit_method":
                "centered-integer-contain-with-edge-replicated-excluded-padding",
            "crop_method": "direct retained-source rectangle sampling",
            "scene_analysis_domain": "inference-rectangle-only",
        })
        runtime_scale, vertical_slope = dump_contract._roi_renderer_constants(
            (277, 415, 2813, 1842), 3840, 2160, content)
        region["renderer"].update({
            "final_parallax_units": "roi-local-source-u",
            "full_source_parallax_scale": runtime_scale,
            "outside": {
                "construction": "signed soft-threshold collar",
                "horizontal_slope_source_u_per_source_u": 0.5,
                "vertical_slope_source_u_per_source_v": vertical_slope,
                "beyond_collar": "exact zero parallax",
            },
        })

        decoded = dump_contract.validate_depth_input_region_document(
            region, matched_frame_id=41, source_width=3840, source_height=2160,
            tensor_width=770, tensor_height=434)
        self.assertEqual(decoded["inference_width"], 2536)
        self.assertEqual(decoded["tensor_content_rect"], content)
        self.assertEqual(decoded["padded_area_fraction"], padding)
        self.assertEqual(decoded["analysis_generation"], 17)
        self.assertEqual(decoded["authorization"]["observer_generation"], 901)
        self.assertNotEqual(
            decoded["authorization"]["observer_generation"],
            decoded["analysis_generation"])
        self.assertEqual(
            dump_contract._fit_host_sbs_v2_depth_tensor_shape(1160, 496),
            (1008, 434))
        self.assertEqual(
            dump_contract._fit_host_sbs_v2_depth_tensor_shape(496, 872),
            (434, 756))

        foreground = copy.deepcopy(region)
        foreground["authorization"].update({
            "authority_kind": "foreground-client",
            "document_id": 0,
            "video_id": 0,
        })
        foreground_decoded = dump_contract.validate_depth_input_region_document(
            foreground, matched_frame_id=41, source_width=3840, source_height=2160,
            tensor_width=770, tensor_height=434)
        self.assertEqual(
            foreground_decoded["authorization"]["authority_kind"],
            "foreground-client")

        forged_foreground = copy.deepcopy(foreground)
        forged_foreground["authorization"]["video_id"] = -28624
        with self.assertRaisesRegex(ValueError, "foreground authority carries DOM identity"):
            dump_contract.validate_depth_input_region_document(forged_foreground)

        moved = copy.deepcopy(region)
        moved["coordinate_space"]["inference_rect_px"]["left"] += 1
        moved["coordinate_space"]["inference_rect_px"]["right"] += 1
        with self.assertRaisesRegex(ValueError, "deterministic authenticated integer contain fit"):
            dump_contract.validate_depth_input_region_document(moved)

        high_plan = dump_contract._plan_host_sbs_v2_window_region(
            (277, 415, 2813, 1842), 3840, 2160, 1540, 868)
        self.assertIsNotNone(high_plan)
        _, high_content, high_padding = high_plan
        self.assertEqual(high_content, tuple(2 * value for value in content))
        self.assertEqual(high_padding, padding)
        high_region = copy.deepcopy(region)
        high_region["analysis"]["tensor_extent_px"] = {
            "width": 1540, "height": 868}
        high_region["analysis"]["tensor_content_rect_px"] = dict(zip(
            ("left", "top", "right", "bottom"), high_content))
        high_region["analysis"]["padded_area_fraction"] = high_padding
        _, high_vertical_slope = dump_contract._roi_renderer_constants(
            (277, 415, 2813, 1842), 3840, 2160, high_content)
        high_region["renderer"]["outside"][
            "vertical_slope_source_u_per_source_v"] = high_vertical_slope
        high_decoded = dump_contract.validate_depth_input_region_document(
            high_region, matched_frame_id=41, source_width=3840, source_height=2160,
            tensor_width=1540, tensor_height=868)
        self.assertEqual(high_decoded["tensor_content_rect"], high_content)
        self.assertIsNone(dump_contract._plan_host_sbs_v2_window_region(
            (277, 415, 2813, 1842), 3840, 2160, 1568, 868))

    def test_depth_input_region_rejects_forged_tensor_content_scale_slope_and_identity(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._write_synthetic_roi_geometry_dump(root)
            valid = json.loads((root / "depth_input_region.json").read_text())
            mutations = {
                "unknown-key": (lambda value: value.update({"future": 1}), "unknown layout"),
                "noncanonical-hwnd": (
                    lambda value: value["authorization"].update({"hwnd": "0xabcdef"}),
                    "canonical uppercase hexadecimal"),
                "wrong-tensor": (
                    lambda value: value["analysis"]["tensor_extent_px"].update({"width": 756}),
                    "does not match the exact source-derived"),
                "wrong-content": (
                    lambda value: value["analysis"]["tensor_content_rect_px"].update(
                        {"top": value["analysis"]["tensor_content_rect_px"]["top"] + 1}),
                    "deterministic authenticated integer contain fit"),
                "wrong-padding": (
                    lambda value: value["analysis"].update({"padded_area_fraction": 0.01}),
                    "inconsistent window-region analysis"),
                "wrong-scale": (
                    lambda value: value["renderer"].update({
                        "full_source_parallax_scale":
                            value["renderer"]["full_source_parallax_scale"] + 1.0e-5}),
                    "inconsistent window-region analysis"),
                "wrong-slope": (
                    lambda value: value["renderer"]["outside"].update({
                        "vertical_slope_source_u_per_source_v":
                            value["renderer"]["outside"]
                            ["vertical_slope_source_u_per_source_v"] + 1.0e-5}),
                    "inconsistent exterior collar semantics"),
            }
            for name, (mutate, expected) in mutations.items():
                with self.subTest(name=name):
                    changed = copy.deepcopy(valid)
                    mutate(changed)
                    with self.assertRaisesRegex(ValueError, expected):
                        dump_contract.validate_depth_input_region_document(changed)

    def test_manifest_rejects_missing_or_misattributed_vertical_intermediate(self):
        changed = copy.deepcopy(self.manifest)
        changed["artifacts"].pop("shadow_vertical_majorant.f32")
        with self.assertRaisesRegex(ValueError, "geometry artifact"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_manifest_requires_shadow_coordinate_descriptor_and_dimensions(self):
        changed = copy.deepcopy(self.manifest)
        changed["artifacts"].pop("shadow_coordinate.f32")
        with self.assertRaisesRegex(ValueError, "geometry artifact"):
            dump_contract.validate_v2_dump_manifest_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["dimensions"].pop("shadow_coordinate")
        with self.assertRaisesRegex(ValueError, "geometry dimension"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_manifest_requires_content_hashes_for_geometry_fields(self):
        for field in (
                "shadow_coordinate.f32",
                "shadow_candidate_parallax.f32",
                "shadow_final_parallax.f32"):
            changed = copy.deepcopy(self.manifest)
            del changed["artifacts"][field]["sha256"]
            with self.assertRaisesRegex(ValueError, "geometry artifact"):
                dump_contract.validate_v2_dump_manifest_document(changed)
            changed = copy.deepcopy(self.manifest)
            changed["artifacts"][field]["sha256"] = "not-a-hash"
            with self.assertRaisesRegex(ValueError, "content sha256"):
                dump_contract.validate_v2_dump_manifest_document(changed)
        # The current schema must not advertise packaged scalar previews at all.
        changed = copy.deepcopy(self.manifest)
        changed["artifacts"]["shadow_vertical_majorant.png"] = {
            "available": True, "required": False, "stage": "retired preview",
            "description": "retired", "sha256": "0" * 64}
        with self.assertRaisesRegex(ValueError, "retired schema-38 artifact"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    @staticmethod
    def _write_subtitle_conditioning_document(root, manifest):
        payload = json.dumps(manifest["subtitle_conditioning"]).encode("utf-8")
        (root / "subtitle_conditioning.json").write_bytes(payload)
        manifest["artifacts"]["subtitle_conditioning.json"]["sha256"] = (
            hashlib.sha256(payload).hexdigest())

    @staticmethod
    def _write_hashed_payload(root, manifest, name, payload):
        (root / name).write_bytes(payload)
        manifest["artifacts"][name]["sha256"] = hashlib.sha256(payload).hexdigest()
        # These two descriptors use the actual serialized file size in the C++ exporter.
        if name in ("subtitle_condition_params.json", "render_source.bin"):
            manifest["artifacts"][name]["byte_count"] = len(payload)

    def _gpu_trace_ring_payload(
            self, input_region_document, field_width, field_height, *,
            slot=0, sequence=1, dump_forced_at_enqueue=False):
        parsed = dump_contract.validate_depth_input_region_document(
            input_region_document,
            matched_frame_id=self.manifest["matched_frame_id"],
            source_width=input_region_document["coordinate_space"]["source_extent_px"]["width"],
            source_height=input_region_document["coordinate_space"]["source_extent_px"]["height"],
            tensor_width=field_width,
            tensor_height=field_height,
        )
        domain_tag = dump_contract._gpu_trace_domain_tag(
            parsed, "srgb", field_width, field_height)
        token = 0x1020304050607080
        token_low, token_high = token & 0xFFFFFFFF, token >> 32
        work = dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION
        transaction = [0] * dump_contract.GPU_TRACE_TRANSACTION_WORD_COUNT
        transaction[:8] = [
            1,
            1 ^ dump_contract.GPU_TRACE_DECISION_COOKIE,
            token_low,
            token_high,
            token_low ^ dump_contract.GPU_TRACE_TOKEN_LOW_COOKIE,
            token_high ^ dump_contract.GPU_TRACE_TOKEN_HIGH_COOKIE,
            dump_contract.GPU_TRACE_RECEIPT_MAGIC,
            0,
        ]
        transaction[8:16] = [
            token_low,
            token_high,
            token_low ^ dump_contract.GPU_TRACE_TOKEN_LOW_COOKIE,
            token_high ^ dump_contract.GPU_TRACE_TOKEN_HIGH_COOKIE,
            dump_contract.GPU_TRACE_REQUEST_MAGIC,
            work,
            work ^ dump_contract.GPU_TRACE_WORK_FLAGS_COOKIE,
            0,
        ]
        timestamp = self.manifest["matched_observation_timestamp_us"]
        plane_state = self._valid_plane_state_words(
            frame=self.manifest["matched_frame_id"], generation=parsed["analysis_generation"],
            timestamp=timestamp, source=(parsed["inference_width"], parsed["inference_height"]),
            field=(field_width, field_height), content=parsed["tensor_content_rect"],
            protected=False, usable=False)
        condition = [coordinate.TEXT_MASK.condition_param_schema,
                     coordinate.TEXT_MASK.condition_param_tag, 0, 0, 0, 0]
        flags = (dump_contract.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED |
                 dump_contract.GPU_TRACE_FLAG_CONDITION_EXECUTED)
        if parsed["input_domain_reset"]:
            flags |= dump_contract.GPU_TRACE_FLAG_INPUT_DOMAIN_RESET
        if dump_forced_at_enqueue:
            flags |= dump_contract.GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE
        record = [0] * dump_contract.GPU_TRACE_RECORD_WORD_COUNT
        record[:24] = [
            dump_contract.GPU_TRACE_RING_SCHEMA,
            dump_contract.GPU_TRACE_RECORD_TAG,
            sequence & 0xFFFFFFFF,
            sequence >> 32,
            self.manifest["matched_frame_id"],
            0,
            parsed["analysis_generation"] & 0xFFFFFFFF,
            parsed["analysis_generation"] >> 32,
            domain_tag & 0xFFFFFFFF,
            domain_tag >> 32,
            token_low,
            token_high,
            1,
            2,
            work,
            2,
            flags,
            1,
            parsed["inference_width"],
            parsed["inference_height"],
            field_width,
            field_height,
            dump_contract.GPU_TRACE_TRANSACTION_WORD_COUNT,
            0,
        ]
        record[24:88] = transaction
        offsets = dump_contract.GPU_TRACE_RECORD_OFFSETS
        record[offsets["subtitle_plane_begin"]:offsets["subtitle_condition_begin"]] = plane_state
        record[offsets["subtitle_condition_begin"]:offsets["observation_timestamp_low"]] = condition
        observation_timestamp_us = self.manifest["matched_observation_timestamp_us"]
        record[offsets["observation_timestamp_low"]] = observation_timestamp_us & 0xFFFFFFFF
        record[offsets["observation_timestamp_high"]] = observation_timestamp_us >> 32
        ring = [0] * dump_contract.GPU_TRACE_RING_WORD_COUNT
        ring[:8] = [
            dump_contract.GPU_TRACE_RING_SCHEMA,
            dump_contract.GPU_TRACE_RING_TAG,
            dump_contract.GPU_TRACE_CAPACITY,
            dump_contract.GPU_TRACE_RECORD_WORD_COUNT,
            (sequence + 1) & 0xFFFFFFFF,
            (sequence + 1) >> 32,
            (slot + 1) % dump_contract.GPU_TRACE_CAPACITY,
            1,
        ]
        base = (dump_contract.GPU_TRACE_HEADER_WORD_COUNT +
                slot * dump_contract.GPU_TRACE_RECORD_WORD_COUNT)
        ring[base:base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT] = record
        return self._pack_uint32_words(ring), parsed, domain_tag


    @staticmethod
    def _set_gpu_trace_reuse(words, *, work, host_outcome, mask_ran=False, retired_hold=False):
        """Turn the ring's first record into an authenticated reuse.

        A reuse observes its own frame's text against the kept depth: the record keeps its own
        plane and is an abstention, or with ``mask_ran`` (the root carries the mask network's
        marker) an optional text mask. ``retired_hold`` writes the retired shape instead: the
        retired held disposition (5) over the previous frame's plane.
        """
        base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        transaction = base + dump_contract.GPU_TRACE_RECORD_OFFSETS["transaction_begin"]
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["submission_class"]] = 2
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["depth_disposition"]] = 1
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["expected_work"]] = work
        flags = base + dump_contract.GPU_TRACE_RECORD_OFFSETS["flags"]
        words[flags] &= ~dump_contract.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED
        if work == dump_contract.GPU_TRACE_WORK_NONE:
            disposition = 0
            words[flags] &= ~(
                dump_contract.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED |
                dump_contract.GPU_TRACE_FLAG_CONDITION_EXECUTED |
                dump_contract.GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED)
            words[flags] |= dump_contract.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED
        else:
            words[flags] &= ~(
                dump_contract.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED |
                dump_contract.GPU_TRACE_FLAG_CONDITION_EXECUTED)
            words[flags] |= dump_contract.GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED
            disposition = 1 if mask_ran else 2
            if retired_hold:
                disposition = 5
                plane_state = base + dump_contract.GPU_TRACE_RECORD_OFFSETS[
                    "subtitle_plane_begin"]
                frame = words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["frame_low"]]
                words[plane_state + 4] = frame - 1
                words[plane_state + 5] = 0
                words[plane_state + 8] -= 1
                words[plane_state + 28] -= 1
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS[
            "subtitle_disposition"]] = disposition
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["host_subtitle_outcome"]] = (
            host_outcome)
        marker = dump_contract.GPU_TRACE_OPTIONAL_RECEIPT_MAGIC if mask_ran else 0
        words[transaction + 0] = 0
        words[transaction + 1] = dump_contract.GPU_TRACE_DECISION_COOKIE ^ marker
        words[transaction + 7] = marker
        words[transaction + 13] = work
        words[transaction + 14] = (
            0 if work == dump_contract.GPU_TRACE_WORK_NONE else
            work ^ dump_contract.GPU_TRACE_WORK_FLAGS_COOKIE)
        return base, transaction

    @staticmethod
    def _add_prior_gpu_trace_infer(words, *, frame=40, timestamp=1_000_000):
        """Put a copy of the ring's first record before it, as the older infer in the last slot.

        Call it while the first record is still the force infer the payload was built with.
        """
        newest_base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        oldest_base = (dump_contract.GPU_TRACE_HEADER_WORD_COUNT +
                       (dump_contract.GPU_TRACE_CAPACITY - 1) *
                       dump_contract.GPU_TRACE_RECORD_WORD_COUNT)
        words[oldest_base:oldest_base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT] = (
            words[newest_base:newest_base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT])
        newest_sequence = words[newest_base + 2]
        words[oldest_base + 2:oldest_base + 6] = [newest_sequence - 1, 0, frame, 0]
        oldest_plane_state = oldest_base + dump_contract.GPU_TRACE_RECORD_OFFSETS[
            "subtitle_plane_begin"]
        words[oldest_plane_state + 4] = frame
        words[oldest_plane_state + 8] = timestamp
        words[oldest_plane_state + 28] = timestamp
        words[oldest_base + 134:oldest_base + 136] = [timestamp, 0]
        words[4:8] = [newest_sequence + 1, 0, 1, 2]

    def _small_gpu_trace_words(self, **payload):
        """The words of a one-record ring over a 16x12 field, and its analysis-domain tag."""
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12, **payload)
        return list(struct.unpack(
            f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw)), domain_tag

    def _validate_small_gpu_trace(self, words, domain_tag, **expected):
        return dump_contract.validate_gpu_trace_ring(
            self._pack_uint32_words(words), **{
                "matched_frame_id": 41, "analysis_generation": 0,
                "source_width": 1920, "source_height": 1080, "field_width": 16, "field_height": 12,
                "expected_domain_tag": domain_tag, "input_domain_reset": False, **expected})

    @staticmethod
    def _gpu_trace_contract_document():
        return {
            "schema": dump_contract.GPU_TRACE_CONTRACT_SCHEMA,
            "role": (
                "diagnostic-only accepted-root completion history; never rendering authority"),
            "byte_order": "little-endian",
            **copy.deepcopy(dump_contract._gpu_trace_contract_expected_sections()),
        }

    def _attach_gpu_trace(self, root, manifest, input_region_document, width, height):
        raw, parsed, domain_tag = self._gpu_trace_ring_payload(
            input_region_document, width, height)
        decoded = dump_contract.validate_gpu_trace_ring(
            raw,
            matched_frame_id=manifest["matched_frame_id"],
            analysis_generation=parsed["analysis_generation"],
            source_width=parsed["inference_width"],
            source_height=parsed["inference_height"],
            field_width=width,
            field_height=height,
            expected_domain_tag=domain_tag,
            input_domain_reset=parsed["input_domain_reset"],
        )
        documents = {
            "gpu_trace_ring.u32": raw,
            "gpu_trace.json": (json.dumps(decoded["decoded"], indent=2) + "\n").encode(),
            "gpu_trace_contract.json": (
                json.dumps(self._gpu_trace_contract_document(), indent=2) + "\n").encode(),
        }
        for name, payload in documents.items():
            (root / name).write_bytes(payload)
            manifest["artifacts"][name].update({
                "available": True,
                "sha256": hashlib.sha256(payload).hexdigest(),
            })
        manifest["gpu_trace"] = {
            "available": True,
            "required": False,
            "rendering_authority": False,
            "raw_artifact": "gpu_trace_ring.u32",
            "decoded_artifact": "gpu_trace.json",
            "contract_artifact": "gpu_trace_contract.json",
            "record_count": decoded["record_count"],
            "oldest_sequence": decoded["oldest_sequence"],
            "next_sequence": decoded["next_sequence"],
            "matched_sequence": decoded["matched_sequence"],
            "source_closure_sha256": dump_contract.GPU_TRACE_SOURCE_CLOSURE_SHA256,
        }
        (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        return raw, decoded

    def _write_synthetic_geometry_dump(self, root, width=16, height=12):
        import numpy as np

        rng = np.random.default_rng(20260804)
        candidate = (rng.uniform(-0.002, 0.03, (height, width))).astype(np.float32)

        majorant, conditioned, final = dump_contract._replay_v2_limiter_fields(
            candidate, width)

        manifest = copy.deepcopy(self.manifest)
        for name in (
                "model_input", "raw_depth",
                "shadow_coordinate",
                "shadow_candidate_parallax",
                "shadow_vertical_majorant", "shadow_vertical_conditioned",
                "shadow_final_parallax"):
            manifest["dimensions"][name] = dict(
                manifest["dimensions"][name], width=width, height=height)
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {
            "width": width, "height": height,
        }
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": width, "bottom": height,
        }
        fields = {
            "shadow_coordinate": np.broadcast_to(
                np.linspace(0.0, 1.0, width, dtype=np.float32),
                (height, width)).copy(),
            "shadow_candidate_parallax": candidate,
            "shadow_vertical_majorant": majorant,
            "shadow_vertical_conditioned": conditioned,
            "shadow_final_parallax": final,
        }
        for name, values in fields.items():
            payload = values.astype("<f4").tobytes()
            (root / f"{name}.f32").write_bytes(payload)
            manifest["artifacts"][f"{name}.f32"]["sha256"] = hashlib.sha256(
                payload).hexdigest()
        region_payload = json.dumps(input_region).encode("utf-8")
        (root / "depth_input_region.json").write_bytes(region_payload)
        manifest["artifacts"]["depth_input_region.json"]["sha256"] = hashlib.sha256(
            region_payload).hexdigest()
        self._write_subtitle_conditioning_document(root, manifest)
        state_payload = json.dumps(self.live_state).encode("utf-8")
        (root / "shadow_state.json").write_bytes(state_payload)
        manifest["artifacts"]["shadow_state.json"]["sha256"] = hashlib.sha256(
            state_payload).hexdigest()
        frame_stats = copy.deepcopy(self.frame_stats)
        frame_stats["named_values"]["valid_count"] = float(width * height)
        frame_stats["named_values"]["texel_count"] = float(width * height)
        stats_payload = json.dumps(frame_stats).encode("utf-8")
        (root / "shadow_frame_stats.json").write_bytes(stats_payload)
        manifest["artifacts"]["shadow_frame_stats.json"]["sha256"] = hashlib.sha256(
            stats_payload).hexdigest()
        (root / "dump_manifest.json").write_text(
            json.dumps(manifest), encoding="utf-8")
        return manifest, fields

    def _activate_synthetic_text_mask_dump(
            self, root, manifest, *, protected=False, mask_current=True, given_rows=None):
        """Add the text protection's records of the completed observation to a synthetic dump.

        The mask is current unless ``mask_current`` is false; ``protected`` says it marks pixels.
        ``given_rows`` makes it a mask the host was given for those rows of the picture.
        """
        manifest = self._active_text_mask_manifest(manifest, given_rows=given_rows)
        analysed = manifest["dimensions"]["analysis_source"]
        field = manifest["dimensions"]["shadow_final_parallax"]
        observation = {
            "frame": manifest["matched_frame_id"], "generation": 0,
            "timestamp": manifest["matched_observation_timestamp_us"],
            "source": (analysed["width"], analysed["height"]),
            "field": (field["width"], field["height"]),
        }
        plane = self._valid_plane_state_words(
            **observation, protected=protected, usable=mask_current)
        identity = self._valid_identity_words(
            **observation, mask_current=mask_current, given_rows=given_rows)
        held = bool(plane[3])
        condition = [coordinate.TEXT_MASK.condition_param_schema,
                     coordinate.TEXT_MASK.condition_param_tag,
                     int(held), 0, 2 if held else 0, plane[27] if held else 0]
        band_bytes = dump_contract._subtitle_artifact_layouts(
            analysed["width"], analysed["height"], given_rows)["band"][1]
        native = manifest["dimensions"]["source"]
        payloads = {
            "subtitle_plane_state.u32": self._pack_uint32_words(plane),
            "subtitle_condition_params.u32": self._pack_uint32_words(condition),
            "text_identity.u32": self._pack_uint32_words(identity),
            "text_band.rgba16f": bytes(band_bytes),
            "subtitle_condition_params.json": json.dumps(
                dump_contract._subtitle_condition_metadata()).encode("utf-8"),
            "render_source.bin": bytes(native["width"] * native["height"] *
                                       (8 if native["format_value"] == 10 else 4)),
        }
        for name, payload in payloads.items():
            self._write_hashed_payload(root, manifest, name, payload)
        self._write_subtitle_conditioning_document(root, manifest)
        (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        return manifest, plane, identity

    def _rewrite_words(self, root, manifest, name, words):
        self._write_hashed_payload(root, manifest, name, self._pack_uint32_words(words))
        (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")


    def _write_synthetic_roi_geometry_dump(self, root, *, near_full=False, fused=False):
        import hashlib

        import numpy as np

        source_width, source_height = ((774, 436) if near_full else (960, 540))
        tensor_width, tensor_height = (868, 1260) if fused else (770, 434)
        if near_full:
            semantic = {"left": 1, "top": 1, "right": 773, "bottom": 435}
        else:
            # Preserve the same 300x434 source in legacy desktop and adaptive fused fixtures.
            semantic = {"left": 330, "top": 53, "right": 630, "bottom": 487}
        inference = dict(semantic)
        plan = dump_contract._plan_host_sbs_v2_window_region(
            tuple(semantic[key] for key in ("left", "top", "right", "bottom")),
            source_width, source_height, tensor_width, tensor_height)
        self.assertIsNotNone(plan)
        _, tensor_content, padded_fraction = plan

        manifest = copy.deepcopy(self.manifest)
        if fused:
            manifest["composite_runtime_provenance"] = self._composite_runtime_provenance()
        manifest["depth_input_region"]["mode"] = "window-region"
        manifest["renderer"].update({
            "authority":
                "authenticated ordinary Base inverse with depth-input-region embedding",
            "mapping_artifacts_match_selected_renderer": True,
            "parallax_v2_position_field":
                'ordinary Base inverse + depth_input_region embedding',
            "parallax_v2_conditioner_role":
                "the scene's field keeps its slope bounds; text is never in a field: the draw's shared pin field holds the protected pixels at their plane",
        })
        manifest["dimensions"].update({
            "source": {
                "width": source_width, "height": source_height,
                "format": "DXGI_FORMAT_R16G16B16A16_FLOAT", "format_value": 10,
            },
            "analysis_source": {
                "width": inference["right"] - inference["left"],
                "height": inference["bottom"] - inference["top"],
                "format": "DXGI_FORMAT_R16G16B16A16_FLOAT", "format_value": 10,
            },
            "packed_sbs": {
                "width": 2 * source_width, "height": source_height,
                "format": "DXGI_FORMAT_B8G8R8A8_UNORM", "format_value": 87,
            },
            "eye": {"width": source_width, "height": source_height},
            "content_fit": {"scale_x": 1.0, "scale_y": 1.0},
            "warp_map": {
                "width": 2 * source_width, "height": source_height,
                "format": "DXGI_FORMAT_R32_FLOAT", "format_value": 41,
            },
            "warp_mask": {
                "width": 2 * source_width, "height": source_height,
                "format": "DXGI_FORMAT_B8G8R8A8_UNORM", "format_value": 87,
            },
        })
        for name in (
                "model_input", "raw_depth",
                "shadow_coordinate",
                "shadow_candidate_parallax",
                "shadow_vertical_majorant", "shadow_vertical_conditioned",
                "shadow_final_parallax"):
            manifest["dimensions"][name] = dict(
                manifest["dimensions"][name],
                width=tensor_width, height=tensor_height)

        constant = np.full(
            (tensor_height, tensor_width), 0.01 if near_full else 0.001,
            dtype=np.float32)
        majorant, conditioned, final = dump_contract._replay_v2_limiter_fields(
            constant, tensor_content[2] - tensor_content[0])
        fields = {
            "shadow_coordinate": np.broadcast_to(
                np.linspace(0.0, 1.0, tensor_width, dtype=np.float32),
                (tensor_height, tensor_width)).copy(),
            "shadow_candidate_parallax": constant,
            "shadow_vertical_majorant": majorant,
            "shadow_vertical_conditioned": conditioned,
            "shadow_final_parallax": final,
        }
        for name, values in fields.items():
            payload = values.astype("<f4").tobytes()
            (root / f"{name}.f32").write_bytes(payload)
            manifest["artifacts"][f"{name}.f32"]["sha256"] = hashlib.sha256(
                payload).hexdigest()
        runtime_scale, vertical_slope = dump_contract._roi_renderer_constants(
            (inference["left"], inference["top"],
             inference["right"], inference["bottom"]),
            source_width, source_height, tensor_content)
        region = copy.deepcopy(self.depth_input_region)
        region.update({
            "mode": "window-region",
            "authorization": {
                "authority_kind": "chromium-video",
                "observer_generation": 901,
                "hwnd": "0x60736",
                "process_id": 34056,
                "document_id": -28681,
                "video_id": -28624,
            },
        })
        region["coordinate_space"].update({
            "source_extent_px": {"width": source_width, "height": source_height},
            "semantic_rect_px": semantic,
            "inference_rect_px": inference,
        })
        region["analysis"].update({
            "analysis_generation": 17,
            "input_domain_reset": True,
            "tensor_extent_px": {"width": tensor_width, "height": tensor_height},
            "tensor_content_rect_px": dict(zip(
                ("left", "top", "right", "bottom"), tensor_content)),
            "padded_area_fraction": padded_fraction,
            "fit_method":
                "centered-integer-contain-with-edge-replicated-excluded-padding",
            "crop_method": "direct retained-source rectangle sampling",
            "scene_analysis_domain": "inference-rectangle-only",
        })
        region["renderer"].update({
            "final_parallax_units": "roi-local-source-u",
            "full_source_parallax_scale": runtime_scale,
            "outside": {
                "construction": "signed soft-threshold collar",
                "horizontal_slope_source_u_per_source_u": 0.5,
                "vertical_slope_source_u_per_source_v": vertical_slope,
                "beyond_collar": "exact zero parallax",
            },
        })
        region_payload = json.dumps(region).encode("utf-8")
        (root / "depth_input_region.json").write_bytes(region_payload)
        manifest["artifacts"]["depth_input_region.json"]["sha256"] = hashlib.sha256(
            region_payload).hexdigest()

        border = {
            "schema": dump_contract.WINDOW_REGION_SCHEMA,
            "capture":
                "same matched source/color/depth/render frame as the parent Dump 3D package",
            "role":
                "matched-window region provenance; no independent geometry or renderer authority",
            "authority_kind": "chromium-video",
            "matched_frame_id": 41,
            "coordinate_space": {
                "name": "matched-source-pixels",
                "rect_semantics": "half-open [left, top, right, bottom)",
                "source_extent_px": {"width": source_width, "height": source_height},
                "capture_rect_px": semantic,
            },
            "identity": {
                "hwnd": "0x60736",
                "process_id": 34056,
                "document_id": -28681,
                "video_id": -28624,
                "generation": 901,
            },
            "freshness": {
                "latest_observation_age_ms_at_capture": 3,
                "maximum_observation_age_ms": 2500,
                "geometry_continuity_ms_at_capture": 1000,
                "source_content_age_ms_at_capture": 3,
                "fresh": True,
                "causal_geometry": True,
            },
        }
        border_payload = json.dumps(border).encode("utf-8")
        (root / "window_region.json").write_bytes(border_payload)
        manifest["window_region"] = {
            "available": True,
            "artifact": "window_region.json",
            "observer_status": "ok",
            "mapping_status": "ok",
            "geometry_authority": False,
            "renderer_authority": False,
        }
        manifest["artifacts"]["window_region.json"] = {
            "available": True,
            "required": True,
            "stage": "matched-frame window region provenance",
            "description": "authenticated test window region",
            "sha256": hashlib.sha256(border_payload).hexdigest(),
        }

        packed_u = ((np.arange(2 * source_width, dtype=np.float32) + np.float32(0.5)) /
                    np.float32(2 * source_width))
        right_eye = packed_u > np.float32(0.5)
        unwarped = np.where(
            right_eye,
            (packed_u - np.float32(0.5)) * np.float32(2.0),
            packed_u * np.float32(2.0),
        ).astype(np.float32)
        eye_sign = np.where(right_eye, np.float32(1.0), np.float32(-1.0))
        roi_left = np.float32(inference["left"]) / np.float32(source_width)
        roi_top = np.float32(inference["top"]) / np.float32(source_height)
        roi_right = np.float32(inference["right"]) / np.float32(source_width)
        roi_bottom = np.float32(inference["bottom"]) / np.float32(source_height)
        embedded = np.float32(runtime_scale) * constant[0, 0]
        warp_map = np.empty((source_height, 2 * source_width), dtype=np.float32)
        for row in range(source_height):
            source_v = np.float32((row + 0.5) / source_height)
            projected_v = np.clip(source_v, roi_top, roi_bottom)
            outside_y = np.abs(source_v - projected_v)
            source_x = unwarped.copy()
            for _ in range(11):
                projected_x = np.clip(source_x, roi_left, roi_right)
                budget = (np.float32(0.5) * np.abs(source_x - projected_x) +
                          np.float32(vertical_slope) * outside_y)
                effective = np.where(
                    budget < np.abs(embedded),
                    np.copysign(np.abs(embedded) - budget, embedded),
                    np.float32(0.0),
                ).astype(np.float32)
                source_x = (unwarped + eye_sign * effective).astype(np.float32)
            warp_map[row] = source_x
        map_payload = warp_map.astype("<f4").tobytes()
        (root / "warp_map.f32").write_bytes(map_payload)
        manifest["artifacts"]["warp_map.f32"] = {
            "available": True,
            "required": True,
            "stage": "exact full-source inverse-warp mapping",
            "description": "authenticated test full-source inverse map",
            "sha256": hashlib.sha256(map_payload).hexdigest(),
        }
        manifest["warp_map_contract"] = {
            "available": True,
            "schema": 3,
            "artifact": "warp_map.f32",
            "width": 2 * source_width,
            "height": source_height,
            "eye_width": source_width,
            "eye_height": source_height,
            "source_width": source_width,
            "source_height": source_height,
            "content_scale_x": 1.0,
            "content_scale_y": 1.0,
            "dtype": "float32-le",
            "layout": "row-major",
            "channels": ["raw_reproject_source_u_normalized"],
            "validity": {
                "content":
                    "derive from content_scale_x/content_scale_y and packed output coordinate",
                "inverse":
                    "pre-clamp U from crop-local ordinary Base inverse with depth_input_region embedding",
                "mask": (
                    "warp_mask.png red marks finite-source boundary extrapolation; V2 has no "
                    "internal owner or synthetic-fill path"),
            },
            "live_sample_source_u_normalized":
                "clamp(raw_reproject_source_u_normalized, 0, 1)",
            "derived_inverse_displacement_output_eye_px":
                "(raw_reproject_source_u_normalized - aspect_fitted_unwarped_source_u) * content_scale_x * eye_width",
            "derived_signed_binocular_disparity_px":
                "invert both eye maps at common source-U samples; x_right - x_left",
        }
        import io
        from PIL import Image

        mask = np.zeros((source_height, 2 * source_width, 3), dtype=np.uint8)
        mask[:, :, 0] = np.where((warp_map < 0) | (warp_map > 1), 255, 0).astype(np.uint8)
        encoded_mask = io.BytesIO()
        Image.fromarray(mask).save(encoded_mask, format="PNG")
        mask_payload = encoded_mask.getvalue()
        (root / "warp_mask.png").write_bytes(mask_payload)
        manifest["artifacts"]["warp_mask.png"] = {
            "available": True,
            "required": True,
            "stage": "V2 boundary-extrapolation mask",
            "description": "authenticated test boundary mask",
            "sha256": hashlib.sha256(mask_payload).hexdigest(),
        }
        self._write_subtitle_conditioning_document(root, manifest)
        roi_state = copy.deepcopy(self.live_state)
        roi_state["units"] = {
            "coordinate": "dimensionless canonical coordinate derived from raw depth",
            "gain": "one-eye ROI-local source-U per coordinate unit",
            "parallax": (
                "signed one-eye ROI-local source-U; full-source renderer authority "
                "additionally requires depth_input_region embedding"),
        }
        state_payload = json.dumps(roi_state).encode("utf-8")
        (root / "shadow_state.json").write_bytes(state_payload)
        manifest["artifacts"]["shadow_state.json"]["sha256"] = hashlib.sha256(
            state_payload).hexdigest()
        frame_stats = copy.deepcopy(self.frame_stats)
        content_texel_count = (
            (tensor_content[2] - tensor_content[0]) *
            (tensor_content[3] - tensor_content[1]))
        frame_stats["named_values"]["valid_count"] = float(content_texel_count)
        frame_stats["named_values"]["texel_count"] = float(content_texel_count)
        stats_payload = json.dumps(frame_stats).encode("utf-8")
        (root / "shadow_frame_stats.json").write_bytes(stats_payload)
        manifest["artifacts"]["shadow_frame_stats.json"]["sha256"] = hashlib.sha256(
            stats_payload).hexdigest()
        (root / "dump_manifest.json").write_text(
            json.dumps(manifest), encoding="utf-8")
        return manifest, region, warp_map

    @staticmethod
    def _advertise_window_region(root, manifest, *, available=True):
        manifest["matched_frame_id"] = 41
        manifest["dimensions"]["source"] = {
            "width": 1920,
            "height": 1080,
            "format": "DXGI_FORMAT_B8G8R8A8_UNORM",
            "format_value": 87,
        }
        manifest["window_region"] = {
            "available": available,
            "artifact": "window_region.json" if available else None,
            "observer_status": "ok" if available else "not-observed",
            "mapping_status": "ok" if available else "not-mapped",
            "geometry_authority": False,
            "renderer_authority": False,
        }
        manifest["artifacts"]["window_region.json"] = {
            "available": available,
            "required": False,
            "stage": "matched-frame window region provenance",
            "description": "diagnostic test artifact",
        }
        border = {
            "schema": dump_contract.WINDOW_REGION_SCHEMA,
            "capture":
                "same matched source/color/depth/render frame as the parent Dump 3D package",
            "role":
                "matched-window region provenance; no independent geometry or renderer authority",
            "authority_kind": "chromium-video",
            "matched_frame_id": 41,
            "coordinate_space": {
                "name": "matched-source-pixels",
                "rect_semantics": "half-open [left, top, right, bottom)",
                "source_extent_px": {"width": 1920, "height": 1080},
                "capture_rect_px": {
                    "left": 160, "top": 90, "right": 1760, "bottom": 990,
                },
            },
            "identity": {
                "hwnd": "0x1234",
                "process_id": 55,
                "document_id": -7,
                "video_id": -9,
                "generation": 3,
            },
            "freshness": {
                "latest_observation_age_ms_at_capture": 120,
                "maximum_observation_age_ms": 1000,
                "geometry_continuity_ms_at_capture": 5000,
                "source_content_age_ms_at_capture": 1000,
                "fresh": True,
                "causal_geometry": True,
            },
        }
        if available:
            (root / "window_region.json").write_text(
                json.dumps(border), encoding="utf-8")
        (root / "dump_manifest.json").write_text(
            json.dumps(manifest), encoding="utf-8")
        return border

    def test_geometry_verifier_accepts_consistent_chain(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._write_synthetic_geometry_dump(root)
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertEqual(summary["width"], 16)
            self.assertEqual(summary["height"], 12)
            self.assertFalse(summary["window_region_verified"])

    def test_schema46_generates_float_previews_on_demand_outside_package(self):
        from PIL import Image

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "dump"
            previews = Path(temporary) / "previews"
            root.mkdir()
            self._write_synthetic_geometry_dump(root)

            summary = dump_contract.generate_float_artifact_previews(
                root, "shadow_final_parallax.f32", previews)

            self.assertEqual(summary["normalization"], "finite p2-p98")
            self.assertEqual(len(summary["files"]), 2)
            self.assertFalse((root / "shadow_final_parallax.png").exists())
            for filename in summary["files"]:
                with Image.open(filename) as image:
                    self.assertEqual(image.size, (16, 12))

            with self.assertRaisesRegex(ValueError, "outside the atomic dump package"):
                dump_contract.generate_float_artifact_previews(
                    root, "shadow_final_parallax.f32", root / "previews")

    def test_model_input_preview_authenticates_shape_sidecar_before_normalization(self):
        import numpy as np
        from PIL import Image

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "dump"
            previews = Path(temporary) / "model-previews"
            rejected_previews = Path(temporary) / "rejected-model-previews"
            root.mkdir()
            manifest, _ = self._write_synthetic_geometry_dump(root)
            width = manifest["dimensions"]["model_input"]["width"]
            height = manifest["dimensions"]["model_input"]["height"]
            model_input = np.zeros((3, height, width), dtype="<f4").tobytes()
            (root / "model_input.f32").write_bytes(model_input)
            manifest["artifacts"]["model_input.f32"] = {
                "available": True,
                "required": True,
                "stage": "exact neural-network input",
                "description": "authenticated test model input",
                "sha256": hashlib.sha256(model_input).hexdigest(),
            }
            shape = {
                "schema": 1,
                "width": width,
                "height": height,
                "dtype": "float32-le",
                "layout": "NCHW",
                "channels": ["R", "G", "B"],
                "stage": "after calibrated preprocessing and ImageNet normalization",
                "imagenet_mean": [0.485, 0.456, 0.406],
                "imagenet_std": [0.229, 0.224, 0.225],
            }
            shape_payload = json.dumps(shape).encode("utf-8")
            (root / "model_input_shape.json").write_bytes(shape_payload)
            manifest["artifacts"]["model_input_shape.json"] = {
                "available": True,
                "required": True,
                "stage": "model-input contract",
                "description": "authenticated test preprocess contract",
                "sha256": hashlib.sha256(shape_payload).hexdigest(),
            }
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")

            summary = dump_contract.generate_float_artifact_previews(
                root, "model_input.f32", previews)
            self.assertEqual(summary["normalization"],
                             "channel * imagenet_std + imagenet_mean; clamped to [0,1]")
            with Image.open(summary["files"][0]) as image:
                self.assertEqual(image.size, (width, height))

            shape["imagenet_mean"][0] = 0.0
            (root / "model_input_shape.json").write_text(
                json.dumps(shape), encoding="utf-8")
            with self.assertRaisesRegex(
                    ValueError, "model_input_shape.json content hash mismatch"):
                dump_contract.generate_float_artifact_previews(
                    root, "model_input.f32", rejected_previews)
            self.assertFalse(rejected_previews.exists())

    def test_preview_generation_requires_complete_authenticated_geometry_package(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "dump"
            previews = Path(temporary) / "previews"
            root.mkdir()
            self._write_synthetic_geometry_dump(root)
            candidate = root / "shadow_candidate_parallax.f32"
            payload = bytearray(candidate.read_bytes())
            payload[0] ^= 1
            candidate.write_bytes(payload)

            with self.assertRaisesRegex(
                    ValueError, "shadow_candidate_parallax.f32 content hash mismatch"):
                dump_contract.generate_float_artifact_previews(
                    root, "shadow_final_parallax.f32", previews)
            self.assertFalse(previews.exists())

    def test_geometry_verifier_requires_exact_shadow_coordinate_file(self):
        for mutation, expected in (
                ("missing", "shadow_coordinate.f32 is missing"),
                ("corrupt", "shadow_coordinate.f32 content hash mismatch")):
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                self._write_synthetic_geometry_dump(root)
                coordinate_path = root / "shadow_coordinate.f32"
                if mutation == "missing":
                    coordinate_path.unlink()
                else:
                    payload = bytearray(coordinate_path.read_bytes())
                    payload[-1] ^= 1
                    coordinate_path.write_bytes(payload)
                with self.assertRaisesRegex(ValueError, expected):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_authenticates_v2_state_artifact_bytes(self):
        for artifact in ("shadow_state.json", "shadow_frame_stats.json"):
            with self.subTest(artifact=artifact), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                self._write_synthetic_geometry_dump(root)
                path = root / artifact
                path.write_bytes(path.read_bytes() + b" ")
                with self.assertRaisesRegex(ValueError, f"{artifact} content hash mismatch"):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_validates_v2_state_artifact_payloads(self):
        mutations = {
            "shadow_state.json": (
                lambda value: value.update({"future": 1}),
                "missing or unknown root fields"),
            "shadow_frame_stats.json": (
                lambda value: value["named_values"].pop("reserved"),
                "exact stats layout"),
        }
        for artifact, (mutate, expected) in mutations.items():
            with self.subTest(artifact=artifact), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                manifest, _ = self._write_synthetic_geometry_dump(root)
                path = root / artifact
                document = json.loads(path.read_text(encoding="utf-8"))
                mutate(document)
                payload = json.dumps(document).encode("utf-8")
                path.write_bytes(payload)
                manifest["artifacts"][artifact]["sha256"] = hashlib.sha256(
                    payload).hexdigest()
                (root / "dump_manifest.json").write_text(
                    json.dumps(manifest), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, expected):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_cross_checks_state_summary_and_exact_frame_stats(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            manifest["parallax_v2_shadow"]["state"]["calibration_revision"] += 1
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "summary disagrees"):
                dump_contract.verify_v2_dump_geometry(root)

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            path = root / "shadow_frame_stats.json"
            stats = json.loads(path.read_text(encoding="utf-8"))
            stats["named_values"]["population_std"] = 0.0
            payload = json.dumps(stats).encode("utf-8")
            path.write_bytes(payload)
            manifest["artifacts"]["shadow_frame_stats.json"]["sha256"] = hashlib.sha256(
                payload).hexdigest()
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "exact-frame statistics"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_accepts_a_current_mask_that_protects_nothing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, fields = self._write_synthetic_geometry_dump(
                root,
                width=770,
                height=434)
            self._activate_synthetic_text_mask_dump(root, manifest)

            summary = dump_contract.verify_v2_dump_geometry(root)

            subtitle = summary["subtitle_conditioning"]
            self.assertEqual(subtitle["mode"], "text-mask-v1")
            self.assertTrue(subtitle["subtitle_evidence_verified"])
            self.assertTrue(subtitle["mask_current"])
            self.assertTrue(subtitle["scene_ready"])
            self.assertTrue(subtitle["current_valid"])
            self.assertFalse(subtitle["protected"])
            self.assertEqual(subtitle["voting_pixels"], 0)
            self.assertEqual(subtitle["active_level"], 0)
            self.assertEqual((subtitle["band_top"], subtitle["band_height"]), (0, 1080))
            self.assertEqual(subtitle["matte"], {
                "available": False, "protected_pixels": None, "count_matches_plane_state": None})
            # The scene's field is the one field, with or without text.
            self.assertEqual(summary["chain_fields_verified"],
                             list(dump_contract._GEOMETRY_CHAIN_FIELDS))
            self.assertNotIn("shadow_base_final_parallax", summary["chain_fields_verified"])

    def test_geometry_verifier_accepts_an_observation_whose_mask_network_did_not_run(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            self._activate_synthetic_text_mask_dump(root, manifest, mask_current=False)
            subtitle = dump_contract.verify_v2_dump_geometry(root)["subtitle_conditioning"]
            self.assertFalse(subtitle["mask_current"])
            self.assertTrue(subtitle["scene_ready"])
            self.assertFalse(subtitle["current_valid"])
            self.assertFalse(subtitle["protected"])
            self.assertEqual(subtitle["active_level"], 0)

    def test_geometry_verifier_authenticates_every_text_protection_artifact_hash_and_byte_count(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, _, _ = self._activate_synthetic_text_mask_dump(root, manifest, protected=True)
            for role in ("plane_state", "condition", "identity", "band"):
                name = dump_contract._SUBTITLE_ARTIFACT_FILES[role]
                original = (root / name).read_bytes()
                changed = bytearray(original)
                changed[0] ^= 1
                (root / name).write_bytes(changed)
                with self.subTest(role=role, fault="hash"), self.assertRaisesRegex(ValueError, "content hash mismatch"):
                    dump_contract.verify_v2_dump_geometry(root)
                self._write_hashed_payload(root, manifest, name, original[:-1])
                (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
                with self.subTest(role=role, fault="byte_count"), self.assertRaisesRegex(ValueError, "byte_count"):
                    dump_contract.verify_v2_dump_geometry(root)
                self._write_hashed_payload(root, manifest, name, original)
                (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            self.assertTrue(dump_contract.verify_v2_dump_geometry(root)[
                "subtitle_conditioning"]["subtitle_evidence_verified"])

    def test_protected_dump_keeps_an_independent_plane_clock(self):
        for accepted_clock, clock_flags in ((999900, 8), (0, 0)):
            with self.subTest(accepted_clock=accepted_clock), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
                manifest, plane, _ = self._activate_synthetic_text_mask_dump(
                    root, manifest, protected=True)
                plane[25], plane[28], plane[29] = clock_flags, accepted_clock, 0
                self._rewrite_words(root, manifest, "subtitle_plane_state.u32", plane)
                result = dump_contract.verify_v2_dump_geometry(root)["subtitle_conditioning"]
                self.assertTrue(result["scene_ready"])
                self.assertTrue(result["protected"])
                self.assertEqual(result["active_level"], 2)
                self.assertEqual(result["publication_timestamp_us"], 1000001)
                self.assertEqual(result["adaptive"]["accepted_observation_timestamp_us"], accepted_clock)
                self.assertEqual(result["voting_pixels"], 1)

    def _rewrite_scene_clock(self, root, manifest, clock):
        """Give the dumped scene state the source time of the observation its depth is of."""
        state = copy.deepcopy(self.live_state)
        for name in ("gain_last_observation_low", "gain_seed_first_low", "gain_seed_last_low"):
            self._set_state_word(state, name, clock)
        self._seal_camera_center(state)
        manifest["parallax_v2_shadow"]["state"].update(copy.deepcopy(state["decoded"]))
        self._write_hashed_payload(
            root, manifest, "shadow_state.json", json.dumps(state).encode("utf-8"))
        (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

    def _write_reuse_text_mask_dump(self, root, *, owner_clock=1_000_000):
        """A text-mask dump of frame 41, observed against the depth frame 40 was inferred for."""
        manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
        manifest, plane, identity = self._activate_synthetic_text_mask_dump(
            root, manifest, protected=True)
        # Identity words 20..21 are the clock the draw compares with the scene's state.
        identity[20] = owner_clock
        self._rewrite_words(root, manifest, "text_identity.u32", identity)
        self._rewrite_scene_clock(root, manifest, owner_clock)
        input_region = json.loads((root / "depth_input_region.json").read_text(encoding="utf-8"))
        self._attach_gpu_trace(root, manifest, input_region, 770, 434)
        raw, parsed, domain_tag = self._gpu_trace_ring_payload(
            input_region, 770, 434, sequence=2)
        words = list(struct.unpack(f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        self._add_prior_gpu_trace_infer(words, frame=40, timestamp=owner_clock)
        base, _ = self._set_gpu_trace_reuse(
            words, work=dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK, host_outcome=1,
            mask_ran=True)
        words[base + 88:base + 128] = plane
        words[base + 128:base + 134] = [coordinate.TEXT_MASK.condition_param_schema,
                                       coordinate.TEXT_MASK.condition_param_tag,
                                       1, 0, 2, plane[27]]
        raw = self._pack_uint32_words(words)
        trace = dump_contract.validate_gpu_trace_ring(
            raw, matched_frame_id=41, analysis_generation=parsed["analysis_generation"],
            source_width=parsed["inference_width"], source_height=parsed["inference_height"],
            field_width=770, field_height=434, expected_domain_tag=domain_tag,
            input_domain_reset=parsed["input_domain_reset"])
        self._write_hashed_payload(root, manifest, "gpu_trace_ring.u32", raw)
        self._write_hashed_payload(root, manifest, "gpu_trace.json",
                                   (json.dumps(trace["decoded"], indent=2) + "\n").encode("utf-8"))
        manifest["gpu_trace"].update({key: trace[key] for key in (
            "record_count", "oldest_sequence", "next_sequence", "matched_sequence")})
        (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        return manifest, plane, identity

    def test_reuse_dump_names_the_completed_frame_and_the_kept_scene_clock(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, plane, identity = self._write_reuse_text_mask_dump(root)
            verified = dump_contract.verify_v2_dump_geometry(root)
            self.assertEqual(
                [(row["frame_id"], row["depth_disposition"]["name"],
                  row["subtitle_disposition"]["name"]) for row in verified["gpu_trace"]["records"]],
                [(40, "infer", "abstention"), (41, "reuse", "optional-text-mask")])
            result = verified["subtitle_conditioning"]
            self.assertTrue(result["depth_kept"])
            # The text is the completed frame's own; only the scene's clock is the earlier one.
            self.assertEqual(result["evidence_frame_id"], 41)
            self.assertEqual(result["publication_timestamp_us"], 1000001)
            self.assertEqual(result["scene_observation_timestamp_us"], 1000000)
            self.assertTrue(result["scene_ready"])
            self.assertTrue(result["mask_current"])
            self.assertTrue(result["protected"])

            # A usable plane cannot be bound to the completion's own clock: the scene it was
            # observed against is the kept one.
            identity[20] = 1000001
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "UIP4 usable verdict differs"):
                dump_contract.verify_v2_dump_geometry(root)
            # Nor can the identity name a third clock.
            identity[20] = 999998
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "SCT5 identity names a clock"):
                dump_contract.verify_v2_dump_geometry(root)
            # A scene state that is not the depth owner's is not the one observed against.
            identity[20] = 999999
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            self._rewrite_scene_clock(root, manifest, 999999)
            with self.assertRaisesRegex(ValueError, "UIP4 usable verdict differs"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_kept_depth_dump_needs_no_trace(self):
        # The trace is recorded only with diagnostics on. A frame that kept its depth is most
        # frames of a still picture, so its package stands on the scene's own state.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, plane, identity = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True)
            identity[20] = 1000000
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            self._rewrite_scene_clock(root, manifest, 1000000)
            result = dump_contract.verify_v2_dump_geometry(root)["subtitle_conditioning"]
            self.assertTrue(result["depth_kept"])
            self.assertEqual(result["publication_timestamp_us"], 1000001)
            self.assertEqual(result["scene_observation_timestamp_us"], 1000000)
            self.assertTrue(result["scene_ready"])
            self.assertTrue(result["protected"])
            # The clock must still be the scene's own, and an earlier one.
            identity[20] = 999999
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "SCT5 identity names a clock"):
                dump_contract.verify_v2_dump_geometry(root)
            identity[20] = 1000002
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            self._rewrite_scene_clock(root, manifest, 1000002)
            with self.assertRaisesRegex(ValueError, "SCT5 identity names a clock"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_reuse_dump_rejects_the_retired_held_records_of_the_depth_owner(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, plane, identity = self._write_reuse_text_mask_dump(root)
            # The retired shape named the depth owner's frame in the state and the identity,
            # and its source time in the state.
            plane[4], identity[4] = 40, 40
            self._rewrite_words(root, manifest, "subtitle_plane_state.u32", plane)
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "UIP4 frame/time/source/field/reserved"):
                dump_contract.verify_v2_dump_geometry(root)
            plane[4], identity[4] = 41, 41
            plane[8] = 1000000
            self._rewrite_words(root, manifest, "subtitle_plane_state.u32", plane)
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "observation timestamp differs"):
                dump_contract.verify_v2_dump_geometry(root)
            plane[8] = 1000001
            self._rewrite_words(root, manifest, "subtitle_plane_state.u32", plane)
            identity[4] = 40
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "SCT5 identity"):
                dump_contract.verify_v2_dump_geometry(root)

    def _attach_text_holding_gpu_trace(self, root, manifest, plane, *, work=None):
        """Attach a trace whose matched record carries ``plane`` held at its plane.

        The record is the fixture's forced root that asked for an observation without the mask
        network (work 2, an abstention), the root of a mask the host was given. ``work`` 1 makes
        it a root that asked for the mask network, which then did not run.
        """
        input_region = json.loads((root / "depth_input_region.json").read_text(encoding="utf-8"))
        self._attach_gpu_trace(root, manifest, input_region, 770, 434)
        raw, parsed, domain_tag = self._gpu_trace_ring_payload(input_region, 770, 434)
        words = list(struct.unpack(f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        if work is not None:
            words[base + 14] = work
            words[base + 24 + 13] = work
            words[base + 24 + 14] = work ^ dump_contract.GPU_TRACE_WORK_FLAGS_COOKIE
        words[base + 88:base + 128] = plane
        words[base + 128:base + 134] = [
            coordinate.TEXT_MASK.condition_param_schema, coordinate.TEXT_MASK.condition_param_tag,
            1, 0, 2, plane[27]]
        raw = self._pack_uint32_words(words)
        self._write_hashed_payload(root, manifest, "gpu_trace_ring.u32", raw)
        if work is None:
            # The decoded document is the one of a ring whose given mask is accepted. A ring
            # the reader refuses is refused before its decoded document is compared.
            trace = dump_contract.validate_gpu_trace_ring(
                raw, matched_frame_id=41, analysis_generation=parsed["analysis_generation"],
                source_width=parsed["inference_width"], source_height=parsed["inference_height"],
                field_width=770, field_height=434, expected_domain_tag=domain_tag,
                input_domain_reset=parsed["input_domain_reset"], matched_text_given=True)
            self._write_hashed_payload(
                root, manifest, "gpu_trace.json",
                (json.dumps(trace["decoded"], indent=2) + "\n").encode("utf-8"))
        (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

    def test_given_mask_dump_is_the_ordinary_package_over_the_given_rows(self):
        import numpy as np

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, plane, identity = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True, given_rows=(640, 96))
            # Without the optional trace the package is complete.
            subtitle = dump_contract.verify_v2_dump_geometry(root)["subtitle_conditioning"]
            self.assertTrue(subtitle["mask_given"])
            self.assertTrue(subtitle["mask_current"])
            self.assertTrue(subtitle["protected"])
            self.assertEqual((subtitle["band_top"], subtitle["band_height"]), (640, 96))
            self.assertEqual(subtitle["active_level"], 2)

            # Its root asked for an observation without the mask network, and that abstention
            # holds the given text.
            self._attach_text_holding_gpu_trace(root, manifest, plane)
            verified = dump_contract.verify_v2_dump_geometry(root)
            matched = verified["gpu_trace"]["matched_record"]
            self.assertEqual(matched["expected_work"]["name"], "subtitle-observation")
            self.assertEqual(matched["subtitle_disposition"]["name"], "abstention")
            self.assertEqual(matched["subtitle_plane"]["current_count"], 1)
            self.assertTrue(verified["subtitle_conditioning"]["protected"])

            # The matte the draw read has the given rows, not the whole picture's.
            def publish(matte_values):
                payload = matte_values.tobytes()
                (root / "actual_draw_M.u32").write_bytes(payload)
                manifest["artifacts"]["actual_draw_M.u32"] = {
                    "available": True, "required": False,
                    "stage": "actual draw binding observation",
                    "description": "authored test draw observation",
                    "sha256": hashlib.sha256(payload).hexdigest(), "byte_count": len(payload),
                    "unavailable_reason": ""}
                (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
                return dump_contract.verify_v2_dump_geometry(root)["subtitle_conditioning"]["matte"]

            matte = np.zeros((96, 1920), dtype="<u4")
            matte[5, 10] = 1
            self.assertEqual(publish(matte), {
                "available": True, "protected_pixels": 1, "count_matches_plane_state": True})
            self.assertFalse(publish(np.zeros((1080, 1920), dtype="<u4"))["available"])

    def test_given_mask_dump_rejects_network_band_sized_records(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, plane, identity = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True, given_rows=(640, 96))
            dump_contract.verify_v2_dump_geometry(root)

            # A band of the whole picture's size is not the band of the given rows.
            given_band = (root / "text_band.rgba16f").read_bytes()
            self._write_hashed_payload(root, manifest, "text_band.rgba16f", bytes(1920 * 1080 * 8))
            (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "byte_count"):
                dump_contract.verify_v2_dump_geometry(root)
            manifest["dimensions"]["text_band"]["height"] = 1080
            manifest["artifacts"]["text_band.rgba16f"]["byte_count"] = 1920 * 1080 * 8
            (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "byte_count"):
                dump_contract.verify_v2_dump_geometry(root)
            manifest["dimensions"]["text_band"]["height"] = 96
            manifest["artifacts"]["text_band.rgba16f"]["byte_count"] = 1920 * 96 * 8
            self._write_hashed_payload(root, manifest, "text_band.rgba16f", given_band)
            (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            dump_contract.verify_v2_dump_geometry(root)

            # Nor does the identity of a given mask name the whole picture.
            identity[10:12] = [0, 1080]
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "SCT5 identity"):
                dump_contract.verify_v2_dump_geometry(root)
            identity[10:12] = [640, 96]
            self._rewrite_words(root, manifest, "text_identity.u32", identity)

            # A given mask takes the mask network's place: its root never asks for the network.
            self._attach_text_holding_gpu_trace(
                root, manifest, plane, work=dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK)
            with self.assertRaisesRegex(ValueError, "asked for the mask network on a given mask"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_abstention_holding_text_without_given_rows_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            # The mask network's package: its rows are the whole picture, so nothing was given.
            manifest, plane, _ = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True)
            dump_contract.verify_v2_dump_geometry(root)
            self._attach_text_holding_gpu_trace(root, manifest, plane)
            with self.assertRaisesRegex(ValueError, "abstention cannot claim"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_gpu_trace_abstention_holds_text_only_for_a_given_mask(self):
        offsets = dump_contract.GPU_TRACE_RECORD_OFFSETS
        base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        optional = dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK

        def holding_text(words, record_base):
            plane = record_base + offsets["subtitle_plane_begin"]
            condition = record_base + offsets["subtitle_condition_begin"]
            words[plane + 2], words[plane + 3], words[plane + 37] = 1, 1, 1
            words[condition + 2:condition + 6] = [1, 0, 2, words[plane + 27]]

        def ask_for_the_mask_network(words, record_base):
            transaction = record_base + offsets["transaction_begin"]
            words[record_base + offsets["expected_work"]] = optional
            words[transaction + 13] = optional
            words[transaction + 14] = optional ^ dump_contract.GPU_TRACE_WORK_FLAGS_COOKIE

        # The fixture's root asked for an observation without the mask network: an abstention.
        words, domain_tag = self._small_gpu_trace_words()
        holding_text(words, base)
        with self.assertRaisesRegex(ValueError, "abstention cannot claim"):
            self._validate_small_gpu_trace(words, domain_tag)
        row = self._validate_small_gpu_trace(
            words, domain_tag, matched_text_given=True)["decoded"]["records"][0]
        self.assertEqual(row["subtitle_disposition"]["name"], "abstention")
        self.assertEqual(row["expected_work"]["name"], "subtitle-observation")
        self.assertEqual(row["subtitle_plane"]["current_count"], 1)
        self.assertTrue(row["subtitle_condition"]["active"])

        # A given mask without text in the picture is an ordinary empty abstention.
        empty, _ = self._small_gpu_trace_words()
        self._validate_small_gpu_trace(empty, domain_tag, matched_text_given=True)

        # The mask network's own abstention holds no text, and is not a given mask's root.
        network = words.copy()
        ask_for_the_mask_network(network, base)
        with self.assertRaisesRegex(ValueError, "abstention cannot claim"):
            self._validate_small_gpu_trace(network, domain_tag)
        with self.assertRaisesRegex(ValueError, "asked for the mask network on a given mask"):
            self._validate_small_gpu_trace(network, domain_tag, matched_text_given=True)

        # An earlier root is held only to the work it asked for: the ring does not record
        # whether its mask was given, and the dumped later frame may have no text of its own.
        earlier, domain_tag = self._small_gpu_trace_words(slot=0, sequence=2)
        self._add_prior_gpu_trace_infer(earlier, frame=40, timestamp=1_000_000)
        oldest = base + (dump_contract.GPU_TRACE_CAPACITY - 1) * dump_contract.GPU_TRACE_RECORD_WORD_COUNT
        holding_text(earlier, oldest)
        records = self._validate_small_gpu_trace(earlier, domain_tag)["decoded"]["records"]
        self.assertEqual([row["subtitle_plane"]["current_count"] for row in records], [1, 0])
        ask_for_the_mask_network(earlier, oldest)
        with self.assertRaisesRegex(ValueError, "abstention cannot claim"):
            self._validate_small_gpu_trace(earlier, domain_tag)

    def test_schema46_requires_an_independent_positive_publication_clock(self):
        for timestamp in (None, 0, -1, True, 1.0, 1 << 64):
            changed = copy.deepcopy(self.manifest)
            if timestamp is None:
                changed.pop("matched_observation_timestamp_us")
            else:
                changed["matched_observation_timestamp_us"] = timestamp
            with self.subTest(timestamp=timestamp), self.assertRaisesRegex(
                    ValueError, "observation timestamp|publication timestamp"):
                dump_contract.validate_v2_dump_manifest_document(changed)


    def test_geometry_verifier_rejects_text_protection_records_of_another_observation(self):
        condition_name = "subtitle_condition_params.u32"
        faults = {
            "state-frame": ("subtitle_plane_state.u32", 4, 42, "UIP4 frame/time/source/field/reserved"),
            "state-time": ("subtitle_plane_state.u32", 8, 1000002, "observation timestamp differs"),
            "state-protected-word": ("subtitle_plane_state.u32", 3, 3, "flags/protected word"),
            "state-reserved-word": ("subtitle_plane_state.u32", 21, 1, "reserved words"),
            "state-tail": ("subtitle_plane_state.u32", 24, 0, "inactive adaptive UI tail"),
            "identity-frame": ("text_identity.u32", 4, 42, "SCT5 identity"),
            "identity-band": ("text_identity.u32", 11, 319, "SCT5 identity"),
            "identity-recipe": ("text_identity.u32", 22, 26, "SCT5 identity"),
            "condition-count": (condition_name, 2, 2, "SCP4 active payload"),
            "condition-kind": (condition_name, 3, 1, "SCP4 active payload"),
            "condition-plane": (condition_name, 5, 0, "SCP4 active payload"),
            "condition-tag": (condition_name, 1, 999, "SCP4 condition has an invalid schema/tag"),
        }
        for name, (artifact, index, value, expected) in faults.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
                manifest, _, _ = self._activate_synthetic_text_mask_dump(
                    root, manifest, protected=True)
                payload = (root / artifact).read_bytes()
                words = list(struct.unpack(f"<{len(payload) // 4}I", payload))
                words[index] = value
                self._rewrite_words(root, manifest, artifact, words)
                with self.assertRaisesRegex(ValueError, expected):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_joins_the_mask_word_to_the_plane_state_and_the_scene(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, plane, identity = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True)
            # A usable plane state needs a current mask.
            identity[2] = identity[23] = 0
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            with self.assertRaisesRegex(ValueError, "usable verdict"):
                dump_contract.verify_v2_dump_geometry(root)
            # And a current mask over a usable scene needs a usable plane state.
            identity[2] = identity[23] = 1
            self._rewrite_words(root, manifest, "text_identity.u32", identity)
            unusable = self._valid_plane_state_words(generation=0, usable=False)
            self._rewrite_words(root, manifest, "subtitle_plane_state.u32", unusable)
            with self.assertRaisesRegex(ValueError, "usable verdict"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_rejects_rehashed_sidecar_corruption(self):
        corruptions = {
            "source-size": ("render_source.bin", lambda data: data[:-1], "native source"),
            "condition-binding": (
                "subtitle_condition_params.json",
                lambda data: data.replace(b'text_identity.u32', b'foreign_identity.u32'),
                "unknown tuple binding"),
            "condition-json": ("subtitle_condition_params.json", lambda data: data[:-1], "invalid JSON"),
        }
        for name, (artifact, corrupt, expected) in corruptions.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
                manifest, _, _ = self._activate_synthetic_text_mask_dump(root, manifest)
                original = (root / artifact).read_bytes()
                self._write_hashed_payload(root, manifest, artifact, corrupt(original))
                (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, expected):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_final_field_stays_the_limiter_replay_while_text_is_protected(self):
        import numpy as np

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, fields = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, _, _ = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True)
            dump_contract.verify_v2_dump_geometry(root)
            # Text is held at its plane by the draw. A field that moved under the band is not
            # the scene's field.
            changed = fields["shadow_final_parallax"].copy()
            changed[400, 300] = np.nextafter(changed[400, 300], np.float32(np.inf), dtype=np.float32)
            self._write_hashed_payload(
                root, manifest, "shadow_final_parallax.f32", changed.astype("<f4").tobytes())
            (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "exact recurrence/serial-Q30 limiter replay"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_actual_draw_matte_is_summarized_against_the_dumped_observation(self):
        import numpy as np

        def descriptor(payload):
            return {"available": True, "required": False,
                    "stage": "actual draw binding observation",
                    "description": "authored test draw observation",
                    "sha256": hashlib.sha256(payload).hexdigest(), "byte_count": len(payload),
                    "unavailable_reason": ""}

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root, width=770, height=434)
            manifest, plane, identity = self._activate_synthetic_text_mask_dump(
                root, manifest, protected=True)
            plane[37] = 3
            self._rewrite_words(root, manifest, "subtitle_plane_state.u32", plane)
            matte = np.zeros((1080, 1920), dtype="<u4")
            matte[5, 10:13] = 1

            def publish(matte_values):
                payload = matte_values.tobytes()
                (root / "actual_draw_M.u32").write_bytes(payload)
                manifest["artifacts"]["actual_draw_M.u32"] = descriptor(payload)
                (root / "dump_manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
                return dump_contract.verify_v2_dump_geometry(root)["subtitle_conditioning"]["matte"]

            self.assertEqual(publish(matte), {
                "available": True, "protected_pixels": 3, "count_matches_plane_state": True})
            # A corner logo's pixels (2) are protected but do not choose the plane while there is text.
            matte[6, 10] = 2
            self.assertEqual(publish(matte), {
                "available": True, "protected_pixels": 4, "count_matches_plane_state": True})
            # A matte that marks another count than the plane state recorded is reported.
            matte[6, 11] = 1
            self.assertEqual(publish(matte), {
                "available": True, "protected_pixels": 5, "count_matches_plane_state": False})
            # With no text the logo's pixels choose the plane.
            logo_only = np.zeros((1080, 1920), dtype="<u4")
            logo_only[5, 10:13] = 2
            self.assertEqual(publish(logo_only), {
                "available": True, "protected_pixels": 3, "count_matches_plane_state": True})
            # A texture that is not a 0/1/2 matte of the band is not summarized as one.
            self.assertFalse(publish(np.full((1080, 1920), 3, dtype="<u4"))["available"])
            self.assertFalse(publish(np.zeros((1, 1920), dtype="<u4"))["available"])
            (root / "actual_draw_M.u32").write_bytes(bytes(8))
            with self.assertRaisesRegex(ValueError, "content hash mismatch"):
                dump_contract.verify_v2_dump_geometry(root)


    def test_roi_warp_map_preserves_and_rejects_historical_analytic_export(self):
        # Literal Build122 schema50 exporter dictionary (3840x2160 ROI capture).
        # This checks manifest semantics only, not availability/authenticity of its pixels.
        exported = json.loads(r'''
{
  "warp_map_contract": {
    "artifact": "warp_map.f32",
    "available": true,
    "channels": [
      "raw_reproject_source_u_normalized"
    ],
    "content_scale_x": 1.0,
    "content_scale_y": 1.0,
    "derived_inverse_displacement_output_eye_px": "(raw_reproject_source_u_normalized - aspect_fitted_unwarped_source_u) * content_scale_x * eye_width",
    "derived_signed_binocular_disparity_px": "invert both eye maps at common source-U samples; x_right - x_left",
    "dtype": "float32-le",
    "eye_height": 2160,
    "eye_width": 3840,
    "height": 2160,
    "layout": "row-major",
    "live_sample_source_u_normalized": "clamp(raw_reproject_source_u_normalized, 0, 1)",
    "schema": 3,
    "source_height": 2160,
    "source_width": 3840,
    "validity": {
      "content": "derive from content_scale_x/content_scale_y and packed output coordinate",
      "inverse": "selected pre-clamp U from crop-local Base inverse with depth_input_region embedding or analytic UI plane via native glyph matte",
      "mask": "warp_mask.png red marks finite-source boundary extrapolation; V2 has no internal owner or synthetic-fill path"
    },
    "width": 7680
  },
  "dimensions": {
    "warp_map": {
      "format": "DXGI_FORMAT_R32_FLOAT",
      "format_value": 41,
      "height": 2160,
      "width": 7680
    },
    "warp_mask": {
      "format": "DXGI_FORMAT_B8G8R8A8_UNORM",
      "format_value": 87,
      "height": 2160,
      "width": 7680
    },
    "packed_sbs": {
      "format": "DXGI_FORMAT_R16G16B16A16_FLOAT",
      "format_value": 10,
      "height": 2160,
      "width": 7680
    },
    "eye": {
      "height": 2160,
      "width": 3840
    },
    "source": {
      "format": "DXGI_FORMAT_R16G16B16A16_FLOAT",
      "format_value": 10,
      "height": 2160,
      "width": 3840
    },
    "content_fit": {
      "scale_x": 1.0,
      "scale_y": 1.0
    }
  },
  "artifacts": {
    "warp_map.f32": {
      "available": true,
      "description": "Raw normalized full-source U selected by production Reproject after crop-local field embedding and the outside-only zero-plane collar.",
      "required": true,
      "sha256": "7b50895bab9c5bf596fff9b8ce8380724d066ced27736a4f9c85a188411bf50f",
      "stage": "exact full-source inverse-warp mapping"
    },
    "warp_mask.png": {
      "available": true,
      "description": "Red marks inverse samples outside the finite source interval that the live renderer clamps to the nearest boundary column; V2 has no internal owner selection or synthetic fill.",
      "required": true,
      "sha256": "ce3455569ff90b94ff0db9b72ad0f8e303bb14ea4e58569e41fc0751f454ddad",
      "stage": "V2 boundary-extrapolation mask"
    }
  }
}
''')
        with self.assertRaisesRegex(ValueError, "warp-map semantics"):
            dump_contract._validate_warp_map_manifest(
                exported, exported["artifacts"], exported["dimensions"], "window-region")
        # A separately authored current contract preserves the literal historical export above.
        current = copy.deepcopy(exported)
        current["warp_map_contract"]["validity"]["inverse"] = (
            "pre-clamp U from crop-local ordinary Base inverse with depth_input_region embedding")
        value = dump_contract._validate_warp_map_manifest(
            current, current["artifacts"], current["dimensions"], "window-region")
        self.assertTrue(value["available"])
        self.assertEqual((value["width"], value["height"]), (7680, 2160))
        self.assertIn(current["warp_map_contract"]["validity"]["inverse"],
                      (REPO / "src/platform/windows/sbs_debug_dump_package.cpp").read_text())
        mutations = {
            "retired-pure-inverse": lambda c: c["validity"].update({"inverse":
                "11-step contractive fixed-point solution of crop-local q embedded by "
                "depth_input_region.json scale and outside-only zero-plane collar"}),
            "unknown-inverse": lambda c: c["validity"].update({"inverse": "ordinary Base only"}),
            "extra-validity": lambda c: c["validity"].update({"unknown": True}),
            "extra-root": lambda c: c.update({"unknown": True}),
            "changed-channel": lambda c: c.update({"channels": ["source_u"]}),
        }
        for name, mutate in mutations.items():
            with self.subTest(fault=name):
                changed = copy.deepcopy(current)
                mutate(changed["warp_map_contract"])
                with self.assertRaisesRegex(ValueError, "unknown warp-map semantics"):
                    dump_contract._validate_warp_map_manifest(
                        changed, changed["artifacts"], changed["dimensions"], "window-region")
        with self.assertRaisesRegex(ValueError, "unknown warp-map semantics"):
            dump_contract._validate_warp_map_manifest(
                exported, exported["artifacts"], exported["dimensions"], "full-source")

    def test_fused_roi_authenticates_adaptive_profile_from_both_dimensions_and_region(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, region, _ = self._write_synthetic_roi_geometry_dump(root, fused=True)
            decoded = dump_contract.validate_v2_dump_manifest_document(manifest)
            self.assertEqual((decoded["embedded_dav2_width"], decoded["embedded_dav2_height"]),
                             (434, 630))
            self.assertEqual(region["analysis"]["tensor_content_rect_px"],
                             {"left": 0, "top": 2, "right": 868, "bottom": 1256})
            self.assertTrue(dump_contract.verify_v2_dump_geometry(root)["window_region_verified"])

            stale = copy.deepcopy(manifest)
            self._set_manifest_capture_grid(stale, 1540, 868)
            with self.assertRaisesRegex(ValueError, "exact source-derived production profile"):
                dump_contract.validate_v2_dump_manifest_document(stale)

            # A valid, supported desktop shape with internally coherent padding still
            # cannot stand in for a window-selected high profile.
            old = copy.deepcopy(region)
            old["analysis"].update({
                "tensor_extent_px": {"width": 1540, "height": 868},
                "tensor_content_rect_px": {"left": 470, "top": 0, "right": 1070, "bottom": 868},
                "padded_area_fraction": dump_contract._float32(1.0 - 300 / 770),
            })
            with self.assertRaisesRegex(ValueError, "exact source-derived window profile"):
                dump_contract.validate_depth_input_region_document(old)

            shifted = copy.deepcopy(region)
            shifted["analysis"]["tensor_content_rect_px"]["top"] += 1
            with self.assertRaisesRegex(ValueError, "deterministic authenticated"):
                dump_contract.validate_depth_input_region_document(shifted)

    def test_roi_geometry_verifier_authenticates_region_border_map_and_zero_plane(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._write_synthetic_roi_geometry_dump(root)
            summary = dump_contract.verify_v2_dump_geometry(root)

            self.assertEqual(summary["depth_input_region"]["mode"], "window-region")
            self.assertTrue(summary["window_region_verified"])
            self.assertEqual(
                summary["depth_input_region"]["authorization"]["observer_generation"],
                901)
            self.assertNotEqual(
                summary["depth_input_region"]["analysis_generation"], 901)
            evidence = summary["roi_exterior_zero_evidence"]
            self.assertTrue(evidence["applicable"])
            self.assertTrue(evidence["has_exterior_zero_plane"])
            self.assertGreater(evidence["beyond_collar_sample_count"], 0)
            self.assertEqual(evidence["max_abs_identity_error_output_eye_px"], 0.0)
        self.assertEqual(
            summary["depth_input_region"]["inference_rect"],
            (330, 53, 630, 487))
        self.assertEqual(
            summary["depth_input_region"]["tensor_content_rect"],
            (235, 0, 535, 434))

    def test_roi_geometry_verifier_binds_frame_stats_to_nonpadding_content(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, region, _ = self._write_synthetic_roi_geometry_dump(root)
            content = region["analysis"]["tensor_content_rect_px"]
            expected_count = float(
                (content["right"] - content["left"]) *
                (content["bottom"] - content["top"]))
            stats_path = root / "shadow_frame_stats.json"
            stats = json.loads(stats_path.read_text(encoding="utf-8"))
            self.assertEqual(stats["named_values"]["texel_count"], expected_count)

            # A full-tensor count incorrectly includes synthetic letterbox padding. Even with a
            # matching descriptor hash, it is not the exact analysis population for this frame.
            full_tensor_count = float(770 * 434)
            stats["named_values"]["valid_count"] = full_tensor_count
            stats["named_values"]["texel_count"] = full_tensor_count
            payload = json.dumps(stats).encode("utf-8")
            stats_path.write_bytes(payload)
            manifest["artifacts"]["shadow_frame_stats.json"]["sha256"] = hashlib.sha256(
                payload).hexdigest()
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "exact analysis content"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_roi_geometry_verifier_uses_content_width_for_full_tensor_recurrences(self):
        import numpy as np

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, region, _ = self._write_synthetic_roi_geometry_dump(root)
            content = region["analysis"]["tensor_content_rect_px"]
            left, right = content["left"], content["right"]
            width, height = 770, 434

            candidate = np.zeros((height, width), dtype=np.float32)
            split = left + (right - left) // 2
            candidate[:, split:] = np.float32(0.001)
            majorant, conditioned, final = dump_contract._replay_v2_limiter_fields(
                candidate, right - left)

            fields = {
                "shadow_candidate_parallax.f32": candidate,
                "shadow_vertical_majorant.f32": majorant,
                "shadow_vertical_conditioned.f32": conditioned,
                "shadow_final_parallax.f32": final,
            }
            for name, values in fields.items():
                self._write_hashed_payload(
                    root, manifest, name, values.astype("<f4").tobytes())
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertEqual(
                summary["depth_input_region"]["tensor_content_rect"],
                (235, 0, 535, 434))

            # The old whole-tensor denominator would propagate the 0.001 cliff leftward. It is
            # a different exact recurrence and must now fail closed.
            _, _, legacy = dump_contract._replay_v2_limiter_fields(candidate, width)
            self.assertFalse(np.array_equal(final, legacy))
            self._write_hashed_payload(
                root, manifest, "shadow_final_parallax.f32",
                legacy.astype("<f4").tobytes())
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "exact recurrence"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_roi_geometry_verifier_accepts_foreground_window_provenance(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _, _ = self._write_synthetic_roi_geometry_dump(root)

            depth_input = json.loads((root / "depth_input_region.json").read_text())
            depth_input["authorization"].update({
                "authority_kind": "foreground-client",
                "document_id": 0,
                "video_id": 0,
            })
            depth_payload = json.dumps(depth_input).encode("utf-8")
            (root / "depth_input_region.json").write_bytes(depth_payload)
            manifest["artifacts"]["depth_input_region.json"]["sha256"] = (
                hashlib.sha256(depth_payload).hexdigest())

            provenance = json.loads((root / "window_region.json").read_text())
            provenance["authority_kind"] = "foreground-client"
            provenance["identity"].update({"document_id": 0, "video_id": 0})
            provenance_payload = json.dumps(provenance).encode("utf-8")
            (root / "window_region.json").write_bytes(provenance_payload)
            manifest["artifacts"]["window_region.json"]["sha256"] = (
                hashlib.sha256(provenance_payload).hexdigest())
            (root / "dump_manifest.json").write_text(json.dumps(manifest))

            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertEqual(
                summary["window_region"]["authority_kind"], "foreground-client")
            self.assertEqual(
                summary["depth_input_region"]["authorization"]["document_id"], 0)

    def test_roi_geometry_verifier_rejects_hashed_authority_and_zero_map_tampering(self):
        import hashlib

        import numpy as np

        mutations = (
            "region-hash", "border-hash", "map-hash", "mask-hash", "map-nonzero",
            "authorization-mismatch", "semantic-mismatch")
        for mutation in mutations:
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                manifest, _, warp_map = self._write_synthetic_roi_geometry_dump(root)
                if mutation == "region-hash":
                    document = json.loads((root / "depth_input_region.json").read_text())
                    document["analysis"]["analysis_generation"] += 1
                    (root / "depth_input_region.json").write_text(json.dumps(document))
                    expected = "depth_input_region.json content hash mismatch"
                elif mutation == "mask-hash":
                    (root / "warp_mask.png").write_bytes(b"tampered mask")
                    expected = "warp_mask.png content hash mismatch"
                elif mutation in {
                        "border-hash", "authorization-mismatch", "semantic-mismatch"}:
                    document = json.loads((root / "window_region.json").read_text())
                    if mutation == "semantic-mismatch":
                        document["coordinate_space"]["capture_rect_px"]["right"] -= 1
                    else:
                        document["identity"]["generation"] += 1
                    payload = json.dumps(document).encode("utf-8")
                    (root / "window_region.json").write_bytes(payload)
                    expected = ("window_region.json content hash mismatch"
                                if mutation == "border-hash" else
                                "authorization disagrees" if mutation == "authorization-mismatch"
                                else "semantic rectangle disagrees")
                    if mutation != "border-hash":
                        manifest["artifacts"]["window_region.json"]["sha256"] = (
                            hashlib.sha256(payload).hexdigest())
                        (root / "dump_manifest.json").write_text(json.dumps(manifest))
                else:
                    changed = warp_map.copy()
                    changed[0, 0] = np.float32(changed[0, 0] + 0.01)
                    payload = changed.astype("<f4").tobytes()
                    (root / "warp_map.f32").write_bytes(payload)
                    expected = ("warp_map.f32 content hash mismatch" if mutation == "map-hash"
                                else "nonzero beyond conservative collar support")
                    if mutation == "map-nonzero":
                        manifest["artifacts"]["warp_map.f32"]["sha256"] = hashlib.sha256(
                            payload).hexdigest()
                        (root / "dump_manifest.json").write_text(json.dumps(manifest))
                with self.assertRaisesRegex(ValueError, expected):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_roi_geometry_verifier_reports_when_collar_covers_all_exterior_samples(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._write_synthetic_roi_geometry_dump(root, near_full=True)
            summary = dump_contract.verify_v2_dump_geometry(root)
            evidence = summary["roi_exterior_zero_evidence"]
            self.assertFalse(evidence["applicable"])
            self.assertFalse(evidence["has_exterior_zero_plane"])
            self.assertEqual(evidence["beyond_collar_sample_count"], 0)
            self.assertGreater(evidence["exterior_content_sample_count"], 0)
            self.assertGreater(evidence["max_horizontal_collar_source_px"], 0.0)

    def test_roi_manifest_dimensions_and_replay_fail_closed(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _, _ = self._write_synthetic_roi_geometry_dump(root)
            decoded = dump_contract.validate_v2_dump_manifest_document(manifest)
            self.assertEqual(decoded["position_authority"], [
                "shadow_final_parallax", "depth_input_region"])
            self.assertEqual(
                manifest["dimensions"]["source"]["format"],
                "DXGI_FORMAT_R16G16B16A16_FLOAT")
            with self.assertRaisesRegex(ValueError, "ROI-active Dump 3D replay"):
                _require_supported_replay_domain({"status": "validated", **decoded})

            changed = copy.deepcopy(manifest)
            changed["dimensions"]["analysis_source"]["width"] += 1
            (root / "dump_manifest.json").write_text(json.dumps(changed))
            with self.assertRaisesRegex(ValueError, "analysis-source dimensions"):
                dump_contract.verify_v2_dump_geometry(root)

            changed = copy.deepcopy(manifest)
            changed["dimensions"]["analysis_source"].update({
                "format": "DXGI_FORMAT_B8G8R8A8_UNORM",
                "format_value": 87,
            })
            with self.assertRaisesRegex(ValueError, "analysis-source dimensions"):
                dump_contract.validate_v2_dump_manifest_document(changed)

            changed = copy.deepcopy(manifest)
            changed["dimensions"]["model_input"]["layout"] = "NHWC"
            with self.assertRaisesRegex(ValueError, "crop-local tensor dimensions"):
                dump_contract.validate_v2_dump_manifest_document(changed)

    def test_geometry_verifier_cross_validates_advertised_window_region(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            self._advertise_window_region(root, manifest)
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertTrue(summary["window_region_verified"])
            self.assertEqual(summary["window_region"]["matched_frame_id"], 41)
            self.assertEqual(summary["window_region"]["right"], 1760)

    def test_full_source_window_statuses_remain_diagnostic(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            self._advertise_window_region(root, manifest)
            manifest["window_region"].update({
                "observer_status": "desktop-or-unsupported-client",
                "mapping_status": "outside-capture-monitor",
            })
            (root / "dump_manifest.json").write_text(json.dumps(manifest))
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertEqual(summary["depth_input_region"]["mode"], "full-source")
            self.assertTrue(summary["window_region_verified"])

    def test_ok_fullscreen_provenance_is_chromium_only(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            provenance = self._advertise_window_region(root, manifest)
            manifest["window_region"]["observer_status"] = "ok-fullscreen"
            provenance["coordinate_space"]["capture_rect_px"] = {
                "left": 0, "top": 0, "right": 1920, "bottom": 1080,
            }
            (root / "window_region.json").write_text(json.dumps(provenance))
            (root / "dump_manifest.json").write_text(json.dumps(manifest))
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertEqual(summary["window_region"]["authority_kind"], "chromium-video")

            provenance["authority_kind"] = "foreground-client"
            provenance["identity"].update({"document_id": 0, "video_id": 0})
            (root / "window_region.json").write_text(json.dumps(provenance))
            with self.assertRaisesRegex(ValueError, "no matched Chromium provenance"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_geometry_verifier_rejects_missing_malformed_and_mismatched_border(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            border = self._advertise_window_region(root, manifest)

            (root / "window_region.json").unlink()
            with self.assertRaisesRegex(ValueError, "missing or malformed"):
                dump_contract.verify_v2_dump_geometry(root)

            (root / "window_region.json").write_text("{", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "missing or malformed"):
                dump_contract.verify_v2_dump_geometry(root)

            changed = copy.deepcopy(border)
            changed["matched_frame_id"] = 42
            (root / "window_region.json").write_text(
                json.dumps(changed), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "parent frame"):
                dump_contract.verify_v2_dump_geometry(root)

            changed = copy.deepcopy(border)
            changed["coordinate_space"]["source_extent_px"]["width"] = 1919
            (root / "window_region.json").write_text(
                json.dumps(changed), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "source extent"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_unavailable_window_region_has_no_package_authority(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            self._advertise_window_region(root, manifest, available=False)
            # An unadvertised leftover is intentionally ignored: only the atomic manifest grants
            # diagnostic-package authority to this optional artifact.
            (root / "window_region.json").write_text("{", encoding="utf-8")
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertFalse(summary["window_region_verified"])
            self.assertIsNone(summary["window_region"])

    def test_manifest_rejects_inconsistent_window_region_advertisement(self):
        changed = copy.deepcopy(self.manifest)
        changed["window_region"] = {
            "available": True,
            "artifact": "window_region.json",
            "observer_status": "ok",
            "mapping_status": "ok",
            "geometry_authority": False,
            "renderer_authority": False,
        }
        changed["artifacts"]["window_region.json"] = {
            "available": False,
            "required": False,
            "stage": "matched-frame window region provenance",
            "description": "diagnostic test artifact",
        }
        with self.assertRaisesRegex(ValueError, "inconsistent window-region contract"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_geometry_verifier_rejects_content_and_chain_tampering(self):
        import hashlib

        import numpy as np

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, fields = self._write_synthetic_geometry_dump(root)

            # 1) Content byte flip: hash mismatch.
            final_path = root / "shadow_final_parallax.f32"
            payload = bytearray(final_path.read_bytes())
            payload[3] ^= 0x40
            final_path.write_bytes(bytes(payload))
            with self.assertRaisesRegex(ValueError, "content hash mismatch"):
                dump_contract.verify_v2_dump_geometry(root)

            # 2) Consistent hash but broken recurrence: chain mismatch.
            tampered = fields["shadow_final_parallax"].copy()
            tampered[5, 5] = np.float32(tampered[5, 5] + 0.001)
            tampered_bytes = tampered.astype("<f4").tobytes()
            final_path.write_bytes(tampered_bytes)
            manifest["artifacts"]["shadow_final_parallax.f32"]["sha256"] = (
                hashlib.sha256(tampered_bytes).hexdigest())
            (root / "dump_manifest.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "exact recurrence"):
                dump_contract.verify_v2_dump_geometry(root)

    def test_gpu_trace_contract_and_wrapped_raw_ring_are_exact(self):
        contract = self._gpu_trace_contract_document()
        summary = dump_contract.validate_gpu_trace_contract_document(contract)
        self.assertEqual(summary["capacity"], 300)
        self.assertEqual(dump_contract.GPU_TRACE_RING_SCHEMA, 5)
        self.assertEqual(dump_contract.GPU_TRACE_CONTRACT_SCHEMA, 7)
        self.assertEqual(dump_contract.GPU_TRACE_DECODED_SCHEMA, 9)
        self.assertEqual(summary["record_words"], 136)
        self.assertEqual(dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_plane_begin"], 88)
        self.assertEqual(dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_condition_begin"], 128)
        self.assertEqual(dump_contract.GPU_TRACE_RECORD_OFFSETS["observation_timestamp_low"], 134)
        self.assertEqual(dump_contract.GPU_TRACE_RECORD_OFFSETS["observation_timestamp_high"], 135)
        self.assertEqual(
            summary["source_closure_sha256"],
            dump_contract.GPU_TRACE_SOURCE_CLOSURE_SHA256)
        # The retired held value keeps its number out of use and the others keep theirs.
        self.assertEqual(contract["enums"]["subtitle_disposition"], {
            "suppressed": 0, "optional_text_mask": 1, "abstention": 2, "invalid": 6})
        self.assertEqual(contract["enums"]["retired_subtitle_disposition_values"], [5])
        for section in ("subtitle_plane", "subtitle_condition"):
            self.assertNotIn("held", contract["record_sections"][section]["validity"])
        retired = copy.deepcopy(contract)
        retired["enums"]["subtitle_disposition"]["held_with_depth"] = 5
        with self.assertRaisesRegex(ValueError, "stale enums"):
            dump_contract.validate_gpu_trace_contract_document(retired)
        for schema in (6, 8):
            with self.assertRaisesRegex(ValueError, "unknown layout"):
                dump_contract.validate_gpu_trace_contract_document({**contract, "schema": schema})
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, parsed, domain_tag = self._gpu_trace_ring_payload(
            input_region, 16, 12, slot=0, sequence=501,
            dump_forced_at_enqueue=False)
        words = list(struct.unpack(
            f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        newest_base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        oldest_base = (dump_contract.GPU_TRACE_HEADER_WORD_COUNT +
                       299 * dump_contract.GPU_TRACE_RECORD_WORD_COUNT)
        words[oldest_base:oldest_base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT] = (
            words[newest_base:newest_base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT])
        words[oldest_base + 2] = 500
        words[oldest_base + 3] = 0
        words[oldest_base + 4] = 40
        words[oldest_base + 5] = 0
        words[oldest_base + 14] = dump_contract.GPU_TRACE_WORK_NONE
        words[oldest_base + 15] = 0
        words[oldest_base + 16] = (
            dump_contract.GPU_TRACE_FLAG_INPUT_DOMAIN_RESET |
            dump_contract.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED)
        words[oldest_base + 17] = 0
        transaction = oldest_base + 24
        words[transaction + 13] = dump_contract.GPU_TRACE_WORK_NONE
        words[transaction + 14] = 0
        words[oldest_base + 88:oldest_base + 134] = [0xFFFFFFFF] * 46
        words[4:8] = [502, 0, 1, 2]
        raw = struct.pack(f"<{len(words)}I", *words)
        decoded = dump_contract.validate_gpu_trace_ring(
            raw,
            matched_frame_id=41,
            analysis_generation=0,
            source_width=1920,
            source_height=1080,
            field_width=16,
            field_height=12,
            expected_domain_tag=domain_tag,
            input_domain_reset=False,
        )
        self.assertEqual(decoded["record_count"], 2)
        self.assertEqual(decoded["oldest_sequence"], 500)
        self.assertEqual(decoded["next_sequence"], 502)
        self.assertEqual(decoded["matched_sequence"], 501)
        records = decoded["decoded"]["records"]
        self.assertEqual([record["ring_slot"] for record in records], [299, 0])
        self.assertTrue(records[0]["flags"]["subtitle_suppressed"])
        self.assertTrue(records[0]["flags"]["input_domain_reset"])
        self.assertTrue(records[0]["subtitle_condition"]["unused"])
        record = records[1]
        self.assertEqual(record["ring_slot"], 0)
        self.assertFalse(record["flags"]["dump_forced_at_enqueue"])
        self.assertEqual(record["depth_disposition"]["name"], "infer")
        self.assertEqual(record["subtitle_disposition"]["name"], "abstention")

    def test_gpu_trace_authenticated_reuse_preserves_explicit_suppression(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12)
        words = list(struct.unpack(
            f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        base, _ = self._set_gpu_trace_reuse(
            words, work=dump_contract.GPU_TRACE_WORK_NONE, host_outcome=0)
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_disposition"]] = 0
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["flags"]] |= (
            dump_contract.GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED)

        decoded = dump_contract.validate_gpu_trace_ring(
            struct.pack(f"<{len(words)}I", *words),
            matched_frame_id=41, analysis_generation=0,
            source_width=1920, source_height=1080,
            field_width=16, field_height=12,
            expected_domain_tag=domain_tag, input_domain_reset=False)
        record = decoded["decoded"]["records"][0]
        self.assertEqual(record["subtitle_disposition"]["name"], "suppressed")
        self.assertIn("subtitle-suppressed", record["subtitle_condition"]["reason"])

    def test_gpu_trace_authenticated_reuse_records_its_own_text_observation(self):
        optional = dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK
        observation = dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION
        for work, mask_ran, name in ((optional, True, "optional-text-mask"),
                                     (optional, False, "abstention"),
                                     (observation, False, "abstention")):
            with self.subTest(work=work, mask_ran=mask_ran):
                words, domain_tag = self._small_gpu_trace_words()
                self._set_gpu_trace_reuse(
                    words, work=work, host_outcome=1, mask_ran=mask_ran)
                record = self._validate_small_gpu_trace(
                    words, domain_tag)["decoded"]["records"][0]
                self.assertEqual(record["depth_disposition"]["name"], "reuse")
                self.assertEqual(record["subtitle_disposition"]["name"], name)
                self.assertTrue(record["flags"]["subtitle_branch_gated"])
                # The receipt, not a host flag, proves that the condition was written.
                self.assertTrue(record["flags"]["condition_executed"])
                self.assertFalse(record["flags"]["condition_executed_host_proven"])
                self.assertTrue(record["subtitle_condition"]["executed"])
                self.assertNotIn("held_with_depth", record["subtitle_condition"])
                # The plane is this record's own observation, not the depth owner's.
                self.assertEqual(record["subtitle_plane"]["frame_id"], 41)
                self.assertEqual(record["subtitle_plane"]["observation_timestamp_us"],
                                 record["observation_timestamp_us"])

    def test_gpu_trace_rejects_the_retired_held_reuse_shape(self):
        offsets = dump_contract.GPU_TRACE_RECORD_OFFSETS
        for work in (dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK,
                     dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION):
            with self.subTest(work=work):
                words, domain_tag = self._small_gpu_trace_words()
                base, _ = self._set_gpu_trace_reuse(
                    words, work=work, host_outcome=1, retired_hold=True)
                with self.assertRaisesRegex(ValueError, "retired held disposition"):
                    self._validate_small_gpu_trace(words, domain_tag)
                # Naming the disposition the receipt proves does not rescue a plane that
                # still names the depth owner's frame and source time.
                words[base + offsets["subtitle_disposition"]] = 2
                with self.assertRaisesRegex(ValueError, "invalid finalized UIP4"):
                    self._validate_small_gpu_trace(words, domain_tag)
                words[base + offsets["subtitle_plane_begin"] + 4] = 41
                with self.assertRaisesRegex(
                        ValueError, "source time differs from current publication"):
                    self._validate_small_gpu_trace(words, domain_tag)

    def test_gpu_trace_reuse_plane_follows_over_time_apart_from_the_prior_record(self):
        words, domain_tag = self._small_gpu_trace_words(slot=0, sequence=2)
        self._add_prior_gpu_trace_infer(words, frame=40, timestamp=1_000_000)
        base, _ = self._set_gpu_trace_reuse(
            words, work=dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION, host_outcome=1)
        # The plane keeps following over time on a reuse: its applied plane moves on.
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_plane_begin"] + 27] ^= 1
        records = self._validate_small_gpu_trace(words, domain_tag)["decoded"]["records"]
        self.assertEqual([row["depth_disposition"]["name"] for row in records],
                         ["infer", "reuse"])
        self.assertEqual([row["subtitle_disposition"]["name"] for row in records],
                         ["abstention", "abstention"])
        self.assertEqual([row["subtitle_plane"]["frame_id"] for row in records], [40, 41])
        self.assertEqual([row["subtitle_plane"]["observation_timestamp_us"] for row in records],
                         [row["observation_timestamp_us"] for row in records])
        self.assertNotEqual(records[0]["subtitle_plane"]["target_bits"],
                            records[1]["subtitle_plane"]["target_bits"])

    def test_gpu_trace_reuse_plane_requires_this_records_own_frame_and_clock(self):
        words, domain_tag = self._small_gpu_trace_words()
        base, _ = self._set_gpu_trace_reuse(
            words, work=dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION, host_outcome=1)
        plane = base + dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_plane_begin"]
        row = self._validate_small_gpu_trace(words, domain_tag)["decoded"]["records"][0]
        self.assertEqual(row["subtitle_plane"]["frame_id"], 41)
        self.assertEqual(row["subtitle_plane"]["observation_timestamp_us"],
                         row["observation_timestamp_us"])
        # The depth owner's older clock is as wrong as a newer one.
        for delta in (-1, 1):
            changed = words.copy()
            changed[plane + 8] += delta
            with self.subTest(delta=delta), self.assertRaisesRegex(
                    ValueError, "source time differs from current publication"):
                self._validate_small_gpu_trace(changed, domain_tag)
        changed = words.copy()
        changed[plane + 4] = 40
        with self.assertRaisesRegex(ValueError, "invalid finalized UIP4"):
            self._validate_small_gpu_trace(changed, domain_tag)

    def test_gpu_trace_abstention_cannot_claim_a_usable_observation(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12)
        words = list(struct.unpack(f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        plane = dump_contract.GPU_TRACE_HEADER_WORD_COUNT + 88
        for mask in (0, 1):
            changed = words.copy()
            changed[plane + 2], changed[plane + 3] = 1, mask
            with self.subTest(mask=mask), self.assertRaisesRegex(ValueError, "abstention cannot claim"):
                dump_contract.validate_gpu_trace_ring(
                    self._pack_uint32_words(changed), matched_frame_id=41, analysis_generation=0,
                    source_width=1920, source_height=1080, field_width=16, field_height=12,
                    expected_domain_tag=domain_tag, input_domain_reset=False)

    def test_gpu_trace_current_tuple_holds_text_with_count_one_and_no_kind(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12)
        words = list(struct.unpack(f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        transaction = base + 24
        work = dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK
        words[base + 14], words[base + 15] = work, 1
        words[transaction + 7] = dump_contract.GPU_TRACE_OPTIONAL_RECEIPT_MAGIC
        words[transaction + 1] = (1 ^ dump_contract.GPU_TRACE_DECISION_COOKIE ^
                                  dump_contract.GPU_TRACE_OPTIONAL_RECEIPT_MAGIC)
        words[transaction + 13] = work
        words[transaction + 14] = work ^ dump_contract.GPU_TRACE_WORK_FLAGS_COOKIE
        words[base + 90], words[base + 91] = 1, 1
        words[base + 128:base + 134] = [4, coordinate.TEXT_MASK.condition_param_tag,
                                       1, 0, 2, words[base + 88 + 27]]
        decoded = dump_contract.validate_gpu_trace_ring(
            self._pack_uint32_words(words), matched_frame_id=41, analysis_generation=0,
            source_width=1920, source_height=1080, field_width=16, field_height=12,
            expected_domain_tag=domain_tag, input_domain_reset=False)
        row = decoded["decoded"]["records"][0]
        self.assertEqual(row["subtitle_disposition"]["name"], "optional-text-mask")
        self.assertTrue(row["subtitle_condition"]["active"])
        self.assertEqual(row["subtitle_plane"]["current_count"], 1)
        self.assertNotIn("current_rectangles", row["subtitle_plane"])

    def test_gpu_trace_rejects_all_retired_approach_and_retreat_fields(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12)
        original = list(struct.unpack(f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        adaptive = (dump_contract.GPU_TRACE_HEADER_WORD_COUNT +
                    dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_plane_begin"] +
                    coordinate.TEXT_MASK.plane_adaptive_offset)
        for field in (1, 6, 7, 8, 9, 10, 11):
            words = original.copy()
            words[adaptive + field] |= 1
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "adaptive UI"):
                dump_contract.validate_gpu_trace_ring(
                    self._pack_uint32_words(words), matched_frame_id=41, analysis_generation=0,
                    source_width=1920, source_height=1080, field_width=16, field_height=12,
                    expected_domain_tag=domain_tag, input_domain_reset=False)
        words = original.copy()
        words[adaptive + 1] |= 2
        with self.assertRaisesRegex(ValueError, "adaptive UI"):
            dump_contract.validate_gpu_trace_ring(
                self._pack_uint32_words(words), matched_frame_id=41, analysis_generation=0,
                source_width=1920, source_height=1080, field_width=16, field_height=12,
                expected_domain_tag=domain_tag, input_domain_reset=False)

    def test_gpu_trace_newer_valid_empty_clears_hidden_plane_but_duplicate_clock_holds(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12)
        template = list(struct.unpack(f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        h, n = dump_contract.GPU_TRACE_HEADER_WORD_COUNT, dump_contract.GPU_TRACE_RECORD_WORD_COUNT
        timestamp = self.manifest["matched_observation_timestamp_us"]
        float_bits = lambda value: struct.unpack("<I", struct.pack("<f", value))[0]

        def record(frame, sequence, clock, count, target):
            row = template[h:h + n].copy()
            row[2:6] = [sequence, 0, frame, 0]
            work, marker = dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK, dump_contract.GPU_TRACE_OPTIONAL_RECEIPT_MAGIC
            row[14], row[15] = work, 1
            row[25] = 1 ^ dump_contract.GPU_TRACE_DECISION_COOKIE ^ marker
            row[31], row[37], row[38] = marker, work, work ^ dump_contract.GPU_TRACE_WORK_FLAGS_COOKIE
            plane = self._valid_plane_state_words(frame=frame, generation=0, timestamp=clock,
                source=(1920, 1080), field=(16, 12), protected=bool(count), usable=True)
            plane[27] = float_bits(target)
            row[88:128] = plane
            row[128:134] = [4, coordinate.TEXT_MASK.condition_param_tag,
                             count, 0, 2 if count else 0, plane[27] if count else 0]
            row[134:136] = [clock & 0xffffffff, clock >> 32]
            return row

        def check(clock, target, *, reset=False, prior=True):
            words = template.copy()
            rows = ([record(41, 1, timestamp, 1, .01)] if prior else [])
            current = record(42, 2 if prior else 1, clock, 0, target)
            if reset:
                current[16] |= dump_contract.GPU_TRACE_FLAG_INPUT_DOMAIN_RESET
            rows.append(current)
            words[4:8] = [len(rows) + 1, 0, len(rows), len(rows)]
            for slot, row in enumerate(rows):
                words[h + slot * n:h + (slot + 1) * n] = row
            return dump_contract.validate_gpu_trace_ring(self._pack_uint32_words(words),
                matched_frame_id=42, analysis_generation=0, source_width=1920, source_height=1080,
                field_width=16, field_height=12, expected_domain_tag=domain_tag, input_domain_reset=reset)

        check(timestamp + 33333, 0)
        with self.assertRaisesRegex(ValueError, "newer empty UI"):
            check(timestamp + 33333, .01)
        check(timestamp, .01)  # A genuinely new frame with repeated source time must hold.
        check(timestamp, 0, reset=True, prior=False)
        with self.assertRaisesRegex(ValueError, "newer empty UI"):
            check(timestamp, .01, reset=True, prior=False)

    def test_gpu_trace_rejects_retired_due_work_and_a_marker_without_its_work_on_reuse(self):
        for work in (4, 8, 16):
            with self.subTest(work=work):
                words, domain_tag = self._small_gpu_trace_words()
                self._set_gpu_trace_reuse(words, work=work, host_outcome=1)
                with self.assertRaisesRegex(ValueError, "depth disposition disagrees"):
                    self._validate_small_gpu_trace(words, domain_tag)
        # The mask network's marker authenticates only with the work that asks for it.
        words, domain_tag = self._small_gpu_trace_words()
        self._set_gpu_trace_reuse(
            words, work=dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION, host_outcome=1,
            mask_ran=True)
        with self.assertRaisesRegex(ValueError, "depth disposition disagrees"):
            self._validate_small_gpu_trace(words, domain_tag)

    def test_gpu_trace_reuse_is_classified_like_an_infer_and_never_held(self):
        import itertools

        optional = dump_contract.GPU_TRACE_WORK_OPTIONAL_TEXT_MASK
        observation = dump_contract.GPU_TRACE_WORK_SUBTITLE_OBSERVATION
        gated = dump_contract.GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED
        host_proven = (dump_contract.GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED |
                       dump_contract.GPU_TRACE_FLAG_CONDITION_EXECUTED)
        classify = dump_contract._gpu_trace_subtitle_disposition
        for depth in (1, 2):
            with self.subTest(depth=depth):
                self.assertEqual(classify(optional, 1, depth, True, True, gated), 1)
                self.assertEqual(classify(optional, 1, depth, True, False, gated), 2)
                self.assertEqual(classify(observation, 1, depth, True, False, gated), 2)
        # Only the GPU decides to keep depth: a host-proven publication cannot be a reuse.
        for work in (optional, observation):
            with self.subTest(work=work):
                self.assertEqual(classify(work, 1, 1, True, False, host_proven), 6)
        # No input yields the retired held value.
        for arguments in itertools.product(
                (0, 1, 2), (0, 1), (0, 1, 2), (False, True), (False, True), range(64)):
            self.assertNotEqual(classify(*arguments), 5, arguments)

    def test_gpu_trace_requires_nonzero_nondecreasing_observation_timestamps(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(
            input_region, 16, 12, slot=0, sequence=2)
        words = list(struct.unpack(
            f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        newest_base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        words[newest_base + 134] = 0
        words[newest_base + 135] = 0
        with self.assertRaisesRegex(ValueError, "observation timestamp"):
            dump_contract.validate_gpu_trace_ring(
                struct.pack(f"<{len(words)}I", *words),
                matched_frame_id=41, analysis_generation=0,
                source_width=1920, source_height=1080,
                field_width=16, field_height=12,
                expected_domain_tag=domain_tag, input_domain_reset=False)

        words = list(struct.unpack(
            f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        oldest_base = (dump_contract.GPU_TRACE_HEADER_WORD_COUNT +
                       (dump_contract.GPU_TRACE_CAPACITY - 1) *
                       dump_contract.GPU_TRACE_RECORD_WORD_COUNT)
        words[oldest_base:oldest_base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT] = (
            words[newest_base:newest_base + dump_contract.GPU_TRACE_RECORD_WORD_COUNT])
        words[oldest_base + 2] = 1
        words[oldest_base + 3] = 0
        words[oldest_base + 4] = 40
        words[oldest_base + 5] = 0
        oldest_plane_state = oldest_base + dump_contract.GPU_TRACE_RECORD_OFFSETS[
            "subtitle_plane_begin"]
        words[oldest_plane_state + 4] = 40
        newer_timestamp = 1_000_041
        older_timestamp = newer_timestamp + 1
        words[oldest_plane_state + 8] = older_timestamp
        words[oldest_plane_state + 28] = older_timestamp
        newest_plane_state = newest_base + dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_plane_begin"]
        words[newest_plane_state + 8] = newer_timestamp
        words[newest_plane_state + 28] = newer_timestamp
        words[oldest_base + 134] = older_timestamp
        words[oldest_base + 135] = 0
        words[newest_base + 134] = newer_timestamp
        words[newest_base + 135] = 0
        words[4:8] = [3, 0, 1, 2]
        with self.assertRaisesRegex(ValueError, "observation timestamp"):
            dump_contract.validate_gpu_trace_ring(
                struct.pack(f"<{len(words)}I", *words),
                matched_frame_id=41, analysis_generation=0,
                source_width=1920, source_height=1080,
                field_width=16, field_height=12,
                expected_domain_tag=domain_tag, input_domain_reset=False)

    def test_gpu_trace_receipt_auth_rejects_force_reuse(self):
        input_region = copy.deepcopy(self.depth_input_region)
        input_region["analysis"]["tensor_extent_px"] = {"width": 16, "height": 12}
        input_region["analysis"]["tensor_content_rect_px"] = {
            "left": 0, "top": 0, "right": 16, "bottom": 12}
        raw, _, domain_tag = self._gpu_trace_ring_payload(input_region, 16, 12)
        words = list(struct.unpack(
            f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", raw))
        base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
        transaction = base + dump_contract.GPU_TRACE_RECORD_OFFSETS["transaction_begin"]
        words[transaction] = 0
        words[transaction + 1] = dump_contract.GPU_TRACE_DECISION_COOKIE
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["depth_disposition"]] = 0
        forged = struct.pack(f"<{len(words)}I", *words)
        decoded = dump_contract.validate_gpu_trace_ring(
            forged,
            matched_frame_id=41,
            analysis_generation=0,
            source_width=1920,
            source_height=1080,
            field_width=16,
            field_height=12,
            expected_domain_tag=domain_tag,
            input_domain_reset=False,
        )
        self.assertEqual(
            decoded["decoded"]["records"][0]["depth_disposition"]["name"],
            "invalid")
        record = decoded["decoded"]["records"][0]
        self.assertEqual(record["subtitle_disposition"]["name"], "abstention")
        self.assertFalse(record["subtitle_condition"]["unused"])
        self.assertTrue(record["subtitle_condition"]["executed"])

        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["flags"]] &= ~(
            dump_contract.GPU_TRACE_FLAG_CONDITION_EXECUTED)
        with self.assertRaisesRegex(ValueError, "subtitle disposition disagrees"):
            dump_contract.validate_gpu_trace_ring(
                struct.pack(f"<{len(words)}I", *words),
                matched_frame_id=41, analysis_generation=0,
                source_width=1920, source_height=1080,
                field_width=16, field_height=12,
                expected_domain_tag=domain_tag, input_domain_reset=False)
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["flags"]] |= (
            dump_contract.GPU_TRACE_FLAG_CONDITION_EXECUTED)
        words[base + dump_contract.GPU_TRACE_RECORD_OFFSETS["subtitle_disposition"]] = 6
        with self.assertRaisesRegex(ValueError, "subtitle disposition disagrees"):
            dump_contract.validate_gpu_trace_ring(
                struct.pack(f"<{len(words)}I", *words),
                matched_frame_id=41, analysis_generation=0,
                source_width=1920, source_height=1080,
                field_width=16, field_height=12,
                expected_domain_tag=domain_tag, input_domain_reset=False)


    def test_geometry_verifier_accepts_optional_gpu_trace_and_matches_raw_decode(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, _ = self._write_synthetic_geometry_dump(root)
            input_region = json.loads((root / "depth_input_region.json").read_text())
            self._attach_gpu_trace(root, manifest, input_region, 16, 12)
            summary = dump_contract.verify_v2_dump_geometry(root)
            self.assertTrue(summary["gpu_trace"]["available"])
            self.assertEqual(summary["gpu_trace"]["record_count"], 1)
            self.assertEqual(summary["gpu_trace"]["matched_sequence"], 1)

    def test_gpu_trace_verifier_rejects_hash_auth_decode_contract_and_domain_tampering(self):
        mutations = ("raw-hash", "receipt", "decoded", "contract", "domain", "torn-tag")
        for mutation in mutations:
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                manifest, _ = self._write_synthetic_geometry_dump(root)
                input_region = json.loads((root / "depth_input_region.json").read_text())
                self._attach_gpu_trace(root, manifest, input_region, 16, 12)
                if mutation in {"raw-hash", "receipt", "domain", "torn-tag"}:
                    path = root / "gpu_trace_ring.u32"
                    words = list(struct.unpack(
                        f"<{dump_contract.GPU_TRACE_RING_WORD_COUNT}I", path.read_bytes()))
                    base = dump_contract.GPU_TRACE_HEADER_WORD_COUNT
                    if mutation == "raw-hash":
                        words[base + 24 + 1] ^= 1
                        expected = "content hash mismatch"
                    elif mutation == "receipt":
                        words[base + 24 + 1] ^= 1
                        expected = "depth disposition disagrees"
                    elif mutation == "domain":
                        words[base + 8] ^= 1
                        expected = "disagrees with the dump domain"
                    else:
                        words[base + 1] = 0
                        expected = "invalid committed record"
                    payload = struct.pack(f"<{len(words)}I", *words)
                    path.write_bytes(payload)
                    if mutation != "raw-hash":
                        manifest["artifacts"]["gpu_trace_ring.u32"]["sha256"] = (
                            hashlib.sha256(payload).hexdigest())
                        (root / "dump_manifest.json").write_text(json.dumps(manifest))
                elif mutation == "decoded":
                    path = root / "gpu_trace.json"
                    document = json.loads(path.read_text())
                    document["records"][0]["depth_disposition"]["name"] = "reuse"
                    payload = json.dumps(document).encode()
                    path.write_bytes(payload)
                    manifest["artifacts"]["gpu_trace.json"]["sha256"] = (
                        hashlib.sha256(payload).hexdigest())
                    (root / "dump_manifest.json").write_text(json.dumps(manifest))
                    expected = "disagrees with the authenticated raw ring"
                else:
                    path = root / "gpu_trace_contract.json"
                    document = json.loads(path.read_text())
                    document["record_word_offsets"]["subtitle_plane_begin"] += 1
                    payload = json.dumps(document).encode()
                    path.write_bytes(payload)
                    manifest["artifacts"]["gpu_trace_contract.json"]["sha256"] = (
                        hashlib.sha256(payload).hexdigest())
                    (root / "dump_manifest.json").write_text(json.dumps(manifest))
                    expected = "stale record_word_offsets"
                with self.assertRaisesRegex(ValueError, expected):
                    dump_contract.verify_v2_dump_geometry(root)

    def test_manifest_authenticates_live_and_diagnostic_renderer_sources(self):
        for key, replacement in (
                ("source_closure_sha256", "0" * 64),
                ("diagnostic_source_closure_sha256", "0" * 64),
                ("source_compile_flags", 0),
                ("entrypoint", "wrong")):
            with self.subTest(key=key):
                changed = copy.deepcopy(self.manifest)
                changed["renderer"]["live_shader_source"][key] = replacement
                with self.assertRaisesRegex(ValueError, "conditioner attribution"):
                    dump_contract.validate_v2_dump_manifest_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["renderer"].pop("live_shader_source")
        with self.assertRaisesRegex(ValueError, "conditioner attribution"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_manifest_requires_complete_renderer_attribution(self):
        for key in (
                "parallax_v2_render_requested",
                "mapping_artifacts_match_selected_renderer",
                "parallax_v2_coordinate_role"):
            with self.subTest(key=key):
                changed = copy.deepcopy(self.manifest)
                changed["renderer"].pop(key)
                with self.assertRaises(ValueError):
                    dump_contract.validate_v2_dump_manifest_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["renderer"]["parallax_v2_position_field"] = (
            "shadow_vertical_majorant")
        with self.assertRaisesRegex(ValueError, "conditioner attribution"):
            dump_contract.validate_v2_dump_manifest_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["dimensions"]["shadow_vertical_majorant"] = None
        with self.assertRaisesRegex(ValueError, "geometry dimension"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_current_manifest_rejects_inactive_shadow_compatibility(self):
        inactive = copy.deepcopy(self.manifest)
        inactive["parallax_v2_shadow"]["active"] = False
        with self.assertRaisesRegex(ValueError, "shadow attribution"):
            dump_contract.validate_v2_dump_manifest_document(inactive)

    def test_manifest_rejects_selection_or_geometry_dimension_disagreement(self):
        changed = copy.deepcopy(self.manifest)
        changed["parallax_v2_shadow"]["rendered_output_selected"] = False
        with self.assertRaisesRegex(ValueError, "shadow attribution"):
            dump_contract.validate_v2_dump_manifest_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["dimensions"]["shadow_final_parallax"]["width"] += 1
        with self.assertRaisesRegex(ValueError, "geometry dimensions disagree"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_manifest_rejects_source_extents_beyond_production_bounds(self):
        at_limit = copy.deepcopy(self.manifest)
        for name in ("source", "analysis_source"):
            at_limit["dimensions"][name].update({"width": 5120, "height": 2160})
        at_limit_shape = dump_contract.expected_capture_grid_for_source(
            5120, 2160, scale=1)
        self.assertIsNotNone(at_limit_shape)
        self._set_manifest_capture_grid(at_limit, *at_limit_shape)
        dump_contract.validate_v2_dump_manifest_document(at_limit)

        invalid_extents = (
            (5121, 1),
            (5120, 2161),
        )
        for name in ("source", "analysis_source"):
            for width, height in invalid_extents:
                with self.subTest(name=name, width=width, height=height):
                    changed = copy.deepcopy(self.manifest)
                    changed["dimensions"][name].update({
                        "width": width,
                        "height": height,
                    })
                    with self.assertRaisesRegex(ValueError, "supported Host SBS V2 bounds"):
                        dump_contract.validate_v2_dump_manifest_document(changed)

    def test_live_rendered_state_is_accepted_with_distinct_wire_semantics(self):
        live = copy.deepcopy(self.state)
        live["rendered_output_selected"] = True
        live["wire_contract"] = (
            "authenticated live Host-SBS renderer input; not a client wire contract")
        decoded = dump_contract.validate_shadow_state_document(live)
        self.assertEqual(decoded["contract_tag_bits"], self.state["decoded"]["contract_tag"])

    def test_shadow_state_accepts_exact_writer_unit_variants(self):
        variants = (
            {
                "coordinate": "dimensionless canonical coordinate derived from raw depth",
                "gain": "one-eye full-source-U per coordinate unit",
                "parallax": "signed one-eye full-source-U",
            },
            {
                "coordinate": "dimensionless canonical coordinate derived from raw depth",
                "gain": "one-eye ROI-local source-U per coordinate unit",
                "parallax": (
                    "signed one-eye ROI-local source-U; full-source renderer authority "
                    "additionally requires depth_input_region embedding"),
            },
        )
        for units in variants:
            with self.subTest(gain=units["gain"]):
                writer_state = copy.deepcopy(self.state)
                writer_state["units"] = units
                decoded = dump_contract.validate_shadow_state_document(writer_state)
                self.assertEqual(decoded["calibration_revision"], 4)

    def test_host_linear_state_requires_coordinate_units_and_hard_cap_semantics(self):
        state = self._host_adapter_state()
        for name, value in (("joint_plane_mode_bits", 3), ("gain_seed_count", 1),
                            ("gain_display_limit", dump_contract._float32(0.04)),
                            ("gain_seed_first_low", 1000001)):
            self._set_state_word(state, name, value)
        state["decoded"].update(joint_plane_mode=3,
                                effective_gain=state["constants"]["requested_gain"])
        state["adaptation_semantics"] = dump_contract.adaptation_semantics_for_mode(3)
        state["units"]["gain"] = "one-eye source-U per coordinate unit"
        self._seal_camera_center(state)
        dump_contract.validate_shadow_state_document(state)
        curve_units = copy.deepcopy(state)
        curve_units["units"]["gain"] = "one-eye source-U per curve unit"
        with self.assertRaisesRegex(ValueError, "unknown units"):
            dump_contract.validate_shadow_state_document(curve_units)
        for key, previous in (("container_scale", "abi-retained-identity-pointwise-soft-container-is-map-local"),
                              ("near_curve", "fixed-contract-logarithmic-tau-independent-of-content-occupancy")):
            changed = copy.deepcopy(state)
            changed["adaptation_semantics"][key] = previous
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "adaptation semantics"):
                dump_contract.validate_shadow_state_document(changed)

    def test_single_dump_replay_reads_frame_and_derived_camera_validity(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "shadow_state.json").write_text(
                json.dumps(self.state), encoding="utf-8")
            (root / "shadow_frame_stats.json").write_text(
                json.dumps(self.frame_stats), encoding="utf-8")

            summary = _inspect_optional_shadow_state(root)

            self.assertEqual(summary["status"], "validated")
            self.assertTrue(summary["frame_valid"])
            self.assertTrue(summary["camera_valid"])
            self.assertEqual(summary["calibration_revision"], 4)

    def test_single_dump_replay_validates_the_current_schema_manifest(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "dump_manifest.json").write_text(
                json.dumps(self.manifest), encoding="utf-8")

            summary = _inspect_optional_v2_dump_manifest(root)

            self.assertEqual(summary["status"], "validated")
            self.assertEqual(
                summary["manifest_schema"], dump_contract.DUMP_MANIFEST_SCHEMA)
            self.assertTrue(summary["active"])

    def test_single_dump_replay_joins_state_and_manifest_scale_to_model_provenance(self):
        state = {
            "status": "validated",
            "raw_coordinate_scale": 2.25,
        }
        manifest = {
            "status": "validated",
            "shadow_state_summary": {"raw_coordinate_scale": 2.25},
        }
        _authenticate_replay_coordinate_scale(2.25, state, manifest)

        for owner in (state, manifest["shadow_state_summary"]):
            changed_state = copy.deepcopy(state)
            changed_manifest = copy.deepcopy(manifest)
            target = (changed_state if owner is state else
                      changed_manifest["shadow_state_summary"])
            target["raw_coordinate_scale"] = 3.0
            with self.assertRaisesRegex(ValueError, "model provenance"):
                _authenticate_replay_coordinate_scale(
                    2.25, changed_state, changed_manifest)

    def test_paired_state_rejects_both_directions_of_frame_validity_mismatch(self):
        collapsed = copy.deepcopy(self.frame_stats)
        collapsed["named_values"]["population_std"] = (
            self.state["constants"]["collapse_abs_epsilon"])
        # Each document remains structurally valid in isolation; the pair is impossible under
        # the frame-resolve shader's exact validity predicate and must fail closed.
        dump_contract.validate_shadow_state_document(self.state)
        dump_contract.validate_shadow_frame_stats_document(collapsed)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "shadow_state.json").write_text(
                json.dumps(self.state), encoding="utf-8")
            (root / "shadow_frame_stats.json").write_text(
                json.dumps(collapsed), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "disagrees with its current-frame"):
                _inspect_optional_shadow_state(root)

        # The serialized threshold may contain more binary64 precision than its
        # authenticated native word.  Pair validation must compare float32 words,
        # not let that extra JSON precision turn equality into a valid frame.
        native_epsilon = struct.unpack(
            "<f", struct.pack(
                "<f", self.state["constants"]["collapse_abs_epsilon"]))[0]
        same_word_state = copy.deepcopy(self.state)
        same_word_state["constants"]["collapse_abs_epsilon"] = (
            native_epsilon - 1.0e-15)
        same_word_stats = copy.deepcopy(self.frame_stats)
        same_word_stats["named_values"]["population_std"] = native_epsilon
        dump_contract.validate_shadow_state_document(same_word_state)
        dump_contract.validate_shadow_frame_stats_document(same_word_stats)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "shadow_state.json").write_text(
                json.dumps(same_word_state), encoding="utf-8")
            (root / "shadow_frame_stats.json").write_text(
                json.dumps(same_word_stats), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "disagrees with its current-frame"):
                _inspect_optional_shadow_state(root)

        flat_state = copy.deepcopy(self.state)
        for name, value in (("frame_valid", 0.0), ("container_scale", 1.0)):
            flat_state["named_values"][name] = value
            field = next(item for item in flat_state["fields"] if item["name"] == name)
            field["value"] = value
        flat_state["decoded"]["frame_valid"] = False
        flat_state["decoded"]["container_scale"] = 1.0
        flat_state["decoded"]["effective_gain"] = 0.0
        self._seal_camera_center(flat_state)
        dump_contract.validate_shadow_state_document(flat_state)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "shadow_state.json").write_text(
                json.dumps(flat_state), encoding="utf-8")
            (root / "shadow_frame_stats.json").write_text(
                json.dumps(self.frame_stats), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "disagrees with its current-frame"):
                _inspect_optional_shadow_state(root)

    def test_serialization_schema_is_independent_and_both_bindings_are_required(self):
        self.assertNotEqual(
            dump_contract.SHADOW_STATE_DUMP_SCHEMA, coordinate.CONTRACT_SCHEMA)
        changed = copy.deepcopy(self.state)
        changed["schema"] = coordinate.CONTRACT_SCHEMA
        with self.assertRaisesRegex(ValueError, "serialization schema"):
            dump_contract.validate_shadow_state_document(changed)
        changed = copy.deepcopy(self.state)
        changed["coordinate_contract"]["schema"] += 1
        with self.assertRaisesRegex(ValueError, "contract binding"):
            dump_contract.validate_shadow_state_document(changed)

    def test_same_count_reorder_and_tag_change_fail_closed(self):
        changed = copy.deepcopy(self.state)
        changed["fields"][0], changed["fields"][1] = changed["fields"][1], changed["fields"][0]
        changed["fields"][0]["index"] = 0
        changed["fields"][1]["index"] = 1
        with self.assertRaisesRegex(ValueError, "field 0"):
            dump_contract.validate_shadow_state_document(changed)
        changed = copy.deepcopy(self.state)
        changed["coordinate_contract"]["tag"] ^= 1
        with self.assertRaisesRegex(ValueError, "contract binding"):
            dump_contract.validate_shadow_state_document(changed)

    def test_reserved_calibration_revision_fails_closed(self):
        changed = copy.deepcopy(self.state)
        self._set_state_word(changed, "calibration_revision", 0xFFFFFFFF)
        changed["decoded"]["calibration_revision"] = 0xFFFFFFFF
        with self.assertRaisesRegex(ValueError, "reserved calibration revision"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        changed["decoded"]["calibration_revision"] = 0xFFFFFFFF
        with self.assertRaisesRegex(ValueError, "reserved calibration revision"):
            dump_contract.validate_shadow_state_document(changed)

    def test_shader_source_identity_change_fails_closed(self):
        for key, replacement in (
                ("source_closure_schema", 3),
                ("source_compile_flags", 0),
                ("source_macro_count", 1),
                ("source_closure_sha256", "0" * 64)):
            changed = copy.deepcopy(self.state)
            changed["coordinate_contract"][key] = replacement
            with self.subTest(key=key), self.assertRaisesRegex(
                    ValueError, "contract binding"):
                dump_contract.validate_shadow_state_document(changed)

    def test_derived_gain_and_convergence_must_match_words(self):
        changed = copy.deepcopy(self.state)
        changed["decoded"]["effective_gain"] += 0.001
        with self.assertRaisesRegex(ValueError, "decoded values"):
            dump_contract.validate_shadow_state_document(changed)
        changed = copy.deepcopy(self.state)
        changed["named_values"]["convergence_curve"] = 0.1
        changed["fields"][2]["value"] = 0.1
        changed["decoded"]["convergence_curve"] = 0.1
        self._seal_camera_center(changed)
        with self.assertRaises(ValueError):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        changed["named_values"]["container_scale"] = 0.9
        changed["fields"][3]["value"] = 0.9
        changed["decoded"]["container_scale"] = 0.9
        # V2's effective gain is the literal request; attenuation is pointwise in the map.
        # Keep the derived field internally consistent so validation reaches the invalid
        # compatibility-state value rather than failing earlier on a stale V1 derivation.
        changed["decoded"]["effective_gain"] = changed["constants"]["requested_gain"]
        with self.assertRaises(ValueError):
            dump_contract.validate_shadow_state_document(changed)

    def test_zero_requested_pop_and_gain_fail_closed_at_both_dump_boundaries(self):
        changed = copy.deepcopy(self.state)
        changed["constants"]["requested_gain"] = 0.0
        changed["constants"]["requested_pop_strength"] = 0.0
        changed["decoded"]["requested_gain"] = 0.0
        changed["decoded"]["requested_pop_strength"] = 0.0
        changed["decoded"]["effective_gain"] = 0.0
        with self.assertRaisesRegex(ValueError, "invalid runtime constants"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.manifest)
        summary = changed["parallax_v2_shadow"]["state"]
        summary["requested_gain"] = 0.0
        summary["requested_pop_strength"] = 0.0
        summary["effective_gain"] = 0.0
        with self.assertRaisesRegex(ValueError, "state summary"):
            dump_contract.validate_v2_dump_manifest_document(changed)

    def test_raw_scale_authentication_uses_the_native_absolute_tolerance(self):
        changed = copy.deepcopy(self.state)
        # The declared decoded value is deliberately closer to the raw scale
        # than the reciprocal encoded by the authenticated float32 word.  The
        # reader must authenticate the word itself rather than compose two
        # independent tolerances through the decoded mirror.
        inverse_scale = 0.44444364309310913
        self._set_state_word(changed, "inverse_scale", inverse_scale)
        changed["decoded"]["latched_scale"] = 2.250002
        self._seal_camera_center(changed)
        with self.assertRaisesRegex(ValueError, "decoded values|out of range"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["parallax_v2_shadow"]["state"]["latched_scale"] = (
            2.250002145767212)
        dump_contract.validate_v2_dump_manifest_document(changed)

    def test_requested_gain_authentication_uses_the_native_absolute_tolerance(self):
        changed = copy.deepcopy(self.state)
        requested_gain = (
            changed["constants"]["requested_pop_strength"] *
            changed["constants"]["gain_per_pop"] + 5.0e-8)
        changed["constants"]["requested_gain"] = requested_gain
        changed["decoded"]["requested_gain"] = requested_gain
        changed["decoded"]["effective_gain"] = requested_gain
        dump_contract.validate_shadow_state_document(changed)

    def test_convergence_curve_is_exact_at_both_dump_boundaries(self):
        changed = copy.deepcopy(self.state)
        self._set_state_word(changed, "convergence_curve", 1.0e-9)
        changed["decoded"]["convergence_curve"] = 1.0e-9
        self._seal_camera_center(changed)
        with self.assertRaises(ValueError):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.manifest)
        changed["parallax_v2_shadow"]["state"]["convergence_curve"] = 1.0e-9
        with self.assertRaisesRegex(ValueError, "state summary"):
            dump_contract.validate_v2_dump_manifest_document(changed)

        for name, value in (("convergence_curve", 1.0e-9),
                            ("container_scale", 1.0 + 1.0e-9)):
            changed = copy.deepcopy(self.state)
            changed["decoded"][name] = value
            with self.subTest(decoded=name), self.assertRaisesRegex(
                    ValueError, "decoded values"):
                dump_contract.validate_shadow_state_document(changed)

    def test_generated_constants_and_state_mirrors_are_exact_float32_identities(self):
        changed = copy.deepcopy(self.state)
        changed["constants"]["max_horizontal_slope"] *= 1.00001
        with self.assertRaisesRegex(ValueError, "generated contract"):
            dump_contract.validate_shadow_state_document(changed)

        for location in ("fields", "named_values"):
            changed = copy.deepcopy(self.state)
            if location == "fields":
                field = next(item for item in changed["fields"]
                             if item["name"] == "inverse_scale")
                field["value"] += 1.0e-9
            else:
                changed["named_values"]["inverse_scale"] += 1.0e-9
            with self.subTest(location=location), self.assertRaisesRegex(
                    ValueError, "disagrees"):
                dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        changed["named_values"]["container_scale"] = True
        with self.assertRaisesRegex(ValueError, "named_values.container_scale"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        field = next(item for item in changed["fields"]
                     if item["name"] == "convergence_curve")
        field["value"] = -0.0
        # Seal with the mutated native word while leaving both redundant mirrors
        # at +0.0.  The reader must preserve the sign bit in its exact join.
        checksum = dump_contract.camera_center_integrity_bits(
            changed["named_values"]["center"],
            changed["named_values"]["inverse_scale"],
            field["value"],
            changed["named_values"]["calibration_revision"],
        )
        self._set_state_word(changed, "camera_center_integrity_bits", checksum)
        changed["decoded"]["camera_center_integrity_bits"] = checksum
        with self.assertRaisesRegex(ValueError, "disagrees"):
            dump_contract.validate_shadow_state_document(changed)

        for location in ("constants", "field"):
            changed = copy.deepcopy(self.state)
            if location == "constants":
                changed["constants"]["max_horizontal_slope"] = 1.0e300
            else:
                self._set_state_word(changed, "center", 1.0e300)
            with self.subTest(huge=location), self.assertRaisesRegex(
                    ValueError, "float32"):
                dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        changed["constants"]["requested_pop_strength"] = 1.0e300
        changed["constants"]["requested_gain"] = 3.75e297
        changed["decoded"]["requested_pop_strength"] = 1.0e300
        changed["decoded"]["requested_gain"] = 3.75e297
        changed["decoded"]["effective_gain"] = 3.75e297
        with self.assertRaisesRegex(ValueError, "float32"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.manifest)
        summary = changed["parallax_v2_shadow"]["state"]
        summary["requested_pop_strength"] = 1.0e300
        summary["requested_gain"] = 3.75e297
        summary["effective_gain"] = 3.75e297
        with self.assertRaisesRegex(ValueError, "float32"):
            dump_contract.validate_v2_dump_manifest_document(changed)

        changed = copy.deepcopy(self.state)
        changed["constants"]["requested_pop_strength"] = 1.0e-100
        changed["constants"]["requested_gain"] = 3.75e-103
        changed["decoded"]["requested_pop_strength"] = 1.0e-100
        changed["decoded"]["requested_gain"] = 3.75e-103
        changed["decoded"]["effective_gain"] = 3.75e-103
        with self.assertRaisesRegex(ValueError, "invalid runtime constants"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.manifest)
        summary = changed["parallax_v2_shadow"]["state"]
        summary["requested_pop_strength"] = 1.0e-100
        summary["requested_gain"] = 3.75e-103
        summary["effective_gain"] = 3.75e-103
        with self.assertRaisesRegex(ValueError, "state summary"):
            dump_contract.validate_v2_dump_manifest_document(changed)

        # Authentication uses the native float32 values, not the wider JSON
        # intermediates.  This pair is exactly related after float32 rounding.
        changed = copy.deepcopy(self.state)
        native_pop = 3930.8535162710605
        native_gain = 14.740700897328566
        changed["constants"]["requested_pop_strength"] = native_pop
        changed["constants"]["requested_gain"] = native_gain
        changed["decoded"]["requested_pop_strength"] = native_pop
        changed["decoded"]["requested_gain"] = native_gain
        changed["decoded"]["effective_gain"] = native_gain
        dump_contract.validate_shadow_state_document(changed)

    def test_center_integrity_authorization_and_reserved_mapping_state_fail_closed(self):
        changed = copy.deepcopy(self.state)
        self._set_state_word(changed, "center", 2.25)
        with self.assertRaisesRegex(ValueError, "center integrity checksum"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        self._set_state_word(changed, "renderer_authorization_bits", 1)
        with self.assertRaisesRegex(ValueError, "renderer authorization"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        self._set_state_word(changed, "joint_plane_mode_bits", 1)
        with self.assertRaisesRegex(ValueError, "center integrity checksum"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        self._set_state_word(changed, "mapping_state_reserved_2", 1)
        with self.assertRaisesRegex(ValueError, "reserved mapping state"):
            dump_contract.validate_shadow_state_document(changed)

        changed = copy.deepcopy(self.state)
        for name, value in (
                ("center", 0.0), ("inverse_scale", 0.0),
                ("container_scale", 1.0), ("frame_valid", 0.0)):
            self._set_state_word(changed, name, value)
        changed["decoded"].update({
            "frame_valid": False,
            "camera_valid": False,
            "latched_scale": 0.0,
            "container_scale": 1.0,
            "effective_gain": 0.0,
        })
        for descriptor in coordinate.load_contract()["shadow_state"]["fields"][12:]:
            self._set_state_word(changed, descriptor["name"],
                                 0.0 if descriptor["gpu_encoding"] == "float" else 0)
        self._seal_camera_center(changed)
        dump_contract.validate_shadow_state_document(changed)

    def test_invalid_state_preserves_requested_gain_but_effective_is_zero(self):
        changed = copy.deepcopy(self.state)
        replacements = {
            "center": 0.0, "inverse_scale": 0.0, "convergence_curve": 0.0,
            "container_scale": 1.0, "frame_valid": 0.0,
            "camera_center_integrity_bits": dump_contract.camera_center_integrity_bits(
                0.0, 0.0, 0.0,
                changed["named_values"]["calibration_revision"]),
            "renderer_authorization_bits": 0,
        }
        for name, value in replacements.items():
            changed["named_values"][name] = value
            changed["fields"][[field["name"] for field in changed["fields"]].index(name)][
                "value"] = value
        changed["decoded"]["frame_valid"] = False
        changed["decoded"]["camera_valid"] = False
        changed["decoded"]["latched_scale"] = 0.0
        changed["decoded"]["container_scale"] = 1.0
        changed["decoded"]["effective_gain"] = 0.0
        changed["decoded"]["camera_center_integrity_bits"] = (
            replacements["camera_center_integrity_bits"])
        changed["decoded"]["renderer_authorization_bits"] = 0
        for descriptor in coordinate.load_contract()["shadow_state"]["fields"][12:]:
            self._set_state_word(changed, descriptor["name"],
                                 0.0 if descriptor["gpu_encoding"] == "float" else 0)
        self._seal_camera_center(changed)
        dump_contract.validate_shadow_state_document(changed)
        self.assertEqual(
            changed["decoded"]["requested_gain"], changed["constants"]["requested_gain"])

        retained = copy.deepcopy(self.state)
        retained["named_values"]["frame_valid"] = 0.0
        retained["fields"][5]["value"] = 0.0
        retained["named_values"]["container_scale"] = 1.0
        retained["fields"][3]["value"] = 1.0
        retained["decoded"]["frame_valid"] = False
        retained["decoded"]["container_scale"] = 1.0
        retained["decoded"]["effective_gain"] = 0.0
        self._set_state_word(retained, "renderer_authorization_bits", 0)
        retained["decoded"]["renderer_authorization_bits"] = 0
        dump_contract.validate_shadow_state_document(retained)
        self.assertTrue(retained["decoded"]["camera_valid"])

    def test_valid_state_requires_a_real_camera_and_consistent_requested_gain(self):
        changed = copy.deepcopy(self.state)
        changed["named_values"]["inverse_scale"] = 0.0
        changed["fields"][1]["value"] = 0.0
        changed["decoded"]["camera_valid"] = False
        changed["decoded"]["latched_scale"] = 0.0
        self._seal_camera_center(changed)
        with self.assertRaisesRegex(ValueError, "out of range"):
            dump_contract.validate_shadow_state_document(changed)
        changed = copy.deepcopy(self.state)
        changed["constants"]["requested_gain"] += 0.001
        changed["decoded"]["requested_gain"] = changed["constants"]["requested_gain"]
        changed["decoded"]["effective_gain"] = (
            changed["constants"]["requested_gain"] *
            changed["named_values"]["container_scale"])
        with self.assertRaisesRegex(ValueError, "requested gain"):
            dump_contract.validate_shadow_state_document(changed)

    def test_removed_state_and_constant_fields_are_rejected(self):
        for removed in (
                "upper_l4", "source_u_safety_scale", "source_u_budget",
                "collapse_relative_epsilon", "spatial_support_ratio"):
            self.assertNotIn(removed, self.state["named_values"])
            self.assertNotIn(removed, self.state["constants"])
        changed = copy.deepcopy(self.state)
        changed["constants"]["source_u_budget"] = 0.01
        with self.assertRaisesRegex(ValueError, "constants object"):
            dump_contract.validate_shadow_state_document(changed)

    def test_frame_stats_schema_and_exact_layout_fail_closed(self):
        changed = copy.deepcopy(self.frame_stats)
        changed["schema"] += 1
        with self.assertRaisesRegex(ValueError, "serialization schema"):
            dump_contract.validate_shadow_frame_stats_document(changed)
        changed = copy.deepcopy(self.frame_stats)
        changed["named_values"].pop("reserved")
        with self.assertRaisesRegex(ValueError, "exact stats layout"):
            dump_contract.validate_shadow_frame_stats_document(changed)
        changed = copy.deepcopy(self.frame_stats)
        changed["named_values"]["valid_count"] = 15.0
        with self.assertRaisesRegex(ValueError, "inconsistent"):
            dump_contract.validate_shadow_frame_stats_document(changed)
        changed = copy.deepcopy(self.frame_stats)
        changed["named_values"]["population_std"] = -0.1
        with self.assertRaisesRegex(ValueError, "counts or spread"):
            dump_contract.validate_shadow_frame_stats_document(changed)
        changed = copy.deepcopy(self.frame_stats)
        changed["named_values"].update({
            "valid": 0.0,
            "valid_count": 15.0,
            "mean": 1.0,
            "population_std": 0.0,
            "minimum": 0.0,
            "maximum": 0.0,
        })
        with self.assertRaisesRegex(ValueError, "canonical zero"):
            dump_contract.validate_shadow_frame_stats_document(changed)


    def test_schema51_rejects_unknown_selected_map_even_with_valid_final_diagnostic(self):
        manifest = copy.deepcopy(self.manifest)
        manifest["selected_map"]["combined_map"] = "continuous-final-inverse"
        with self.assertRaisesRegex(ValueError, "selected-map contract"):
            dump_contract.validate_v2_dump_manifest_document(manifest)

    def test_schema51_render_permission_is_required_boolean_and_independent_of_tuple(self):
        for value in (None, 0, 1, "true", [], {}):
            with self.subTest(value=value):
                manifest = copy.deepcopy(self.manifest)
                manifest["selected_map"]["render_enabled"] = value
                with self.assertRaisesRegex(ValueError, "selected-map contract"):
                    dump_contract.validate_v2_dump_manifest_document(manifest)
        manifest = copy.deepcopy(self.manifest)
        del manifest["selected_map"]["render_enabled"]
        with self.assertRaisesRegex(ValueError, "selected-map contract"):
            dump_contract.validate_v2_dump_manifest_document(manifest)
        for enabled in (False, True):
            with self.subTest(enabled=enabled):
                manifest = self._active_text_mask_manifest(self.manifest)
                manifest["selected_map"]["render_enabled"] = enabled
                decoded = dump_contract.validate_v2_dump_manifest_document(manifest)
                self.assertIs(decoded["subtitle_render_enabled"], enabled)
                self.assertTrue(decoded["subtitle_conditioning"]["live"])
                self.assertIn("shadow_final_parallax", decoded["position_authority"])

    def test_schema51_selected_map_metadata_requires_exported_byte_counts(self):
        names = ("subtitle_condition_params.json", "render_source.bin")
        valid = self._active_text_mask_manifest(self.manifest)
        dump_contract.validate_v2_dump_manifest_document(valid)
        for name in names:
            for bad in (None, True, False, 0, -1, 1.5, "907"):
                with self.subTest(artifact=name, byte_count=bad):
                    changed = copy.deepcopy(valid)
                    changed["artifacts"][name]["byte_count"] = bad
                    with self.assertRaisesRegex(ValueError, "byte_count"):
                        dump_contract.validate_v2_dump_manifest_document(changed)
            for fault in ("missing-size", "extra-field"):
                with self.subTest(artifact=name, fault=fault):
                    changed = copy.deepcopy(valid)
                    descriptor = changed["artifacts"][name]
                    if fault == "missing-size":
                        del descriptor["byte_count"]
                    else:
                        descriptor["unexpected"] = 1
                    with self.assertRaisesRegex(ValueError, "artifact descriptor"):
                        dump_contract.validate_v2_dump_manifest_document(changed)
        # Other metadata roles retain their five-key contract; this is not a global relaxation.
        descriptor = {"available": True, "required": True, "stage": "other metadata",
                      "description": "five-key role", "sha256": "0" * 64}
        dump_contract._required_hashed_artifact({"other.json": descriptor}, "other.json", "other")
        with self.assertRaisesRegex(ValueError, "artifact descriptor"):
            dump_contract._required_hashed_artifact(
                {"other.json": dict(descriptor, byte_count=1)}, "other.json", "other")

    def test_schema51_selected_map_metadata_authenticates_actual_length_and_hash(self):
        payloads = {
            "subtitle_condition_params.json": b'{"artifact": "subtitle_condition_params.u32"}\n',
            "render_source.bin": b"\x00" * 16,
        }
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name, payload in payloads.items():
                with self.subTest(artifact=name):
                    path = root / name
                    path.write_bytes(payload)
                    descriptor = {"available": True, "required": True, "stage": "selected-map input",
                                  "description": "exporter-sized payload", "sha256": hashlib.sha256(payload).hexdigest(),
                                  "byte_count": len(payload)}
                    artifacts = {name: descriptor}
                    dump_contract._required_hashed_artifact(
                        artifacts, name, name, require_byte_count=True)
                    self.assertEqual(dump_contract._read_hashed_artifact(root, artifacts, name), payload)
                    descriptor["byte_count"] += 1
                    with self.assertRaisesRegex(ValueError, "exact byte_count mismatch"):
                        dump_contract._read_hashed_artifact(root, artifacts, name)
                    descriptor["byte_count"] = len(payload)
                    path.write_bytes(payload + b" ")
                    with self.assertRaisesRegex(ValueError, "content hash mismatch"):
                        dump_contract._read_hashed_artifact(root, artifacts, name)
                    path.write_bytes(payload)
                    descriptor["sha256"] = "0" * 64
                    with self.assertRaisesRegex(ValueError, "content hash mismatch"):
                        dump_contract._read_hashed_artifact(root, artifacts, name)


class WindowRegionDumpContractTests(unittest.TestCase):
    def setUp(self):
        self.border = {
            "schema": dump_contract.WINDOW_REGION_SCHEMA,
            "capture":
                "same matched source/color/depth/render frame as the parent Dump 3D package",
            "role":
                "matched-window region provenance; no independent geometry or renderer authority",
            "authority_kind": "chromium-video",
            "matched_frame_id": 41,
            "coordinate_space": {
                "name": "matched-source-pixels",
                "rect_semantics": "half-open [left, top, right, bottom)",
                "source_extent_px": {"width": 3840, "height": 2160},
                "capture_rect_px": {
                    "left": 320, "top": 180, "right": 3520, "bottom": 1980,
                },
            },
            "identity": {
                "hwnd": "0x1234",
                "process_id": 55,
                "document_id": -7,
                "video_id": -9,
                "generation": 3,
            },
            "freshness": {
                "latest_observation_age_ms_at_capture": 120,
                "maximum_observation_age_ms": 1000,
                "geometry_continuity_ms_at_capture": 5000,
                "source_content_age_ms_at_capture": 1000,
                "fresh": True,
                "causal_geometry": True,
            },
        }

    def test_valid_border_is_bound_to_parent_frame_and_source_extent(self):
        decoded = dump_contract.validate_window_region_document(
            self.border, matched_frame_id=41, source_width=3840, source_height=2160)
        self.assertEqual(decoded["authority_kind"], "chromium-video")
        self.assertEqual(decoded["left"], 320)
        self.assertEqual(decoded["right"], 3520)
        self.assertEqual(decoded["hwnd"], 0x1234)

    def test_frame_extent_and_half_open_bounds_fail_closed(self):
        with self.assertRaisesRegex(ValueError, "parent frame"):
            dump_contract.validate_window_region_document(
                self.border, matched_frame_id=40, source_width=3840, source_height=2160)
        with self.assertRaisesRegex(ValueError, "source extent"):
            dump_contract.validate_window_region_document(
                self.border, matched_frame_id=41, source_width=1920, source_height=1080)
        changed = copy.deepcopy(self.border)
        changed["coordinate_space"]["capture_rect_px"]["right"] = 3841
        with self.assertRaisesRegex(ValueError, "out of bounds"):
            dump_contract.validate_window_region_document(changed)

    def test_stale_or_incomplete_identity_fails_closed(self):
        changed = copy.deepcopy(self.border)
        changed["identity"]["video_id"] = 0
        with self.assertRaisesRegex(ValueError, "incomplete Chromium identity"):
            dump_contract.validate_window_region_document(changed)
        changed = copy.deepcopy(self.border)
        changed["freshness"]["latest_observation_age_ms_at_capture"] = 1001
        with self.assertRaisesRegex(ValueError, "stale"):
            dump_contract.validate_window_region_document(changed)
        changed = copy.deepcopy(self.border)
        changed["freshness"]["geometry_continuity_ms_at_capture"] = 999
        with self.assertRaisesRegex(ValueError, "postdates"):
            dump_contract.validate_window_region_document(changed)

    def test_unknown_fields_and_authority_claims_are_rejected(self):
        changed = copy.deepcopy(self.border)
        changed["normalized_rect"] = [0.0, 0.0, 1.0, 1.0]
        with self.assertRaisesRegex(ValueError, "unknown layout"):
            dump_contract.validate_window_region_document(changed)
        changed = copy.deepcopy(self.border)
        changed["role"] = "renderer authority"
        with self.assertRaisesRegex(ValueError, "unknown authority"):
            dump_contract.validate_window_region_document(changed)

    def test_foreground_authority_requires_native_identity_without_dom_ids(self):
        foreground = copy.deepcopy(self.border)
        foreground["authority_kind"] = "foreground-client"
        foreground["identity"]["document_id"] = 0
        foreground["identity"]["video_id"] = 0
        decoded = dump_contract.validate_window_region_document(foreground)
        self.assertEqual(decoded["authority_kind"], "foreground-client")
        self.assertEqual(decoded["document_id"], 0)
        self.assertEqual(decoded["video_id"], 0)

        foreground["identity"]["document_id"] = -7
        with self.assertRaisesRegex(ValueError, "foreground authority carries DOM identity"):
            dump_contract.validate_window_region_document(foreground)

        unknown = copy.deepcopy(self.border)
        unknown["authority_kind"] = "desktop"
        with self.assertRaisesRegex(ValueError, "unknown authority kind"):
            dump_contract.validate_window_region_document(unknown)


if __name__ == "__main__":
    unittest.main()
