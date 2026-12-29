import copy
import re
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

import depth_coordinate_v2_contract as coordinate
import harness_contract as harness
import harness_test_support as harness_run
import run_adaptive_replay
import whole_clip_raw_contract

REPO = Path(__file__).resolve().parents[2]
IDENTITY = {
    "producer_source_closure_sha256": coordinate.SHADER_IMPLEMENTATION.source_closure_sha256,
    "renderer_source_closure_sha256": harness_run.contract_document(8, 6)["parallax_v2_live"][
        "renderer_source_closure_sha256"],
    "contract_schema": coordinate.CONTRACT_SCHEMA,
}


def run_meta(**changes):
    """What the results of a default run name themselves."""
    return {
        "model": coordinate.MODEL_CALIBRATIONS[0].depth_model,
        "depth_step": "current-once",
        "depth_reuse_interval": 1,
        "depth_setting": {"in_front": 5.0, "behind": 0.0, "window_multiplier": 1.0},
        "parallax_v2_live": IDENTITY,
        **changes,
    }


class HarnessSourceTests(unittest.TestCase):
    """The numbers that this side writes down a second time are the host's."""

    def test_schema_numbers(self):
        source = (REPO / "src" / "sbs_bench_harness.cpp").read_text(encoding="utf-8")
        for name, expected in (
                ("evaluation_contract_schema", whole_clip_raw_contract.HARNESS_CONTRACT_SCHEMA),
                ("adaptive_replay_contract_schema", run_adaptive_replay.CONDITIONAL_HARNESS_SCHEMA),
                ("adaptive_control_contract_schema", run_adaptive_replay.CONTROL_HARNESS_SCHEMA)):
            with self.subTest(name=name):
                self.assertEqual(re.findall(rf"constexpr unsigned {name} = (\d+)u;", source), [str(expected)])

    def test_setting(self):
        source = (REPO / "src" / "stereo_depth.h").read_text(encoding="utf-8")
        for name, expected in (
                ("front_initial", harness.DEPTH_FRONT_DEFAULT),
                ("behind_initial", harness.DEPTH_BEHIND_DEFAULT),
                ("total_maximum", coordinate.FIELD_LIMITS.setting_total_maximum),
                ("behind_maximum", coordinate.FIELD_LIMITS.setting_behind_maximum)):
            with self.subTest(name=name):
                written = re.findall(rf"inline constexpr double {name} = ([0-9.]+);", source)
                self.assertEqual(len(written), 1)
                self.assertAlmostEqual(float(written[0]), expected, places=6)


class DepthSettingTests(unittest.TestCase):
    def test_the_harness_converts_with_the_default_until_an_option_names_another(self):
        for arguments, in_front, behind in (
                ([], 5.0, 0.0),
                (["--depth-front", "3"], 3.0, 0.0),
                (["--depth-behind", "1.5"], 5.0, 1.5),
                (["--limit", "4", "--depth-behind", "3.1", "--depth-front", "8.9"], 8.9, 3.1),
                (["--depth-front", "2", "--depth-front", "12"], 12.0, 0.0),
                (["--depth-front", "0"], 0.0, 0.0)):
            with self.subTest(arguments=arguments):
                self.assertEqual(harness.requested_depth_setting(arguments), {
                    "in_front": float(np.float32(in_front)), "behind": float(np.float32(behind)),
                    "window_multiplier": 1.0})

    def test_an_option_without_a_number_is_refused(self):
        for arguments in (["--depth-front"], ["--depth-behind", "--depth-front", "3"], ["--depth-front", ""]):
            with self.subTest(arguments=arguments), self.assertRaisesRegex(ValueError, "needs a number"):
                harness.requested_depth_setting(arguments)

    def test_the_setting_stays_inside_the_hosts_range(self):
        for front, behind in (("12.1", "0"), ("0", "3.2"), ("9", "3.1"), ("-0.1", "0"), ("1", "-0.1"),
                              ("nan", "0"), ("1", "nan"), ("inf", "0")):
            with self.subTest(front=front, behind=behind), self.assertRaisesRegex(
                    ValueError, r"behind 0 to 3\.1, both together 0 to 12\.0"):
                harness.requested_depth_setting(["--depth-front", front, "--depth-behind", behind])


