"""Reader for the GPU trace ring and its contract in a depth-coordinate-v2 dump."""

from __future__ import annotations

import math
import struct
from typing import Any, Dict

try:
    from . import generate_depth_coordinate_v2_contract as generator
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import generate_depth_coordinate_v2_contract as generator  # type: ignore

try:
    from .dump_contract_schema import (
        GPU_TRACE_CAPACITY, GPU_TRACE_CONTRACT_SCHEMA, GPU_TRACE_DECISION_COOKIE, GPU_TRACE_DECODED_SCHEMA,
        GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE, GPU_TRACE_FLAG_INPUT_DOMAIN_RESET,
        GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED, GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED,
        GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED, GPU_TRACE_HEADER_OFFSETS, GPU_TRACE_HEADER_WORD_COUNT,
        GPU_TRACE_KNOWN_FLAGS, GPU_TRACE_OPTIONAL_RECEIPT_MAGIC, GPU_TRACE_PROPOSAL_MAGIC,
        GPU_TRACE_RECEIPT_MAGIC, GPU_TRACE_RECORD_OFFSETS, GPU_TRACE_RECORD_TAG, GPU_TRACE_RECORD_WORD_COUNT,
        GPU_TRACE_REQUEST_MAGIC, GPU_TRACE_RING_BYTE_COUNT, GPU_TRACE_RING_SCHEMA, GPU_TRACE_RING_TAG,
        GPU_TRACE_RING_WORD_COUNT, GPU_TRACE_SHADER_SPEC, GPU_TRACE_SOURCE_CLOSURE_SHA256,
        GPU_TRACE_TOKEN_HIGH_COOKIE, GPU_TRACE_TOKEN_LOW_COOKIE, GPU_TRACE_WORK_FLAGS_COOKIE, GPU_TRACE_WORK_NONE,
        GPU_TRACE_WORK_OPTIONAL_TEXT_MASK, GPU_TRACE_WORK_SUBTITLE_OBSERVATION, SUBTITLE_IDENTITY_SCHEMA,
        SUBTITLE_IDENTITY_TAG, SUBTITLE_IDENTITY_WORD_COUNT, _float32_bits, _is_sha256_hex, _uint32,
        _uint32_words, _uint64, _uint64_words,
    )
    from .dump_contract_subtitle import (
        _manifest_given_text_rows, _read_hashed_artifact, validate_subtitle_identity_words,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # type: ignore
        GPU_TRACE_CAPACITY, GPU_TRACE_CONTRACT_SCHEMA, GPU_TRACE_DECISION_COOKIE, GPU_TRACE_DECODED_SCHEMA,
        GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE, GPU_TRACE_FLAG_INPUT_DOMAIN_RESET,
        GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED, GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED,
        GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED, GPU_TRACE_HEADER_OFFSETS, GPU_TRACE_HEADER_WORD_COUNT,
        GPU_TRACE_KNOWN_FLAGS, GPU_TRACE_OPTIONAL_RECEIPT_MAGIC, GPU_TRACE_PROPOSAL_MAGIC,
        GPU_TRACE_RECEIPT_MAGIC, GPU_TRACE_RECORD_OFFSETS, GPU_TRACE_RECORD_TAG, GPU_TRACE_RECORD_WORD_COUNT,
        GPU_TRACE_REQUEST_MAGIC, GPU_TRACE_RING_BYTE_COUNT, GPU_TRACE_RING_SCHEMA, GPU_TRACE_RING_TAG,
        GPU_TRACE_RING_WORD_COUNT, GPU_TRACE_SHADER_SPEC, GPU_TRACE_SOURCE_CLOSURE_SHA256,
        GPU_TRACE_TOKEN_HIGH_COOKIE, GPU_TRACE_TOKEN_LOW_COOKIE, GPU_TRACE_WORK_FLAGS_COOKIE, GPU_TRACE_WORK_NONE,
        GPU_TRACE_WORK_OPTIONAL_TEXT_MASK, GPU_TRACE_WORK_SUBTITLE_OBSERVATION, SUBTITLE_IDENTITY_SCHEMA,
        SUBTITLE_IDENTITY_TAG, SUBTITLE_IDENTITY_WORD_COUNT, _float32_bits, _is_sha256_hex, _uint32,
        _uint32_words, _uint64, _uint64_words,
    )
    from dump_contract_subtitle import (  # type: ignore
        _manifest_given_text_rows, _read_hashed_artifact, validate_subtitle_identity_words,
    )

