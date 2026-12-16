#!/usr/bin/env python3
from __future__ import annotations

import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import numpy as np


SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import prod_zipdepth_convex2x as convex  # noqa: E402


class ProdZipDepthConvex2xTests(unittest.TestCase):
    def _assert_contract_rejected(self, mutate, expected="contract"):
        document = copy.deepcopy(convex.load_contract())
        mutate(document)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "contract.json"
            path.write_text(json.dumps(document), encoding="utf-8")
            with mock.patch.object(convex, "CONTRACT_PATH", path):
                with self.assertRaisesRegex(ValueError, expected):
                    convex.load_contract()

    def test_contract_exposes_only_single_high_input_and_output(self):
        contract = convex.load_contract()
        io = contract["engine_io"]
        self.assertEqual(
            convex.tensor_names(io["inputs"]),
            ("pixel_values",),
        )
        self.assertEqual(
            convex.tensor_names(io["outputs"]),
            ("refined_depth",),
        )
        self.assertEqual(
            convex.tensor_names(io["internal_tensors"]),
            ("dav2_pixel_values", "predicted_depth"),
        )
        downsample = contract["operator"]["input_downsample"]
        self.assertEqual(downsample["operator"], "Resize")
        self.assertEqual(downsample["dtype"], "float32")
        self.assertEqual(downsample["mode"], "linear")
        self.assertEqual(downsample["scale"], 0.6875)
        self.assertEqual(downsample["patch"], 14)
        self.assertEqual(contract["operator"]["output_gain"], 1.0258)
        tuning = contract["sources"]["tuning"]
        self.assertEqual(tuning["name"], "quality1920")
        self.assertEqual(tuning["base_name"], "bt7")
        self.assertEqual(tuning["base_vit_input_scale"], 0.6875)
        self.assertEqual(tuning["base_output_gain"], 1.0258)
        self.assertEqual(
            tuning["base_onnx_sha256"],
            "134d92fa67ca746c4e03a42cc85666a7802bf459ae2245edc70d16d398d6ea05",
        )
        self.assertEqual(tuning["head_overlay"], {
            "file": "step-1920.npz",
            "bytes": 628282,
            "sha256": "6d27dd6768f7f0963755b63898fba51c4aee995b6d0523a9a9a7b7ceaa16e556",
            "tensors": 5,
        })
        self.assertEqual(tuning["vit_input_scale"], downsample["scale"])
        self.assertEqual(tuning["output_gain"], contract["operator"]["output_gain"])
        self.assertEqual(
            tuning["checkpoint_sha256"],
            "a08834f278e516f4ecfe179e9901d1633a318b97781a8d8f5aae7499d88f5f95",
        )
        self.assertEqual(contract["operator"]["pixel_gate"], "none")
        self.assertEqual(contract["sources"]["zipdepth"]["variant"], "base")
        self.assertEqual(contract["operator"]["temperature"], 1.0)
        self.assertIs(contract["operator"]["zipdepth_use_unfold"], True)
        self.assertEqual(
            contract["sources"]["fused_onnx"]["sha256"],
            "158b03d59f055c2d5e1d8ab3e2956aa53280e4986b8ce1d08d0b551dc7079f91",
        )
        optimization = contract["export"]["model_optimization"]
        self.assertEqual(
            optimization["recipe"],
            "zipdepth-selective-fp16-project-before-resize-dense-group4-v1",
        )
        self.assertEqual(optimization["selective_fp16_initializer_count"], 88)
        self.assertEqual(len(optimization["project_before_resize_nodes"]), 4)
        self.assertEqual(len(optimization["dense_group4_nodes"]), 10)
        self.assertEqual(
            optimization["precision"]["predicted_depth_and_convex_tail"],
            "float32",
        )
        self.assertIn("graph-cut", contract["authority"]["forbidden"])
        self.assertIn("adaptive-j", contract["authority"]["forbidden"])

    def test_contract_rejects_incomplete_or_malformed_continuation(self):
        for key, value in (
            ("base_onnx_sha256", "invalid"), ("base_vit_input_scale", 2.0),
            ("base_output_gain", False), ("head_overlay", {}), ("vit_input_scale", 0.625),
        ):
            with self.subTest(key=key):
                self._assert_contract_rejected(
                    lambda c: c["sources"]["tuning"].update({key: value}))
        for key, value in (
            ("file", "../file.npz"), ("sha256", "invalid"), ("bytes", True),
            ("tensors", 4), ("tensors", 5.0), ("extra", "invalid"),
        ):
            with self.subTest(key=key, value=value):
                self._assert_contract_rejected(
                    lambda c: c["sources"]["tuning"]["head_overlay"].update({key: value}))

    def test_all_production_shapes_scale_exactly(self):
        expected = {
            (770, 434): (1540, 868),
            (1022, 434): (2044, 868),
            (1036, 434): (2072, 868),
            (434, 770): (868, 1540),
            (434, 1022): (868, 2044),
            (434, 1036): (868, 2072),
            (574, 434): (1148, 868),
            (616, 434): (1232, 868),
            (630, 434): (1260, 868),
            (658, 434): (1316, 868),
            (700, 434): (1400, 868),
            (868, 434): (1736, 868),
            (938, 434): (1876, 868),
            (966, 434): (1932, 868),
            (980, 434): (1960, 868),
            (434, 574): (868, 1148),
            (434, 616): (868, 1232),
            (434, 630): (868, 1260),
            (434, 658): (868, 1316),
            (434, 700): (868, 1400),
            (434, 868): (868, 1736),
            (434, 938): (868, 1876),
            (434, 966): (868, 1932),
            (434, 980): (868, 1960),
            (434, 434): (868, 868),
        }
        actual = {
            (shape.width, shape.height): (
                convex.refined_shape(shape).width,
                convex.refined_shape(shape).height,
            )
            for shape in convex.supported_coarse_shapes()
        }
        self.assertEqual(actual, expected)

    def test_tensorrt_uses_one_fixed_high_point_profile_per_shape(self):
        contract = convex.load_contract()
        tensorrt = contract["tensorrt"]
        self.assertEqual(
            tensorrt["profile_strategy"],
            "one-engine-fixed-high-point-profiles",
        )
        self.assertEqual(tensorrt["profile_order"], "high_shapes_wh")
        self.assertEqual(tensorrt["builder_optimization_level"], 5)
        self.assertEqual(tensorrt["engine_recipe"], "trt-25high-point-l5-v4")
        self.assertEqual(len(contract["high_shapes_wh"]), 25)
        self.assertEqual(
            [(shape.width, shape.height) for shape in convex.supported_high_shapes()],
            [
                (1540, 868),
                (2044, 868),
                (2072, 868),
                (868, 1540),
                (868, 2044),
                (868, 2072),
                (1148, 868), (1232, 868), (1260, 868),
                (1316, 868), (1400, 868), (1736, 868),
                (1876, 868), (1932, 868), (1960, 868),
                (868, 1148), (868, 1232), (868, 1260),
                (868, 1316), (868, 1400), (868, 1736),
                (868, 1876), (868, 1932), (868, 1960),
                (868, 868),
            ],
        )
        for index, shape in enumerate(convex.supported_high_shapes()):
            self.assertEqual(convex.fixed_profile_index(shape), index)
        with self.assertRaisesRegex(ValueError, "unsupported high shape"):
            convex.fixed_profile_index(convex.Shape(434, 434))

    def test_contract_rejects_nonexact_or_coerced_profile_tables(self):
        mutations = {
            "missing": lambda value: value["high_shapes_wh"].pop(),
            "duplicate": lambda value: value["high_shapes_wh"].__setitem__(
                5, list(value["high_shapes_wh"][4])),
            "wrong-order": lambda value: value["high_shapes_wh"].__setitem__(
                slice(0, 2), list(reversed(value["high_shapes_wh"][:2]))),
            "wrong-calibrated-half": lambda value: value["high_shapes_wh"][0].__setitem__(
                0, 1568),
            "asymmetric-mobile": lambda value: value["high_shapes_wh"].__setitem__(
                23, [868, 1988]),
            "duplicate-mobile": lambda value: value["high_shapes_wh"].__setitem__(
                23, list(value["high_shapes_wh"][22])),
            "odd": lambda value: value["high_shapes_wh"][0].__setitem__(0, 1539),
            "string": lambda value: value["high_shapes_wh"][0].__setitem__(0, "1540"),
            "float": lambda value: value["high_shapes_wh"][0].__setitem__(0, 1540.0),
            "boolean": lambda value: value["high_shapes_wh"][0].__setitem__(0, True),
        }
        for name, mutate in mutations.items():
            with self.subTest(name=name):
                self._assert_contract_rejected(mutate, "exact ordered 25 calibrated")

    def test_contract_rejects_profile_strategy_and_io_drift(self):
        for name, mutate in {
                "profile-strategy": lambda value: value["tensorrt"].update(
                    {"profile_strategy": "one-ranged-profile"}),
                "profile-order": lambda value: value["tensorrt"].update(
                    {"profile_order": "sorted"}),
                "old-engine-recipe": lambda value: value["tensorrt"].update(
                    {"engine_recipe": "trt-6high-point-l5-v2"}),
                "input-shape": lambda value: value["engine_io"]["inputs"][0].update(
                    {"shape": [1, 3, "H", "W"]}),
                "output-shape": lambda value: value["engine_io"]["outputs"][0].update(
                    {"shape": [1, "H", "W"]}),
                "bool-optimization-level": lambda value: value["tensorrt"].update(
                    {"builder_optimization_level": True}),
                }.items():
            with self.subTest(name=name):
                self._assert_contract_rejected(mutate)

    def test_contract_rejects_model_optimization_drift(self):
        mutations = {
            "recipe": lambda value: value["export"]["model_optimization"].update(
                {"recipe": "generic-autocast"}
            ),
            "order": lambda value: value["export"]["model_optimization"].update(
                {"order": list(reversed(
                    value["export"]["model_optimization"]["order"]
                ))}
            ),
            "feature-precision": lambda value: value["export"][
                "model_optimization"
            ]["precision"].update({"zipdepth_feature_mask": "float32"}),
            "dense-target": lambda value: value["export"]["model_optimization"][
                "dense_group4_nodes"
            ].pop(),
            "tail-target": lambda value: value["export"]["model_optimization"][
                "frozen_convex_tail_nodes"
            ].append("node_extra"),
            "raw-hash": lambda value: value["export"].update(
                {"raw_zipdepth_branch_onnx_sha256": "0" * 63}
            ),
        }
        for name, mutate in mutations.items():
            with self.subTest(name=name):
                self._assert_contract_rejected(mutate)

    def test_content_edges_are_scaled_not_refitted(self):
        shape = convex.Shape(770, 434)
        content = convex.ContentRect(17, 9, 752, 421)
        self.assertEqual(
            convex.refined_content_rect(shape, content),
            convex.ContentRect(34, 18, 1504, 842),
        )

    def test_uniform_logits_are_a_convex_local_average(self):
        depth = np.asarray([[[1.0, 2.0], [3.0, 4.0]]], dtype=np.float32)
        logits = np.zeros((1, 36, 2, 2), dtype=np.float32)
        output = convex.convex2x(depth, logits)
        lower, upper = convex.local_bounds2x(depth)
        self.assertEqual(output.shape, (1, 4, 4))
        self.assertTrue(np.all(output >= lower - 1.0e-6))
        self.assertTrue(np.all(output <= upper + 1.0e-6))

    def test_subpixel_layout_is_row_major_pixel_shuffle(self):
        depth = np.asarray(
            [[[1.0, 2.0, 3.0], [4.0, 5.0, 6.0], [7.0, 8.0, 9.0]]],
            dtype=np.float32,
        )
        logits = np.full((1, 9, 4, 3, 3), -80.0, dtype=np.float32)
        # Each 2x2 phase selects a different 3x3 neighbour at the center cell.
        for phase, neighbor in enumerate((0, 2, 6, 8)):
            logits[:, neighbor, phase, :, :] = 80.0
        output = convex.convex2x(depth, logits)
        center = output[0, 2:4, 2:4]
        np.testing.assert_array_equal(center, np.asarray([[1.0, 3.0], [7.0, 9.0]]))

    def test_nonfinite_input_rejects_the_whole_frame(self):
        depth = np.ones((1, 2, 2), dtype=np.float32)
        logits = np.zeros((1, 36, 2, 2), dtype=np.float32)
        depth[0, 0, 0] = np.nan
        with self.assertRaisesRegex(ValueError, "one unit"):
            convex.convex2x(depth, logits)

    def test_evaluation_harness_exports_one_single_high_model_boundary(self):
        repo = SCRIPT_DIR.parent.parent
        harness = (repo / "src" / "sbs_bench_harness.cpp").read_text(
            encoding="utf-8"
        )
        self.assertIn('"model_input_" + output_id + ".f32"', harness)
        self.assertIn("prod_zipdepth_convex2x_diagnostics.json", harness)
        self.assertIn("single-high-input-output-boundary", harness)
        self.assertIn("est.model_input_snapshot.Get()", harness)
        self.assertIn(
            "est.guidance_model_input_snapshot.Get() ==",
            harness,
        )
        self.assertIn(
            "est.refined_model_depth_snapshot.Get() ==",
            harness,
        )
        self.assertNotIn(
            "warp_depth = est.refined_model_depth_snapshot",
            harness,
        )
        self.assertNotIn(
            "est.raw_model_depth = est.refined_model_depth_snapshot",
            harness,
        )


if __name__ == "__main__":
    unittest.main()
