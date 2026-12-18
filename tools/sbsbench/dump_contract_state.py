"""Readers for the parallax state and frame-statistics documents of a depth-coordinate-v2 dump."""

from __future__ import annotations

import math
import struct
from typing import Any, Dict

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore

try:
    from .dump_contract_schema import (
        V2_FRAME_STATS_DUMP_SCHEMA, V2_STATE_DUMP_SCHEMA, _CONTRACT, _CONTRACT_TAG, _DECODED_FLOAT_KEYS,
        _DECODED_KEYS, _DEFAULTS, _FRAME_STATS_FIELDS, _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE,
        _STATE_CONSTANT_KEYS, _STATE_FIELDS, _STATE_ROOT_KEYS, _calibration_revision, _display_budget_for_mode,
        _finite_float32, _finite_number, _float32, _float32_bits, _same_serialized_number, _uint32, _uint32_words,
        _uint64_words, _within_absolute_tolerance, adaptation_semantics_for_mode, v2_state_constant_float32,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # type: ignore
        V2_FRAME_STATS_DUMP_SCHEMA, V2_STATE_DUMP_SCHEMA, _CONTRACT, _CONTRACT_TAG, _DECODED_FLOAT_KEYS,
        _DECODED_KEYS, _DEFAULTS, _FRAME_STATS_FIELDS, _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE,
        _STATE_CONSTANT_KEYS, _STATE_FIELDS, _STATE_ROOT_KEYS, _calibration_revision, _display_budget_for_mode,
        _finite_float32, _finite_number, _float32, _float32_bits, _same_serialized_number, _uint32, _uint32_words,
        _uint64_words, _within_absolute_tolerance, adaptation_semantics_for_mode, v2_state_constant_float32,
    )


def camera_center_integrity_bits(
        center: float, inverse_scale: float, convergence_curve: float, revision: int,
        joint_plane_mode: int = 3) -> int:
    """Mirror the authenticated SM5 uint32 checksum over the latched camera center."""

    words = (
        struct.unpack("<I", struct.pack("<f", center))[0],
        struct.unpack("<I", struct.pack("<f", inverse_scale))[0],
        struct.unpack("<I", struct.pack("<f", convergence_curve))[0],
        revision,
    )
    checksum = 0
    for word in words:
        checksum = ((checksum ^ word) * 16777619) & 0xFFFFFFFF
    checksum = ((checksum ^ joint_plane_mode) * 16777619) & 0xFFFFFFFF
    return checksum


def camera_center_integrity_for_state_values(values: Dict[str, Any]) -> int:
    """Seal the complete generated tuple; mode 3 includes all sixteen controller-tail words."""
    checksum = camera_center_integrity_bits(
        values["center"], values["inverse_scale"], values["convergence_curve"],
        values["calibration_revision"], values["joint_plane_mode_bits"])
    for descriptor in _STATE_FIELDS[12:]:
        value = values[descriptor["name"]]
        bits = (struct.unpack("<I", struct.pack("<f", value))[0]
                if descriptor["gpu_encoding"] == "float" else int(value))
        checksum = ((checksum ^ bits) * 16777619) & 0xFFFFFFFF
    return checksum


def _validate_adaptive_controller_tail(values: Dict[str, Any]) -> None:
    def clock(name: str) -> int:
        return _uint64_words(values[name + "_low"], values[name + "_high"])

    last = clock("gain_last_observation")
    first = clock("gain_seed_first")
    seed_last = clock("gain_seed_last")
    count = values["gain_seed_count"]
    armed = values["gain_clock_armed"]
    cap = values["gain_display_limit"]
    samples = 1
    limit = _DEFAULTS.direct_container_limit
    pending = _float32_bits(values["gain_pending_floor_ratio_bits"])
    if (armed > 1 or count > samples or
            (values["gain_pending_floor_ratio_bits"] != 0 and (armed != 0 or count != 1 or
             not _DEFAULTS.host_floor_min_ratio <= pending <= _DEFAULTS.host_floor_max_ratio)) or
            values["gain_reserved1"] != 0 or (armed != 0 and last == 0) or
            not 0.0 <= cap <= _float32(limit)):
        raise ValueError("adaptive controller tail has invalid clock, count, reserved words or display budget")
    target_inverse = values["gain_target_inverse_scale"]
    target_nearest = values["gain_target_nearest"]
    no_target = (values["gain_target_zero"] == 0.0 and
                 target_inverse == 0.0 and target_nearest == 0.0)
    try:
        reciprocal_product = _float32(target_inverse * target_nearest)
    except ValueError:
        reciprocal_product = math.inf
    target_valid = (target_inverse > 0.0 and target_nearest > 0.0 and
                    abs(reciprocal_product - 1.0) <= 2.0e-6)
    if (not no_target and not target_valid) or (armed != 0 and not target_valid):
        raise ValueError("adaptive controller tail has an invalid nearest reference or reciprocal")
    if count == 0:
        if (armed != 0 or first != 0 or seed_last != 0 or values["gain_seed_mean_nearest"] != 0.0 or
                values["gain_seed_mean_zero"] != 0.0):
            raise ValueError("adaptive controller tail has nonzero empty seed state")
    elif (first == 0 or seed_last < first or last < seed_last or
          values["gain_seed_mean_nearest"] <= 0.0 or cap <= 0.0 or
          seed_last != first):
        raise ValueError("adaptive controller tail has invalid source-time seed state")