_GPU_TRACE_ARTIFACTS = {
    "gpu_trace_ring.u32": "diagnostic GPU accepted-root completion history",
    "gpu_trace.json": "decoded diagnostic GPU history",
    "gpu_trace_contract.json": "diagnostic GPU trace wire contract",
}


def _validate_gpu_trace_manifest(
        document: Dict[str, Any], artifacts: Dict[str, Any]) -> Dict[str, Any]:
    summary = document.get("gpu_trace")
    if not isinstance(summary, dict) or not isinstance(summary.get("available"), bool):
        raise ValueError("dump_manifest.json has an invalid GPU trace summary")
    available = summary["available"]
    for name, stage in _GPU_TRACE_ARTIFACTS.items():
        descriptor = artifacts.get(name)
        expected_keys = {"available", "required", "stage", "description"}
        if available:
            expected_keys.add("sha256")
        if (not isinstance(descriptor, dict) or set(descriptor) != expected_keys or
                descriptor.get("available") is not available or
                descriptor.get("required") is not False or
                descriptor.get("stage") != stage or
                not isinstance(descriptor.get("description"), str) or
                not descriptor["description"] or
                (available and not _is_sha256_hex(descriptor.get("sha256")))):
            raise ValueError(
                f"dump_manifest.json has an invalid optional GPU trace artifact {name}")
    if not available:
        expected = {
            "available": False,
            "required": False,
            "rendering_authority": False,
            "raw_artifact": None,
            "decoded_artifact": None,
            "contract_artifact": None,
        }
        if summary != expected:
            raise ValueError("unavailable GPU trace summary is not canonical")
        return {"available": False}

    expected_keys = {
        "available", "required", "rendering_authority", "raw_artifact",
        "decoded_artifact", "contract_artifact", "record_count",
        "oldest_sequence", "next_sequence", "matched_sequence",
        "source_closure_sha256",
    }
    if (set(summary) != expected_keys or summary.get("required") is not False or
            summary.get("rendering_authority") is not False or
            summary.get("raw_artifact") != "gpu_trace_ring.u32" or
            summary.get("decoded_artifact") != "gpu_trace.json" or
            summary.get("contract_artifact") != "gpu_trace_contract.json" or
            summary.get("source_closure_sha256") !=
            GPU_TRACE_SOURCE_CLOSURE_SHA256):
        raise ValueError("available GPU trace summary is not canonical")
    count = _uint32(summary.get("record_count"), "GPU trace record count")
    oldest = _uint64(summary.get("oldest_sequence"), "GPU trace oldest sequence")
    next_sequence = _uint64(summary.get("next_sequence"), "GPU trace next sequence")
    matched = _uint64(summary.get("matched_sequence"), "GPU trace matched sequence")
    if (count == 0 or count > GPU_TRACE_CAPACITY or oldest == 0 or
            next_sequence != oldest + count or not oldest <= matched < next_sequence):
        raise ValueError("available GPU trace summary has impossible chronology")
    return {
        "available": True,
        "record_count": count,
        "oldest_sequence": oldest,
        "next_sequence": next_sequence,
        "matched_sequence": matched,
    }


# The retired subtitle disposition of a reuse that held the earlier frame's text. The values
# around it keep their numbers; nothing writes it and a record that carries it is rejected.
_GPU_TRACE_RETIRED_HELD_DISPOSITION = 5


