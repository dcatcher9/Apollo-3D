#!/usr/bin/env python3
import copy
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest import mock


SCRIPT_DIR = Path(__file__).resolve().parent
REPO = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

import depth_coordinate_v2_contract as python_contract  # noqa: E402
import generate_depth_coordinate_v2_contract as generator  # noqa: E402


def _float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", float(value)))[0]


class DepthCoordinateV2ContractTests(unittest.TestCase):
    def test_every_view_carries_the_identity_of_the_manifest(self):
        contract = generator.load_contract()
        digest = generator.contract_digest(contract)
        tag = generator.contract_tag(contract)
        self.assertEqual(python_contract.CONTRACT_SCHEMA, contract["schema"])
        self.assertEqual(python_contract.CONTRACT_CANONICAL_SHA256, digest)
        cpp = generator.CPP_TARGET.read_text(encoding="utf-8")
        hlsl = generator.HLSL_TARGET.read_text(encoding="utf-8")
        self.assertIn(f"contract_schema = {contract['schema']}u;", cpp)
        self.assertIn(f"contract_tag = 0x{tag:08X}u;", cpp)
        self.assertIn(f'contract_canonical_sha256 = "{digest}";', cpp)
        self.assertIn(
            f'contract_tag_semantic_sha256 = "{generator.contract_tag_semantic_digest(contract)}";', cpp)
        self.assertIn(f"#define V2_CONTRACT_SCHEMA {contract['schema']}u\n", hlsl)
        self.assertIn(f"#define V2_CONTRACT_TAG 0x{tag:08X}u\n", hlsl)
        self.assertEqual(
            contract["shader_implementation"]["source_closure_sha256"],
            generator.shader_manifest_generator.closure_group(
                generator.SHADER_MANIFEST, "parallax_v2_producer")["source_closure_sha256"])

    def test_tag_is_never_the_value_of_a_cleared_record(self):
        contract = generator.load_contract()
        digest = bytes(8) + bytes.fromhex("0000002a") + bytes(20)
        with mock.patch.object(generator.hashlib, "sha256", return_value=mock.Mock(digest=lambda: digest)):
            self.assertEqual(generator.contract_tag(contract), 0x2A)

    def test_lookup_and_publication_texts_reject_drift(self):
        original = generator.load_contract()
        for section, change in (
                ("selected_map", {"schema": 2}),
                ("selected_map", {"selector": "a-second-lookup"}),
                ("selected_map", {"sample_policy": "nearest-pixel"}),
                ("selected_map", {"sample_policy":
                                  "native-bilinear-centre-and-covered-sides-then-soft-edge-blend-before-letters"}),
                ("final_parallax", {"schema": 4}),
                ("final_parallax", {"invalid_policy": "keep-the-last-field"}),
                ("final_parallax", {"diagnostic": True})):
            with self.subTest(section=section, change=change):
                changed = copy.deepcopy(original)
                changed[section].update(change)
                self._assert_refused(changed, section)

    def test_state_record_is_the_same_words_in_json_cpp_and_hlsl(self):
        contract = generator.load_contract()
        fields = contract["v2_state"]["fields"]
        words = [(field["name"], field["type"]) for field in fields]
        hlsl = generator.render_hlsl(contract)
        body = re.search(r"struct DepthFieldState \{\n(.*?)\};", hlsl, re.DOTALL).group(1)
        self.assertEqual(
            [(name, {"uint": "uint32", "float": "float32"}[kind])
             for kind, name in re.findall(r"^    (\w+) (\w+);$", body, re.MULTILINE)],
            words)
        self.assertIn(f"#define V2_STATE_WORD_COUNT {len(words)}u\n", hlsl)
        self.assertIn(f"#define V2_STATE_BYTE_COUNT {4 * len(words)}u\n", hlsl)
        cpp = generator.render_cpp(contract)
        body = re.search(r"enum class state_word_e : std::size_t \{\n(.*?)  \};", cpp, re.DOTALL).group(1)
        self.assertEqual(
            re.findall(r"^    (\w+) = (\d+)u,$", body, re.MULTILINE),
            [(name, str(index)) for index, (name, _) in enumerate(words)] + [("count", str(len(words)))])
        # A cleared buffer is a record nobody has written: every word starts at zero, the tag too.
        self.assertEqual({field["initial"] for field in fields}, {0})
        self.assertEqual(words[:2], [("tag", "uint32"), ("authorised", "uint32")])

    def test_state_record_rejects_another_order_type_or_start_value(self):
        def swap_entries(fields):
            fields[0], fields[1] = fields[1], fields[0]

        def swap_names(fields):
            fields[0]["name"], fields[1]["name"] = fields[1]["name"], fields[0]["name"]

        for name, mutate, message in (
                ("entries", swap_entries, "ordered by contiguous index"),
                ("duplicate index", lambda fields: fields[1].update(index=0), "ordered by contiguous index"),
                ("names", swap_names, "physical field order"),
                ("missing word", lambda fields: fields.pop(), "physical field order"),
                ("unknown key", lambda fields: fields[0].update(unit="none"), "must contain exactly"),
                ("type", lambda fields: fields[0].update(type="int32"), "unsupported field type"),
                ("encoding", lambda fields: fields[0].update(gpu_encoding="float"), "uint_bits encoding"),
                ("uint start", lambda fields: fields[0].update(initial=-1), "uint32 initial value"),
                ("float start", lambda fields: fields[8].update(initial=float("nan")), "finite initial value")):
            with self.subTest(name=name):
                changed = copy.deepcopy(generator.load_contract())
                mutate(changed["v2_state"]["fields"])
                self._assert_refused(changed, message)

    def test_limits_are_the_same_numbers_everywhere(self):
        contract = generator.load_contract()
        cpp = generator.render_cpp(contract)
        hlsl = generator.render_hlsl(contract)
        for name, value in contract["field_limits"].items():
            with self.subTest(limit=name):
                in_cpp = re.search(rf"inline constexpr float {name} = ([0-9.]+)f;", cpp).group(1)
                in_hlsl = re.search(rf"#define V2_{name.upper()} ([0-9.]+)f\n", hlsl).group(1)
                self.assertEqual((float(in_cpp), float(in_hlsl)), (value, value))
                self.assertEqual(getattr(python_contract.FIELD_LIMITS, name), _float32(value))
        setting = (REPO / "src" / "stereo_depth.h").read_text(encoding="utf-8")
        for name in ("total_maximum", "behind_maximum"):
            with self.subTest(setting=name):
                offered = re.search(rf"inline constexpr double {name} = ([0-9.]+);", setting).group(1)
                self.assertEqual(float(offered), contract["field_limits"][f"setting_{name}"])

    def test_limits_that_could_fold_the_picture_are_refused(self):
        original = generator.load_contract()
        for change in (
                {"seen_slope": 1.0}, {"covered_slope": 1.01}, {"covered_slope": 0.4},
                {"shift_limit": 0.5}, {"shift_limit": 0.0}, {"vertical_shift_cells": -2.0},
                {"seen_slope": float("nan")}, {"covered_slope": True}, {"shift_limit": "0.1"},
                {"setting_behind_maximum": 12.1},
                {"another_limit": 1.0}):
            with self.subTest(change=change):
                changed = copy.deepcopy(original)
                changed["field_limits"].update(change)
                self._assert_refused(changed, "field_limits")
        for name in original["field_limits"]:
            with self.subTest(missing=name):
                changed = copy.deepcopy(original)
                del changed["field_limits"][name]
                self._assert_refused(changed, "field_limits")

    def test_model_calibration_binds_identity_preprocess_and_exact_shape(self):
        calibration = python_contract.MODEL_CALIBRATIONS[0]
        self.assertEqual(calibration.depth_model, "depth_anything_v2_fp16")
        self.assertEqual(
            calibration.onnx_sha256,
            "2df6223f206b5164e21f664ace61dabeb9bb6a49b8b5a3e00510b4807d0f5b04")
        self.assertEqual(
            calibration.preprocess.profile,
            "apollo-dav2-centered-integer-contain-edge-pad-area-hdr-srgb-imagenet-v2")
        self.assertEqual(
            calibration.preprocess.stage,
            "exact model input after centered integer contain-fit area resize, HDR tone "
            "mapping, sRGB conversion, ImageNet normalization, and edge-replicated tensor "
            "padding excluded from the analysis domain")
        self.assertEqual(calibration.preprocess.source_closure_schema, 2)
        self.assertEqual(
            calibration.preprocess.source_file,
            "rgb_to_nchw_near_identical_cs.hlsl")
        self.assertEqual(calibration.preprocess.source_entrypoint, "fused_domain_main")
        self.assertEqual(calibration.preprocess.source_target, "cs_5_0")
        self.assertEqual(calibration.preprocess.source_compile_flags, 0x00008800)
        self.assertEqual(calibration.preprocess.source_macro_count, 0)
        self.assertEqual(
            calibration.preprocess.source_closure_sha256,
            generator.shader_source_closure_sha256())
        self.assertEqual(
            calibration.calibration_id,
            "dav2-small-fp16-mobile-tablet-ui-shapes-v5",
        )
        self.assertEqual(
            calibration.calibrated_input_shapes,
            (
                (770, 434),
                (1022, 434),
                (1036, 434),
                (434, 770),
                (434, 1022),
                (434, 1036),
                (574, 434), (616, 434), (630, 434),
                (658, 434), (700, 434), (868, 434),
                (938, 434), (966, 434), (980, 434),
                (434, 574), (434, 616), (434, 630),
                (434, 658), (434, 700), (434, 868),
                (434, 938), (434, 966), (434, 980),
                (434, 434),
            ),
        )
        cpp = generator.render_cpp(generator.load_contract())
        for width, height in calibration.calibrated_input_shapes:
            self.assertIn(f'{{"{calibration.calibration_id}", {width}u, {height}u}}', cpp)
        self.assertIs(
            python_contract.find_model_calibration(
                calibration.depth_model, calibration.depth_model_url,
                calibration.onnx_sha256),
            calibration)
        self.assertIsNone(python_contract.find_model_calibration(
            calibration.depth_model, calibration.depth_model_url, "0" * 64))

    def test_text_mask_views_hold_the_manifest_values(self):
        contract = generator.load_contract()
        manifest = contract["text_mask"]
        view = python_contract.TEXT_MASK
        cpp = generator.render_cpp(contract)
        hlsl = generator.render_hlsl(contract)
        self.assertEqual(view.schema, manifest["schema"])
        self.assertIn(f"text_mask_contract_schema = {manifest['schema']}u;", cpp)
        self.assertEqual(view.geometry_authority, manifest["geometry_authority"])
        self.assertIn(f"subtitle_geometry_authority = {json.dumps(manifest['geometry_authority'])};", cpp)
        for name in (
                "asset_path", "artifact_onnx_sha256", "source_url", "source_onnx_sha256",
                "conversion_tool", "conversion_version", "conversion_recipe",
                "conversion_calibration_profile", "engine_recipe", "preprocess_profile", "source_crop"):
            with self.subTest(name=name):
                self.assertEqual(getattr(view, name), manifest[name])
                self.assertIn(f"text_mask_{name} = {json.dumps(manifest[name])};", cpp)
        self.assertEqual(view.logical_model, manifest["logical_model"])
        self.assertIn(f"text_mask_model_name = {json.dumps(manifest['logical_model'])};", cpp)
        for side in ("input", "output"):
            with self.subTest(tensor=side):
                tensor = manifest[f"{side}_tensor"]
                for name in ("name", "dtype", "layout"):
                    self.assertEqual(getattr(view, f"{side}_{name}"), tensor[name])
                    self.assertIn(f'text_mask_{side}_{name} = "{tensor[name]}";', cpp)
                self.assertEqual(getattr(view, f"{side}_shape"), tuple(tensor["shape"]))
                for axis, size in zip(("n", "c", "height", "width"), tensor["shape"]):
                    self.assertIn(f"text_mask_{side}_{axis} = {size}u;", cpp)
                for axis, size in zip(("HEIGHT", "WIDTH"), tensor["shape"][2:]):
                    self.assertIn(f"#define V2_TEXT_MASK_{side.upper()}_{axis} {size}u\n", hlsl)
        self.assertEqual(view.input_channels, ("R", "G", "B"))
        self.assertEqual(
            view.picture_shapes,
            tuple((shape["width"], shape["height"]) for shape in manifest["picture_shapes"]))
        # The network reads the whole picture, every row of it, whatever its shape.
        self.assertIs(view.source_crop_whole_picture, True)
        self.assertIn("text_mask_crop_whole_picture = true;", cpp)
        self.assertIn("#define V2_TEXT_MASK_CROP_WHOLE_PICTURE 1u\n", hlsl)
        self.assertIn("    crop_height = source_height;\n", hlsl)
        policy = manifest["identity_policy"]
        self.assertEqual(view.identity_policy, policy)
        for name in ("schema", "recipe", "word_count", "matte_valid_word", "reserved_offset"):
            with self.subTest(identity=name):
                self.assertIn(f"text_identity_{name} = {policy[name]}u;", cpp)
                self.assertIn(f"#define V2_TEXT_IDENTITY_{name.upper()} {policy[name]}u\n", hlsl)
        self.assertIn(f"text_identity_tag = {policy['tag']}u;", cpp)
        self.assertIn(f"#define V2_TEXT_IDENTITY_TAG 0x{policy['tag']:08X}u\n", hlsl)

    def test_text_mask_field_cell_scale_covers_all_calibrated_fields(self):
        coarse = {shape for calibration in python_contract.MODEL_CALIBRATIONS
                  for shape in calibration.calibrated_input_shapes}
        self.assertIn((770, 434), coarse)
        # The convex 2x engine draws the same shapes at twice the size.
        for width, height in coarse:
            for field, scale in (((width, height), 1), ((2 * width, 2 * height), 2)):
                with self.subTest(field=field):
                    self.assertEqual(python_contract.text_mask_field_cell_scale(*field), scale)
                    self.assertTrue(python_contract.text_mask_field_is_calibrated(*field))
        self.assertEqual(python_contract.text_mask_field_cell_scale(768, 432), 0)
        self.assertFalse(python_contract.text_mask_field_is_calibrated(768, 432))

    def test_text_mask_contract_rejects_model_tensor_profile_and_abi_drift(self):
        original = generator.load_contract()
        for path, change in (
                ((), {"geometry_authority": "the-letters-move-the-scene"}),
                ((), {"artifact_onnx_sha256": "0" * 64}),
                ((), {"source_onnx_sha256": "0" * 64}),
                ((), {"conversion_recipe": "unreviewed-fp16"}),
                ((), {"preprocess_profile": "generic-rgb"}),
                ((), {"another_section": {}}),
                (("input_tensor",), {"channels": ["B", "G", "R"]}),
                (("input_tensor",), {"shape": [1, 3, 160, 960]}),
                (("input_tensor",), {"imagenet_mean": [0.0, 0.0, 0.0]}),
                (("output_tensor",), {"shape": [1, 2, 544, 120]}),
                (("output_tensor",), {"shape": [1, 1, 544, 960]}),
                (("field_policy",), {"source_crop_whole_picture": False}),
                (("field_policy",), {"source_crop_whole_picture": 1}),
                (("field_policy",), {"another_rule": 1}),
                (("identity_policy",), {"recipe": 27}),
                (("identity_policy",), {"word_count": 64}),
                (("identity_policy",), {"reserved_offset": 25}),
                (("identity_policy",), {"schema": 6.0}),
                (("identity_policy",), {"another_word": 24})):
            with self.subTest(path=path, change=change):
                changed = copy.deepcopy(original)
                section = changed["text_mask"]
                for name in path:
                    section = section[name]
                section.update(change)
                self._assert_refused(changed, "text_mask")

    def test_generated_native_and_hlsl_contracts_are_current(self):
        result = subprocess.run(
            [sys.executable, str(generator.__file__), "--check"],
            cwd=REPO,
            text=True,
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_generation_owns_the_only_production_hlsl_contract_copy(self):
        contract = generator.load_contract()
        target = generator.HLSL_TARGET
        self.assertEqual(set(generator.SHADER_ROOT.rglob(target.name)), {target})
        self.assertEqual(target.read_text(encoding="utf-8"), generator.render_hlsl(contract), str(target))

    def test_generated_hlsl_check_rejects_drift(self):
        contract = generator.load_contract()
        hlsl = generator.render_hlsl(contract)
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / generator.HLSL_TARGET.relative_to(generator.SHADER_ROOT)
            self.assertTrue(generator._write_or_check(target, hlsl, False))
            with mock.patch("sys.stderr"):
                target.write_text("// stale generated contract\n", encoding="utf-8")
                self.assertFalse(generator._write_or_check(target, hlsl, True))
                self.assertTrue(generator._write_or_check(target, hlsl, False))
                self.assertTrue(generator._write_or_check(target, hlsl, True))

    def test_renderer_closure_pins_cover_generated_contract_include(self):
        closure_manifest = generator.SHADER_MANIFEST

        def closure_pin(name):
            return generator.shader_manifest_generator.closure_group(
                closure_manifest, name
            )["source_closure_sha256"]

        self.assertEqual(
            generator.validate_renderer_source_closure_pins(),
            {
                "parallax_v2_live_renderer_source_closure_sha256":
                    closure_pin("parallax_v2_live_renderer"),
            },
        )

        # Producer and renderer roots reach this generated include. Prove a DVC regeneration
        # cannot pass while a checked-in closure pin still names the old bytes.
        with tempfile.TemporaryDirectory() as temporary:
            shader_root = Path(temporary) / "directx"
            shutil.copytree(generator.PREPROCESS_SHADER_ROOT, shader_root)
            generated = (
                shader_root / "include" / "depth_coordinate_v2_contract.generated.hlsl")
            generated.write_bytes(generated.read_bytes() + b"\n// simulated DVC drift\n")
            with self.assertRaisesRegex(
                    ValueError,
                    "parallax_v2_producer source closure pin is stale"):
                generator.validate_renderer_source_closure_pins(
                    shader_root=shader_root)

    def test_limit_change_changes_tag_and_both_languages(self):
        original = generator.load_contract()
        changed = copy.deepcopy(original)
        changed["field_limits"]["vertical_shift_cells"] = 1.5
        generator.validate_contract(changed)
        self.assertNotEqual(generator.contract_tag(original), generator.contract_tag(changed))
        self.assertNotEqual(generator.render_cpp(original), generator.render_cpp(changed))
        self.assertNotEqual(generator.render_hlsl(original), generator.render_hlsl(changed))
        self._assert_stale_check_fails(changed)

    def test_preprocess_closure_does_not_read_the_generated_contract(self):
        # That closure is part of the tag, and the tag is written into this file: if the closure
        # read it, one refresh could not pin everything.
        _, sources = generator.shader_manifest_generator.shader_source_closure(
            generator.PREPROCESS_SHADER_ROOT, generator.PREPROCESS_SHADER_SPECS)
        self.assertNotIn(generator.HLSL_TARGET.resolve(), sources)

    def test_shader_digest_is_independent_and_generation_converges(self):
        original = generator.load_contract()
        mutated_digest = copy.deepcopy(original)
        mutated_digest["shader_implementation"]["source_closure_sha256"] = "0" * 64

        # Shader bodies are authenticated by the independent closure digest.  The GPU tag omits
        # only that self-referential value, while the complete manifest digest still binds it.
        self.assertEqual(
            generator.contract_tag(original), generator.contract_tag(mutated_digest))
        self.assertEqual(
            generator.contract_tag_semantic_digest(original),
            generator.contract_tag_semantic_digest(mutated_digest))
        self.assertNotEqual(
            generator.contract_digest(original), generator.contract_digest(mutated_digest))
        self.assertEqual(
            generator.render_hlsl(original), generator.render_hlsl(mutated_digest))

        # Replacing the recorded digest with the closure of the generated shader leaves the HLSL
        # unchanged.  Therefore a second closure/generation pass is exactly idempotent.
        closure = generator.shader_source_closure_sha256(
            generator.PREPROCESS_SHADER_ROOT,
            generator.PARALLAX_V2_SHADER_SPECS,
        )
        rebound = copy.deepcopy(original)
        rebound["shader_implementation"]["source_closure_sha256"] = closure
        self.assertEqual(generator.render_hlsl(original), generator.render_hlsl(rebound))
        self.assertEqual(
            closure,
            generator.shader_source_closure_sha256(
                generator.PREPROCESS_SHADER_ROOT,
                generator.PARALLAX_V2_SHADER_SPECS,
            ),
        )

    def test_preprocess_source_identity_covers_transitive_includes_and_specs(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "root.hlsl").write_text(
                '#include "shared.hlsl"\nvoid main() {}\n', encoding="utf-8")
            include = root / "shared.hlsl"
            include.write_text("#define VALUE 1\n", encoding="utf-8")
            specs = (("root.hlsl", "main", "cs_5_0"),)
            initial = generator.shader_source_closure_sha256(root, specs)
            include.write_text("#define VALUE 2\n", encoding="utf-8")
            self.assertNotEqual(
                initial, generator.shader_source_closure_sha256(root, specs))
            include.write_text("#define VALUE 1\n", encoding="utf-8")
            self.assertEqual(initial, generator.shader_source_closure_sha256(root, specs))
            (root / "root.hlsl").write_bytes(
                b'#include "shared.hlsl"\rvoid main() {}\r')
            include.write_bytes(b"#define VALUE 1\r")
            self.assertEqual(initial, generator.shader_source_closure_sha256(root, specs))
            self.assertNotEqual(
                initial,
                generator.shader_source_closure_sha256(
                    root, (("root.hlsl", "different", "cs_5_0"),)))

            nested = root / "nested"
            nested.mkdir()
            (root / "root.hlsl").write_text(
                '#include "nested/parent.hlsl"\nvoid main() {}\n', encoding="utf-8")
            (nested / "parent.hlsl").write_text(
                '#include "shared.hlsl"\n', encoding="utf-8")
            (nested / "shared.hlsl").write_text(
                "#define VALUE 2\n", encoding="utf-8")
            (root / "shared.hlsl").write_text(
                "#define VALUE 1\n", encoding="utf-8")
            nested_digest = generator.shader_source_closure_sha256(root, specs)
            (root / "shared.hlsl").write_text(
                "#define VALUE 9\n", encoding="utf-8")
            self.assertEqual(
                nested_digest, generator.shader_source_closure_sha256(root, specs))
            (nested / "shared.hlsl").write_text(
                "#define VALUE 3\n", encoding="utf-8")
            self.assertNotEqual(
                nested_digest, generator.shader_source_closure_sha256(root, specs))

    def _assert_refused(self, contract, message):
        with self.assertRaisesRegex(ValueError, message):
            generator.validate_contract(contract)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "contract.json"
            path.write_text(json.dumps(contract), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, message):
                python_contract.load_contract(path)

    def _assert_stale_check_fails(self, contract):
        with tempfile.TemporaryDirectory() as temporary:
            manifest = Path(temporary) / "changed.json"
            manifest.write_text(json.dumps(contract), encoding="utf-8")
            result = subprocess.run(
                [sys.executable, str(generator.__file__), "--check", "--manifest", str(manifest)],
                cwd=REPO,
                text=True,
                capture_output=True,
                check=False,
            )
        self.assertEqual(result.returncode, 1)
        self.assertIn("stale generated contract", result.stderr)


class GeneratedContractWriteTests(unittest.TestCase):
    def test_identical_refresh_preserves_mtime_and_exact_utf8_lf_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "view.hlsl"
            expected = "// caf\u00e9\n#define VALUE 1\n"
            path.write_bytes(expected.encode("utf-8"))
            os.utime(path, ns=(1600000000000000000, 1600000000000000000))
            before = path.stat().st_mtime_ns
            self.assertTrue(generator._write_or_check(path, expected, False))
            self.assertTrue(generator._write_or_check(path, expected, False))
            self.assertTrue(generator._write_or_check(path, expected, True))
            self.assertEqual(path.stat().st_mtime_ns, before)
            self.assertEqual(path.read_bytes(), expected.encode("utf-8"))

    def test_changed_and_missing_outputs_write_exact_utf8_lf_bytes(self):
        expected = "// caf\u00e9\n#define VALUE 2\n"
        for initial in (None, b"old\r\n", expected.replace("\n", "\r\n").encode("utf-8")):
            with self.subTest(initial=initial), tempfile.TemporaryDirectory() as temporary:
                path = Path(temporary) / "nested" / "view.hlsl"
                if initial is not None:
                    path.parent.mkdir()
                    path.write_bytes(initial)
                self.assertTrue(generator._write_or_check(path, expected, False))
                self.assertEqual(path.read_bytes(), expected.encode("utf-8"))

    def test_check_mode_preserves_bytes_mtime_and_newline_tolerance(self):
        with tempfile.TemporaryDirectory() as temporary, mock.patch("sys.stderr"):
            root = Path(temporary)
            path = root / "view.hlsl"
            path.write_bytes(b"old\r\n")
            os.utime(path, ns=(1600000000000000000, 1600000000000000000))
            before = path.stat().st_mtime_ns
            self.assertFalse(generator._write_or_check(path, "expected\n", True))
            self.assertEqual(path.read_bytes(), b"old\r\n")
            self.assertEqual(path.stat().st_mtime_ns, before)
            self.assertFalse(generator._write_or_check(root / "missing" / "view.hlsl", "expected\n", True))
            self.assertFalse((root / "missing").exists())
            self.assertTrue(generator._write_or_check(path, "old\n", True))
            self.assertEqual(path.stat().st_mtime_ns, before)

    def test_refresh_orchestration_preserves_projected_manifests_and_output_mtimes(self):
        shader_generator = generator.shader_manifest_generator
        groups = shader_generator.load_manifest()
        manifest_text = generator.MANIFEST.read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as temporary, ExitStack() as patches:
            root = Path(temporary)
            manifest = root / "custom-manifest.json"
            manifest.write_text(manifest_text, encoding="utf-8", newline="\n")
            cpp = root / "view.h"
            hlsl = root / "base.hlsl"
            # Exercise the real refresh writer orchestration with temporary targets only.
            # Rendering/source authentication have separate tests; they do not belong to IO.
            replacements = {
                "CPP_TARGET": cpp, "HLSL_TARGET": hlsl,
                "SHADER_MANIFEST": copy.deepcopy(generator.SHADER_MANIFEST),
                "validate_renderer_source_closure_pins": lambda: None,
                "load_contract": lambda *args, **kwargs: {},
                "render_cpp": lambda contract: "// C++ caf\u00e9\n",
                "render_hlsl": lambda contract: "// HLSL caf\u00e9\n",
            }
            for name, replacement in replacements.items():
                patches.enter_context(mock.patch.object(generator, name, replacement))
            patches.enter_context(mock.patch.object(shader_generator, "DVC_MANIFEST", root / "other-manifest.json"))
            patches.enter_context(mock.patch.object(
                shader_generator, "load_manifest", side_effect=lambda: copy.deepcopy(groups)))
            patches.enter_context(mock.patch.object(shader_generator, "generate", return_value=True))
            write_output = shader_generator._write_utf8_if_changed

            def write_temporary_output(path, content):
                self.assertTrue(
                    path.resolve().is_relative_to(root.resolve()),
                    f"generator output escaped temporary fixture: {path}")
                return write_output(path, content)

            patches.enter_context(mock.patch.object(
                shader_generator, "_write_utf8_if_changed", side_effect=write_temporary_output))
            refresh = ["--refresh-shader-identity", "--manifest", str(manifest)]
            self.assertEqual(generator.main(refresh), 0)
            paths = (manifest, cpp, hlsl)
            expected = {path: path.read_bytes() for path in paths}
            for path in paths:
                os.utime(path, ns=(1600000000000000000, 1600000000000000000))
            before = {path: path.stat().st_mtime_ns for path in paths}
            self.assertEqual(generator.main(refresh), 0)
            self.assertEqual(generator.main(["--check", "--manifest", str(manifest)]), 0)
            for path in paths:
                self.assertEqual(path.read_bytes(), expected[path])
                self.assertEqual(path.stat().st_mtime_ns, before[path])
            cpp.write_bytes(b"stale\r\n")
            os.utime(cpp, ns=(1600000000000000000, 1600000000000000000))
            with mock.patch("sys.stderr"):
                self.assertEqual(generator.main(["--check", "--manifest", str(manifest)]), 1)
            self.assertEqual(cpp.read_bytes(), b"stale\r\n")
            self.assertEqual(cpp.stat().st_mtime_ns, before[cpp])

    def test_preprocess_source_edit_refreshes_contract_identity_in_one_pass(self):
        shader_generator = generator.shader_manifest_generator
        original = generator.load_contract()
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)

            def staged(path):
                return root / path.relative_to(REPO)

            for path in (
                    Path(generator.__file__), Path(shader_generator.__file__),
                    generator.MANIFEST, shader_generator.MANIFEST,
                    shader_generator.DOC_TARGET):
                target = staged(path)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, target)
            shader_root = staged(generator.PREPROCESS_SHADER_ROOT)
            shutil.copytree(generator.PREPROCESS_SHADER_ROOT, shader_root)
            preprocess = shader_root / "rgb_to_nchw_common.hlsl"
            preprocess.write_bytes(preprocess.read_bytes() + b"\n// Preprocess edit for refresh test\n")

            def run(script, flag):
                result = subprocess.run(
                    [sys.executable, "-B", str(staged(Path(script.__file__))), flag],
                    cwd=root, text=True, capture_output=True, check=False,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            run(generator, "--refresh-shader-identity")
            run(generator, "--check")
            run(shader_generator, "--check")
            refreshed = json.loads(staged(generator.MANIFEST).read_text(encoding="utf-8"))
            self.assertNotEqual(generator.contract_tag(refreshed), generator.contract_tag(original))
            outputs = tuple(map(staged, (
                generator.MANIFEST, shader_generator.MANIFEST, generator.CPP_TARGET,
                shader_generator.CPP_TARGET, shader_generator.PYTHON_TARGET, shader_generator.DOC_TARGET,
                generator.HLSL_TARGET,
            )))
            timestamp = 1600000000000000000
            for path in outputs:
                os.utime(path, ns=(timestamp, timestamp))
            before = {path: (path.read_bytes(), path.stat().st_mtime_ns) for path in outputs}
            run(generator, "--refresh-shader-identity")
            self.assertEqual(
                {path: (path.read_bytes(), path.stat().st_mtime_ns) for path in outputs}, before)


if __name__ == "__main__":
    unittest.main()
