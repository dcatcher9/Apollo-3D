#!/usr/bin/env python3
from __future__ import annotations

import hashlib
from pathlib import Path
import sys
import tempfile
import unittest

import numpy as np
import onnx
from onnx import helper, numpy_helper


SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import export_prod_zipdepth_convex2x as exporter  # noqa: E402
import prod_zipdepth_convex2x as contract_api  # noqa: E402
import prod_zipdepth_tuning as tuning  # noqa: E402


def make_dummy_dav2() -> onnx.ModelProto:
    pixel_values = helper.make_tensor_value_info(
        "pixel_values", onnx.TensorProto.FLOAT, [1, 3, "height", "width"]
    )
    predicted_depth = helper.make_tensor_value_info(
        "predicted_depth", onnx.TensorProto.FLOAT, [1, "height", "width"]
    )
    channel = helper.make_tensor("channel", onnx.TensorProto.INT64, [], [0])
    graph = helper.make_graph(
        [helper.make_node("Gather", ["pixel_values", "channel"], ["predicted_depth"], axis=1)],
        "dummy_dav2",
        [pixel_values],
        [predicted_depth],
        [channel],
    )
    return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 14)])


def make_dummy_zip_branch() -> onnx.ModelProto:
    guidance = helper.make_tensor_value_info(
        "zip_pixel_values", onnx.TensorProto.FLOAT, [1, 3, "2*height", "2*width"]
    )
    predicted_depth = helper.make_tensor_value_info(
        "predicted_depth", onnx.TensorProto.FLOAT, [1, "height", "width"]
    )
    refined_depth = helper.make_tensor_value_info(
        "refined_depth", onnx.TensorProto.FLOAT, [1, "2*height", "2*width"]
    )
    channel = helper.make_tensor("channel", onnx.TensorProto.INT64, [], [0])
    graph = helper.make_graph(
        [helper.make_node("Gather", ["zip_pixel_values", "channel"], ["refined_depth"], axis=1)],
        "dummy_zip_branch",
        [guidance, predicted_depth],
        [refined_depth],
        [channel],
    )
    return helper.make_model(
        graph, opset_imports=[helper.make_opsetid("", exporter.OPSET_VERSION)]
    )