class EvaluationContractTests(unittest.TestCase):
    def test_a_run_that_did_what_was_asked_is_accepted(self):
        harness.validate_evaluation_contract(harness_run.contract_document(8, 6), run_meta())
        harness.validate_evaluation_contract(
            harness_run.contract_document(8, 6, content=(1, 2, 7, 5), setting=(3.3, 1.1, 1.0)),
            run_meta(depth_setting=harness.requested_depth_setting(
                ["--depth-front", "3.3", "--depth-behind", "1.1"])))

    def test_the_shaders_of_this_source_tree_are_the_ones_of_its_build(self):
        self.assertEqual(harness.live_shader_identity(), IDENTITY)

    def test_every_other_run_is_refused(self):
        meta = run_meta()
        written = harness_run.contract_document(8, 6)
        for change in (
                {"schema": 22}, {"model": "another"}, {"depth_step": "gpu-device-conditional"},
                {"depth_reuse_interval": 2},
                {"depth_setting": {"in_front": 3.0, "behind": 0.0, "window_multiplier": 1.0}},
                {"depth_setting": {"in_front": 5.0, "behind": 0.0, "window_multiplier": 1.2}},
                {"parallax_v2_live": {**IDENTITY, "producer_source_closure_sha256": "0" * 64}},
                {"parallax_v2_live": {**IDENTITY, "renderer_source_closure_sha256": "0" * 64}},
                {"warp_mask": {**written["warp_mask"], "green": "nothing"}},
                {"warp_mapping": {**written["warp_mapping"], "channels": 1}}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "harness contract mismatch") as caught:
                harness.validate_evaluation_contract({**written, **change}, meta)
            self.assertIn(next(iter(change)), str(caught.exception))
        for key in ("schema", *harness.RUN_IDENTITY_KEYS, "warp_mask", "warp_mapping"):
            contract = {name: value for name, value in written.items() if name != key}
            with self.subTest(missing=key), self.assertRaisesRegex(ValueError, "harness contract mismatch"):
                harness.validate_evaluation_contract(contract, meta)
        with self.assertRaisesRegex(ValueError, "must be an object"):
            harness.validate_evaluation_contract([written], meta)

    def test_the_results_have_to_name_what_the_run_was_made_with(self):
        for key in harness.RUN_IDENTITY_KEYS:
            meta = {name: value for name, value in run_meta().items() if name != key}
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, f"do not name the run's {key}"):
                harness.validate_evaluation_contract(harness_run.contract_document(8, 6), meta)

    def test_a_network_that_ran_in_pieces_gives_no_time_to_compare(self):
        for captured in (False, None, 1, "true"):
            with self.subTest(captured=captured), self.assertRaisesRegex(ValueError, "one captured CUDA graph"):
                harness.validate_evaluation_contract(
                    harness_run.contract_document(8, 6, cuda_graph_captured=captured), run_meta())

    def test_the_fields_have_the_size_of_the_networks_depth(self):
        contract = harness_run.contract_document(8, 6)
        for change in ({"raw_width": 10}, {"raw_height": 8}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "size of the network's depth"):
                harness.depth_field_layout(
                    {**contract, "raw_model_provenance": {**contract["raw_model_provenance"], **change}})
        with self.assertRaisesRegex(ValueError, "size of the network's depth"):
            harness.depth_field_layout({**contract, "raw_model_provenance": None})

    def test_other_fields_are_refused_and_their_sentences_are_free(self):
        contract = harness_run.contract_document(10, 9, content=(1, 2, 8, 9))
        self.assertEqual(harness.depth_field_layout(contract), (10, 9, (1, 2, 8, 9)))
        reworded = copy.deepcopy(contract)
        for name in ("base_parallax", "eye_shifts", "shown_rows"):
            reworded["depth_fields"][name]["meaning"] = "said in other words"
        self.assertEqual(harness.depth_field_layout(reworded), (10, 9, (1, 2, 8, 9)))

        fields = contract["depth_fields"]
        for name, change in (
                ("contract_schema", {"contract_schema": 4}),
                ("reuse_policy", {"reuse_policy": "another"}),
                ("eye_shifts", {"eye_shifts": {**fields["eye_shifts"], "size": [10, 9]}}),
                ("shown_rows", {"shown_rows": {**fields["shown_rows"], "size": [3, 3]}}),
                ("v2_state", {"v2_state": {**fields["v2_state"], "state_dump_schema": 20}}),
                ("one_more", {"one_more": {}})):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, f"other depth fields: {name}$"):
                harness.depth_field_layout({**contract, "depth_fields": {**fields, **change}})
        without = {key: value for key, value in fields.items() if key != "shown_rows"}
        with self.assertRaisesRegex(ValueError, "other depth fields: shown_rows$"):
            harness.depth_field_layout({**contract, "depth_fields": without})


