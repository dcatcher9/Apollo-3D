import hashlib
import io
import json
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import harness_test_support as support
import run_adaptive_replay as replay


class AdaptiveReplayPreflightTests(unittest.TestCase):
    def test_probe_stops_after_requested_presentation_frames(self):
        self.subprocess.return_value.stdout = '{"streams":[{"time_base":"1/90000"}]}'

        def frames():
            yield "frame|pts=100|best_effort_timestamp=100|side_data|extra=1\n"
            yield "side_data|extra=1\n"
            yield "frame|pts=N/A|best_effort_timestamp=3103\n"
            yield "frame|pts=9109|best_effort_timestamp=9109\n"
            self.fail("probe consumed frames outside the requested prefix")

        with mock.patch.object(replay.subprocess, "Popen") as popen:
            process = popen.return_value.__enter__.return_value
            process.stdout = frames()
            process.poll.return_value = None
            self.assertEqual(replay.video_observation_timestamps(
                Path("long.mkv"), Path("ffprobe"), 3), [1, 33367, 100101])
            self.assertNotIn("-show_frames", self.subprocess.call_args.args[0])
            self.assertIn("-show_frames", popen.call_args.args[0])
            process.kill.assert_called_once()
            process.wait.assert_called_once()

    def test_probe_rejects_missing_nonmonotone_or_incomplete_timestamps(self):
        self.subprocess.return_value.stdout = '{"streams":[{"time_base":"1/90000"}]}'
        for records, status in ((["frame|pts=5", "frame|pts=4"], 0),
                                (["frame|pts=N/A"], 0), (["frame|pts=9"], 1)):
            with self.subTest(records=records), mock.patch.object(replay.subprocess, "Popen") as p:
                process = p.return_value.__enter__.return_value
                process.stdout = records
                process.wait.return_value = status
                with self.assertRaises(replay.EvidenceError):
                    replay.video_observation_timestamps(Path("bad.mkv"), Path("ffprobe"), 3)

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.build = self.root / "build"
        self.build.mkdir()
        self.exe = self.build / "sunshine.exe"
        self.exe.write_bytes(b"preflight-test-executable")
        self.conf = self.root / "mode3.conf"
        self.conf.write_text("sbs_3d_max_encode_width = 3840\n", encoding="utf-8")
        self.frames = self.root / "frames"
        self.frames.mkdir()
        self.timeline = self.root / "observation_timeline.sbsotl"
        replay.write_observation_timeline(self.timeline, [567890, 601223, 634556])
        self.model = "depth_anything_v2_fp16"
        self.environment = {"PATH": "production-runtime", "TEST_PREFLIGHT": "preserved"}
        self.subprocess = self.enterContext(mock.patch.object(replay.subprocess, "run"))
        self.env = self.enterContext(mock.patch.object(
            replay.run_eval, "production_subprocess_env", return_value=self.environment))
        self.engines = self.enterContext(mock.patch.object(
            replay.run_eval, "check_engines", return_value=[]))
        self.subprocess.return_value = mock.Mock(returncode=0, stdout="", stderr="")

    def run_preflight(self):
        replay.run_engine_preflight(
            self.exe, self.conf, self.build, self.frames, self.timeline, self.model)

    def test_uses_exact_one_timestamp_prefix_and_same_runtime_without_frame_copies(self):
        original_timeline = self.timeline.read_bytes()
        observed_paths = []

        def native(command, **kwargs):
            timeline = Path(command[command.index("--observation-timeline") + 1])
            out = Path(command[command.index("--out") + 1])
            observed_paths.append(timeline.parent)
            self.assertEqual(command, [
                str(self.exe), str(self.conf.resolve()), "--sbs-bench", "--frames",
                str(self.frames), "--out", str(out), "--limit", "1",
                "--observation-timeline", str(timeline),
            ])
            self.assertEqual(replay.read_observation_timeline(timeline), [567890])
            self.assertEqual(timeline.parent.parent, self.frames.parent)
            self.assertEqual(set(path.name for path in timeline.parent.iterdir()),
                             {"out", "observation_timeline.sbsotl"})
            self.assertEqual(kwargs, {
                "cwd": self.build, "capture_output": True, "text": True,
                "timeout": 900, "env": self.environment,
            })
            self.assertEqual(self.conf.read_text(encoding="utf-8"),
                             "sbs_3d_max_encode_width = 3840\n")
            self.engines.assert_not_called()
            return mock.Mock(returncode=0, stdout="ready", stderr="")

        self.subprocess.side_effect = native
        self.run_preflight()
        self.subprocess.assert_called_once()
        self.env.assert_called_once_with()
        self.engines.assert_called_once_with(str(self.build), self.model)
        self.assertEqual(self.timeline.read_bytes(), original_timeline)
        self.assertFalse(observed_paths[0].exists())

    def test_native_failure_does_not_authenticate_engines(self):
        self.subprocess.return_value = mock.Mock(
            returncode=7, stdout="native output\n", stderr="mode3 rejected context")
        with self.assertRaisesRegex(replay.EvidenceError, "exit 7.*") as caught:
            self.run_preflight()
        self.assertIn("mode3 rejected context", str(caught.exception))
        self.engines.assert_not_called()
        self.assertEqual(list(self.root.glob("sbs-engine-preflight-*")), [])

    def test_timeout_does_not_authenticate_engines(self):
        self.subprocess.side_effect = replay.subprocess.TimeoutExpired("native", 900)
        with self.assertRaisesRegex(replay.EvidenceError, "preflight timed out"):
            self.run_preflight()
        self.engines.assert_not_called()
        self.assertEqual(list(self.root.glob("sbs-engine-preflight-*")), [])

    def test_exact_engine_authentication_failure_is_not_waived(self):
        self.engines.return_value = ["wrong ONNX identity", "missing runtime manifest"]
        with self.assertRaisesRegex(replay.EvidenceError, "valid exact-engine manifest") as caught:
            self.run_preflight()
        self.assertIn("wrong ONNX identity; missing runtime manifest", str(caught.exception))
        self.engines.assert_called_once_with(str(self.build), self.model)

    def test_invalid_timeline_fails_before_native_submission(self):
        self.timeline.write_bytes(struct.pack(
            "<8sIIQQ", replay.OBSERVATION_TIMELINE_MAGIC,
            replay.OBSERVATION_TIMELINE_SCHEMA, replay.OBSERVATION_TIMELINE_HEADER_BYTES,
            1, 0))
        with self.assertRaisesRegex(replay.EvidenceError, "timestamps are zero"):
            self.run_preflight()
        self.subprocess.assert_not_called()
        self.env.assert_not_called()
        self.engines.assert_not_called()

    def test_main_passes_selected_timeline_to_local_preflight_before_measured_legs(self):
        for index in (1, 2):
            Image.new("RGB", (2, 2), color=(index, 2, 3)).save(
                self.frames / f"frame_{index:06d}.png")
        output = self.root / "replay"
        with mock.patch.object(replay.run_eval, "require_current_build"), \
                mock.patch.object(replay.run_eval, "expected_depth_model", return_value=self.model), \
                mock.patch.object(replay.run_eval, "run_engine_preflight") as generic, \
                mock.patch.object(replay, "run_harness") as harness, \
                mock.patch.object(replay, "run_engine_preflight", side_effect=replay.EvidenceError("preflight sentinel")) as preflight, \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as errors:
            result = replay.main([
                str(self.frames), "--build-dir", str(self.build), "--conf", str(self.conf),
                "--prepared-fps", "30/1", "--max-frames", "2", "--out", str(output),
            ])
        self.assertEqual(result, 2)
        self.assertIn("preflight sentinel", errors.getvalue())
        preflight.assert_called_once()
        exe, conf, build, frames, timeline, model = preflight.call_args.args
        self.assertEqual((exe, conf, build, model),
                         (self.exe.resolve(), self.conf.resolve(), self.build.resolve(), self.model))
        self.assertEqual(frames.parent.parent, output)
        self.assertEqual(timeline.parent, frames.parent)
        self.assertEqual(replay.read_observation_timeline(timeline), [1, 33334])
        generic.assert_not_called()
        harness.assert_not_called()
        self.subprocess.assert_not_called()