def _gpu_trace_contract_expected_sections() -> Dict[str, Any]:
    return {
        "decoded_trace_schema": GPU_TRACE_DECODED_SCHEMA,
        "ring": {
            "schema": GPU_TRACE_RING_SCHEMA,
            "tag": GPU_TRACE_RING_TAG,
            "capacity": GPU_TRACE_CAPACITY,
            "header_words": GPU_TRACE_HEADER_WORD_COUNT,
            "record_words": GPU_TRACE_RECORD_WORD_COUNT,
            "record_bytes": GPU_TRACE_RECORD_WORD_COUNT * 4,
            "ring_words": GPU_TRACE_RING_WORD_COUNT,
            "ring_bytes": GPU_TRACE_RING_BYTE_COUNT,
            "record_array_word_offset": GPU_TRACE_HEADER_WORD_COUNT,
            "record_array_byte_offset": GPU_TRACE_HEADER_WORD_COUNT * 4,
            "record_slot_word_stride": GPU_TRACE_RECORD_WORD_COUNT,
            "record_slot_byte_stride": GPU_TRACE_RECORD_WORD_COUNT * 4,
            "commit_protocol": (
                "header tag invalidated before slot overwrite; payload then record tag; "
                "cursor then header tag last"),
        },
        "header_word_offsets": GPU_TRACE_HEADER_OFFSETS,
        "record_word_offsets": GPU_TRACE_RECORD_OFFSETS,
        "record_sections": {
            "transaction": {
                "word_offset": 24, "word_count": 64,
                "validity": (
                    "immutable postprocessed transaction snapshot; branch remains invalid "
                    "unless RQST/CBRG/cookies/token/class all authenticate"),
            },
            # The two subtitle validity texts are the live dump writer's own, byte for byte.
            "text_identity": {
                "word_offset": 88, "word_count": SUBTITLE_IDENTITY_WORD_COUNT,
                "validity": "completed observation and depth owner, unused when suppressed",
            },
            "observation_timestamp": {
                "word_offset": 120, "word_count": 2,
                "validity": (
                    "nonzero monotonic source-observation microseconds; zero is invalid"),
            },
            "reserved": {
                "word_offset": 122, "word_count": 0, "validity": "must be zero"},
        },
        "transaction_word_offsets": {
            "receipt": {"word_offset": 0, "word_count": 8},
            "request": {"word_offset": 8, "word_count": 8},
            "indirect_dispatch_groups": {
                "word_offset": 16, "word_count": 48, "group_word_stride": 4},
        },
        "trace_constant_word_offsets": {
            "frame_low": 0, "frame_high": 1,
            "analysis_generation_low": 2, "analysis_generation_high": 3,
            "domain_tag_low": 4, "domain_tag_high": 5,
            "transaction_token_low": 6, "transaction_token_high": 7,
            "expected_work": 8, "submission_class": 9, "flags": 10,
            "host_subtitle_outcome": 11, "source_width": 12,
            "source_height": 13, "field_width": 14, "field_height": 15,
            "observation_timestamp_low": 16, "observation_timestamp_high": 17,
            "padding0": 18, "padding1": 19,
        },
        "tags": {"header": GPU_TRACE_RING_TAG, "record": GPU_TRACE_RECORD_TAG},
        "receipt_abi": {
            "decision_cookie": GPU_TRACE_DECISION_COOKIE,
            "token_low_cookie": GPU_TRACE_TOKEN_LOW_COOKIE,
            "token_high_cookie": GPU_TRACE_TOKEN_HIGH_COOKIE,
            "work_flags_cookie": GPU_TRACE_WORK_FLAGS_COOKIE,
            "proposal_magic": GPU_TRACE_PROPOSAL_MAGIC,
            "request_magic": GPU_TRACE_REQUEST_MAGIC,
            "receipt_magic": GPU_TRACE_RECEIPT_MAGIC,
            "optional_text_mask_receipt_magic": GPU_TRACE_OPTIONAL_RECEIPT_MAGIC,
            "branch": {"reuse": 0, "infer": 1},
            "work": {
                "none": GPU_TRACE_WORK_NONE,
                "optional_text_mask": GPU_TRACE_WORK_OPTIONAL_TEXT_MASK,
                "subtitle_observation": GPU_TRACE_WORK_SUBTITLE_OBSERVATION,
            },
        },
        "enums": {
            "submission_class": {"invalid": 0, "force_infer": 1, "gpu_undecided": 2},
            "depth_disposition": {"invalid": 0, "reuse": 1, "infer": 2},
            "subtitle_disposition": {
                "suppressed": 0, "optional_text_mask": 1, "abstention": 2,
                "invalid": 6,
            },
            # A reuse that held the earlier frame's text: never written, rejected when read.
            "retired_subtitle_disposition_values": [_GPU_TRACE_RETIRED_HELD_DISPOSITION],
            "host_subtitle_outcome": {
                "suppressed": 0, "ordinary_record": 1,
            },
            "flags": {
                "input_domain_reset": GPU_TRACE_FLAG_INPUT_DOMAIN_RESET,
                "dump_forced_at_enqueue": GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE,
                "text_mask_record_submitted": GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED,
                "subtitle_suppressed": GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED,
                "subtitle_branch_gated": GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED,
                "known_mask": GPU_TRACE_KNOWN_FLAGS,
            },
        },
        "text_identity": {
            "schema": SUBTITLE_IDENTITY_SCHEMA,
            "tag": SUBTITLE_IDENTITY_TAG,
            "word_count": SUBTITLE_IDENTITY_WORD_COUNT,
        },
        "shader": {
            "source_file": GPU_TRACE_SHADER_SPEC[0],
            "entrypoint": GPU_TRACE_SHADER_SPEC[1],
            "profile": GPU_TRACE_SHADER_SPEC[2],
            "source_closure_schema": generator.SOURCE_CLOSURE_SCHEMA,
            "source_compile_flags": generator.SHADER_COMPILE_FLAGS,
            "source_macro_count": 0,
            "source_closure_sha256": GPU_TRACE_SOURCE_CLOSURE_SHA256,
        },
    }


