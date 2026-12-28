"""Network-identity rules of a depth-coordinate-v2 dump: DUMP_FORMAT.md, Network identity."""

from __future__ import annotations

import re
from typing import Any, Dict

try:
    from . import depth_coordinate_v2_contract as coordinate_contract
    from . import prod_zipdepth_convex2x as convex2x_contract
    from .dump_contract_schema import _PRODUCTION_CALIBRATION, _float32, _is_sha256_hex
except ImportError:  # Direct script/module loading from tools/sbsbench.
    import depth_coordinate_v2_contract as coordinate_contract  # type: ignore
    import prod_zipdepth_convex2x as convex2x_contract  # type: ignore
    from dump_contract_schema import _PRODUCTION_CALIBRATION, _float32, _is_sha256_hex  # type: ignore

_RAW_MODEL_PROVENANCE_KEYS = {
    "schema", "binding", "depth_model", "depth_model_url", "onnx_sha256", "preprocess_profile",
    "preprocess_source_closure_sha256", "raw_depth_sha256", "model_input_sha256", "model_input_shape_sha256",
}
_COMPOSITE_RUNTIME_PROVENANCE_KEYS = {
    "schema", "runtime", "model", "onnx_sha256", "embedded_dav2_onnx_sha256",
    "zipdepth_checkpoint_sha256", "guidance_preprocess_source_closure_sha256",
    "engine_recipe", "engine_artifact", "active_engine_manifest",
}
# The digest in raw_model_provenance and the file whose bytes it is of.
_NETWORK_FILES = {
    "raw_depth_sha256": "raw_depth.f32",
    "model_input_sha256": "model_input.f32",
    "model_input_shape_sha256": "model_input_shape.json",
}


def composite_engine_filename_matches(engine_name: Any, model: str, recipe: str) -> bool:
    """Whether this is the name, never a path, that the host gives a built engine of the joined network."""
    return isinstance(engine_name, str) and re.fullmatch(
        re.escape(f"{model}.{recipe}.") + r"cache-[0-9a-f]{64}\.engine", engine_name) is not None


def validate_composite_runtime_provenance(
        value: Any, *, expected_dav2_onnx_sha256: str | None = None,
        expected_preprocess_source_closure_sha256: str | None = None) -> Dict[str, Any]:
    """Authenticate schema-2 fused runtime evidence against the frozen production contract."""

    if not isinstance(value, dict) or set(value) != _COMPOSITE_RUNTIME_PROVENANCE_KEYS:
        raise ValueError(
            "dump_manifest.json lacks exact schema-2 fused composite runtime provenance")
    contract = convex2x_contract.load_contract()
    sources = contract["sources"]
    fused = sources["fused_onnx"]
    dav2_sha256 = str(sources["dav2"]["onnx_sha256"])
    model = str(fused["logical_model"])
    engine_recipe = str(contract["tensorrt"]["engine_recipe"])
    if (value.get("schema") != int(contract["schema"]) or
            value.get("runtime") != "dav2_zipdepth_convex2x_composite" or
            value.get("model") != model or
            value.get("onnx_sha256") != str(fused["sha256"]) or
            value.get("embedded_dav2_onnx_sha256") != dav2_sha256 or
            value.get("zipdepth_checkpoint_sha256") != str(sources["zipdepth"]["checkpoint_sha256"]) or
            value.get("guidance_preprocess_source_closure_sha256") !=
            _PRODUCTION_CALIBRATION.preprocess.source_closure_sha256 or
            value.get("engine_recipe") != engine_recipe or
            not composite_engine_filename_matches(value.get("engine_artifact"), model, engine_recipe) or
            value.get("active_engine_manifest") != f"{model}.active-engine.json"):
        raise ValueError(
            "dump_manifest.json has unauthenticated schema-2 fused composite runtime provenance")
    if (expected_dav2_onnx_sha256 is not None and
            dav2_sha256 != expected_dav2_onnx_sha256):
        raise ValueError(
            "dump_manifest.json fused composite does not embed the captured DAV2 model")
    if (expected_preprocess_source_closure_sha256 is not None and
            value["guidance_preprocess_source_closure_sha256"] !=
            expected_preprocess_source_closure_sha256):
        raise ValueError(
            "dump_manifest.json fused composite does not bind the captured preprocess closure")
    return dict(value)


def validate_network_identity(document: Dict[str, Any], artifacts: Dict[str, Any]) -> None:
    """The network and its preprocessing are calibrated ones, and the manifest binds the network's files to them.

    A model name or a download address identifies a configuration, not the bytes that answered.
    Only the digest of the network together with those of its files does.
    """
    proof = document.get(coordinate_contract.CAPTURE_PROVENANCE_KEY)
    if (not isinstance(proof, dict) or set(proof) != _RAW_MODEL_PROVENANCE_KEYS or
            proof["schema"] != coordinate_contract.CAPTURE_PROVENANCE_SCHEMA or
            proof["binding"] != coordinate_contract.CAPTURE_PROVENANCE_BINDING):
        raise ValueError("dump_manifest.json has an unknown raw_model_provenance")
    live = document["config"]["live_effective"]
    if not (proof["depth_model"] == document.get("depth_model") == live["depth_model"] and
            proof["depth_model_url"] == live["depth_model_url"]):
        raise ValueError("raw_model_provenance names another network than the configuration")
    calibration = (
        coordinate_contract.find_model_calibration(
            proof["depth_model"], proof["depth_model_url"], proof["onnx_sha256"])
        if all(isinstance(proof[key], str) for key in ("depth_model", "depth_model_url", "onnx_sha256")) else None)
    if calibration is None:
        raise ValueError("raw_model_provenance names no calibrated network")
    if (proof["preprocess_profile"] != calibration.preprocess.profile or
            proof["preprocess_source_closure_sha256"] != calibration.preprocess.source_closure_sha256):
        raise ValueError("raw_model_provenance names no calibrated preprocessing")
    for key, name in _NETWORK_FILES.items():
        if not _is_sha256_hex(proof[key]) or proof[key] != artifacts[name]["sha256"]:
            raise ValueError(f"raw_model_provenance does not bind {name}")
    validate_composite_runtime_provenance(
        document.get("composite_runtime_provenance"),
        expected_dav2_onnx_sha256=calibration.onnx_sha256,
        expected_preprocess_source_closure_sha256=calibration.preprocess.source_closure_sha256)


def validate_model_input_shape_document(document: Any, width: int, height: int) -> None:
    """Check ``model_input_shape.json``: the network's input is that of the calibrated preprocessing."""
    expected = _PRODUCTION_CALIBRATION.preprocess
    if document != {
            "schema": expected.model_input_schema, "stage": expected.stage, "dtype": expected.dtype,
            "layout": expected.layout, "channels": list(expected.channels), "width": width, "height": height,
            "imagenet_mean": [_float32(value) for value in expected.imagenet_mean],
            "imagenet_std": [_float32(value) for value in expected.imagenet_std]}:
        raise ValueError("model_input_shape.json is not the calibrated input of this size")