class AdaptiveReplayContractTests(unittest.TestCase):
    @staticmethod
    def mutate_trace_word(treatment: Path, frame_id: int, word: int, value: int):
        path = treatment / "device_conditional_gpu_trace_ring.u32"
        words = list(struct.unpack(f"<{path.stat().st_size // 4}I", path.read_bytes()))
        base = replay.TRACE_HEADER_WORDS + (frame_id - 1) * replay.TRACE_RECORD_WORDS
        words[base + word] = value
        path.write_bytes(struct.pack(f"<{len(words)}I", *words))

    def bind_authenticated_high_grid(
            self, control: Path, treatment: Path,
            source_shape=(1920, 1080), field_shape=(1540, 868)):
        """Upgrade the small trace fixture to one exact production fused-grid identity."""

        calibration = replay.depth_coordinate_v2_contract.MODEL_CALIBRATIONS[0]
        composite = support.composite_provenance()
        grid = support.contract_document(*field_shape)
        raw_shape = {
            "schema": 1,
            "width": field_shape[0],
            "height": field_shape[1],
            "dtype": "float32-le",
            "layout": "row-major",
            "stage": "raw model output before the depth field",
        }
        for directory in (control, treatment):
            path = directory / "contract.json"
            contract = json.loads(path.read_text(encoding="utf-8"))
            for key in ("raw_model_provenance", "depth_fields"):
                contract[key] = grid[key]
            contract["composite_runtime_provenance"] = composite
            path.write_text(json.dumps(contract), encoding="utf-8")
            (directory / "raw_shape.json").write_text(
                json.dumps(raw_shape), encoding="utf-8")
        metadata_path = treatment / "device_conditional_replay.json"
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
        metadata["capture_match"].update({
            "source_width": source_shape[0],
            "source_height": source_shape[1],
            "field_width": field_shape[0],
            "field_height": field_shape[1],
        })
        metadata_path.write_text(json.dumps(metadata), encoding="utf-8")
        for frame_id in (1, 2):
            for word, value in (
                    (replay.TRACE_RECORD_SOURCE_WIDTH, source_shape[0]),
                    (replay.TRACE_RECORD_SOURCE_HEIGHT, source_shape[1]),
                    (replay.TRACE_RECORD_FIELD_WIDTH, field_shape[0]),
                    (replay.TRACE_RECORD_FIELD_HEIGHT, field_shape[1])):
                self.mutate_trace_word(treatment, frame_id, word, value)
            self.assertTrue(replay.depth_coordinate_v2_contract.text_mask_field_is_calibrated(*field_shape))
            # The two words after the field extent are reserved and stay zero.
            for offset, values in (
                    (8, (*source_shape, 0, source_shape[1])),
                    (12, field_shape),
                    (16, (0, 0, *field_shape))):
                for index, value in enumerate(values):
                    self.mutate_trace_word(treatment, frame_id,
                                           replay.TRACE_RECORD_IDENTITY_BEGIN + offset + index, value)
        engine_sha256 = "e" * 64
        manifest_sha256 = "f" * 64
        return {
            "engine_name": composite["engine_artifact"],
            "engine_sha256": engine_sha256,
            "onnx_sha256": calibration.onnx_sha256,
            "preprocess_source_closure_sha256":
                calibration.preprocess.source_closure_sha256,
            "composite_runtime_provenance": {
                **composite,
                "engine_sha256": engine_sha256,
                "active_engine_manifest_sha256": manifest_sha256,
            },
        }

    def make_pair(self, root: Path, modes=("force", "reuse"), corrupt_reuse_identity=False,
                  invalid_reuse_disposition=False, timestamps=None, analysis_generation=9,
                  retired_held_reuse=False):
        """Write one control/treatment pair.

        A reuse row observes its own text against the kept depth. The retired fixture
        holds the previous observation under the retired disposition (5). The summary has no count for it, so the fixture
        counts that row as the abstention its root proves.
        """
        control = root / "control"
        treatment = root / "treatment"
        control.mkdir()
        treatment.mkdir()
        frame_count = len(modes)
        if timestamps is None:
            timestamps = [1 + index * 16_667 for index in range(frame_count)]
        self.assertEqual(len(timestamps), frame_count)
        timeline = root / "observation_timeline.sbsotl"
        replay.write_observation_timeline(timeline, timestamps)
        timeline_descriptor = {
            "schema": replay.OBSERVATION_TIMELINE_SCHEMA,
            "timestamp_unit": "monotonic-source-us-plus-one",
            "count": frame_count,
            "sha256": replay.sha256_file(timeline),
        }
        shared = support.contract_document(
            2, 2,
            observation_timeline=timeline_descriptor,
            adaptive_conditional={
                "request_policy_schema": replay.ADAPTIVE_REQUEST_POLICY_SCHEMA,
                "near_identical_detector_source_closure_sha256":
                    replay.host_sbs_shader_manifest.NEAR_IDENTICAL_DETECTOR_GROUP.
                    source_closure_sha256,
            })
        (control / "contract.json").write_text(json.dumps({
            **shared, "schema": replay.CONTROL_HARNESS_SCHEMA,
            "depth_step": "force-current-adaptive-replay",
            "depth_reuse_interval": 1,
            "device_conditional_replay_control": {
                "enabled": True, "scope": replay.CONTROL_SCOPE,
            },
        }), encoding="utf-8")

        force_count = sum(mode in ("force", "force_no_text_mask", "suppress") for mode in modes)
        gpu_count = len(modes) - force_count
        (treatment / "contract.json").write_text(json.dumps({
            **shared, "schema": replay.CONDITIONAL_HARNESS_SCHEMA,
            "depth_step": "gpu-device-conditional",
            "depth_reuse_interval": None,
            "device_conditional_replay": {
                "enabled": True,
                "scope": replay.TREATMENT_SCOPE,
                "bootstrap": "force-infer",
                "followup": "known-publication-actual-depth-owner",
                "metadata": replay.METADATA_FILENAME,
                "raw_trace": replay.TRACE_FILENAME,
                "force_submissions": force_count,
                "gpu_undecided_submissions": gpu_count,
            },
        }), encoding="utf-8")

        capacity = replay.MAX_TRACE_FRAMES
        record_words = replay.TRACE_RECORD_WORDS
        words = [0] * (replay.TRACE_HEADER_WORDS + capacity * record_words)
        words[:8] = [
            replay.TRACE_RING_SCHEMA, replay.TRACE_RING_TAG, capacity, record_words,
            frame_count + 1, 0, frame_count, frame_count,
        ]
        identity = [0] * replay.TRACE_IDENTITY_WORDS
        contract = replay.dump_contract_schema
        identity[:2] = [contract.SUBTITLE_IDENTITY_SCHEMA, contract.SUBTITLE_IDENTITY_TAG]
        identity[6:8] = [analysis_generation & 0xFFFFFFFF, analysis_generation >> 32]
        identity[8:14] = [1920, 1080, 0, 1080, 770, 434]
        identity[16:20] = [0, 0, 770, 434]
        identity[22] = contract.SUBTITLE_IDENTITY_RECIPE
        infer_count = 0
        reuse_count = 0
        previous_identity = identity.copy()
        subtitle_counts = {"suppressed": 0, "optional_text_mask": 0, "abstention": 0}
        for slot, mode in enumerate(modes):
            frame_id = slot + 1
            timestamp = timestamps[slot]
            row_identity = previous_identity.copy()
            if mode == "suppress":
                submission = replay.TRACE_SUBMISSION_FORCE
                depth = replay.TRACE_DEPTH_INFER
                expected_work = replay.WORK_NONE
                subtitle = replay.TRACE_SUBTITLE_SUPPRESSED
                flags = replay.TRACE_FLAG_SUBTITLE_SUPPRESSED
                host_outcome = replay.TRACE_HOST_SUBTITLE_SUPPRESSED
                optional_executed = False
                infer_count += 1
                subtitle_counts["suppressed"] += 1
            else:
                is_force = mode in ("force", "force_no_text_mask")
                is_reuse = mode.startswith("reuse")
                if mode not in (
                        "force", "force_no_text_mask", "opaque", "reset",
                        "reuse", "opaque_no_text_mask", "reuse_no_text_mask"):
                    raise AssertionError(mode)
                submission = (replay.TRACE_SUBMISSION_FORCE if is_force else
                              replay.TRACE_SUBMISSION_GPU_UNDECIDED)
                depth = replay.TRACE_DEPTH_REUSE if is_reuse else replay.TRACE_DEPTH_INFER
                optional_ready = not mode.endswith("_no_text_mask")
                expected_work = (replay.WORK_OPTIONAL_TEXT_MASK if optional_ready else
                                 replay.WORK_SUBTITLE_OBSERVATION)
                retired_hold = retired_held_reuse and is_reuse
                # The mask network runs with every proposal that asks for it, on reuse too.
                optional_executed = optional_ready and not retired_hold
                if retired_hold:
                    subtitle = replay.TRACE_SUBTITLE_RETIRED_HELD
                    subtitle_counts["abstention"] += 1
                elif optional_executed:
                    subtitle = replay.TRACE_SUBTITLE_OPTIONAL_TEXT_MASK
                    subtitle_counts["optional_text_mask"] += 1
                else:
                    subtitle = replay.TRACE_SUBTITLE_ABSTENTION
                    subtitle_counts["abstention"] += 1
                flags = (replay.TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED if is_force else
                         replay.TRACE_FLAG_SUBTITLE_BRANCH_GATED)
                host_outcome = replay.TRACE_HOST_SUBTITLE_ORDINARY
                if mode == "reset":
                    flags |= replay.TRACE_FLAG_INPUT_DOMAIN_RESET
                if depth == replay.TRACE_DEPTH_INFER:
                    infer_count += 1
                else:
                    reuse_count += 1
                if not retired_hold:
                    row_identity[4:6] = [frame_id, 0]
                    row_identity[2] = row_identity[23] = int(optional_executed)
                    row_identity[24:26] = [timestamp & 0xFFFFFFFF, timestamp >> 32]
                    if depth == replay.TRACE_DEPTH_INFER:
                        row_identity[20:22] = row_identity[24:26]
                    row_identity[26] = 1

            if invalid_reuse_disposition and mode.startswith("reuse"):
                subtitle = replay.TRACE_SUBTITLE_INVALID
            base = replay.TRACE_HEADER_WORDS + slot * record_words
            words[base] = replay.TRACE_RING_SCHEMA
            words[base + 1] = replay.TRACE_RECORD_TAG
            words[base + 2] = frame_id
            words[base + replay.TRACE_RECORD_FRAME] = frame_id
            words[base + replay.TRACE_RECORD_ANALYSIS_GENERATION] = (
                analysis_generation & 0xFFFFFFFF)
            words[base + replay.TRACE_RECORD_ANALYSIS_GENERATION + 1] = (
                analysis_generation >> 32)
            words[base + replay.TRACE_RECORD_DOMAIN_TAG] = 0x1234
            words[base + replay.TRACE_RECORD_SUBMISSION] = submission
            words[base + replay.TRACE_RECORD_DEPTH] = depth
            words[base + replay.TRACE_RECORD_EXPECTED_WORK] = expected_work
            words[base + replay.TRACE_RECORD_SUBTITLE] = subtitle
            words[base + replay.TRACE_RECORD_FLAGS] = flags
            words[base + replay.TRACE_RECORD_HOST_SUBTITLE_OUTCOME] = host_outcome
            words[base + replay.TRACE_RECORD_SOURCE_WIDTH] = 1920
            words[base + replay.TRACE_RECORD_SOURCE_HEIGHT] = 1080
            words[base + replay.TRACE_RECORD_FIELD_WIDTH] = 770
            words[base + replay.TRACE_RECORD_FIELD_HEIGHT] = 434
            words[base + replay.TRACE_RECORD_TRANSACTION_WORDS] = replay.TRACE_TRANSACTION_WORDS
            token = frame_id
            branch = 0 if depth == replay.TRACE_DEPTH_REUSE else 1
            optional_marker = (replay.OPTIONAL_TEXT_MASK_RECEIPT_MAGIC
                               if optional_executed else 0)
            transaction = [0] * replay.TRACE_TRANSACTION_WORDS
            transaction[:8] = [
                branch, branch ^ 0xD1EC15A5 ^ optional_marker,
                token, 0, token ^ 0xA3756C91, 0x5C8A936E,
                0x47524243, optional_marker,
            ]
            transaction[8:16] = [
                token, 0, token ^ 0xA3756C91, 0x5C8A936E,
                0x54535152, expected_work,
                0 if expected_work == 0 else expected_work ^ 0x6F435257, 0,
            ]
            words[
                base + replay.TRACE_RECORD_TRANSACTION_BEGIN:
                base + replay.TRACE_RECORD_TRANSACTION_BEGIN + replay.TRACE_TRANSACTION_WORDS
            ] = transaction
            if corrupt_reuse_identity and mode.startswith("reuse"):
                row_identity[0] += 1
            words[
                base + replay.TRACE_RECORD_IDENTITY_BEGIN:
                base + replay.TRACE_RECORD_IDENTITY_BEGIN + replay.TRACE_IDENTITY_WORDS
            ] = row_identity
            words[base + replay.TRACE_RECORD_OBSERVATION_TIMESTAMP] = timestamp & 0xFFFFFFFF
            words[base + replay.TRACE_RECORD_OBSERVATION_TIMESTAMP_HIGH] = timestamp >> 32
            previous_identity = row_identity
        trace_name = "device_conditional_gpu_trace_ring.u32"
        (treatment / trace_name).write_bytes(struct.pack(f"<{len(words)}I", *words))
        metadata = {
            "schema": replay.CONDITIONAL_METADATA_SCHEMA,
            "role": replay.TRACE_ROLE,
            "raw_trace": replay.TRACE_FILENAME,
            "ring": {
                "schema": replay.TRACE_RING_SCHEMA,
                "tag": replay.TRACE_RING_TAG,
                "capacity": capacity,
                "record_words": record_words,
                "committed_count": frame_count,
                "next_sequence": frame_count + 1,
            },
            "submission_counts": {"force": force_count, "gpu_undecided": gpu_count},
            "authenticated_device_dispositions": {
                "infer": infer_count, "reuse": reuse_count,
            },
            "authenticated_subtitle_dispositions": {
                **subtitle_counts,
            },
            "capture_match": {
                "matched_frame_id": frame_count,
                "analysis_generation": analysis_generation,
                "source_width": 1920,
                "source_height": 1080,
                "field_width": 770,
                "field_height": 434,
                "domain_tag": 0x1234,
                "input_domain_reset": bool(modes and
                                           words[replay.TRACE_HEADER_WORDS +
                                                 (frame_count - 1) * record_words +
                                                 replay.TRACE_RECORD_FLAGS] &
                                           replay.TRACE_FLAG_INPUT_DOMAIN_RESET),
            },
            "per_frame_artifact_scope": replay.PER_FRAME_ARTIFACT_SCOPE,
            "gpu_trace_source": {
                "closure_schema": replay.host_sbs_shader_manifest.SOURCE_CLOSURE_SCHEMA,
                "compile_flags": replay.host_sbs_shader_manifest.SHADER_COMPILE_FLAGS,
                "macro_count": replay.host_sbs_shader_manifest.SOURCE_MACRO_COUNT,
                "closure_sha256":
                    replay.host_sbs_shader_manifest.GPU_TRACE_GROUP.source_closure_sha256,
            },
        }
        (treatment / "device_conditional_replay.json").write_text(
            json.dumps(metadata), encoding="utf-8")

        map_shape = support.warp_map_shape((1920, 1080), (6, 9), (1.0, 0.375))
        for folder in (control, treatment):
            support.write_json(folder / "warp_map_shape.json", map_shape)
        owner = 1
        for frame_id, mode in enumerate(modes, 1):
            if not mode.startswith("reuse"):
                owner = frame_id
            # The control infers every frame. The treatment keeps the depth of the frame it reuses,
            # and with it the fields and the state: they have no text in them.
            for folder, source_frame in ((control, frame_id), (treatment, owner)):
                np.full(4, source_frame / 100.0, dtype="<f4").tofile(
                    folder / f"raw_{frame_id:010d}.f32")
                support.write_drawn_frame(
                    folder, f"{frame_id:010d}", 2, 2, clock=timestamps[source_frame - 1], shape=map_shape,
                    scene=source_frame % 32 / 1000.0 * np.array([[1.0, -0.8], [0.7, -0.6]]))
                Image.new("L", (6, 9)).save(folder / f"depth_{frame_id:010d}.png")

            image = Image.fromarray(
                np.full((9, 12, 3), (frame_id * 20) % 256, dtype=np.uint8))
            image.save(control / f"sbs_{frame_id:010d}.png")
            image.save(treatment / f"sbs_{frame_id:010d}.png")
        return control, treatment

    @staticmethod
    def change_field(path: Path, change):
        values = np.fromfile(path, dtype="<f4")
        values[0] += np.float32(change)
        values.tofile(path)

    def validate_pair(self, control: Path, treatment: Path, count: int):
        metadata, records = replay._validate_contract_and_trace(
            control, treatment, count, control.parent / "observation_timeline.sbsotl")
        checks = replay.validate_adaptive_artifacts(control, treatment, records)
        return metadata, records, checks

    def test_authenticates_kept_fields_and_direct_infer_publication(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            metadata, records, checks = self.validate_pair(control, treatment, 2)
            self.assertEqual(metadata["authenticated_device_dispositions"]["reuse"], 1)
            self.assertEqual([row["frame_id"] for row in records], [1, 2])
            self.assertEqual(checks["infer_current_raw_bit_exact_frames"], 1)
            self.assertEqual(checks["reuse_previous_raw_bit_exact_frames"], 1)
            self.assertEqual(checks["reuse_previous_fields_bit_exact_frames"], 1)
            self.assertEqual(checks["authenticated_reuse_owner_ages"], {"2": 1})
            transitions = checks["transition_metrics"]
            self.assertAlmostEqual(
                transitions["control"]["scene_step_mae"]["max"], (1.0 + 0.8 + 0.7 + 0.6) / 4000.0)
            self.assertEqual(transitions["treatment"]["scene_step_mae"]["max"], 0.0)
            self.assertEqual(transitions["treatment_scene_step_p95_vs_control"], 0.0)
            comparison = replay.comparison_metrics(control, treatment, 2)
            self.assertEqual(comparison["summary"]["residual_mae"]["max"], 0.0)

    def test_authenticates_each_infer_branch_as_direct_atomic_publication(self):
        for mode in ("opaque", "reset"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(
                    Path(directory), modes=("force", mode))
                _, _, checks = self.validate_pair(control, treatment, 2)
                self.assertEqual(checks["infer_current_raw_bit_exact_frames"], 2)
                self.assertEqual(checks["reuse_previous_fields_bit_exact_frames"], 0)
                self.assertEqual(
                    checks["transition_metrics"]["treatment"]
                    ["scene_step_mae"]["count"], 1)

    def test_reuse_observes_its_own_text_against_the_kept_depth(self):
        timestamps = [1, 11_112, 22_223]
        for reuse_mode, disposition, name, executed in (
                ("reuse", replay.TRACE_SUBTITLE_OPTIONAL_TEXT_MASK, "optional_text_mask", True),
                ("reuse_no_text_mask", replay.TRACE_SUBTITLE_ABSTENTION, "abstention", False)):
            with self.subTest(mode=reuse_mode), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(
                    Path(directory), modes=("force", reuse_mode, reuse_mode),
                    timestamps=timestamps)
                metadata, records, checks = self.validate_pair(control, treatment, 3)
                expected_counts = {"suppressed": 0, "optional_text_mask": 1, "abstention": 0}
                expected_counts[name] += 2
                self.assertEqual(
                    metadata["authenticated_subtitle_dispositions"], expected_counts)
                for record, timestamp in zip(records[1:], timestamps[1:]):
                    self.assertEqual(record["depth"], replay.TRACE_DEPTH_REUSE)
                    self.assertEqual(record["submission"], replay.TRACE_SUBMISSION_GPU_UNDECIDED)
                    self.assertEqual(record["subtitle"], disposition)
                    self.assertEqual(record["optional_text_mask_executed"], executed)
                    identity = record["text_identity"]
                    self.assertEqual(identity[4], record["frame_id"])
                    self.assertEqual(identity[24], timestamp)
                    self.assertEqual(identity[2], int(executed))
                self.assertNotEqual(records[1]["text_identity"], records[2]["text_identity"])
                # The depth and the fields made of it are still kept exactly.
                self.assertEqual(checks["authenticated_reuse_owner_ages"], {"2": 1, "3": 2})
                self.assertEqual(checks["reuse_previous_raw_bit_exact_frames"], 2)
                self.assertEqual(checks["reuse_previous_fields_bit_exact_frames"], 2)

    def test_rejects_the_retired_held_reuse_shape(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), retired_held_reuse=True)
            with self.assertRaisesRegex(replay.EvidenceError, "retired held subtitle disposition"):
                replay._validate_contract_and_trace(control, treatment, 2)
            # Renaming the disposition does not rescue an identity that still names the depth
            # owner's frame: the root carries no marker, so the record claims an abstention.
            self.mutate_trace_word(
                treatment, 2, replay.TRACE_RECORD_SUBTITLE, replay.TRACE_SUBTITLE_ABSTENTION)
            with self.assertRaisesRegex(replay.EvidenceError, "not bound to the current frame"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_rejects_reuse_identity_that_is_not_a_canonical_current_observation(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), corrupt_reuse_identity=True)
            with self.assertRaisesRegex(replay.EvidenceError, "subtitle identity publication"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_rejects_treatment_infer_raw_that_differs_from_force_control(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            _, records = replay._validate_contract_and_trace(control, treatment, 2)
            (treatment / "raw_0000000001.f32").write_bytes(
                np.ones(4, dtype="<f4").tobytes())
            with self.assertRaisesRegex(replay.EvidenceError, "differs from force control"):
                replay.validate_adaptive_artifacts(control, treatment, records)

    def test_rejects_reuse_whose_disposition_is_not_its_own_text_observation(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), invalid_reuse_disposition=True)
            with self.assertRaisesRegex(replay.EvidenceError, "disposition disagrees"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_a_reused_frame_shows_the_state_of_the_frame_it_keeps(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), timestamps=[1, 16_668])
            _, records = replay._validate_contract_and_trace(control, treatment, 2)
            path = treatment / "v2_state_0000000002.json"
            kept = json.loads(path.read_text(encoding="utf-8"))
            for change, error in (
                    ({"clock_low": 16_668}, "treatment: frame 2: the depth is of the picture at 16668 us"),
                    ({"in_front": 4.0}, "treatment: frame 2: the depth was made with the setting"),
                    ({"pictures": 7}, "reuse frame 2 did not retain the previous v2_state_")):
                with self.subTest(change=change):
                    support.write_json(path, {**kept, "named_values": {**kept["named_values"], **change}})
                    with self.assertRaisesRegex(replay.EvidenceError, error):
                        replay.validate_adaptive_artifacts(control, treatment, records)

    def test_rejects_fields_that_no_picture_can_have(self):
        for change, error in ((0.2, "beyond the limit"), (np.nan, "non-finite")):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(Path(directory))
                _, records = replay._validate_contract_and_trace(control, treatment, 2)
                self.change_field(control / "eye_shifts_0000000001.f32", change)
                with self.assertRaisesRegex(replay.EvidenceError, f"control: frame 1: eye_shifts.f32 .*{error}"):
                    replay.validate_adaptive_artifacts(control, treatment, records)

    def test_rejects_missing_or_misaligned_artifacts(self):
        for name, error in (("base_parallax_0000000002.f32", "has not the size of its field"),
                            ("raw_0000000002.f32", "is not a depth of 2x2")):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(Path(directory))
                _, records = replay._validate_contract_and_trace(control, treatment, 2)
                path = treatment / name
                path.write_bytes(path.read_bytes()[:-1])
                with self.assertRaisesRegex(replay.EvidenceError, error):
                    replay.validate_adaptive_artifacts(control, treatment, records)
                path.unlink()
                with self.assertRaisesRegex(replay.EvidenceError, r"treatment: .*missing=\[2\]"):
                    replay.validate_adaptive_artifacts(control, treatment, records)

    def test_both_legs_name_one_setting_and_the_present_fields(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            documents = {
                output: json.loads((output / "contract.json").read_text(encoding="utf-8"))
                for output in (control, treatment)}
            other_setting = {**documents[treatment]["depth_setting"], "in_front": 4.0}
            support.write_json(
                treatment / "contract.json", {**documents[treatment], "depth_setting": other_setting})
            with self.assertRaisesRegex(replay.EvidenceError, "identity differs"):
                replay._validate_contract_and_trace(control, treatment, 2)
            for output, document in documents.items():
                fields = {**document["depth_fields"], "contract_schema": 4}
                support.write_json(output / "contract.json", {**document, "depth_fields": fields})
            with self.assertRaisesRegex(replay.EvidenceError, "stale or incomplete: .*contract_schema"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_real_infer_replaces_the_owner_for_later_reuse(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force", "reuse", "reuse", "force", "reuse"),
                timestamps=[1, 11_112, 22_223, 33_334, 44_445])
            metadata, records, checks = self.validate_pair(control, treatment, 5)
            self.assertEqual(metadata["authenticated_device_dispositions"],
                             {"infer": 2, "reuse": 3})
            self.assertEqual(checks["authenticated_reuse_owner_ages"],
                             {"2": 1, "3": 2, "5": 1})
            self.assertEqual(checks["reuse_previous_fields_bit_exact_frames"], 3)
            self.assertEqual([row["expected_work"] for row in records],
                             [replay.WORK_OPTIONAL_TEXT_MASK] * 5)

    def test_reuse_has_no_source_age_or_hold_count_expiration(self):
        count = 66
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force",) + ("reuse",) * (count - 1),
                timestamps=[1 + index * (1 << 32) for index in range(count)])
            metadata, _, checks = self.validate_pair(control, treatment, count)
            self.assertEqual(metadata["authenticated_device_dispositions"],
                             {"infer": 1, "reuse": count - 1})
            self.assertEqual(checks["authenticated_reuse_owner_ages"],
                             {str(frame): frame - 1 for frame in range(2, count + 1)})
            self.assertEqual(checks["reuse_previous_raw_bit_exact_frames"], count - 1)
            self.assertEqual(checks["reuse_previous_fields_bit_exact_frames"], count - 1)

    def test_changed_30fps_observations_can_reuse_the_same_infer_owner(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force", "reuse", "reuse", "reuse"),
                timestamps=[1, 33_334, 66_667, 100_001])
            metadata, _, checks = self.validate_pair(control, treatment, 4)
            self.assertEqual(metadata["authenticated_device_dispositions"],
                             {"infer": 1, "reuse": 3})
            self.assertEqual(checks["authenticated_reuse_owner_ages"],
                             {"2": 1, "3": 2, "4": 3})

    def test_long_reuse_chain_still_rejects_changed_depth_or_fields(self):
        for prefix, change, error in (
                ("raw_", 0.001, "retain previous raw depth"),
                ("base_parallax_", 0.001, "reuse frame 9 did not retain the previous base_parallax_"),
                ("eye_shifts_", 0.001, "treatment: frame 9: warp_map.f32 does not follow from the fields"),
                ("shown_rows_", -0.001, "treatment: frame 9: warp_map.f32 does not follow from the fields")):
            with self.subTest(artifact=prefix), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(
                    Path(directory), modes=("force",) + ("reuse",) * 8,
                    timestamps=[1 + index * 1_000_000 for index in range(9)])
                self.change_field(treatment / f"{prefix}0000000009.f32", change)
                with self.assertRaisesRegex(replay.EvidenceError, error):
                    self.validate_pair(control, treatment, 9)

    def test_a_reused_frame_is_not_drawn_from_fields_of_its_own(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), timestamps=[1, 16_668])
            shape = json.loads((treatment / "warp_map_shape.json").read_text(encoding="utf-8"))
            support.write_drawn_frame(treatment, "0000000002", 2, 2, clock=1, shape=shape, scene=0.002)
            with self.assertRaisesRegex(
                    replay.EvidenceError, "reuse frame 2 did not retain the previous base_parallax_, eye_shifts_$"):
                self.validate_pair(control, treatment, 2)

    def test_long_reuse_chain_rejects_inconsistent_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force",) + ("reuse",) * 8,
                timestamps=[1 + index * 1_000_000 for index in range(9)])
            self.mutate_trace_word(
                treatment, 9, replay.TRACE_RECORD_IDENTITY_BEGIN + 23, 999)
            with self.assertRaisesRegex(replay.EvidenceError, "subtitle identity publication"):
                self.validate_pair(control, treatment, 9)

    def test_offline_joint_replay_still_rejects_subtitle_suppression(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force", "suppress"))
            with self.assertRaisesRegex(replay.EvidenceError, "ordinary joint analysis work"):
                self.validate_pair(control, treatment, 2)

    def test_completed_conditional_infer_is_the_next_reuse_owner(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force", "opaque", "opaque", "reuse"),
                timestamps=[1, 1_001, 2_001, 3_001])
            _, _, checks = self.validate_pair(control, treatment, 4)
            self.assertEqual(checks["authenticated_reuse_owner_ages"], {"4": 1})
            self.assertEqual(checks["infer_current_raw_bit_exact_frames"], 3)

    def test_rejects_missing_or_regressed_reuse_owner_timestamps(self):
        for owner_time, current_time in ((0, 1), (1, 0), (2, 1)):
            with self.subTest(owner_time=owner_time, current_time=current_time):
                records = [
                    {"frame_id": 1, "depth": replay.TRACE_DEPTH_INFER,
                     "observation_timestamp_us": owner_time, "flags": 0},
                    {"frame_id": 2, "depth": replay.TRACE_DEPTH_REUSE,
                     "observation_timestamp_us": current_time, "flags": 0},
                ]
                with self.assertRaisesRegex(replay.EvidenceError, "time ordering"):
                    replay._authenticated_reuse_owner_ages(records)

    def test_force_without_text_mask_infers_and_publishes_current_abstention(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), modes=("force", "force_no_text_mask"), timestamps=[1, 40_001])
            metadata, records, checks = self.validate_pair(control, treatment, 2)
            self.assertEqual(records[1]["expected_work"], replay.WORK_SUBTITLE_OBSERVATION)
            self.assertEqual(records[1]["depth"], replay.TRACE_DEPTH_INFER)
            self.assertEqual(records[1]["subtitle"], replay.TRACE_SUBTITLE_ABSTENTION)
            self.assertEqual(metadata["authenticated_subtitle_dispositions"]["abstention"], 1)
            self.assertEqual(checks["reuse_previous_fields_bit_exact_frames"], 0)

    def test_rejects_tampered_observation_timeline(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            timeline = Path(directory) / "observation_timeline.sbsotl"
            timeline.write_bytes(timeline.read_bytes() + b"\0")
            with self.assertRaisesRegex(replay.EvidenceError, "timeline"):
                replay._validate_contract_and_trace(control, treatment, 2, timeline)

    def test_rejects_trace_timestamp_that_differs_from_sidecar(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            self.mutate_trace_word(
                treatment, 2, replay.TRACE_RECORD_OBSERVATION_TIMESTAMP, 12345)
            with self.assertRaisesRegex(replay.EvidenceError, "timestamps disagree"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_accepts_zero_as_canonical_full_frame_analysis_generation(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(
                Path(directory), analysis_generation=0)
            metadata, records = replay._validate_contract_and_trace(control, treatment, 2)
            self.assertEqual(metadata["capture_match"]["analysis_generation"], 0)
            self.assertEqual([record["analysis_generation"] for record in records], [0, 0])

    def test_rejects_analysis_generation_outside_unsigned_64_bit_range(self):
        for generation in (-1, replay.UINT64_MAX + 1):
            with self.subTest(generation=generation), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(Path(directory))
                metadata_path = treatment / replay.METADATA_FILENAME
                metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
                metadata["capture_match"]["analysis_generation"] = generation
                metadata_path.write_text(json.dumps(metadata), encoding="utf-8")
                with self.assertRaisesRegex(
                        replay.EvidenceError, "unsigned 64-bit value"):
                    replay._validate_contract_and_trace(control, treatment, 2)

    def test_rejects_retired_independent_due_work(self):
        for work in (8, 16):
            with self.subTest(work=work), tempfile.TemporaryDirectory() as directory:
                control, treatment = self.make_pair(Path(directory))
                self.mutate_trace_word(treatment, 2, replay.TRACE_RECORD_EXPECTED_WORK, work)
                with self.assertRaises(replay.EvidenceError):
                    replay._validate_contract_and_trace(control, treatment, 2)

    def test_rejects_previous_bounded_refresh_policy_even_when_pair_agrees(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            for output in (control, treatment):
                path = output / "contract.json"
                contract = json.loads(path.read_text(encoding="utf-8"))
                contract["adaptive_conditional"]["request_policy_schema"] = 5
                path.write_text(json.dumps(contract), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "adaptive request policy.*stale"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_rejects_stale_trace_schema(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            trace = treatment / "device_conditional_gpu_trace_ring.u32"
            words = list(struct.unpack(f"<{trace.stat().st_size // 4}I", trace.read_bytes()))
            words[0] = 2
            trace.write_bytes(struct.pack(f"<{len(words)}I", *words))
            metadata_path = treatment / "device_conditional_replay.json"
            metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
            metadata["ring"]["schema"] = 2
            metadata_path.write_text(json.dumps(metadata), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "unexpected trace identity"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_decodes_native_text_identity_and_owner_time(self):
        self.assertEqual((replay.TRACE_RING_SCHEMA, replay.TRACE_RECORD_WORDS,
                          replay.TRACE_IDENTITY_WORDS, replay.TRACE_RECORD_IDENTITY_BEGIN,
                          replay.TRACE_RECORD_OBSERVATION_TIMESTAMP), (6, 122, 32, 88, 120))
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), timestamps=(10, 20))
            _, records = replay._validate_contract_and_trace(control, treatment, 2)
            self.assertEqual([r["text_identity"][20] for r in records], [10, 10])
            self.assertEqual([r["text_identity"][24] for r in records], [10, 20])

    def test_rejects_mixed_source_domain_owner_and_invalid_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            trace = treatment / replay.TRACE_FILENAME
            original = trace.read_bytes()
            for offset in range(replay.TRACE_IDENTITY_WORDS):
                with self.subTest(offset=offset):
                    trace.write_bytes(original)
                    self.mutate_trace_word(treatment, 2, replay.TRACE_RECORD_IDENTITY_BEGIN + offset, 0x40000000)
                    with self.assertRaises(replay.EvidenceError):
                        replay._validate_contract_and_trace(control, treatment, 2)

    def test_abstaining_text_mask_cannot_forge_a_current_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), modes=("force", "reuse_no_text_mask"))
            for offset in (2, 23):
                self.mutate_trace_word(treatment, 2, replay.TRACE_RECORD_IDENTITY_BEGIN + offset, 1)
            with self.assertRaisesRegex(replay.EvidenceError, "abstaining text mask"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_reuse_source_clock_must_be_its_own_observation_not_the_depth_owner(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), timestamps=(10, 20))
            # The depth owner's clock (10) in the reuse's identity is the retired relation.
            self.mutate_trace_word(
                treatment, 2,
                replay.TRACE_RECORD_IDENTITY_BEGIN + 24, 10)
            with self.assertRaisesRegex(replay.EvidenceError, 'observation timestamp differs'):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_equal_source_clock_reuse_is_still_its_own_frames_observation(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), timestamps=(10, 10))
            _, records, checks = self.validate_pair(control, treatment, 2)
            self.assertEqual(
                [row['text_identity'][4] for row in records], [1, 2])
            self.assertEqual(
                [row['text_identity'][24] for row in records],
                [10, 10])
            self.assertEqual(checks["authenticated_reuse_owner_ages"], {"2": 1})
            records[1]['observation_timestamp_us'] = 9
            with self.assertRaisesRegex(replay.EvidenceError, 'observation timestamp differs'):
                replay._validate_subtitle_record(records[1], 10)

    def test_decodes_shifted_timestamp_low_and_high_words_and_rejects_mutations(self):
        timestamps = [(1 << 32) + 1, (1 << 32) + 33334]
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory), timestamps=timestamps)
            _, records = replay._validate_contract_and_trace(control, treatment, 2)
            self.assertEqual([row["observation_timestamp_us"] for row in records], timestamps)
            trace = treatment / replay.TRACE_FILENAME
            original = trace.read_bytes()
            for timestamp_word in (120, 121):
                with self.subTest(word=timestamp_word):
                    trace.write_bytes(original)
                    self.mutate_trace_word(treatment, 2, timestamp_word, 0)
                    with self.assertRaisesRegex(replay.EvidenceError, "media timeline"):
                        replay._validate_contract_and_trace(control, treatment, 2)

    def test_rejects_obsolete_layout_even_when_binary_and_metadata_agree(self):
        for schema, record_words in ((4, 192), (3, 176), (5, 192), (4, 136), (5, 136)):
            with self.subTest(schema=schema, words=record_words), \
                    tempfile.TemporaryDirectory() as directory:
                _, treatment = self.make_pair(Path(directory))
                trace = treatment / replay.TRACE_FILENAME
                native = list(struct.unpack(f"<{trace.stat().st_size // 4}I", trace.read_bytes()))
                words = native[:16] + [0] * (300 * record_words)
                words[0], words[3] = schema, record_words
                record_native = replay.TRACE_RECORD_WORDS
                for slot in (0, 1):
                    row = native[16 + slot * record_native:16 + (slot + 1) * record_native]
                    row = row[:record_words] + [0] * max(0, record_words - len(row))
                    row[0] = schema
                    words[16 + slot * record_words:16 + (slot + 1) * record_words] = row
                trace.write_bytes(struct.pack(f"<{len(words)}I", *words))
                metadata = replay.load_json(treatment / replay.METADATA_FILENAME)
                metadata["ring"].update(schema=schema, record_words=record_words)
                with self.assertRaisesRegex(replay.EvidenceError, "unexpected trace identity"):
                    replay.decode_trace(trace, metadata, 2)

    def test_current_layout_still_rejects_header_record_and_size_mutations(self):
        mutations = (
            ("tag", 1, 0, "tag"),
            ("capacity", 2, 299, "capacity"),
            ("committed_count", 7, 1, "committed_count"),
            ("reserved_header", 8, 1, None),
            ("record_schema", 16, 3, None),
            ("torn_commit", 17, 0, None),
            ("reserved_record", 16 + 23, 1, None),
        )
        with tempfile.TemporaryDirectory() as directory:
            _, treatment = self.make_pair(Path(directory))
            trace = treatment / replay.TRACE_FILENAME
            original = trace.read_bytes()
            metadata = replay.load_json(treatment / replay.METADATA_FILENAME)
            for name, word, value, metadata_key in mutations:
                with self.subTest(mutation=name):
                    words = list(struct.unpack(f"<{len(original) // 4}I", original))
                    words[word] = value
                    trace.write_bytes(struct.pack(f"<{len(words)}I", *words))
                    changed_metadata = {**metadata, "ring": dict(metadata["ring"])}
                    if metadata_key:
                        changed_metadata["ring"][metadata_key] = value
                    with self.assertRaises(replay.EvidenceError):
                        replay.decode_trace(trace, changed_metadata, 2)
            for name, payload in (("truncated", original[:-4]), ("extra_word", original + b"\0" * 4)):
                with self.subTest(mutation=name):
                    trace.write_bytes(payload)
                    with self.assertRaisesRegex(replay.EvidenceError, "GPU trace byte size"):
                        replay.decode_trace(trace, metadata, 2)
            trace.write_bytes(original)
            changed_metadata = {**metadata, "ring": {**metadata["ring"], "schema": 3}}
            with self.assertRaisesRegex(replay.EvidenceError, "trace header disagrees with metadata"):
                replay.decode_trace(trace, changed_metadata, 2)

    def test_stages_numeric_subset_once_with_canonical_ids(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            source.mkdir()
            (source / "frame_10.png").write_bytes(b"ten")
            (source / "frame_2.png").write_bytes(b"two")
            (source / "frame_1.png").write_bytes(b"one")
            staged = replay.stage_prepared_corpus(source, root / "staged", 2)
            self.assertEqual(
                [path.name for path in staged],
                ["frame_000001.png", "frame_000002.png"])
            self.assertEqual([path.read_bytes() for path in staged], [b"one", b"two"])

    def test_public_validation_binds_exact_source_derived_fused_grid(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            runtime_identity = self.bind_authenticated_high_grid(control, treatment)
            metadata, records = replay.validate_contract_and_trace(
                control, treatment, 2,
                Path(directory) / "observation_timeline.sbsotl", (1920, 1080),
                runtime_identity)
            self.assertEqual(metadata["capture_match"]["field_width"], 1540)
            self.assertEqual(records[0]["field_width"], 1540)

    def test_public_validation_rejects_same_byte_count_transpose(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            runtime_identity = self.bind_authenticated_high_grid(
                control, treatment, field_shape=(868, 1540))
            with self.assertRaisesRegex(replay.EvidenceError, "preflight-selected fused runtime"):
                replay.validate_contract_and_trace(
                    control, treatment, 2,
                    Path(directory) / "observation_timeline.sbsotl", (1920, 1080),
                    runtime_identity)

    def test_public_validation_rejects_missing_fused_provenance(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            runtime_identity = self.bind_authenticated_high_grid(control, treatment)
            for path in (control / "contract.json", treatment / "contract.json"):
                contract = json.loads(path.read_text(encoding="utf-8"))
                del contract["composite_runtime_provenance"]
                path.write_text(json.dumps(contract), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "composite runtime provenance"):
                replay.validate_contract_and_trace(
                    control, treatment, 2,
                    Path(directory) / "observation_timeline.sbsotl", (1920, 1080),
                    runtime_identity)

    def test_public_validation_rejects_preflight_fused_to_legacy_downgrade(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            runtime_identity = self.bind_authenticated_high_grid(control, treatment)
            for output in (control, treatment):
                contract_path = output / "contract.json"
                contract = json.loads(contract_path.read_text(encoding="utf-8"))
                for key in ("raw_model_provenance", "depth_fields"):
                    contract[key] = support.contract_document(770, 434)[key]
                contract["composite_runtime_provenance"] = None
                contract_path.write_text(json.dumps(contract), encoding="utf-8")
                shape_path = output / "raw_shape.json"
                shape = json.loads(shape_path.read_text(encoding="utf-8"))
                shape["width"], shape["height"] = 770, 434
                shape_path.write_text(json.dumps(shape), encoding="utf-8")
            metadata_path = treatment / replay.METADATA_FILENAME
            metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
            metadata["capture_match"]["field_width"] = 770
            metadata["capture_match"]["field_height"] = 434
            metadata_path.write_text(json.dumps(metadata), encoding="utf-8")
            for frame_id in (1, 2):
                self.mutate_trace_word(
                    treatment, frame_id, replay.TRACE_RECORD_FIELD_WIDTH, 770)
                self.mutate_trace_word(
                    treatment, frame_id, replay.TRACE_RECORD_FIELD_HEIGHT, 434)
                for offset, values in (
                        (12, (770, 434)),
                        (16, (0, 0, 770, 434))):
                    for index, value in enumerate(values):
                        self.mutate_trace_word(treatment, frame_id,
                                               replay.TRACE_RECORD_IDENTITY_BEGIN + offset + index, value)
            with self.assertRaisesRegex(replay.EvidenceError, "downgraded"):
                replay.validate_contract_and_trace(
                    control, treatment, 2,
                    Path(directory) / "observation_timeline.sbsotl", (1920, 1080),
                    runtime_identity)

    def test_rejects_arbitrary_shader_provenance_and_out_of_tree_trace(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            for output in (control, treatment):
                contract_path = output / "contract.json"
                contract = json.loads(contract_path.read_text(encoding="utf-8"))
                contract["adaptive_conditional"][
                    "near_identical_detector_source_closure_sha256"] = "0" * 64
                contract_path.write_text(json.dumps(contract), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "detector identity"):
                replay._validate_contract_and_trace(control, treatment, 2)
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            metadata_path = treatment / replay.METADATA_FILENAME
            metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
            metadata["gpu_trace_source"] = {
                "macro_count": 0, "closure_sha256": "1" * 64,
            }
            metadata_path.write_text(json.dumps(metadata), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "shader provenance"):
                replay._validate_contract_and_trace(control, treatment, 2)
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            contract_path = treatment / "contract.json"
            contract = json.loads(contract_path.read_text(encoding="utf-8"))
            contract["device_conditional_replay"]["raw_trace"] = "../shadow/trace.u32"
            contract_path.write_text(json.dumps(contract), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "replay authority"):
                replay._validate_contract_and_trace(control, treatment, 2)

    def test_public_validation_binds_contract_to_actual_preflight_engine(self):
        with tempfile.TemporaryDirectory() as directory:
            control, treatment = self.make_pair(Path(directory))
            runtime_identity = self.bind_authenticated_high_grid(control, treatment)
            for output in (control, treatment):
                contract_path = output / "contract.json"
                contract = json.loads(contract_path.read_text(encoding="utf-8"))
                contract["composite_runtime_provenance"]["engine_artifact"] = (
                    contract["composite_runtime_provenance"]["engine_artifact"].replace(
                        f".cache-{'a' * 64}", f".cache-{'b' * 64}"))
                contract_path.write_text(json.dumps(contract), encoding="utf-8")
            with self.assertRaisesRegex(replay.EvidenceError, "preflight-selected fused engine"):
                replay.validate_contract_and_trace(
                    control, treatment, 2,
                    Path(directory) / "observation_timeline.sbsotl", (1920, 1080),
                    runtime_identity)

    def test_reports_aligned_per_stage_timing_delta(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            control = root / "control"
            treatment = root / "treatment"
            control.mkdir()
            treatment.mkdir()
            base = {
                "min_ms": 1.0, "p50_ms": 2.0, "p95_ms": 3.0,
                "max_ms": 4.0, "mean_ms": 2.5, "n": 300, "total": 300,
            }
            changed = {
                "min_ms": 0.5, "p50_ms": 1.5, "p95_ms": 2.5,
                "max_ms": 3.5, "mean_ms": 2.0, "n": 300, "total": 300,
            }
            (control / "sbs_perf.json").write_text(
                json.dumps({"stages": {"transaction": base}}), encoding="utf-8")
            (treatment / "sbs_perf.json").write_text(
                json.dumps({"stages": {"transaction": changed}}), encoding="utf-8")
            report = replay.performance_comparison(control, treatment)
            self.assertAlmostEqual(
                report["stages"]["transaction"]["mean_delta_percent"], -20.0)
            self.assertAlmostEqual(
                report["stages"]["transaction"]["p95_delta_ms"], -0.5)

    def test_authenticates_manifest_selected_model_artifact(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            assets = build / "assets"
            models = assets / "models"
            models.mkdir(parents=True)
            onnx = b"contract-onnx"
            onnx_sha = hashlib.sha256(onnx).hexdigest()
            (models / "text_mask.onnx").write_bytes(onnx)
            (assets / "text_mask.engine").write_bytes(b"engine")
            (assets / "text_mask.active-engine.json").write_text(json.dumps({
                "schema": 1,
                "model": "text_mask",
                "engine": "text_mask.engine",
                "onnx_sha256": onnx_sha,
            }), encoding="utf-8")
            provenance = replay.model_artifact_provenance(
                build, "text_mask", "models/text_mask.onnx", onnx_sha)
            self.assertEqual(provenance["onnx_sha256"], onnx_sha)
            self.assertEqual(provenance["engine_name"], "text_mask.engine")


if __name__ == "__main__":
    unittest.main()
