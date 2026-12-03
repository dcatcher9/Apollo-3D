"""Integrity tests for the packaged text mask network and its per-pixel weights."""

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
# The packaged model: the whole-picture model lu27 at step 2000, a fine-tune of lzc27 step 1000 with the unit head.
CHECKPOINT_NAME = "text_mask_whole_lu27_step2000.pt"
CHECKPOINT_SHA256 = "c2004012a0d7db278fbd54d2fec18d5f94c94d233b0ee4fb4410eac1e51a9ca5"
WEIGHTS_SHA256 = "1a0cfc0591aeffca73ac43ad8e806c7d883f2c2218a723bb811040775e37d9f2"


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

    def test_weights_file_matches_its_provenance_and_the_two_heads(self):
        weights = self.provenance["weights"]
        payload = (ASSETS_ROOT / weights["path"]).read_bytes()
        self.assertEqual(len(payload), weights["bytes"])
        self.assertEqual(hashlib.sha256(payload).hexdigest(), weights["sha256"])
        self.assertEqual(weights["sha256"], WEIGHTS_SHA256)
        # Per head: first layer 48 x 60 inputs (59 used) in rows of four, its 48 biases, the
        # second layer 24 x 48, its 24 biases, the last layer's 24 weights, and its bias.
        rows_per_head = 48 * 15 + 48 // 4 + 24 * (48 // 4) + 24 // 4 + 24 // 4 + 1
        self.assertEqual(len(payload), 2 * rows_per_head * 4 * 4)
        # The host refuses any weights file but the one it pins; a new model must move the pin
        # with the file, or the stream runs with nothing protected.
        host = (REPO_ROOT / "src" / "host_sbs_text_protection.h").read_text(encoding="utf-8")
        self.assertIn(f'weights_path = "{weights["path"]}"', host)
        self.assertIn(f'weights_sha256 = "{weights["sha256"]}"', host)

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
        self.assertEqual(source["url"], "local-training://mask-own-20261129/claude-lu27/step-2000")
        # The export's switches: the five of the network, the least logo size the owner chose (12-02) and the unit head.
        self.assertEqual(
            source["model_switches"],
            "MASK_GH=544 MASK_AXES=1 MASK_LOGO_SEP=1 MASK_BRANCH=1 MASK_LOGO_ZONE=.28 MASK_LOGO_OPEN=7 MASK_UNITS=1",
        )
        # export.py exports the packaged checkpoint by default.
        text_mask_paths = (REPO_ROOT / "tools" / "text_mask" / "paths.py").read_text(encoding="utf-8")
        self.assertIn(f"CHECKPOINT = HERE / 'weights' / '{CHECKPOINT_NAME}'", text_mask_paths)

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
        self.assertEqual(
            [dimension.dim_value for dimension in model_input.type.tensor_type.shape.dim],
            self.contract["input_tensor"]["shape"],
        )
        output_dimensions = [
            dimension.dim_value for dimension in model_output.type.tensor_type.shape.dim
        ]
        # The converter leaves the output's plane count unstated in the graph; the engine fixes
        # it, and the host checks the engine's output size against the contract.
        self.assertEqual(output_dimensions[0], 1)
        self.assertEqual(output_dimensions[2:], self.contract["output_tensor"]["shape"][2:])
        # The whole picture, stretched to 960x544 (tools/text_mask/README.md, "Whole-picture model").
        self.assertEqual(self.contract["input_tensor"]["shape"], [1, 3, 544, 960])
        self.assertEqual(self.contract["output_tensor"]["shape"], [1, 19, 544, 960])
        self.assertIn("fixed960x544", self.contract["engine_recipe"])
        self.assertEqual(
            self.provenance["conversion"]["calibration_profile"],
            "apollo-text-mask-whole-960x544-v1",
        )
        self.assertEqual(self.provenance["graph"]["input"]["shape"], [1, 3, 544, 960])
        self.assertEqual(self.provenance["graph"]["output"]["shape"], [1, 19, 544, 960])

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
