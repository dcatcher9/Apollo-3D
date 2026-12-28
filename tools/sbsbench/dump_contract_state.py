"""Reader for the depth state of a depth-coordinate-v2 dump."""

from __future__ import annotations

from typing import Any, Dict

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore

try:
    from .dump_contract_schema import (
        V2_STATE_DUMP_SCHEMA, _CONTRACT, _CONTRACT_TAG, _FIELD_LIMITS, _STATE_FIELDS, _finite_number, _float32,
        _uint32, _uint64_words,
    )
except ImportError:  # Direct script/module loading from tools/sbsbench.
    from dump_contract_schema import (  # type: ignore
        V2_STATE_DUMP_SCHEMA, _CONTRACT, _CONTRACT_TAG, _FIELD_LIMITS, _STATE_FIELDS, _finite_number, _float32,
        _uint32, _uint64_words,
    )

# What the host allows a setting to be off by, in percent of the picture's width.
_SETTING_TOLERANCE = 1.0e-4


def _exact_float32(value: Any, label: str) -> float:
    result = _finite_number(value, label)
    if _float32(result) != result:
        raise ValueError(f"{label} must be a float32 written out in full")
    return result


def validate_depth_setting(in_front: Any, behind: Any, window: Any, label: str) -> tuple[float, float, float]:
    """Check one depth setting: In front and Behind in percent of the width, and a small window's multiplier."""
    in_front = _exact_float32(in_front, f"{label} in front")
    behind = _exact_float32(behind, f"{label} behind")
    window = _exact_float32(window, f"{label} window multiplier")
    if (in_front < 0.0 or behind < 0.0 or
            behind > _FIELD_LIMITS.setting_behind_maximum + _SETTING_TOLERANCE or
            in_front + behind > _FIELD_LIMITS.setting_total_maximum + _SETTING_TOLERANCE or
            not 1.0 <= window <= _FIELD_LIMITS.window_multiplier_maximum):
        raise ValueError(f"{label} is outside the range of the depth setting")
    return in_front, behind, window


def validate_v2_state_document(document: Any) -> Dict[str, Any]:
    """Check ``v2_state.json``: the record of a usable depth, by the names of the coordinate contract."""
    if not isinstance(document, dict) or set(document) != {
            "schema", "coordinate_contract", "source", "capture", "named_values"}:
        raise ValueError("v2_state.json has an unknown layout")
    if document["schema"] != V2_STATE_DUMP_SCHEMA:
        raise ValueError("v2_state.json has an unknown serialization schema")
    shader = coordinate_contract.SHADER_IMPLEMENTATION
    if document["coordinate_contract"] != {
            "schema": coordinate_contract.CONTRACT_SCHEMA,
            "tag": _CONTRACT_TAG,
            "state_word_count": len(_STATE_FIELDS),
            "source_closure_schema": shader.source_closure_schema,
            "source_compile_flags": shader.source_compile_flags,
            "source_macro_count": shader.source_macro_count,
            "source_closure_sha256": shader.source_closure_sha256}:
        raise ValueError("v2_state.json does not bind the current depth-coordinate-v2 contract")
    if any(document[key] != _CONTRACT["v2_state"][key] for key in ("source", "capture")):
        raise ValueError("v2_state.json has unknown capture semantics")

    named = document["named_values"]
    if not isinstance(named, dict) or set(named) != {field["name"] for field in _STATE_FIELDS}:
        raise ValueError("v2_state.json does not hold the contract's state words")
    values = {
        name: (_uint32 if kind == "uint32" else _exact_float32)(named[name], f"v2_state.json {name}")
        for name, kind in ((field["name"], field["type"]) for field in _STATE_FIELDS)}
    clock = _uint64_words(values["clock_low"], values["clock_high"])
    if values["tag"] != _CONTRACT_TAG or values["authorised"] != _CONTRACT_TAG or clock == 0 or not (
            values["scale"] > 0.0):
        raise ValueError("v2_state.json is not the record of a usable depth")
    setting = validate_depth_setting(values["in_front"], values["behind"], values["window"], "v2_state.json setting")
    return {"setting": setting, "observation_timestamp_us": clock, "values": values}