def validate_gpu_trace_contract_document(document: Any) -> Dict[str, Any]:
    """Validate the exact diagnostic trace wire/schema/provenance document."""

    expected_keys = {
        "schema", "role", "byte_order", "decoded_trace_schema", "ring", "header_word_offsets",
        "record_word_offsets", "record_sections", "transaction_word_offsets",
        "trace_constant_word_offsets", "tags", "receipt_abi", "enums",
        "text_identity", "shader",
    }
    if (not isinstance(document, dict) or set(document) != expected_keys or
            document.get("schema") != GPU_TRACE_CONTRACT_SCHEMA or
            document.get("role") !=
            "diagnostic-only accepted-root completion history; never rendering authority" or
            document.get("byte_order") != "little-endian"):
        raise ValueError("gpu_trace_contract.json has an unknown layout")
    for name, expected in _gpu_trace_contract_expected_sections().items():
        if document.get(name) != expected:
            raise ValueError(f"gpu_trace_contract.json has stale {name}")
    return {
        "schema": GPU_TRACE_CONTRACT_SCHEMA,
        "capacity": GPU_TRACE_CAPACITY,
        "record_words": GPU_TRACE_RECORD_WORD_COUNT,
        "source_closure_sha256": GPU_TRACE_SOURCE_CLOSURE_SHA256,
    }


def _gpu_trace_authenticate_receipt(
        transaction: tuple[int, ...], token: int, expected_work: int,
        submission_class: int) -> tuple[int, bool, bool]:
    valid_work = expected_work in {
        GPU_TRACE_WORK_NONE, GPU_TRACE_WORK_OPTIONAL_TEXT_MASK,
        GPU_TRACE_WORK_SUBTITLE_OBSERVATION}
    token_low, token_high = token & 0xFFFFFFFF, token >> 32
    request_valid = (
        token != 0 and valid_work and transaction[8] == token_low and
        transaction[9] == token_high and
        transaction[10] == (token_low ^ GPU_TRACE_TOKEN_LOW_COOKIE) and
        transaction[11] == (token_high ^ GPU_TRACE_TOKEN_HIGH_COOKIE) and
        transaction[12] == GPU_TRACE_REQUEST_MAGIC and
        transaction[13] == expected_work and
        transaction[14] == (0 if expected_work == 0 else
                            expected_work ^ GPU_TRACE_WORK_FLAGS_COOKIE) and
        transaction[15] == 0)
    decision = transaction[0]
    marker = transaction[7]
    receipt_valid = (
        request_valid and submission_class in {1, 2} and decision in {0, 1} and
        not (submission_class == 1 and decision == 0) and
        transaction[1] == (decision ^ GPU_TRACE_DECISION_COOKIE ^ marker) and
        transaction[2] == token_low and transaction[3] == token_high and
        transaction[4] == (token_low ^ GPU_TRACE_TOKEN_LOW_COOKIE) and
        transaction[5] == (token_high ^ GPU_TRACE_TOKEN_HIGH_COOKIE) and
        transaction[6] == GPU_TRACE_RECEIPT_MAGIC and
        # The mask network's child runs with every authenticated proposal that asks for it,
        # so its marker is valid with a reuse as with an infer.
        (marker == 0 or
         (marker == GPU_TRACE_OPTIONAL_RECEIPT_MAGIC and
          expected_work == GPU_TRACE_WORK_OPTIONAL_TEXT_MASK)))
    optional = receipt_valid and marker == GPU_TRACE_OPTIONAL_RECEIPT_MAGIC
    depth = 0 if not receipt_valid else (1 if decision == 0 else 2)
    return depth, receipt_valid, optional


