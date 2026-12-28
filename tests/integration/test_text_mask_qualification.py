"""Regression tests for file-fed qualification evidence, independent of the GPU."""

import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

from check_text_mask_qualification import check


class QualificationTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.frames = [self.frame(1, "00005"), self.frame(2, "00007")]

    def frame(self, ordinal, frame_id):
        directory = self.root / "text-mask" / f"frame_{frame_id}"
        directory.mkdir(parents=True)

        def plane(name, fmt, values):
            path = directory / name
            data = struct.pack("<3I", *values)
            path.write_bytes(data)
            return dict(file=path.relative_to(self.root).as_posix(), size=[3, 1],
                        source_rect=[0, 0, 3, 1], format=fmt, byte_count=len(data),
                        sha256=hashlib.sha256(data).hexdigest())

        return dict(source_file_id=frame_id, observation_ordinal=ordinal,
                    completed_frame_id=ordinal, source_file=f"frame_{frame_id}.PNG",
                    source_size=[3, 1],
                    selected_mask=plane("selected.u32", "r32_uint_little_endian_0_1_or_2", (0, 1, 2)),
                    alpha8=plane("alpha8.u32", "r32_uint_little_endian_alpha8", (37, 38, 255)))

    def verify(self):
        manifest = dict(schema=12, status="COMPLETE", frame_count=len(self.frames),
                        frames=self.frames, model=dict(cutoff_alpha8=38))
        (self.root / "text_mask_qualification.json").write_text(json.dumps(manifest))
        return check(self.root)

    def test_identical_pixels_are_valid_for_distinct_source_ids(self):
        self.assertEqual(self.verify().tolist(), [2, 2, 2])

    def test_same_plane_cannot_count_twice_with_new_ordinal(self):
        self.frames[1] = dict(self.frames[0], observation_ordinal=2, completed_frame_id=2)
        with self.assertRaisesRegex(ValueError, "duplicate frame ID"):
            self.verify()

    def test_rejects_gaps_or_reordered_evidence(self):
        for key in ("observation_ordinal", "completed_frame_id"):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "sequence"):
                self.frames[1][key] = 3
                self.verify()
            self.frames[1][key] = 2

    def test_rejects_mixed_input(self):
        self.frames[0]["source_file"] = "first.jpg"
        with self.assertRaisesRegex(ValueError, "PNG"):
            self.verify()

    def test_rejects_wrong_binding_even_with_correct_file_hash(self):
        for binding in ("selected_mask", "alpha8"):
            for key, bad in (("format", "other"), ("source_rect", [1, 0, 4, 1])):
                plane = self.frames[0][binding]
                original = plane[key]
                with self.subTest(binding=binding, key=key), self.assertRaisesRegex(ValueError, "format or source"):
                    plane[key] = bad
                    self.verify()
                plane[key] = original


if __name__ == "__main__":
    unittest.main()
