"""Actual-map readbacks must never inherit the Base map diagnostic's authority."""

import copy
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

import numpy as np

try:
    from . import generate_depth_coordinate_v2_contract as generator
    from . import shared_ui_pin_dump as pin
except ImportError:
    import generate_depth_coordinate_v2_contract as generator
    import shared_ui_pin_dump as pin


class SharedUiPinDumpTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        # The current producer's draw: the completed kind at its registered closure, schema-2
        # attribution and evidence, and the band once per eye.
        self.closure = pin._expected_closure(pin.COMPLETED_KIND)
        self.manifest = {
            "matched_frame_id": 42, "matched_observation_timestamp_us": 100001,
            "renderer": {"mapping_artifacts_match_selected_renderer": False,
                "actual_draw_renderer": {"schema": 2, "kind": pin.COMPLETED_KIND,
                    "source_closure_sha256": self.closure,
                    "mapping_role": pin.SHARED_ROLE, "evidence_artifact": pin.EVIDENCE}},
            "dimensions": {"source": {"width": 8, "height": 4},
                "packed_sbs": {"width": 16, "height": 4}}, "artifacts": {},
        }
        self.evidence = {"schema": 2, "captured": True, "conversion_frame": 999, "model_frame": 42,
            "observation_us": 100001, "program": pin.COMPLETED_KIND,
            "pixel_shader_closure": self.closure,
            "binding_roles": {"t3": "actual_draw_M.u32"},
            "shared_pin": {"selected": True, "source_closure_sha256": self.closure,
                "source_shape": [8, 4, 1, 2], "map_artifact": pin.ARTIFACTS[4],
                "boundary_artifact": pin.ARTIFACTS[5],
                "map_layout": "packed-output row-major float32-le RGBA: sourceU,sourceV,pinnedRow,contentValid",
                "boundary_layout": "packed-output row-major float32-le RGBA: finiteSourceBoundary,0,0,1"},
            "artifacts": {}}
        # Two band rows of eight pixels, as the left eye is drawn and then as the right eye is.
        weights = np.zeros((pin.EYE_COPIES, 2, 8), dtype="<f4")
        weights[0, 0, 3] = 1
        field = np.zeros_like(weights)
        rows = np.array([1, 0, 1], dtype="<u4")
        mapping = np.zeros((4, 16, 4), dtype="<f4")
        mapping[..., 0] = (np.arange(16) % 8 + 0.5) / 8
        mapping[..., 1] = (np.arange(4)[:, None] + 0.5) / 4
        mapping[..., 3] = 1
        mapping[1, :, 2] = 1
        boundary = np.zeros_like(mapping)
        boundary[..., 3] = 1
        for name, value, shape in zip(pin.ARTIFACTS,
                (weights.tobytes(), field.tobytes(), rows.tobytes(), struct.pack("<4I", 8, 4, 1, 2),
                 mapping.tobytes(), boundary.tobytes()),
                ((8, 4, 41), (8, 4, 41), (1, 3, 42), None, (16, 4, 2), (16, 4, 2))):
            self.save(name, value, shape)
        self.seal()

    def save(self, name, payload, shape=None):
        (self.root / name).write_bytes(payload)
        descriptor = {"available": True, "sha256": hashlib.sha256(payload).hexdigest(),
                      "byte_count": len(payload)}
        if shape is not None:
            w, h, fmt = shape
            descriptor["texture"] = {"width": w, "height": h, "format_value": fmt}
        self.manifest["artifacts"][name] = descriptor
        self.evidence["artifacts"][name] = copy.deepcopy(descriptor)

    def seal(self, payload=None):
        if payload is None:
            payload = json.dumps(self.evidence).encode()
        (self.root / pin.EVIDENCE).write_bytes(payload)
        self.manifest["artifacts"][pin.EVIDENCE] = {
            "available": True, "sha256": hashlib.sha256(payload).hexdigest()}

    def test_exact_readbacks_and_actual_map_selection(self):
        summary = pin.verify(self.root, self.manifest)
        self.assertTrue(summary["actual_map_verified"])
        self.assertEqual(summary["kind"], pin.COMPLETED_KIND)
        self.assertEqual(summary["evidence_schema"], 2)
        self.assertEqual(summary["eye_copies"], 2)
        self.assertEqual(summary["authorized_native_pixels"], 1)
        self.assertEqual(summary["pinned_native_rows"], 1)
        self.assertTrue(summary["pin_authorized"])
        self.assertFalse(summary["legacy_map_has_render_authority"])
        self.assertEqual(pin.load_actual_map(self.root, self.manifest).shape, (4, 16))

    def test_draw_has_no_prepare_of_its_own_and_no_receipt(self):
        summary = pin.verify(self.root, self.manifest)
        self.assertNotIn("model_prepare_source_closure_sha256", summary)
        self.assertNotIn("verified_text_matte_kind", summary)
        self.assertNotIn("t7", self.evidence["binding_roles"])
        # Evidence that names a prepare stage of its own is not the current producer's.
        self.evidence["shared_pin"]["model_prepare_source_closure_sha256"] = "0" * 64
        self.seal()
        with self.assertRaisesRegex(ValueError, "model prepare has an unknown source or route"):
            pin.verify(self.root, self.manifest)

    def test_the_band_is_held_once_per_eye(self):
        # One copy of the band is not this producer's layout.
        for name in pin.ARTIFACTS[:2]:
            band = (self.root / name).read_bytes()[:2 * 8 * 4]
            self.save(name, band, (8, 2, 41))
        self.seal()
        with self.assertRaisesRegex(ValueError, "exact texture layout"):
            pin.verify(self.root, self.manifest)

    def test_only_the_completed_kind_at_its_registered_closure_is_shared(self):
        attribution = self.manifest["renderer"]["actual_draw_renderer"]
        for change in ({"kind": "shared-ui-pin-v1"}, {"kind": "legacy-analytic-v1"},
                       {"source_closure_sha256": "a" * 64}, {"mapping_role": pin.BASE_ROLE}):
            with self.subTest(change=change):
                previous = dict(attribution)
                attribution.update(change)
                with self.assertRaisesRegex(ValueError, "unknown source or map"):
                    pin.verify(self.root, self.manifest)
                attribution.clear()
                attribution.update(previous)

    def test_draw_evidence_names_its_attributed_route(self):
        for program in ("shared-ui-pin-v1", pin.BASE_KIND, None):
            with self.subTest(program=program):
                self.evidence["program"] = program
                self.seal()
                with self.assertRaisesRegex(ValueError, "attributed shared pin route"):
                    pin.verify(self.root, self.manifest)

    def test_ordinary_base_draw_has_no_shared_map(self):
        value = self.manifest["renderer"]["actual_draw_renderer"]
        value.update(kind=pin.BASE_KIND, source_closure_sha256="", mapping_role=pin.BASE_ROLE)
        summary = pin.verify(self.root, self.manifest)
        self.assertEqual(summary["kind"], pin.BASE_KIND)
        self.assertFalse(summary["shared_pin_selected"])
        self.assertFalse(summary["actual_map_verified"])
        value["source_closure_sha256"] = self.closure
        with self.assertRaisesRegex(ValueError, "unknown source or map"):
            pin.verify(self.root, self.manifest)

    def test_renderer_attribution_and_evidence_are_versioned(self):
        missing = copy.deepcopy(self.manifest)
        del missing["renderer"]["actual_draw_renderer"]
        with self.assertRaisesRegex(ValueError, "requires versioned"):
            pin.verify(self.root, missing)
        for attribution in (
                {"kind": pin.COMPLETED_KIND, "source_closure_sha256": self.closure,
                 "legacy_mapping_role": pin.SHARED_ROLE, "evidence_artifact": pin.EVIDENCE},
                {**self.manifest["renderer"]["actual_draw_renderer"], "schema": 1},
                {**self.manifest["renderer"]["actual_draw_renderer"], "schema": True}):
            with self.subTest(attribution=attribution):
                unversioned = copy.deepcopy(self.manifest)
                unversioned["renderer"]["actual_draw_renderer"] = attribution
                with self.assertRaisesRegex(ValueError, "unknown schema"):
                    pin.verify(self.root, unversioned)
        for schema in (None, True, 1, 3):
            with self.subTest(schema=schema):
                self.evidence["schema"] = schema
                self.seal()
                with self.assertRaisesRegex(ValueError, "evidence schema"):
                    pin.verify(self.root, self.manifest)
        del self.evidence["schema"]
        self.seal()
        with self.assertRaisesRegex(ValueError, "evidence schema"):
            pin.verify(self.root, self.manifest)

    def test_current_evidence_rejects_retired_t8_role_and_artifact(self):
        self.evidence["binding_roles"]["t8"] = "actual_original_legacy_M.u32"
        self.seal()
        with self.assertRaisesRegex(ValueError, "retired legacy t8"):
            pin.verify(self.root, self.manifest)
        self.evidence["binding_roles"].pop("t8")
        for container in (self.evidence["artifacts"], self.manifest["artifacts"]):
            container["actual_original_legacy_M.u32"] = {"available": False}
            self.seal()
            with self.assertRaisesRegex(ValueError, "retired legacy t8"):
                pin.verify(self.root, self.manifest)
            container.pop("actual_original_legacy_M.u32")

    def test_shared_renderer_cannot_claim_legacy_map(self):
        self.manifest["renderer"]["mapping_artifacts_match_selected_renderer"] = True
        with self.assertRaisesRegex(ValueError, "legacy analytic map"):
            pin.verify(self.root, self.manifest)

    def test_source_clock_and_closure_are_independent_joins(self):
        for key, value in (("model_frame", 41), ("observation_us", 100000),
                           ("pixel_shader_closure", "b" * 64)):
            with self.subTest(key=key):
                previous = self.evidence[key]
                self.evidence[key] = value
                self.seal()
                with self.assertRaisesRegex(ValueError, "exact draw and source"):
                    pin.verify(self.root, self.manifest)
                self.evidence[key] = previous

    def test_payload_hash_and_row_flags_reject_mutations(self):
        name = pin.ARTIFACTS[2]
        (self.root / name).write_bytes(struct.pack("<3I", 0, 0, 1))
        with self.assertRaisesRegex(ValueError, "content hash mismatch"):
            pin.verify(self.root, self.manifest)
        self.save(name, struct.pack("<3I", 0, 0, 1), (1, 3, 42))
        self.seal()
        with self.assertRaisesRegex(ValueError, "weights/rows/header"):
            pin.verify(self.root, self.manifest)

    def test_boundary_must_come_from_same_map(self):
        name = pin.ARTIFACTS[5]
        values = np.frombuffer((self.root / name).read_bytes(), dtype="<f4").copy()
        values[0] = 1
        self.save(name, values.tobytes(), (16, 4, 2))
        self.seal()
        with self.assertRaisesRegex(ValueError, "finite-source boundary disagree"):
            pin.verify(self.root, self.manifest)

    def test_evidence_requires_one_unambiguous_json_object(self):
        duplicate = b'{"captured":false,' + json.dumps(self.evidence).encode()[1:]
        for payload in (b"[]", b"null", duplicate):
            with self.subTest(payload=payload[:30]):
                self.seal(payload)
                with self.assertRaisesRegex(ValueError, "object|duplicate"):
                    pin.verify(self.root, self.manifest)

    def test_source_identity_and_shape_reject_boolean_aliases(self):
        for field, manifest_field in (("model_frame", "matched_frame_id"),
                                      ("observation_us", "matched_observation_timestamp_us")):
            with self.subTest(field=field):
                manifest = copy.deepcopy(self.manifest)
                manifest[manifest_field] = 1
                previous = self.evidence[field]
                self.evidence[field] = True
                self.seal()
                manifest["artifacts"][pin.EVIDENCE] = self.manifest["artifacts"][pin.EVIDENCE]
                try:
                    with self.assertRaisesRegex(ValueError, "exact draw and source"):
                        pin.verify(self.root, manifest)
                finally:
                    self.evidence[field] = previous
        self.evidence["shared_pin"]["source_shape"][2] = True
        self.seal()
        with self.assertRaisesRegex(ValueError, "source shape"):
            pin.verify(self.root, self.manifest)

    def test_invalid_content_map_uses_canonical_sentinel(self):
        name = pin.ARTIFACTS[4]
        values = np.frombuffer((self.root / name).read_bytes(), dtype="<f4").copy()
        values[:4] = (0, 0, 1, 0)
        self.save(name, values.tobytes(), (16, 4, 2))
        self.seal()
        with self.assertRaisesRegex(ValueError, "invalid content"):
            pin.verify(self.root, self.manifest)

    def test_malformed_descriptors_report_validation_errors(self):
        previous = self.manifest["artifacts"][pin.EVIDENCE]
        self.manifest["artifacts"][pin.EVIDENCE] = []
        with self.assertRaisesRegex(ValueError, "descriptor must be an object"):
            pin.verify(self.root, self.manifest)
        self.manifest["artifacts"][pin.EVIDENCE] = previous
        name = pin.ARTIFACTS[4]
        self.manifest["artifacts"][name]["texture"] = None
        self.evidence["artifacts"][name]["texture"] = None
        self.seal()
        with self.assertRaisesRegex(ValueError, "exact texture layout"):
            pin.verify(self.root, self.manifest)

    def test_evidence_artifact_map_must_be_an_object(self):
        for artifacts in (None, []):
            with self.subTest(artifacts=artifacts):
                self.evidence["artifacts"] = artifacts
                self.seal()
                with self.assertRaisesRegex(ValueError, "artifacts must be an object"):
                    pin.verify(self.root, self.manifest)

    def test_optional_readback_failure_never_substitutes_legacy_map(self):
        name = pin.ARTIFACTS[4]
        self.manifest["artifacts"][name] = {"available": False}
        self.evidence["artifacts"][name] = {"available": False}
        self.seal()
        summary = pin.verify(self.root, self.manifest)
        self.assertFalse(summary["actual_map_verified"])
        with self.assertRaisesRegex(ValueError, "no complete authenticated"):
            pin.load_actual_map(self.root, self.manifest)

    def test_optional_binding_observation_failure_has_no_map_authority(self):
        self.evidence["captured"] = False
        self.evidence["shared_pin"] = {}
        self.seal()
        summary = pin.verify(self.root, self.manifest)
        self.assertFalse(summary["actual_map_verified"])


class SharedUiPinDumpOwnerTests(unittest.TestCase):
    def test_completed_route_closure_is_its_registry_group_source_closure(self):
        shader_generator = generator.shader_manifest_generator
        expected = shader_generator.computed_group_pins(
            generator.SHADER_MANIFEST, names=("shared_ui_warp_completed",)
        )["shared_ui_warp_completed"]
        self.assertEqual(pin._expected_closure(pin.COMPLETED_KIND), expected)


if __name__ == "__main__":
    unittest.main()
