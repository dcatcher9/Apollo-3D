"""Integrity tests for the packaged text mask network."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import unittest

import onnx
from onnx import TensorProto


REPO_ROOT = Path(__file__).resolve().parents[2]
CONTRACT_PATH = REPO_ROOT / "tools" / "sbsbench" / "contracts" / "depth-coordinate-v2-v1.json"
ASSETS_ROOT = REPO_ROOT / "src_assets" / "windows" / "assets"
# The packaged model: the simple model Aster45 (see the packaged provenance), its text and line answers.
CHECKPOINT_NAME = "text_mask_simple_Aster45_161334d291f8.pt"
CHECKPOINT_SHA256 = "161334d291f8ddb92d9658ea3e350c02e40b87824969b872f7621337780c488f"


class TextMaskModelAssetTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.contract = json.loads(CONTRACT_PATH.read_text(encoding="utf-8"))["text_mask"]
        cls.asset_path = ASSETS_ROOT / cls.contract["asset_path"]
        cls.provenance_path = cls.asset_path.with_suffix(".provenance.json")
        cls.provenance = json.loads(cls.provenance_path.read_text(encoding="utf-8"))

    def test_packaged_artifact_and_provenance_match_the_authenticated_contract(self):
        payload = self.asset_path.read_bytes()
        self.assertEqual(
            hashlib.sha256(payload).hexdigest(),
            self.contract["artifact_onnx_sha256"],
        )
        provenance = self.provenance
        self.assertEqual(provenance["artifact"]["path"], self.contract["asset_path"])
        self.assertEqual(provenance["artifact"]["bytes"], len(payload))
        self.assertEqual(
            provenance["artifact"]["sha256"],
            self.contract["artifact_onnx_sha256"],
        )
        self.assertEqual(provenance["source"]["url"], self.contract["source_url"])
        self.assertEqual(
            provenance["source"]["sha256"],
            self.contract["source_onnx_sha256"],
        )
        self.assertEqual(provenance["conversion"]["tool"], self.contract["conversion_tool"])
        self.assertEqual(
            provenance["conversion"]["version"],
            self.contract["conversion_version"],
        )
        self.assertEqual(
            provenance["conversion"]["recipe"],
            self.contract["conversion_recipe"],
        )
        self.assertEqual(
            provenance["conversion"]["calibration_profile"],
            self.contract["conversion_calibration_profile"],
        )
        # The backbone is PP-OCRv6's small detector, fine-tuned.
        self.assertTrue((ASSETS_ROOT / "licenses" / "PP-OCRv6-Apache-2.0.txt").is_file())

    def test_training_sources_in_the_repository_are_the_ones_the_provenance_names(self):
        # tools/text_mask/convert.py rebuilds the packaged files from these two; a new model
        # must replace the checkpoint with the files it was exported to.
        weights = REPO_ROOT / "tools" / "text_mask" / "weights"
        source = self.provenance["source"]
        for name, expected in (
            ("pp_ocrv6_small_stem_neck.onnx", source["backbone_onnx_sha256"]),
            (CHECKPOINT_NAME, source["checkpoint_sha256"]),
        ):
            with self.subTest(name=name):
                self.assertEqual(hashlib.sha256((weights / name).read_bytes()).hexdigest(), expected)
        self.assertEqual(source["checkpoint_sha256"], CHECKPOINT_SHA256)
        self.assertEqual(source["url"], "local-training://p1/simple/Aster45/161334d291f8ddb92d9658ea3e350c02e40b87824969b872f7621337780c488f")
        # export_simple.py exports the packaged checkpoint by default.
        text_mask_paths = (REPO_ROOT / "tools" / "text_mask" / "paths.py").read_text(encoding="utf-8")
        self.assertIn(f"SIMPLE_CHECKPOINT = HERE / 'weights' / '{CHECKPOINT_NAME}'", text_mask_paths)

    def test_model_is_self_contained_fp16_compute_with_fp32_boundaries(self):
        model = onnx.load(self.asset_path, load_external_data=False)
        onnx.checker.check_model(model)
        self.assertFalse(any(initializer.external_data for initializer in model.graph.initializer))

        self.assertEqual(len(model.graph.input), 1)
        self.assertEqual(len(model.graph.output), 1)
        model_input = model.graph.input[0]
        model_output = model.graph.output[0]
        self.assertEqual(model_input.name, self.contract["input_tensor"]["name"])
        self.assertEqual(model_output.name, self.contract["output_tensor"]["name"])
        self.assertEqual(model_input.type.tensor_type.elem_type, TensorProto.FLOAT)
        self.assertEqual(model_output.type.tensor_type.elem_type, TensorProto.FLOAT)
        # The picture's height and width are free in the graph: the host gives one of the shapes
        # the contract lists.
        input_dimensions = model_input.type.tensor_type.shape.dim
        self.assertEqual([dimension.dim_value for dimension in input_dimensions[:2]], [1, 3])
        self.assertEqual([dimension.dim_param for dimension in input_dimensions[2:]], ["height", "width"])
        output_dimensions = [
            dimension.dim_value for dimension in model_output.type.tensor_type.shape.dim
        ]
        # The converter leaves the output's plane count unstated in the graph; the engine fixes
        # it, and the host checks the engine's output size against the contract.
        self.assertEqual(output_dimensions[0], 1)
        # The whole picture, at the trained shape nearest its own; the tensor shapes are the 16:9
        # one, which the engine is tuned for.
        self.assertEqual(self.contract["input_tensor"]["shape"], [1, 3, 544, 960])
        self.assertEqual(self.contract["output_tensor"]["shape"], [1, 2, 544, 960])
        self.assertIn("point-profile-per-shape", self.contract["engine_recipe"])
        # The shapes are the ones training and scoring use (tools/text_mask/elements.py, SHAPES).
        elements = (REPO_ROOT / "tools" / "text_mask" / "elements.py").read_text(encoding="utf-8")
        self.assertIn("GW, GH = 960, 544", elements)
        self.assertIn(
            "SHAPES = ((GW, GH), (832, 608), (704, 704), (608, 832), (GH, GW), (448, 1088), (384, 1344))",
            elements,
        )
        self.assertEqual(
            [(shape["height"], shape["width"]) for shape in self.contract["picture_shapes"]],
            [(960, 544), (832, 608), (704, 704), (608, 832), (544, 960), (448, 1088), (384, 1344)],
        )
        self.assertEqual(
            self.provenance["conversion"]["calibration_profile"],
            "apollo-text-mask-whole-960x544-v1",
        )
        self.assertEqual(self.provenance["graph"]["input"]["shape"], [1, 3, "height", "width"])
        self.assertEqual(self.provenance["graph"]["output"]["shape"], [1, 2, "height", "width"])

        self.assertTrue(all(
            initializer.data_type == TensorProto.FLOAT16
            for initializer in model.graph.initializer
        ))
        casts = [node for node in model.graph.node if node.op_type == "Cast"]
        cast_targets = {
            attribute.i
            for node in casts
            for attribute in node.attribute
            if attribute.name == "to"
        }
        self.assertEqual(cast_targets, {TensorProto.FLOAT, TensorProto.FLOAT16})


if __name__ == "__main__":
    unittest.main()