class ProdZipDepthExporterTests(unittest.TestCase):
    def test_nonempty_output_is_refused(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            occupied = root / "occupied"
            occupied.mkdir()
            (occupied / "prior.txt").write_text("prior run", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "refusing nonempty"):
                exporter.prepare_output_directory(occupied)

            empty = root / "empty"
            self.assertEqual(exporter.prepare_output_directory(empty), empty.resolve())
            self.assertTrue(empty.is_dir())

    def test_source_hash_check_fails_closed(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "asset.bin"
            path.write_bytes(b"frozen asset")
            expected = hashlib.sha256(b"frozen asset").hexdigest()
            self.assertEqual(exporter.require_file_hash(path, expected, "asset"), expected)
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                exporter.require_file_hash(path, "0" * 64, "asset")

    def test_generated_artifact_identity_is_frozen_by_bytes_and_hash(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "artifact.onnx"
            path.write_bytes(b"canonical graph")
            digest = hashlib.sha256(b"canonical graph").hexdigest()
            observed = exporter.require_artifact_identity(
                path, len(b"canonical graph"), digest, "fused ONNX"
            )
            self.assertEqual(observed["sha256"], digest)
            with self.assertRaisesRegex(ValueError, "not the frozen release artifact"):
                exporter.require_artifact_identity(
                    path, len(b"canonical graph") + 1, digest, "fused ONNX"
                )

        fused_contract = contract_api.load_contract()["sources"]["fused_onnx"]
        self.assertEqual(
            fused_contract["sha256"],
            "158b03d59f055c2d5e1d8ab3e2956aa53280e4986b8ce1d08d0b551dc7079f91",
        )
        self.assertEqual(fused_contract["bytes"], 62344826)

    def test_overlay_authenticates_the_base_and_exact_npz_before_loading(self):
        model = make_dummy_dav2()
        original = exporter.deterministic_model_bytes(model)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "step.npz"
            np.savez(path, unrelated=np.ones(1, np.float32))
            overlay = {
                "file": path.name, "bytes": path.stat().st_size,
                "sha256": exporter.sha256_file(path), "tensors": len(tuning.HEAD_OVERLAY_NAMES),
            }
            recipe = {
                "base_onnx_sha256": hashlib.sha256(original).hexdigest(), "head_overlay": overlay,
            }
            with self.assertRaisesRegex(ValueError, "base composite ONNX"):
                exporter.apply_production_overlay(model, path, {**recipe, "base_onnx_sha256": "0"*64})
            with self.assertRaisesRegex(ValueError, "tensor count"):
                exporter.apply_production_overlay(model, path, recipe)
            for key, value, message in (
                ("file", "other.npz", "filename"), ("bytes", 0, "byte count"),
                ("sha256", "0"*64, "SHA-256"),
            ):
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, message):
                    exporter.apply_production_overlay(
                        model, path, {**recipe, "head_overlay": {**overlay, key: value}})
            self.assertEqual(exporter.deterministic_model_bytes(model), original)

    def test_tensorrt_arguments_preserve_all_25_fixed_profile_shapes_and_order(self):
        command = exporter.point_profile_build_arguments(
            Path("trtexec.exe"),
            Path("fused.onnx"),
            Path("fused.plan"),
            5,
        )
        profiles = [item for item in command if item.startswith("--profile=")]
        self.assertEqual(profiles, [f"--profile={index}" for index in range(25)])
        self.assertIn("--builderOptimizationLevel=5", command)
        self.assertIn(
            "--minShapes=pixel_values:1x3x868x1540",
            command,
        )
        self.assertIn(
            "--maxShapes=pixel_values:1x3x2072x868",
            command,
        )
        self.assertFalse(any("zip_pixel_values" in item for item in command))
        expected = [
            (shape.width, shape.height)
            for shape in contract_api.supported_high_shapes()
        ]
        self.assertEqual(
            expected,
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
        for selector in ("min", "opt", "max"):
            with self.subTest(selector=selector):
                self.assertEqual(
                    [item for item in command if item.startswith(f"--{selector}Shapes=")],
                    [f"--{selector}Shapes=pixel_values:1x3x{height}x{width}"
                     for width, height in expected],
                )

    def test_tensorrt_arguments_reject_incomplete_or_unauthenticated_profiles(self):
        supported = contract_api.supported_high_shapes()
        candidates = {
            "empty": (),
            "old-six": supported[:6],
            "old-twenty-four": supported[:24],
            "reordered": tuple(reversed(supported)),
            "duplicate": (*supported[:-1], supported[-2]),
            "asymmetric-mobile": (*supported[:-1], contract_api.Shape(868, 1988)),
        }
        for name, shapes in candidates.items():
            with self.subTest(name=name), self.assertRaisesRegex(
                    ValueError, "exact ordered production high shapes"):
                exporter.point_profile_build_arguments(
                    Path("trtexec.exe"), Path("fused.onnx"), Path("fused.plan"), 5,
                    high_shapes=shapes,
                )

    def test_fused_composition_is_deterministic_and_has_single_high_io(self):
        first = exporter.compose_fused_models(make_dummy_dav2(), make_dummy_zip_branch())
        second = exporter.compose_fused_models(make_dummy_dav2(), make_dummy_zip_branch())
        self.assertEqual(
            exporter.deterministic_model_bytes(first),
            exporter.deterministic_model_bytes(second),
        )
        self.assertEqual(
            tuple(item.name for item in first.graph.input),
            ("pixel_values",),
        )
        self.assertEqual(
            tuple(item.name for item in first.graph.output),
            ("refined_depth",),
        )
        self.assertEqual(
            exporter.shape_of(first.graph.input[0]),
            [1, 3, "2*height", "2*width"],
        )
        self.assertEqual(
            exporter.shape_of(first.graph.output[0]), [1, "2*height", "2*width"]
        )
        pools = [node for node in first.graph.node if node.op_type == "AveragePool"]
        self.assertEqual(len(pools), 1)
        self.assertEqual(pools[0].name, "single_high_io_average_pool_2x2")
        attributes = {
            attribute.name: helper.get_attribute_value(attribute)
            for attribute in pools[0].attribute
        }
        self.assertEqual(attributes["kernel_shape"], [2, 2])
        self.assertEqual(attributes["strides"], [2, 2])
        self.assertEqual(attributes["pads"], [0, 0, 0, 0])
        self.assertEqual(attributes["ceil_mode"], 0)
        self.assertEqual(attributes["count_include_pad"], 0)
        internal = next(
            value
            for value in first.graph.value_info
            if value.name == "dav2_pixel_values"
        )
        self.assertEqual(internal.type.tensor_type.elem_type, onnx.TensorProto.FLOAT)
        self.assertEqual(
            exporter.shape_of(internal), [1, 3, "height", "width"]
        )
        self.assertNotIn("predicted_depth", {item.name for item in first.graph.output})
        self.assertEqual(
            [(item.domain, item.version) for item in first.opset_import],
            [("", exporter.OPSET_VERSION)],
        )
        onnx.checker.check_model(first, full_check=True)

    def test_composition_rejects_a_partial_zip_boundary(self):
        branch = make_dummy_zip_branch()
        branch.graph.output[0].name = "convex_logits"
        with self.assertRaisesRegex(ValueError, "unexpected ZipDepth convex branch boundary"):
            exporter.compose_fused_models(make_dummy_dav2(), branch)

    def test_group4_pointwise_expansion_is_exact_block_diagonal_fp16(self):
        for output_channels, input_channels_per_group in ((8, 2), (8, 3), (12, 2)):
            with self.subTest(
                output_channels=output_channels,
                input_channels_per_group=input_channels_per_group,
            ):
                compact = np.arange(
                    1,
                    output_channels * input_channels_per_group + 1,
                    dtype=np.float16,
                ).reshape(output_channels, input_channels_per_group, 1, 1)
                weight = numpy_helper.from_array(compact, name="group4.weight")
                rebuilt, evidence = exporter.expand_group4_pointwise_weight(weight)
                dense = numpy_helper.to_array(rebuilt)
                output_channels_per_group = output_channels // 4
                dense_input_channels = 4 * input_channels_per_group
                self.assertEqual(dense.dtype, np.float16)
                self.assertEqual(
                    dense.shape,
                    (output_channels, dense_input_channels, 1, 1),
                )
                self.assertEqual(
                    evidence["source_shape"],
                    [output_channels, input_channels_per_group, 1, 1],
                )
                self.assertEqual(
                    evidence["dense_shape"],
                    [output_channels, dense_input_channels, 1, 1],
                )
                for group in range(4):
                    output_start = group * output_channels_per_group
                    output_end = output_start + output_channels_per_group
                    input_start = group * input_channels_per_group
                    input_end = input_start + input_channels_per_group
                    output_slice = slice(output_start, output_end)
                    np.testing.assert_array_equal(
                        dense[output_slice, input_start:input_end],
                        compact[output_slice],
                    )
                    np.testing.assert_array_equal(
                        dense[output_slice, :input_start],
                        np.zeros_like(dense[output_slice, :input_start]),
                    )
                    np.testing.assert_array_equal(
                        dense[output_slice, input_end:],
                        np.zeros_like(dense[output_slice, input_end:]),
                    )
                self.assertFalse(np.signbit(dense[dense == 0]).any())

    def test_group4_pointwise_expansion_rejects_wrong_dtype_shape_or_grouping(self):
        invalid = (
            np.ones((8, 2, 1, 1), dtype=np.float32),
            np.ones((8, 2, 3, 3), dtype=np.float16),
            np.ones((6, 2, 1, 1), dtype=np.float16),
        )
        for array in invalid:
            with self.subTest(dtype=array.dtype, shape=array.shape):
                with self.assertRaises(ValueError):
                    exporter.expand_group4_pointwise_weight(
                        numpy_helper.from_array(array, name="invalid.weight")
                    )

    def test_production_postpass_recipe_freezes_only_model_graph_rewrites(self):
        self.assertEqual(
            exporter.MODEL_OPTIMIZATION_RECIPE,
            "zipdepth-selective-fp16-project-before-resize-dense-group4-v1",
        )
        self.assertEqual(
            tuple(
                entry["projection"]
                for entry in exporter._ZIP_PROJECT_BEFORE_RESIZE
            ),
            ("node_Conv_442", "node_Conv_444", "node_Conv_446", "node_Conv_450"),
        )
        self.assertEqual(
            tuple((entry[0], entry[1]) for entry in exporter._ZIP_DENSE_GROUP4),
            (
                ("node_Conv_437", "encoder.cross_scale.low_to_high.weight"),
                ("node_Conv_438", "encoder.cross_scale.high_to_low.weight"),
                ("node_Conv_441", "decoder.fuse3.proj_high.weight"),
                ("node_Conv_442", "decoder.fuse3.proj_low.weight"),
                ("node_Conv_443", "decoder.fuse2.proj_high.weight"),
                ("node_Conv_444", "decoder.fuse2.proj_low.weight"),
                ("node_Conv_445", "decoder.fuse1.proj_high.weight"),
                ("node_Conv_446", "decoder.fuse1.proj_low.weight"),
                ("node_Conv_449", "decoder.fuse_half.proj_high.weight"),
                ("node_Conv_450", "decoder.fuse_half.proj_low.weight"),
            ),
        )

    def test_raw_and_optimized_export_metadata_versions_are_distinct(self):
        branch = make_dummy_zip_branch()
        exporter.canonicalize_export_metadata(
            branch,
            "zipdepth_mask_convex2x_dynamic",
            producer_version=exporter.RAW_BRANCH_EXPORTER_VERSION,
        )
        self.assertEqual(branch.producer_version, "2")
        exporter.canonicalize_export_metadata(
            branch,
            "zipdepth_mask_convex2x_dynamic_optimized",
        )
        self.assertEqual(branch.producer_version, exporter.EXPORTER_VERSION)
        self.assertEqual(branch.graph.name, "zipdepth_mask_convex2x_dynamic_optimized")

    def test_production_postpass_rejects_nonproduction_branch_before_mutation(self):
        branch = make_dummy_zip_branch()
        original = exporter.deterministic_model_bytes(branch)
        with self.assertRaisesRegex(ValueError, "value-info count drifted"):
            exporter.optimize_zipdepth_branch_for_production(branch)
        self.assertEqual(exporter.deterministic_model_bytes(branch), original)


if __name__ == "__main__":
    unittest.main()