class WarpMapShapeTests(unittest.TestCase):
    SOURCE, EYE = (64, 32), (32, 16)

    def check(self, shape, source=(SOURCE,), sbs=((64, 16),), masks=((64, 16),)):
        harness.validate_warp_map_shape(shape, source, sbs, masks)

    def test_a_map_of_the_pictures_is_accepted(self):
        self.check(harness_run.warp_map_shape(self.SOURCE, self.EYE))
        # The picture is higher than the eye allows, and the eye is filled over its height alone.
        self.check(harness_run.warp_map_shape((64, 64), self.EYE, (0.5, 1.0)), source=((64, 64),))
        # It is lower than that, and the eye is filled over its width alone.
        self.check(harness_run.warp_map_shape((64, 16), self.EYE, (1.0, 0.5)), source=((64, 16),))
        # A float32 number of the harness, as its JSON names it.
        self.check(harness_run.warp_map_shape((66, 64), self.EYE, (float(np.float32(66 / 64 / 2)), 1.0)),
                   source=((66, 64),))

    def test_another_map_is_refused(self):
        written = harness_run.warp_map_shape(self.SOURCE, self.EYE)
        for key, value in (("schema", 1), ("channels", 1), ("channel_names", ["source_y", "source_x"]),
                           ("dtype", "float16-le"), ("layout", "column-major"), ("range", "-1 to 1"),
                           ("live_sample", "source"), ("validity", {})):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, f"another map: {key}$"):
                self.check({**written, key: value})
        with self.assertRaisesRegex(ValueError, "another map: one_more$"):
            self.check({**written, "one_more": 1})
        with self.assertRaisesRegex(ValueError, "another map: format$"):
            self.check({key: value for key, value in written.items() if key != "format"})
        with self.assertRaisesRegex(ValueError, "must be an object"):
            self.check([written])

    def test_sizes_are_those_of_the_decoded_pictures(self):
        written = harness_run.warp_map_shape(self.SOURCE, self.EYE)
        for change in ({"width": 0}, {"eye_width": -1}, {"height": 16.0}, {"source_width": True}, {"width": None}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "invalid size"):
                self.check({**written, **change})
        for change in ({"width": 66}, {"eye_height": 15}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "two eyes side by side"):
                self.check({**written, **change})
        with self.assertRaisesRegex(ValueError, "of a source of 64x32"):
            self.check(written, source=((62, 32),))
        with self.assertRaisesRegex(ValueError, "of a source of 64x32"):
            self.check(written, source=(self.SOURCE, (62, 32)))
        with self.assertRaisesRegex(ValueError, "of an output of 64x16"):
            self.check(written, sbs=((64, 18),))
        with self.assertRaisesRegex(ValueError, "of an output of 64x16"):
            self.check(written, masks=((62, 16),))

    def test_the_picture_keeps_its_shape(self):
        for fit in ((0.9, 1.0), (1.0, 0.9), (0.9999, 1.0), (1.0, float("nan")), (True, 1.0), ("1", 1.0), (None, 1.0)):
            with self.subTest(fit=fit), self.assertRaisesRegex(ValueError, "has content_scale_"):
                self.check(harness_run.warp_map_shape(self.SOURCE, self.EYE, fit))


class FrameFileTests(unittest.TestCase):
    def test_every_picture_has_one_file_of_each_kind(self):
        with tempfile.TemporaryDirectory() as directory:
            for name in ("sbs_00001.png", "sbs_00003.png", "raw_00001.f32", "raw_00003.f32", "raw_note.txt"):
                (Path(directory) / name).write_bytes(b"")
            kinds = {"sbs_": ".png", "raw_": ".f32"}
            found = harness.frame_files(directory, kinds, {1, 3})
            self.assertEqual(
                {prefix: {frame: Path(path).name for frame, path in files.items()}
                 for prefix, files in found.items()},
                {"sbs_": {1: "sbs_00001.png", 3: "sbs_00003.png"},
                 "raw_": {1: "raw_00001.f32", 3: "raw_00003.f32"}})
            with self.assertRaisesRegex(ValueError, r"sbs_\*\.png.* missing=\[2\], extra=\[\]"):
                harness.frame_files(directory, kinds, {1, 2, 3})
            (Path(directory) / "raw_00003.f32").rename(Path(directory) / "raw_00004.f32")
            with self.assertRaisesRegex(ValueError, r"raw_\*\.f32.* missing=\[3\], extra=\[4\]"):
                harness.frame_files(directory, kinds, {1, 3})