def _gpu_trace_subtitle_disposition(
        expected_work: int, host_outcome: int, depth: int,
        receipt_valid: bool, optional_text_mask: bool, flags: int) -> int:
    if flags & ~GPU_TRACE_KNOWN_FLAGS:
        return 6
    published = bool(flags & GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED)
    suppressed = bool(flags & GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED)
    branch_gated = bool(flags & GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED)
    if branch_gated:
        if (not receipt_valid or expected_work == GPU_TRACE_WORK_NONE or
                suppressed or published):
            return 6
        if (expected_work not in {GPU_TRACE_WORK_OPTIONAL_TEXT_MASK,
                                  GPU_TRACE_WORK_SUBTITLE_OBSERVATION} or
                host_outcome != 1):
            return 6
        # The text of a frame is observed whether its depth was inferred or kept, so a reuse is
        # classified like an infer.
        if depth not in {1, 2}:
            return 6
        if expected_work == GPU_TRACE_WORK_OPTIONAL_TEXT_MASK:
            return 1 if optional_text_mask else 2
        return 2
    # Only the GPU can decide to keep depth, so a forced root never authenticates a reuse.
    # Keep the existing force-root invalid-receipt diagnostic abstention; it grants no depth
    # authority.
    if expected_work == GPU_TRACE_WORK_NONE:
        return 0 if host_outcome == 0 and suppressed and not published else 6
    if receipt_valid and depth == 1:
        return 6
    if expected_work == GPU_TRACE_WORK_OPTIONAL_TEXT_MASK:
        if host_outcome != 1 or suppressed or not published:
            return 6
        return 1 if optional_text_mask else 2
    if expected_work == GPU_TRACE_WORK_SUBTITLE_OBSERVATION:
        return 2 if host_outcome == 1 and not suppressed and published else 6
    return 6