def validate_parallax_state_words(
        words: Any, *, raw_coordinate_scale: float,
        expected_joint_plane_mode: int | None = 3,
        requested_gain: float | None = None) -> Dict[str, Any]:
    """Authenticate the generated 28-word GPU tuple, including the adaptive controller tail.

    ``words`` may be the exact little-endian byte record or a uint32 sequence. Source clocks
    are microseconds; held tuples intentionally need not equal a later request timestamp.
    ``requested_gain`` is retained for caller compatibility; the mode 3 representation
    budget is independent of stream strength.
    """
    if isinstance(words, (bytes, bytearray, memoryview)):
        raw = _uint32_words(words, len(_STATE_FIELDS), "ParallaxState")
    elif isinstance(words, (list, tuple)) and len(words) == len(_STATE_FIELDS):
        raw = tuple(_uint32(value, f"ParallaxState word {index}")
                    for index, value in enumerate(words))
    else:
        raise ValueError("ParallaxState must contain the exact generated uint32 layout")
    scale = _finite_float32(raw_coordinate_scale, "ParallaxState raw coordinate scale")
    if scale <= 0.0:
        raise ValueError("ParallaxState raw coordinate scale must be positive")
    if (expected_joint_plane_mode is not None and
            (isinstance(expected_joint_plane_mode, bool) or
             not isinstance(expected_joint_plane_mode, int) or
             expected_joint_plane_mode != 3)):
        raise ValueError("ParallaxState expected joint plane mode must be adaptive policy identity 3")
    values = {
        descriptor["name"]: (
            _finite_float32(_float32_bits(word), f"ParallaxState {descriptor['name']}")
            if descriptor["gpu_encoding"] == "float" else word)
        for descriptor, word in zip(_STATE_FIELDS, raw)
    }
    mode = values["joint_plane_mode_bits"]
    if (mode != 3 or
            (expected_joint_plane_mode is not None and mode != expected_joint_plane_mode) or
            values["mapping_state_reserved_2"] != 0 or
            values["control_reserved_0"] != 0):
        raise ValueError("ParallaxState has invalid mode or reserved mapping state")
    if values["contract_tag_bits"] != _CONTRACT_TAG:
        raise ValueError("ParallaxState has the wrong contract tag")
    if values["camera_center_integrity_bits"] != camera_center_integrity_for_state_values(values):
        raise ValueError("ParallaxState camera center integrity checksum disagrees")
    _validate_adaptive_controller_tail(values)
    valid = values["frame_valid"]
    if (valid not in (0.0, 1.0) or values["container_scale"] != 1.0 or
            values["convergence_curve"] != _float32(_DEFAULTS.convergence_curve_default) or
            values["renderer_authorization_bits"] != (_CONTRACT_TAG if valid == 1.0 else 0)):
        raise ValueError("ParallaxState violates frame/camera validity semantics")
    revision = _calibration_revision(values["calibration_revision"], "ParallaxState revision")
    inverse = values["inverse_scale"]
    camera_initialized = inverse > 0.0 and revision > 0
    camera_empty = values["center"] == 0.0 and inverse == 0.0
    samples = 1
    if ((valid == 1.0 and values["gain_clock_armed"] != 1) or
            (camera_initialized and values["gain_seed_count"] != samples) or
            (camera_empty and values["gain_seed_count"] >= samples) or
            (valid == 1.0 and not camera_initialized) or
            (valid == 0.0 and not (camera_initialized or camera_empty))):
        raise ValueError("ParallaxState violates frame/camera validity semantics")
    scale = _float32(scale * _DEFAULTS.host_floor_min_ratio)
    if mode == 3 and (
            (camera_initialized and inverse > _float32(1.0 / scale) + 2.0e-6) or
            (values["gain_target_nearest"] != 0.0 and values["gain_target_nearest"] < scale) or
            (values["gain_seed_mean_nearest"] != 0.0 and values["gain_seed_mean_nearest"] < scale)):
        raise ValueError("ParallaxState Host amplitude reference is below the model prior")
    budget = _display_budget_for_mode(requested_gain, mode)
    stored = values["gain_display_limit"]
    if (stored != 0.0 or valid == 1.0) and stored != budget:
        raise ValueError("ParallaxState adaptive representation budget disagrees with the contract")
    return values