class DrawnFrameTests(unittest.TestCase):
    SIZE, CONTENT = (16, 12), (2, 1, 14, 11)
    SHAPE = harness_run.warp_map_shape((60, 50), (48, 40))

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name)
        width, height = self.SIZE
        self.scene = np.zeros((height, width), "<f4")
        self.scene[:, 7:] = 0.01
        self.write()

    def write(self, name="00001", **changes):
        harness_run.write_drawn_frame(
            self.folder, name, *self.SIZE, scene=self.scene, content=self.CONTENT, shape=self.SHAPE, **changes)

    def check(self, *, setting=harness_run.SETTING, clock=harness_run.TIME, more=None):
        contract = harness_run.contract_document(*self.SIZE, content=self.CONTENT, setting=setting)
        observations = {1: clock, **(more or {})}
        kinds = {**harness.DRAWN_FIELD_FILES, "warp_map_": ".f32", "warp_mask_": ".png"}
        harness.check_drawn_frames(
            harness.frame_files(self.folder, kinds, observations), contract, self.SHAPE, observations)

    def test_a_sound_run_is_accepted(self):
        self.check()
        self.write("00004", clock=harness_run.TIME + 41_667)
        self.check(more={4: harness_run.TIME + 41_667})

    def test_the_first_bad_picture_is_named(self):
        for name in ("00004", "00002", "00003"):
            self.write(name, clock=harness_run.TIME + 1)
        with self.assertRaisesRegex(ValueError, "^frame 2: the depth is of the picture at 1000002 us"):
            self.check(more=dict.fromkeys((4, 3, 2), harness_run.TIME))

    def test_a_map_that_does_not_follow_from_the_fields_is_refused(self):
        path = self.folder / "warp_map_00001.f32"
        places = np.fromfile(path, "<f4")
        for index, pixels in ((2 * 700, 0.05), (2 * 700 + 1, -0.05)):
            moved = places.copy()
            moved[index] += pixels / (60, 50)[index % 2]
            moved.tofile(path)
            with self.subTest(index=index), self.assertRaisesRegex(
                    ValueError, "frame 1: warp_map.f32 does not follow from the fields"):
                self.check()
        places[:-2].tofile(path)
        with self.assertRaisesRegex(ValueError, "frame 1: warp_map.f32 does not have two numbers"):
            self.check()
        places.tofile(path)
        Image.new("RGB", (96, 41)).save(self.folder / "warp_mask_00001.png")
        with self.assertRaisesRegex(ValueError, "frame 1: warp_mask.png does not have the size of the map"):
            self.check()

    def test_the_depth_is_of_the_asked_setting_and_picture(self):
        with self.assertRaisesRegex(ValueError, "frame 1: the depth was made with the setting"):
            self.check(setting=(4.0, 0.0, 1.0))
        with self.assertRaisesRegex(ValueError, "frame 1: the depth is of the picture at 1000001 us, "
                                                "not of the one at 1041668 us"):
            self.check(clock=harness_run.TIME + 41_667)
        self.write(clock=harness_run.TIME + 41_667, setting=(4.0, 1.0, 1.0))
        self.check(setting=(4.0, 1.0, 1.0), clock=harness_run.TIME + 41_667)

    def test_a_field_that_no_draw_may_use_is_refused(self):
        path = self.folder / "eye_shifts_00001.f32"
        written = np.fromfile(path, "<f4")
        written[:-1].tofile(path)
        with self.assertRaisesRegex(ValueError, "frame 1: eye_shifts_00001.f32 has not the size of its field"):
            self.check()
        far = written.copy()
        far[:] = 2.0 * coordinate.FIELD_LIMITS.shift_limit
        far.tofile(path)
        with self.assertRaisesRegex(ValueError, "^frame 1: "):
            self.check()

    def test_a_state_that_no_draw_may_use_is_refused(self):
        path = self.folder / "v2_state_00001.json"
        state = harness_run.state_document()
        state["named_values"]["authorised"] = 0
        harness_run.write_json(path, state)
        with self.assertRaisesRegex(ValueError, "^frame 1: "):
            self.check()
        path.write_text("{", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "^frame 1: "):
            self.check()


if __name__ == "__main__":
    unittest.main()