def _gpu_trace_domain_tag(
        input_region: Dict[str, Any], color_mode: Any,
        field_width: int, field_height: int) -> int:
    color = {"srgb": 0, "linear_sdr": 1, "scrgb_hdr": 2}.get(color_mode)
    if color is None:
        raise ValueError("GPU trace requires a known dump color_mode")
    if input_region["mode"] == "full-source":
        authority = 0
    else:
        authority = {
            "chromium-video": 1,
            "foreground-client": 2,
        }.get(input_region["authorization"]["authority_kind"])
        if authority is None:
            raise ValueError("GPU trace has an unknown analysis authority")
    content = input_region["tensor_content_rect"]
    values = (
        input_region["source_width"], input_region["source_height"],
        input_region["inference_width"], input_region["inference_height"],
        *content, input_region["analysis_generation"],
        1 if input_region["mode"] == "window-region" else 0,
        authority, color, field_width, field_height,
    )
    result = 1469598103934665603
    for value in values:
        for byte in range(8):
            result ^= (value >> (byte * 8)) & 0xFF
            result = (result * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return result or 1


_GPU_TRACE_CLASS_NAMES = {0: "invalid", 1: "force-infer", 2: "gpu-undecided"}
_GPU_TRACE_DEPTH_NAMES = {0: "invalid", 1: "reuse", 2: "infer"}
_GPU_TRACE_SUBTITLE_NAMES = {
    0: "suppressed", 1: "optional-text-mask", 2: "abstention", 6: "invalid",
}
_GPU_TRACE_OUTCOME_NAMES = {
    0: "suppressed", 1: "ordinary-record",
}
_GPU_TRACE_WORK_NAMES = {
    0: "none", 1: "optional-text-mask", 2: "subtitle-observation",
}


def _gpu_trace_json_float(word: int) -> float | None:
    value = _float32_bits(word)
    return value if math.isfinite(value) else None


def validate_gpu_trace_ring(
        payload: Any, *, matched_frame_id: int,
        analysis_generation: int, source_width: int, source_height: int,
        field_width: int, field_height: int, expected_domain_tag: int,
        input_domain_reset: bool, matched_text_given: bool = False) -> Dict[str, Any]:
    """Validate, authenticate, and chronologically decode one raw GPU trace ring.

    Every record carries the text observation of its own frame. The mask network's abstention
    holds no text. A root that asked for an observation without the network may have been given
    its mask, and such an observation can hold text; the ring does not record that, so the
    matched record is held to ``matched_text_given`` (the package has given rows) and an earlier
    record only to the work it asked for.
    """

    words = _uint32_words(payload, GPU_TRACE_RING_WORD_COUNT, "GPU trace ring")
    if (words[0] != GPU_TRACE_RING_SCHEMA or words[1] != GPU_TRACE_RING_TAG or
            words[2] != GPU_TRACE_CAPACITY or words[3] != GPU_TRACE_RECORD_WORD_COUNT or
            any(words[index] != 0 for index in range(8, GPU_TRACE_HEADER_WORD_COUNT))):
        raise ValueError("GPU trace ring has an invalid committed header")
    next_sequence = _uint64_words(words[4], words[5])
    next_slot, count = words[6], words[7]
    if (next_sequence == 0 or next_slot >= GPU_TRACE_CAPACITY or
            count == 0 or count > GPU_TRACE_CAPACITY or next_sequence <= count):
        raise ValueError("GPU trace ring has impossible cursor state")
    oldest_sequence = next_sequence - count
    oldest_slot = (next_slot + GPU_TRACE_CAPACITY - count) % GPU_TRACE_CAPACITY
    records = []
    matched_sequence = 0
    previous_observation_timestamp_us = 0
    for ordinal in range(count):
        slot = (oldest_slot + ordinal) % GPU_TRACE_CAPACITY
        base = GPU_TRACE_HEADER_WORD_COUNT + slot * GPU_TRACE_RECORD_WORD_COUNT
        record = words[base:base + GPU_TRACE_RECORD_WORD_COUNT]
        sequence = _uint64_words(record[2], record[3])
        if (record[0] != GPU_TRACE_RING_SCHEMA or record[1] != GPU_TRACE_RECORD_TAG or
                sequence != oldest_sequence + ordinal or record[22] != 64 or
                record[23] != 0 or any(
                    record[index] != 0 for index in range(
                        GPU_TRACE_RECORD_OFFSETS["reserved_begin"],
                        GPU_TRACE_RECORD_WORD_COUNT))):
            raise ValueError("GPU trace ring has an invalid committed record")
        frame_id = _uint64_words(record[4], record[5])
        generation = _uint64_words(record[6], record[7])
        domain_tag = _uint64_words(record[8], record[9])
        token = _uint64_words(record[10], record[11])
        observation_timestamp_us = _uint64_words(record[120], record[121])
        if (frame_id == 0 or domain_tag == 0 or token == 0 or
                record[18] == 0 or record[19] == 0 or
                record[20] == 0 or record[21] == 0):
            raise ValueError("GPU trace record has empty identity or dimensions")
        if (observation_timestamp_us == 0 or
                (previous_observation_timestamp_us != 0 and
                 observation_timestamp_us < previous_observation_timestamp_us)):
            raise ValueError("GPU trace record has an invalid observation timestamp")
        previous_observation_timestamp_us = observation_timestamp_us
        transaction = tuple(record[24:88])
        depth, receipt_valid, optional = _gpu_trace_authenticate_receipt(
            transaction, token, record[14], record[12])
        if record[13] != depth:
            raise ValueError("GPU trace depth disposition disagrees with raw receipt")
        subtitle = _gpu_trace_subtitle_disposition(
            record[14], record[17], depth, receipt_valid, optional, record[16])
        if record[15] == _GPU_TRACE_RETIRED_HELD_DISPOSITION:
            raise ValueError(
                "GPU trace record carries the retired held disposition; "
                "a reuse observes its own frame's text")
        if record[15] != subtitle:
            raise ValueError("GPU trace subtitle disposition disagrees with raw proof")
        identity = tuple(record[88:120])
        suppressed = bool(record[16] & GPU_TRACE_FLAG_SUBTITLE_SUPPRESSED)
        matched = frame_id == matched_frame_id
        observation_without_network = record[14] == GPU_TRACE_WORK_SUBTITLE_OBSERVATION
        text_may_be_given = observation_without_network and (not matched or matched_text_given)
        # A given mask takes the mask network's place: its root asks for an observation
        # without the network.
        if matched and matched_text_given and not observation_without_network:
            raise ValueError("GPU trace matched record asked for the mask network on a given mask")
        if not suppressed:
            if (_uint64_words(*identity[24:26]) != observation_timestamp_us or
                    (subtitle == 2 and not text_may_be_given and identity[2])):
                raise ValueError("GPU trace has a stale or unauthorized text observation")
            validate_subtitle_identity_words(
                struct.pack("<32I", *identity), evidence_frame_id=frame_id, analysis_generation=generation,
                source_width=record[18], source_height=record[19],
                field_width=record[20], field_height=record[21],
                tensor_content=identity[16:20], observation_timestamp_us=_uint64_words(*identity[20:22]),
                given_rows=identity[10:12] if text_may_be_given else None)

        if matched:
            if (generation != analysis_generation or domain_tag != expected_domain_tag or
                    record[18] != source_width or record[19] != source_height or
                    record[20] != field_width or record[21] != field_height or
                    bool(record[16] & GPU_TRACE_FLAG_INPUT_DOMAIN_RESET) !=
                    input_domain_reset):
                raise ValueError("GPU trace matched record disagrees with the dump domain")
            matched_sequence = sequence

        branch_gated = bool(
            record[16] & GPU_TRACE_FLAG_SUBTITLE_BRANCH_GATED)
        records.append({
            "sequence": sequence,
            "ring_slot": slot,
            "frame_id": frame_id,
            "analysis_generation": generation,
            "domain_tag": domain_tag,
            "transaction_token": token,
            "observation_timestamp_us": observation_timestamp_us,
            "submission_class": {
                "value": record[12], "name": _GPU_TRACE_CLASS_NAMES.get(record[12], "invalid")},
            "depth_disposition": {
                "value": record[13], "name": _GPU_TRACE_DEPTH_NAMES.get(record[13], "invalid")},
            "expected_work": {
                "value": record[14], "name": _GPU_TRACE_WORK_NAMES.get(record[14], "invalid")},
            "subtitle_disposition": {
                "value": record[15],
                "name": _GPU_TRACE_SUBTITLE_NAMES.get(record[15], "invalid")},
            "host_subtitle_outcome": {
                "value": record[17],
                "name": _GPU_TRACE_OUTCOME_NAMES.get(record[17], "invalid")},
            "flags": {
                "value": record[16],
                "input_domain_reset": bool(record[16] & GPU_TRACE_FLAG_INPUT_DOMAIN_RESET),
                "dump_forced_at_enqueue": bool(
                    record[16] & GPU_TRACE_FLAG_DUMP_FORCED_AT_ENQUEUE),
                "text_mask_record_submitted": bool(
                    record[16] & GPU_TRACE_FLAG_TEXT_MASK_RECORD_SUBMITTED),
                "subtitle_suppressed": suppressed,
                "subtitle_branch_gated": branch_gated,
            },
            "analysis_source": {"width": record[18], "height": record[19]},
            "field": {"width": record[20], "height": record[21]},
            "matched_dump_frame": matched,
            "transaction_words": list(transaction),
            "text_identity_words": list(identity),
        })
    if matched_sequence == 0:
        raise ValueError("GPU trace ring does not contain the dump's matched frame")
    decoded = {
        "schema": GPU_TRACE_DECODED_SCHEMA,
        "role": "decoded diagnostic history; no rendering authority",
        "ring": {
            "schema": GPU_TRACE_RING_SCHEMA, "tag": GPU_TRACE_RING_TAG,
            "capacity": GPU_TRACE_CAPACITY, "record_words": GPU_TRACE_RECORD_WORD_COUNT,
            "next_sequence": next_sequence, "next_slot": next_slot,
            "committed_count": count, "oldest_sequence": oldest_sequence,
        },
        "capture_match": {
            "matched_frame_id": matched_frame_id,
            "analysis_generation": analysis_generation,
            "source_width": source_width, "source_height": source_height,
            "field_width": field_width, "field_height": field_height,
            "sequence": matched_sequence,
        },
        "records": records,
    }
    return {
        "record_count": count,
        "oldest_sequence": oldest_sequence,
        "next_sequence": next_sequence,
        "matched_sequence": matched_sequence,
        "decoded": decoded,
    }


def _verify_gpu_trace_artifacts(
        dump_dir: Any, manifest: Dict[str, Any], *,
        input_region: Dict[str, Any], field_width: int, field_height: int) -> Dict[str, Any]:
    import json

    summary = manifest["gpu_trace"]
    if summary["available"] is not True:
        return {"available": False}
    artifacts = manifest["artifacts"]
    raw = _read_hashed_artifact(dump_dir, artifacts, "gpu_trace_ring.u32")
    decoded_payload = _read_hashed_artifact(dump_dir, artifacts, "gpu_trace.json")
    contract_payload = _read_hashed_artifact(
        dump_dir, artifacts, "gpu_trace_contract.json")
    try:
        decoded_document = json.loads(decoded_payload.decode("utf-8"))
        contract_document = json.loads(contract_payload.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("GPU trace JSON artifact is malformed") from error
    validate_gpu_trace_contract_document(contract_document)
    expected_domain = _gpu_trace_domain_tag(
        input_region, manifest.get("color_mode"), field_width, field_height)
    ring = validate_gpu_trace_ring(
        raw,
        matched_frame_id=_uint64(
            manifest.get("matched_frame_id"), "dump manifest matched frame id"),
        analysis_generation=input_region["analysis_generation"],
        source_width=input_region["inference_width"],
        source_height=input_region["inference_height"],
        field_width=field_width,
        field_height=field_height,
        expected_domain_tag=expected_domain,
        input_domain_reset=input_region["input_domain_reset"],
        matched_text_given=_manifest_given_text_rows(manifest) is not None,
    )
    if decoded_document != ring["decoded"]:
        raise ValueError("gpu_trace.json disagrees with the authenticated raw ring")
    for key in ("record_count", "oldest_sequence", "next_sequence", "matched_sequence"):
        if summary.get(key) != ring[key]:
            raise ValueError("dump manifest GPU trace summary disagrees with the raw ring")
    matched_record = next(
        record for record in ring["decoded"]["records"]
        if record["matched_dump_frame"])
    if matched_record["observation_timestamp_us"] != manifest["matched_observation_timestamp_us"]:
        raise ValueError("GPU trace matched source observation timestamp disagrees with dump")
    return {
        "available": True,
        "record_count": ring["record_count"],
        "oldest_sequence": ring["oldest_sequence"],
        "next_sequence": ring["next_sequence"],
        "matched_sequence": ring["matched_sequence"],
        "source_closure_sha256": GPU_TRACE_SOURCE_CLOSURE_SHA256,
        "matched_record": matched_record,
        "records": ring["decoded"]["records"],
    }


def _gpu_trace_depth_owner(
        records: Any, matched: Dict[str, Any]) -> Dict[str, Any] | None:
    """Return the record whose depth a matched reuse keeps, when the ring still proves it.

    Walking back from the reuse over the reuses before it reaches the completion that inferred
    the kept depth. A ring that has wrapped past that completion, or a predecessor whose
    receipt does not authenticate an infer in the same analysis domain, proves no owner.
    """
    index = next(position for position, row in enumerate(records)
                 if row["sequence"] == matched["sequence"])
    for row in reversed(records[:index]):
        if row["depth_disposition"]["name"] == "reuse":
            continue
        if (row["depth_disposition"]["name"] == "infer" and
                row["domain_tag"] == matched["domain_tag"]):
            return row
        return None
    return None