def _require_coordinate_binding(value: Any, count_key: str, count: int) -> int:
    shader = coordinate_contract.SHADER_IMPLEMENTATION
    current = {
        "schema": coordinate_contract.CONTRACT_SCHEMA,
        "tag": _CONTRACT_TAG,
        "source_closure_schema": shader.source_closure_schema,
        "source_compile_flags": shader.source_compile_flags,
        "source_macro_count": shader.source_macro_count,
        "source_closure_sha256": shader.source_closure_sha256,
        count_key: count,
    }
    if value != current:
        raise ValueError("dump has an unknown depth-coordinate-v2 contract binding")
    return _CONTRACT_TAG


def validate_v2_state_document(document: Any) -> Dict[str, Any]:
    """Validate one parsed ``v2_state.json`` and return its typed named values."""

    if not isinstance(document, dict) or set(document) != _STATE_ROOT_KEYS:
        raise ValueError("v2_state.json has missing or unknown root fields")
    if document.get("schema") != V2_STATE_DUMP_SCHEMA:
        raise ValueError("v2_state.json has an unknown serialization schema")
    coordinate_tag = _require_coordinate_binding(
        document.get("coordinate_contract"), "state_word_count", len(_STATE_FIELDS))
    if (document.get("source") != _CONTRACT["v2_state"]["source"] or
            document.get("capture") != _CONTRACT["v2_state"]["capture"] or
            document.get("wire_contract") != (
                "authenticated live Host-SBS renderer input; not a client wire contract")):
        raise ValueError("v2_state.json has unknown capture semantics")
    mode_view = document.get("decoded")
    decoded_mode = mode_view.get("joint_plane_mode") if isinstance(mode_view, dict) else None
    if (isinstance(decoded_mode, bool) or not isinstance(decoded_mode, int) or
            decoded_mode != 3):
        raise ValueError("v2_state.json has an invalid joint plane mode")
    gain_unit = "coordinate unit"
    accepted_units = (
        {
            "coordinate": "dimensionless canonical coordinate derived from raw depth",
            "gain": f"one-eye source-U per {gain_unit}",
            "parallax": "signed one-eye source-U",
        },
        {
            "coordinate": "dimensionless canonical coordinate derived from raw depth",
            "gain": f"one-eye full-source-U per {gain_unit}",
            "parallax": "signed one-eye full-source-U",
        },
        {
            "coordinate": "dimensionless canonical coordinate derived from raw depth",
            "gain": f"one-eye ROI-local source-U per {gain_unit}",
            "parallax": (
                "signed one-eye ROI-local source-U; full-source renderer authority "
                "additionally requires depth_input_region embedding"),
        },
    )
    if document.get("units") not in accepted_units:
        raise ValueError("v2_state.json has unknown units")
    if document.get("adaptation_semantics") != adaptation_semantics_for_mode(decoded_mode):
        raise ValueError("v2_state.json has unknown adaptation semantics")

    constants = document.get("constants")
    if not isinstance(constants, dict) or set(constants) != _STATE_CONSTANT_KEYS:
        raise ValueError("v2_state.json has an invalid constants object")
    native_constants = {
        key: v2_state_constant_float32(document, key)
        for key in _STATE_CONSTANT_KEYS
    }
    expected_defaults = {
        "collapse_abs_epsilon": _DEFAULTS.collapse_abs_epsilon,
        "gain_per_pop": _DEFAULTS.gain_per_pop,
        "reference_pop_strength": _DEFAULTS.reference_pop_strength,
        "reference_gain_at_reference_pop":
            _DEFAULTS.gain_per_pop * _DEFAULTS.reference_pop_strength,
        "direct_container_limit": _DEFAULTS.direct_container_limit,
        "max_horizontal_slope": _DEFAULTS.max_horizontal_slope,
        "max_vertical_shear": _DEFAULTS.max_vertical_shear,
        "vertical_majorant_share": _DEFAULTS.vertical_majorant_share,
        "convergence_curve_default": _DEFAULTS.convergence_curve_default,
    }
    if any(_float32(constants.get(key)) != _float32(value)
           for key, value in expected_defaults.items()):
        raise ValueError("v2_state.json constants disagree with the generated contract")
    if (native_constants["raw_coordinate_scale"] <= 0.0 or
            native_constants["requested_gain"] <= 0.0 or
            native_constants["requested_pop_strength"] <= 0.0):
        raise ValueError("v2_state.json has invalid runtime constants")
    native_requested_gain = _float32(
        native_constants["requested_pop_strength"] *
        _float32(_DEFAULTS.gain_per_pop)
    )
    if not _within_absolute_tolerance(
            native_constants["requested_gain"],
            native_requested_gain,
            _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE):
        raise ValueError("v2_state.json requested gain disagrees with requested pop")

    fields = document.get("fields")
    named = document.get("named_values")
    expected_names = [field["name"] for field in _STATE_FIELDS]
    if (not isinstance(fields, list) or len(fields) != len(_STATE_FIELDS) or
            not isinstance(named, dict) or set(named) != set(expected_names)):
        raise ValueError("v2_state.json does not contain the exact state layout")
    typed: Dict[str, Any] = {}
    for index, (serialized, descriptor) in enumerate(zip(fields, _STATE_FIELDS)):
        expected_type = ("float32" if descriptor["gpu_encoding"] == "float" else
                         "uint32-bitcast")
        if (not isinstance(serialized, dict) or
                set(serialized) != {"index", "name", "type", "value"} or
                serialized.get("index") != index or
                serialized.get("name") != descriptor["name"] or
                serialized.get("type") != expected_type):
            raise ValueError(f"v2_state.json field {index} has unknown semantics")
        value = serialized.get("value")
        if descriptor["gpu_encoding"] == "float":
            serialized_value = _finite_number(
                value, f"v2_state.json field {index}")
            value = _finite_float32(
                serialized_value, f"v2_state.json field {index}")
            serialized_named_value = _finite_number(
                named.get(descriptor["name"]),
                f"v2_state.json named_values.{descriptor['name']}",
            )
            _finite_float32(
                serialized_named_value,
                f"v2_state.json named_values.{descriptor['name']}",
            )
            # These two JSON fields are redundant serializations of one native word.
            # Compare their serialized values exactly before using the float32 word.
            named_matches = _same_serialized_number(
                serialized_named_value, serialized_value)
        else:
            value = _uint32(value, f"v2_state.json field {index}")
            named_matches = (
                _uint32(
                    named.get(descriptor["name"]),
                    f"v2_state.json named_values.{descriptor['name']}",
                ) == value
            )
        if not named_matches:
            raise ValueError(f"v2_state.json field {index} disagrees with named_values")
        typed[descriptor["name"]] = value
    _calibration_revision(
        typed["calibration_revision"],
        "v2_state.json state calibration_revision",
    )
    if typed["contract_tag_bits"] != coordinate_tag:
        raise ValueError("v2_state.json state words have the wrong contract tag")
    expected_camera_integrity = camera_center_integrity_for_state_values(typed)
    if typed["camera_center_integrity_bits"] != expected_camera_integrity:
        raise ValueError("v2_state.json camera center integrity checksum disagrees")
    expected_authorization = coordinate_tag if typed["frame_valid"] > 0.5 else 0
    if typed["renderer_authorization_bits"] != expected_authorization:
        raise ValueError("v2_state.json renderer authorization disagrees with frame validity")
    if (typed["joint_plane_mode_bits"] != 3 or
            typed["joint_plane_mode_bits"] != decoded_mode or
            typed["mapping_state_reserved_2"] != 0):
        raise ValueError("v2_state.json has nonzero reserved mapping state")
    _validate_adaptive_controller_tail(typed)
    minimum = _float32(native_constants["raw_coordinate_scale"] * _DEFAULTS.host_floor_min_ratio)
    if decoded_mode == 3 and (
            (typed["inverse_scale"] > 0.0 and
             typed["inverse_scale"] > _float32(1.0 / minimum) + 2.0e-6) or
            (typed["gain_target_nearest"] != 0.0 and
             typed["gain_target_nearest"] < minimum) or
            (typed["gain_seed_mean_nearest"] != 0.0 and
             typed["gain_seed_mean_nearest"] < minimum)):
        raise ValueError("v2_state.json Host amplitude reference is below the model prior")
    budget = _display_budget_for_mode(native_constants["requested_gain"], decoded_mode)
    stored_budget = typed["gain_display_limit"]
    if ((stored_budget != 0.0 or typed["frame_valid"] == 1.0) and
            stored_budget != budget):
        raise ValueError("v2_state.json adaptive representation budget disagrees with stream strength")

    decoded = document.get("decoded")
    if not isinstance(decoded, dict) or set(decoded) != _DECODED_KEYS:
        raise ValueError("v2_state.json has an invalid decoded object")
    if not isinstance(decoded.get("frame_valid"), bool) or not isinstance(
            decoded.get("camera_valid"), bool):
        raise ValueError("v2_state.json decoded validity fields must be boolean")
    if (typed["frame_valid"] not in (0.0, 1.0) or
            decoded["frame_valid"] != (typed["frame_valid"] > 0.5)):
        raise ValueError("v2_state.json has an invalid or inconsistent frame_valid flag")
    _calibration_revision(
        decoded.get("calibration_revision"),
        "v2_state.json decoded.calibration_revision",
    )
    for key in ("contract_tag", "camera_center_integrity_bits",
                "renderer_authorization_bits"):
        _uint32(decoded.get(key), f"v2_state.json decoded.{key}")
    native_decoded = {
        key: _finite_float32(
            decoded.get(key), f"v2_state.json decoded.{key}")
        for key in ("requested_gain", "requested_pop_strength", "latched_scale",
                    "convergence_curve", "container_scale", "effective_gain")
    }
    camera_valid = (
        typed["inverse_scale"] > 0.0 and typed["calibration_revision"] > 0)
    native_latched_scale = (
        _float32(1.0 / _float32(typed["inverse_scale"]))
        if camera_valid else 0.0)
    expected_decoded = {
        "calibration_revision": typed["calibration_revision"],
        "contract_tag": coordinate_tag,
        "requested_gain": constants["requested_gain"],
        "requested_pop_strength": constants["requested_pop_strength"],
        "camera_valid": camera_valid,
        "latched_scale": native_latched_scale,
        "convergence_curve": typed["convergence_curve"],
        "container_scale": typed["container_scale"],
        "effective_gain": constants["requested_gain"] if decoded["frame_valid"] else 0.0,
        "camera_center_integrity_bits": expected_camera_integrity,
        "renderer_authorization_bits": expected_authorization,
        "joint_plane_mode": typed["joint_plane_mode_bits"],
    }
    # These are redundant decoded views of authenticated words/constants, not
    # independent measurements.  Require their canonical values exactly so a
    # pair of permissive comparisons cannot bridge an invalid state word to a
    # plausible decoded value.
    if any(
        (not _same_serialized_number(decoded.get(key), value)
         if key in _DECODED_FLOAT_KEYS else decoded.get(key) != value)
        for key, value in expected_decoded.items()
    ):
        raise ValueError("v2_state.json decoded values disagree with the state words")
    convergence_valid = (
        typed["convergence_curve"] == _DEFAULTS.convergence_curve_default)
    if (typed["container_scale"] != 1.0 or
            not convergence_valid or
            native_decoded["effective_gain"] < 0.0 or
            native_decoded["effective_gain"] >
            native_decoded["requested_gain"] + 1.0e-7 or
            (decoded["frame_valid"] and not decoded["camera_valid"]) or
            ((
                (camera_valid and typed["gain_seed_count"] != 1) or
                (not camera_valid and typed["gain_seed_count"] >= 1) or
                (decoded["frame_valid"] and typed["gain_clock_armed"] != 1))) or
            (not decoded["camera_valid"] and (
                typed["center"] != 0.0 or typed["inverse_scale"] != 0.0 or
                typed["convergence_curve"] !=
                _DEFAULTS.convergence_curve_default))):
        raise ValueError("v2_state.json decoded safety state is out of range")
    return typed


def validate_v2_frame_stats_document(document: Any) -> Dict[str, float]:
    """Validate one parsed ``v2_frame_stats.json`` under its independent schema."""

    expected_root = {"schema", "coordinate_contract", "source", "named_values"}
    if not isinstance(document, dict) or set(document) != expected_root:
        raise ValueError("v2_frame_stats.json has missing or unknown root fields")
    if document.get("schema") != V2_FRAME_STATS_DUMP_SCHEMA:
        raise ValueError("v2_frame_stats.json has an unknown serialization schema")
    _require_coordinate_binding(
        document.get("coordinate_contract"),
        "frame_stats_word_count",
        len(_FRAME_STATS_FIELDS),
    )
    if document.get("source") != _CONTRACT["frame_stats"]["source"]:
        raise ValueError("v2_frame_stats.json has an unknown source")
    named = document.get("named_values")
    names = [field["name"] for field in _FRAME_STATS_FIELDS]
    if not isinstance(named, dict) or set(named) != set(names):
        raise ValueError("v2_frame_stats.json does not contain the exact stats layout")
    values = {name: _finite_float32(named[name], f"v2_frame_stats.json {name}")
              for name in names}
    if values["valid"] not in (0.0, 1.0):
        raise ValueError("v2_frame_stats.json valid must be zero or one")
    valid_count = values["valid_count"]
    texel_count = values["texel_count"]
    if (valid_count < 0.0 or texel_count <= 0.0 or valid_count > texel_count or
            valid_count != math.floor(valid_count) or
            texel_count != math.floor(texel_count) or
            values["population_std"] < 0.0):
        raise ValueError("v2_frame_stats.json has invalid counts or spread")
    if values["valid"] > 0.5:
        if (valid_count != texel_count or values["maximum"] < values["minimum"]):
            raise ValueError("v2_frame_stats.json valid statistics are inconsistent")
    elif any(values[key] != 0.0 for key in
             ("mean", "population_std", "minimum", "maximum")):
        raise ValueError("v2_frame_stats.json invalid statistics must be canonical zero")
    if values["percentile_valid"] not in (0.0, 1.0):
        raise ValueError("v2_frame_stats.json percentile validity must be zero or one")
    if values["percentile_valid"] == 1.0:
        if (values["valid"] != 1.0 or values["percentile_bin_width"] < 0.0 or
                not values["minimum"] <= values["percentile_low"] <=
                values["percentile_high"] <= values["maximum"]):
            raise ValueError("v2_frame_stats.json quantile statistics are inconsistent")
    elif any(values[key] != 0.0 for key in
             ("percentile_low", "percentile_high", "percentile_bin_width")):
        raise ValueError("v2_frame_stats.json unavailable quantiles must be canonical zero")
    return values


def _validate_v2_state_manifest_summary(value: Any) -> Dict[str, Any]:
    expected_keys = _DECODED_KEYS | {"raw_coordinate_scale"}
    if not isinstance(value, dict) or set(value) != expected_keys:
        raise ValueError("dump_manifest.json has an invalid V2 state summary")
    if (value.get("frame_valid") is not True or
            value.get("camera_valid") is not True):
        raise ValueError("dump_manifest.json has an invalid V2 state summary")
    _calibration_revision(
        value.get("calibration_revision"),
        "dump_manifest.json V2 state calibration_revision")
    for key in ("contract_tag", "camera_center_integrity_bits",
                "renderer_authorization_bits", "joint_plane_mode"):
        _uint32(value.get(key), f"dump_manifest.json V2 state {key}")
    native_value = {
        key: _finite_float32(
            value.get(key), f"dump_manifest.json V2 state {key}")
        for key in ("requested_gain", "requested_pop_strength", "latched_scale",
                    "convergence_curve", "container_scale", "effective_gain",
                    "raw_coordinate_scale")
    }
    native_requested_gain = _float32(
        native_value["requested_pop_strength"] *
        _float32(_DEFAULTS.gain_per_pop)
    )
    if (value["contract_tag"] != _CONTRACT_TAG or
            value["renderer_authorization_bits"] != _CONTRACT_TAG or
            value["calibration_revision"] == 0 or
            native_value["requested_gain"] <= 0.0 or
            native_value["requested_pop_strength"] <= 0.0 or
            native_value["effective_gain"] <= 0.0 or
            native_value["raw_coordinate_scale"] <= 0.0 or
            not _within_absolute_tolerance(
                native_value["requested_gain"], native_requested_gain,
                _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE) or
            not _within_absolute_tolerance(
                native_value["effective_gain"],
                native_value["requested_gain"],
                _REQUESTED_GAIN_AUTHENTICATION_TOLERANCE) or
            value["joint_plane_mode"] != 3 or
            native_value["latched_scale"] <= 0.0 or
            native_value["convergence_curve"] !=
            _float32(_DEFAULTS.convergence_curve_default) or
            native_value["container_scale"] != 1.0):
        raise ValueError("dump_manifest.json has an invalid V2 state summary")
    return value
