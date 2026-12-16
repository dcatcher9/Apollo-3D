#!/usr/bin/env python3
"""Export the frozen production DAV2 + ZipDepth convex-2x TensorRT artifact.

The script writes its ONNX and TensorRT products to the output directory it
is given. The released fused ONNX is checked in under
``src_assets/windows/assets``; an export must reproduce it byte for byte.
Source identities and the fixed point-profile order come from
``contracts/prod-zipdepth-convex2x-v2.json``; callers cannot silently substitute
another DAV2 graph, ZipDepth commit, or checkpoint under the production name.
"""

from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from typing import Sequence

import numpy as np
import onnx
from onnx import TensorProto, compose, helper, numpy_helper, shape_inference, version_converter


SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import prod_zipdepth_convex2x as contract_api  # noqa: E402
import prod_zipdepth_tuning as tuning  # noqa: E402


EXPORTER_NAME = "apollo-prod-zipdepth-convex2x-exporter"
EXPORTER_VERSION = "3"
RAW_BRANCH_EXPORTER_VERSION = "2"
OPSET_VERSION = 18
RAW_BRANCH_FILENAME = "zipdepth_mask_convex2x_dynamic_opset18.raw.onnx"
BRANCH_FILENAME = "zipdepth_mask_convex2x_dynamic_opset18.onnx"
FUSED_FILENAME = "prod_dav2_zipdepth_c2x_high_opset18.onnx"
TUNED_ZIPDEPTH_STATE_FILENAME = "zipdepth_tuned_state.pth"
PLAN_FILENAME = "prod_dav2_zipdepth_c2x_high_25_profiles.plan"
MODEL_OPTIMIZATION_RECIPE = (
    "zipdepth-selective-fp16-project-before-resize-dense-group4-v1"
)

_ZIP_FEATURE_FIRST = "node_Conv_423"
_ZIP_FEATURE_LAST = "node_conv2d_39"
_ZIP_INTERNAL_FLOAT_CAST = "node_convert_element_type_default"
_ZIP_CONVEX_TAIL = (
    "node_view_2",
    "node_softmax_1",
    "node_unsqueeze_10",
    "node_pad",
    "node_Conv_455",
    "node_unsqueeze_11",
    "node_mul_587",
    "node_sum_1",
    "node_convolution",
    "node_select_18",
    "node_relu_27",
)
_ZIP_GROUP96_NODES = ("node_Conv_426", "node_Conv_427", "node_Conv_429")
_ZIP_PROJECT_BEFORE_RESIZE = (
    {
        "label": "fuse3",
        "resize": "node_upsample_bilinear2d",
        "projection": "node_Conv_442",
        "size_concat": "node_Concat_211",
        "weight": "decoder.fuse3.proj_low.weight",
        "low_input": "relu_21",
        "old_resize_output": "upsample_bilinear2d",
        "final_output": "conv2d_31",
        "input_channels": 288,
        "output_channels": 192,
    },
    {
        "label": "fuse2",
        "resize": "node_upsample_bilinear2d_1",
        "projection": "node_Conv_444",
        "size_concat": "node_Concat_235",
        "weight": "decoder.fuse2.proj_low.weight",
        "low_input": "relu_22",
        "old_resize_output": "upsample_bilinear2d_1",
        "final_output": "conv2d_33",
        "input_channels": 192,
        "output_channels": 144,
    },
    {
        "label": "fuse1",
        "resize": "node_upsample_bilinear2d_2",
        "projection": "node_Conv_446",
        "size_concat": "node_Concat_259",
        "weight": "decoder.fuse1.proj_low.weight",
        "low_input": "relu_23",
        "old_resize_output": "upsample_bilinear2d_2",
        "final_output": "conv2d_35",
        "input_channels": 144,
        "output_channels": 96,
    },
    {
        "label": "fuse_half",
        "resize": "node_upsample_bilinear2d_3",
        "projection": "node_Conv_450",
        "size_concat": "node_Concat_283",
        "weight": "decoder.fuse_half.proj_low.weight",
        "low_input": "relu_24",
        "old_resize_output": "upsample_bilinear2d_3",
        "final_output": "conv2d_37",
        "input_channels": 96,
        "output_channels": 32,
    },
)
_ZIP_DENSE_GROUP4 = (
    ("node_Conv_437", "encoder.cross_scale.low_to_high.weight", (192, 96, 1, 1)),
    ("node_Conv_438", "encoder.cross_scale.high_to_low.weight", (384, 48, 1, 1)),
    ("node_Conv_441", "decoder.fuse3.proj_high.weight", (192, 48, 1, 1)),
    ("node_Conv_442", "decoder.fuse3.proj_low.weight", (192, 72, 1, 1)),
    ("node_Conv_443", "decoder.fuse2.proj_high.weight", (144, 24, 1, 1)),
    ("node_Conv_444", "decoder.fuse2.proj_low.weight", (144, 48, 1, 1)),
    ("node_Conv_445", "decoder.fuse1.proj_high.weight", (96, 12, 1, 1)),
    ("node_Conv_446", "decoder.fuse1.proj_low.weight", (96, 36, 1, 1)),
    ("node_Conv_449", "decoder.fuse_half.proj_high.weight", (32, 6, 1, 1)),
    ("node_Conv_450", "decoder.fuse_half.proj_low.weight", (32, 24, 1, 1)),
)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def file_record(path: Path) -> dict[str, object]:
    return {
        "path": os.fspath(path.resolve()),
        "bytes": path.stat().st_size,
        "sha256": sha256_file(path),
    }


def prepare_output_directory(path: Path) -> Path:
    """Create an empty output directory, refusing to reuse any prior run."""

    resolved = path.resolve()
    if resolved.exists():
        if not resolved.is_dir():
            raise ValueError(f"output is not a directory: {resolved}")
        if any(resolved.iterdir()):
            raise ValueError(f"refusing nonempty output directory: {resolved}")
    else:
        resolved.mkdir(parents=True)
    return resolved


def require_file_hash(path: Path, expected_sha256: str, label: str) -> str:
    if not path.is_file():
        raise FileNotFoundError(f"missing {label}: {path}")
    observed = sha256_file(path)
    if observed != expected_sha256:
        raise ValueError(
            f"{label} SHA-256 mismatch: expected {expected_sha256}, observed {observed}"
        )
    return observed


def require_artifact_identity(
    path: Path,
    expected_bytes: int,
    expected_sha256: str,
    label: str,
) -> dict[str, object]:
    observed = file_record(path)
    if observed["bytes"] != expected_bytes or observed["sha256"] != expected_sha256:
        raise ValueError(
            f"{label} is not the frozen release artifact: expected "
            f"{expected_bytes} bytes / {expected_sha256}, observed "
            f"{observed['bytes']} bytes / {observed['sha256']}"
        )
    return observed


def reconfigure_utf8_streams() -> None:
    """Allow the current PyTorch exporter to print Unicode status glyphs on Windows."""

    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if callable(reconfigure):
            reconfigure(encoding="utf-8", errors="backslashreplace")


def git_identity(repository: Path, expected_commit: str) -> dict[str, object]:
    if not (repository / ".git").exists():
        raise ValueError(f"ZipDepth source is not a Git checkout: {repository}")
    head = subprocess.check_output(
        ["git", "-C", os.fspath(repository), "rev-parse", "HEAD"],
        text=True,
        encoding="utf-8",
    ).strip()
    if head != expected_commit:
        raise ValueError(
            f"ZipDepth commit mismatch: expected {expected_commit}, observed {head}"
        )
    status = subprocess.check_output(
        ["git", "-C", os.fspath(repository), "status", "--porcelain"],
        text=True,
        encoding="utf-8",
    ).strip()
    if status:
        raise ValueError("ZipDepth checkout must be clean before export")
    return {"path": os.fspath(repository.resolve()), "commit": head, "clean": True}


def shape_of(value_info: onnx.ValueInfoProto) -> list[object]:
    result: list[object] = []
    for dim in value_info.type.tensor_type.shape.dim:
        result.append(int(dim.dim_value) if dim.dim_value else dim.dim_param)
    return result


def set_shape(value_info: onnx.ValueInfoProto, dimensions: Sequence[object]) -> None:
    value_info.type.tensor_type.shape.ClearField("dim")
    for value in dimensions:
        dim = value_info.type.tensor_type.shape.dim.add()
        if isinstance(value, int):
            dim.dim_value = value
        else:
            dim.dim_param = str(value)


def rename_value(model: onnx.ModelProto, old: str, new: str) -> None:
    for collection in (
        model.graph.input,
        model.graph.output,
        model.graph.value_info,
        model.graph.initializer,
        model.graph.sparse_initializer,
    ):
        for item in collection:
            if item.name == old:
                item.name = new
    for node in model.graph.node:
        for index, value in enumerate(node.input):
            if value == old:
                node.input[index] = new
        for index, value in enumerate(node.output):
            if value == old:
                node.output[index] = new


def model_contract(model: onnx.ModelProto) -> dict[str, object]:
    return {
        "ir_version": model.ir_version,
        "opsets": [(item.domain, item.version) for item in model.opset_import],
        "inputs": {
            item.name: {
                "shape": shape_of(item),
                "onnx_elem_type": item.type.tensor_type.elem_type,
            }
            for item in model.graph.input
        },
        "outputs": {
            item.name: {
                "shape": shape_of(item),
                "onnx_elem_type": item.type.tensor_type.elem_type,
            }
            for item in model.graph.output
        },
        "node_count": len(model.graph.node),
        "initializer_count": len(model.graph.initializer),
        "operators": dict(sorted(Counter(node.op_type for node in model.graph.node).items())),
    }


def _require_model_boundary(
    model: onnx.ModelProto,
    expected_inputs: Sequence[str],
    expected_outputs: Sequence[str],
    label: str,
) -> None:
    inputs = tuple(item.name for item in model.graph.input)
    outputs = tuple(item.name for item in model.graph.output)
    if inputs != tuple(expected_inputs) or outputs != tuple(expected_outputs):
        raise ValueError(
            f"unexpected {label} boundary: inputs={inputs}, outputs={outputs}"
        )
    for value_info in (*model.graph.input, *model.graph.output):
        if value_info.type.tensor_type.elem_type != onnx.TensorProto.FLOAT:
            raise ValueError(f"{label} tensor {value_info.name} must be FP32")


def deterministic_model_bytes(model: onnx.ModelProto) -> bytes:
    return model.SerializeToString(deterministic=True)


def canonicalize_export_metadata(
    model: onnx.ModelProto,
    graph_name: str,
    producer_version: str = EXPORTER_VERSION,
) -> None:
    """Remove source-path/line metadata without touching executable graph data.

    PyTorch records the Python wrapper's absolute path and line numbers on most
    ONNX nodes.  Those annotations do not affect inference, but retaining them
    makes otherwise identical exports differ across checkouts or harmless source
    formatting changes.  Provenance is recorded in ``export_report.json``.
    """

    model.ClearField("metadata_props")
    model.doc_string = ""
    model.producer_name = EXPORTER_NAME
    model.producer_version = producer_version
    model.domain = ""
    model.model_version = 1
    model.graph.name = graph_name
    model.graph.doc_string = ""
    for value_info in (*model.graph.input, *model.graph.output, *model.graph.value_info):
        value_info.ClearField("metadata_props")
        value_info.doc_string = ""
    for node in model.graph.node:
        node.ClearField("metadata_props")
        node.doc_string = ""


def save_deterministic_model(model: onnx.ModelProto, path: Path) -> onnx.ModelProto:
    onnx.checker.check_model(model, full_check=True)
    path.write_bytes(deterministic_model_bytes(model))
    checked = onnx.load(os.fspath(path))
    onnx.checker.check_model(checked, full_check=True)
    return checked


def apply_production_overlay(
    fused: onnx.ModelProto, path: Path, recipe: dict[str, object],
) -> dict[str, object]:
    """Verify both inputs before editing the reproduced base graph in memory."""
    base_hash = hashlib.sha256(deterministic_model_bytes(fused)).hexdigest()
    if base_hash != recipe["base_onnx_sha256"]:
        raise ValueError(f"base composite ONNX SHA-256 mismatch: observed {base_hash}")
    expected = recipe["head_overlay"]
    if path.name != expected["file"]:
        raise ValueError(f"head overlay filename must be {expected['file']}: {path}")
    payload = path.read_bytes()
    digest = hashlib.sha256(payload).hexdigest()
    if len(payload) != expected["bytes"] or digest != expected["sha256"]:
        raise ValueError(f"head overlay byte count or SHA-256 mismatch: {path}")
    with np.load(io.BytesIO(payload), allow_pickle=False) as weights:
        if len(weights.files) != expected["tensors"]:
            raise ValueError("head overlay tensor count mismatch")
        tuning.apply_head_overlay(
            fused, weights, float(recipe["vit_input_scale"]), float(recipe["output_gain"])
        )
    return {"path": os.fspath(path.resolve()), "bytes": len(payload), "sha256": digest}


def _copy_model(model: onnx.ModelProto) -> onnx.ModelProto:
    result = onnx.ModelProto()
    result.CopyFrom(model)
    return result


def _proto_bytes(value: object) -> bytes:
    return value.SerializeToString(deterministic=True)


def _named_nodes(model: onnx.ModelProto) -> dict[str, onnx.NodeProto]:
    result: dict[str, onnx.NodeProto] = {}
    for node in model.graph.node:
        if not node.name or node.name in result:
            raise ValueError("production ZipDepth branch requires unique named nodes")
        result[node.name] = node
    return result


def _initializers(model: onnx.ModelProto) -> dict[str, onnx.TensorProto]:
    result = {value.name: value for value in model.graph.initializer}
    if len(result) != len(model.graph.initializer):
        raise ValueError("production ZipDepth branch has duplicate initializer names")
    return result


def _value_info(model: onnx.ModelProto) -> dict[str, onnx.ValueInfoProto]:
    values = {
        value.name: value
        for value in (
            *model.graph.input,
            *model.graph.output,
            *model.graph.value_info,
        )
    }
    if len(values) != (
        len(model.graph.input) + len(model.graph.output) + len(model.graph.value_info)
    ):
        raise ValueError("production ZipDepth branch has duplicate tensor metadata")
    return values


def _tensor_types(model: onnx.ModelProto) -> dict[str, int]:
    result = {
        value.name: value.type.tensor_type.elem_type
        for value in (
            *model.graph.input,
            *model.graph.output,
            *model.graph.value_info,
        )
        if value.type.HasField("tensor_type")
    }
    result.update(
        (initializer.name, initializer.data_type)
        for initializer in model.graph.initializer
    )
    return result


def _node_attributes(node: onnx.NodeProto) -> dict[str, object]:
    result: dict[str, object] = {}
    for attribute in node.attribute:
        value = helper.get_attribute_value(attribute)
        if isinstance(value, bytes):
            value = value.decode("ascii")
        result[attribute.name] = value
    return result


def _attribute_int(node: onnx.NodeProto, name: str, default: int | None = None) -> int:
    matches = [attribute for attribute in node.attribute if attribute.name == name]
    if not matches:
        if default is None:
            raise ValueError(f"node {node.name} has no {name} attribute")
        return default
    if len(matches) != 1:
        raise ValueError(f"node {node.name} repeats the {name} attribute")
    return int(matches[0].i)


def _set_attribute_int(node: onnx.NodeProto, name: str, value: int) -> None:
    matches = [attribute for attribute in node.attribute if attribute.name == name]
    if len(matches) != 1:
        raise ValueError(f"node {node.name} must have exactly one {name} attribute")
    matches[0].i = value


def _consumer_indices(model: onnx.ModelProto) -> dict[str, list[int]]:
    result: dict[str, list[int]] = {}
    for index, node in enumerate(model.graph.node):
        for name in node.input:
            if name:
                result.setdefault(name, []).append(index)
    return result


def _consumer_names(model: onnx.ModelProto) -> dict[str, list[str]]:
    result: dict[str, list[str]] = {}
    for node in model.graph.node:
        for name in node.input:
            if name:
                result.setdefault(name, []).append(node.name)
    return result


def _require_topological_order(model: onnx.ModelProto) -> None:
    available = {
        value.name for value in (*model.graph.input, *model.graph.initializer)
    }
    for node in model.graph.node:
        missing = [name for name in node.input if name and name not in available]
        if missing:
            raise ValueError(f"node {node.name} is not topological; missing {missing}")
        available.update(name for name in node.output if name)
    missing_outputs = [
        value.name for value in model.graph.output if value.name not in available
    ]
    if missing_outputs:
        raise ValueError(f"production ZipDepth outputs have no producer: {missing_outputs}")


def _strict_shape_inference(model: onnx.ModelProto) -> onnx.ModelProto:
    return shape_inference.infer_shapes(
        model,
        check_type=True,
        strict_mode=True,
        data_prop=False,
    )


def _selective_zipdepth_fp16(
    source: onnx.ModelProto,
) -> tuple[onnx.ModelProto, dict[str, object]]:
    nodes = list(source.graph.node)
    first = next(
        (index for index, node in enumerate(nodes) if node.name == _ZIP_FEATURE_FIRST),
        None,
    )
    last = next(
        (index for index, node in enumerate(nodes) if node.name == _ZIP_FEATURE_LAST),
        None,
    )
    if first != 29 or last != 255:
        raise ValueError(
            f"production ZipDepth feature landmarks drifted: first={first}, last={last}"
        )
    if nodes[256].name != "node_Concat_317" or tuple(
        node.name for node in nodes[257:]
    ) != _ZIP_CONVEX_TAIL:
        raise ValueError("production ZipDepth convex-tail landmarks drifted")
    if len(nodes) != 268 or len(source.graph.initializer) != 111:
        raise ValueError("production ZipDepth raw graph counts drifted")

    inferred_source = _strict_shape_inference(source)
    source_types = _tensor_types(inferred_source)
    consumers = _consumer_indices(source)
    initializers = _initializers(source)
    initializer_names = set(initializers)
    feature_indices = set(range(first, last + 1))
    producer: dict[str, int] = {}
    for index, node in enumerate(source.graph.node):
        for output in node.output:
            if output:
                producer[output] = index

    external_float_inputs: set[str] = set()
    external_float_outputs: set[str] = set()
    graph_outputs = {value.name for value in source.graph.output}
    for index in sorted(feature_indices):
        node = source.graph.node[index]
        for input_name in node.input:
            if not input_name or input_name in initializer_names:
                continue
            if (
                producer.get(input_name) not in feature_indices
                and source_types.get(input_name) == TensorProto.FLOAT
            ):
                external_float_inputs.add(input_name)
        for output_name in node.output:
            outside = any(
                consumer not in feature_indices
                for consumer in consumers.get(output_name, [])
            )
            if (
                (outside or output_name in graph_outputs)
                and source_types.get(output_name) == TensorProto.FLOAT
            ):
                external_float_outputs.add(output_name)
    if external_float_inputs != {"zip_pixel_values"}:
        raise ValueError(
            f"ZipDepth FP16 feature ingress drifted: {sorted(external_float_inputs)}"
        )
    if external_float_outputs != {"conv2d_39"}:
        raise ValueError(
            f"ZipDepth FP16 feature egress drifted: {sorted(external_float_outputs)}"
        )

    selected_initializers = sorted(
        initializer.name
        for initializer in source.graph.initializer
        if initializer.data_type == TensorProto.FLOAT
        and any(index in feature_indices for index in consumers.get(initializer.name, []))
        and set(consumers.get(initializer.name, [])).issubset(feature_indices)
    )
    if len(selected_initializers) != 88:
        raise ValueError(
            "production ZipDepth FP16 initializer count drifted: "
            f"{len(selected_initializers)}"
        )
    if {"neighbor_kernel", "pixel_shuffle_kernel"} & set(selected_initializers):
        raise ValueError("convex-tail kernels entered the ZipDepth FP16 selection")

    candidate = _copy_model(source)
    candidate_initializers = _initializers(candidate)
    converted_elements = 0
    converted_bytes_before = 0
    converted_bytes_after = 0
    for name in selected_initializers:
        source_array = numpy_helper.to_array(initializers[name])
        converted = source_array.astype(np.float16)
        candidate_initializers[name].CopyFrom(
            numpy_helper.from_array(converted, name=name)
        )
        converted_elements += int(source_array.size)
        converted_bytes_before += int(source_array.nbytes)
        converted_bytes_after += int(converted.nbytes)

    candidate_nodes = list(candidate.graph.node)
    first_node = candidate_nodes[first]
    last_node = candidate_nodes[last]
    if first_node.input[0] != "zip_pixel_values":
        raise ValueError("ZipDepth feature input wiring drifted")
    if list(last_node.output) != ["conv2d_39"]:
        raise ValueError("ZipDepth mask-logit output wiring drifted")
    first_node.input[0] = "pixel_values_fp16"
    last_node.output[0] = "conv2d_39_fp16"

    internal_casts = [
        (index, node)
        for index, node in enumerate(candidate_nodes)
        if node.name == _ZIP_INTERNAL_FLOAT_CAST
    ]
    if len(internal_casts) != 1 or internal_casts[0][0] != 206:
        raise ValueError("ZipDepth adaptive-pool denominator Cast drifted")
    internal_cast = internal_casts[0][1]
    if internal_cast.op_type != "Cast" or _attribute_int(internal_cast, "to") != TensorProto.FLOAT:
        raise ValueError("ZipDepth adaptive-pool denominator is not the frozen FP32 Cast")
    _set_attribute_int(internal_cast, "to", TensorProto.FLOAT16)

    input_cast = helper.make_node(
        "Cast",
        ["zip_pixel_values"],
        ["pixel_values_fp16"],
        name="selective_fp16_input_cast",
        to=TensorProto.FLOAT16,
    )
    output_cast = helper.make_node(
        "Cast",
        ["conv2d_39_fp16"],
        ["conv2d_39"],
        name="selective_fp16_logits_cast",
        to=TensorProto.FLOAT,
    )
    rebuilt_nodes = (
        candidate_nodes[:first]
        + [input_cast]
        + candidate_nodes[first : last + 1]
        + [output_cast]
        + candidate_nodes[last + 1 :]
    )
    candidate.graph.ClearField("node")
    candidate.graph.node.extend(rebuilt_nodes)

    feature_outputs = {
        output
        for node in source.graph.node[first : last + 1]
        for output in node.output
        if output
    }
    rewritten_metadata = feature_outputs | set(selected_initializers) | {
        "pixel_values_fp16",
        "conv2d_39_fp16",
    }
    retained_value_info = [
        value
        for value in candidate.graph.value_info
        if value.name not in rewritten_metadata
    ]
    candidate.graph.ClearField("value_info")
    candidate.graph.value_info.extend(retained_value_info)
    candidate = _strict_shape_inference(candidate)
    onnx.checker.check_model(candidate, full_check=True)
    return candidate, {
        "feature_node_range": [_ZIP_FEATURE_FIRST, _ZIP_FEATURE_LAST],
        "feature_node_count": last - first + 1,
        "converted_initializer_count": len(selected_initializers),
        "converted_initializer_names": selected_initializers,
        "converted_elements": converted_elements,
        "converted_bytes_before": converted_bytes_before,
        "converted_bytes_after": converted_bytes_after,
        "input_cast": "selective_fp16_input_cast",
        "logits_cast": "selective_fp16_logits_cast",
        "retargeted_internal_cast": _ZIP_INTERNAL_FLOAT_CAST,
    }


def _set_channel(value: onnx.ValueInfoProto, channels: int) -> None:
    shape = value.type.tensor_type.shape
    if len(shape.dim) != 4:
        raise ValueError(f"tensor {value.name} is not NCHW")
    shape.dim[1].Clear()
    shape.dim[1].dim_value = channels


def _project_before_resize(
    source: onnx.ModelProto,
) -> tuple[onnx.ModelProto, list[dict[str, object]]]:
    candidate = _copy_model(source)
    nodes = list(candidate.graph.node)
    named = _named_nodes(candidate)
    values = _value_info(candidate)
    initializers = _initializers(candidate)
    consumers = _consumer_names(candidate)
    positions = {node.name: index for index, node in enumerate(nodes)}
    audits: list[dict[str, object]] = []

    for spec in _ZIP_PROJECT_BEFORE_RESIZE:
        label = str(spec["label"])
        resize = named[str(spec["resize"])]
        projection = named[str(spec["projection"])]
        size_concat = named[str(spec["size_concat"])]
        resize_index = positions[resize.name]
        projection_index = positions[projection.name]
        attributes = _node_attributes(projection)
        resize_attributes = _node_attributes(resize)
        if resize.op_type != "Resize" or projection.op_type != "Conv":
            raise ValueError(f"{label} project-before-resize landmarks drifted")
        if not resize_index < projection_index or len(projection.input) != 2:
            raise ValueError(f"{label} low projection is not the frozen bias-free form")
        if (
            attributes.get("group") != 4
            or attributes.get("strides") != [1, 1]
            or attributes.get("pads") != [0, 0, 0, 0]
            or attributes.get("dilations") != [1, 1]
        ):
            raise ValueError(f"{label} low projection attributes drifted")
        expected_weight = str(spec["weight"])
        if projection.input[1] != expected_weight:
            raise ValueError(f"{label} low projection weight identity drifted")
        weight = initializers[expected_weight]
        expected_weight_shape = (
            int(spec["output_channels"]),
            int(spec["input_channels"]) // 4,
            1,
            1,
        )
        if (
            weight.data_type != TensorProto.FLOAT16
            or tuple(weight.dims) != expected_weight_shape
        ):
            raise ValueError(f"{label} low projection weight shape/dtype drifted")
        if (
            projection.input[0] != spec["old_resize_output"]
            or resize.input[0] != spec["low_input"]
            or projection.output[0] != spec["final_output"]
            or resize.output[0] != spec["old_resize_output"]
            or consumers.get(resize.output[0]) != [projection.name]
        ):
            raise ValueError(f"{label} resize/projection wiring drifted")
        if (
            resize_attributes.get("mode") != "linear"
            or resize_attributes.get("coordinate_transformation_mode") != "half_pixel"
            or len(resize.input) != 4
            or list(resize.input[1:3]) != ["", ""]
            or not resize.input[3]
        ):
            raise ValueError(f"{label} bilinear Resize attributes drifted")
        if (
            size_concat.op_type != "Concat"
            or _attribute_int(size_concat, "axis") != 0
            or len(size_concat.input) != 2
            or resize.input[3] != size_concat.output[0]
        ):
            raise ValueError(f"{label} Resize size-vector producer drifted")
        current_prefix_name = size_concat.input[0]
        current_prefix = numpy_helper.to_array(initializers[current_prefix_name])
        expected_prefix = np.asarray([1, int(spec["input_channels"])], dtype=np.int64)
        if current_prefix.dtype != np.int64 or not np.array_equal(
            current_prefix, expected_prefix
        ):
            raise ValueError(f"{label} Resize size-vector prefix drifted")

        projected_low = f"project_before_resize_{label}_low"
        size_prefix = f"project_before_resize_{label}_size_prefix"
        if projected_low in values or size_prefix in initializers:
            raise ValueError(f"{label} project-before-resize name collision")
        candidate.graph.initializer.append(
            numpy_helper.from_array(
                np.asarray([1, int(spec["output_channels"])], dtype=np.int64),
                name=size_prefix,
            )
        )
        projection.input[0] = str(spec["low_input"])
        projection.output[0] = projected_low
        resize.input[0] = projected_low
        resize.output[0] = str(spec["final_output"])
        size_concat.input[0] = size_prefix

        projected_info = onnx.ValueInfoProto()
        projected_info.CopyFrom(values[str(spec["low_input"])])
        projected_info.name = projected_low
        _set_channel(projected_info, int(spec["output_channels"]))
        old_value_indices = [
            index
            for index, value in enumerate(candidate.graph.value_info)
            if value.name == spec["old_resize_output"]
        ]
        if len(old_value_indices) != 1:
            raise ValueError(f"{label} resized tensor metadata drifted")
        candidate.graph.value_info[old_value_indices[0]].CopyFrom(projected_info)
        nodes[resize_index], nodes[projection_index] = (
            nodes[projection_index],
            nodes[resize_index],
        )
        audits.append(
            {
                "label": label,
                "projection": projection.name,
                "resize": resize.name,
                "size_concat": size_concat.name,
                "weight": expected_weight,
                "projected_low": projected_low,
                "size_prefix": size_prefix,
                "input_channels": int(spec["input_channels"]),
                "output_channels": int(spec["output_channels"]),
            }
        )

    candidate.graph.ClearField("node")
    candidate.graph.node.extend(nodes)
    _require_topological_order(candidate)
    onnx.checker.check_model(candidate, full_check=True)
    return candidate, audits


def expand_group4_pointwise_weight(
    weight: onnx.TensorProto,
) -> tuple[onnx.TensorProto, dict[str, object]]:
    source = numpy_helper.to_array(weight)
    if source.dtype != np.float16 or source.ndim != 4 or source.shape[2:] != (1, 1):
        raise ValueError(f"{weight.name} is not an FP16 pointwise kernel")
    output_channels, input_channels_per_group, _, _ = source.shape
    if output_channels % 4:
        raise ValueError(f"{weight.name} output channels are not divisible by four")
    output_channels_per_group = output_channels // 4
    dense = np.zeros(
        (output_channels, input_channels_per_group * 4, 1, 1),
        dtype=np.float16,
    )
    for group in range(4):
        output_start = group * output_channels_per_group
        output_end = output_start + output_channels_per_group
        input_start = group * input_channels_per_group
        input_end = input_start + input_channels_per_group
        dense[output_start:output_end, input_start:input_end] = source[
            output_start:output_end
        ]
        if not np.array_equal(
            dense[output_start:output_end, input_start:input_end],
            source[output_start:output_end],
        ):
            raise ValueError(f"{weight.name} live group block changed")
        if np.count_nonzero(dense[output_start:output_end, :input_start]) or np.count_nonzero(
            dense[output_start:output_end, input_end:]
        ):
            raise ValueError(f"{weight.name} off-block data is nonzero")
    if np.count_nonzero(source) != np.count_nonzero(dense):
        raise ValueError(f"{weight.name} nonzero count changed during expansion")
    return numpy_helper.from_array(dense, name=weight.name), {
        "source_shape": list(source.shape),
        "dense_shape": list(dense.shape),
        "source_nonzero_count": int(np.count_nonzero(source)),
        "dense_nonzero_count": int(np.count_nonzero(dense)),
    }


def _densify_group4_pointwise(
    source: onnx.ModelProto,
) -> tuple[onnx.ModelProto, list[dict[str, object]]]:
    candidate = _copy_model(source)
    named = _named_nodes(candidate)
    initializers = _initializers(candidate)
    expected_nodes = {entry[0] for entry in _ZIP_DENSE_GROUP4}
    actual_nodes = {
        node.name
        for node in candidate.graph.node
        if node.op_type == "Conv" and _attribute_int(node, "group", 1) == 4
    }
    if actual_nodes != expected_nodes:
        raise ValueError(
            "production ZipDepth group-4 target set drifted: "
            f"expected={sorted(expected_nodes)}, observed={sorted(actual_nodes)}"
        )

    audits: list[dict[str, object]] = []
    for node_name, weight_name, compact_shape in _ZIP_DENSE_GROUP4:
        node = named[node_name]
        if (
            node.op_type != "Conv"
            or len(node.input) != 2
            or node.input[1] != weight_name
            or _attribute_int(node, "group") != 4
        ):
            raise ValueError(f"production grouped projection {node_name} drifted")
        weight = initializers[weight_name]
        if weight.data_type != TensorProto.FLOAT16 or tuple(weight.dims) != compact_shape:
            raise ValueError(f"production grouped weight {weight_name} drifted")
        rebuilt, evidence = expand_group4_pointwise_weight(weight)
        initializers[weight_name].CopyFrom(rebuilt)
        _set_attribute_int(node, "group", 1)
        audits.append(
            {
                "node": node_name,
                "weight": weight_name,
                "group_before": 4,
                "group_after": 1,
                **evidence,
            }
        )
    remaining = [
        node.name
        for node in candidate.graph.node
        if node.op_type == "Conv" and _attribute_int(node, "group", 1) == 4
    ]
    if remaining:
        raise ValueError(f"group-4 Conv remains after production rewrite: {remaining}")
    onnx.checker.check_model(candidate, full_check=True)
    return candidate, audits


def optimize_zipdepth_branch_for_production(
    raw_branch: onnx.ModelProto,
) -> tuple[onnx.ModelProto, dict[str, object]]:
    """Apply the frozen model-only production optimization recipe.

    The caller authenticates the raw exported bytes before invoking this
    postpass. These structural checks then fail closed if the expected feature,
    decoder, or convex-tail topology changes.
    """

    if [(item.domain, item.version) for item in raw_branch.opset_import] != [
        ("", OPSET_VERSION)
    ]:
        raise ValueError(f"ZipDepth optimization requires opset {OPSET_VERSION}")
    _require_model_boundary(
        raw_branch,
        ("zip_pixel_values", "predicted_depth"),
        ("refined_depth",),
        "raw ZipDepth convex branch",
    )
    if len(raw_branch.graph.value_info) != 378:
        raise ValueError("production ZipDepth raw value-info count drifted")
    _named_nodes(raw_branch)
    _require_topological_order(raw_branch)
    onnx.checker.check_model(raw_branch, full_check=True)
    raw_serialized = deterministic_model_bytes(raw_branch)

    raw_nodes = _named_nodes(raw_branch)
    raw_initializers = _initializers(raw_branch)
    frozen_tail = {name: _proto_bytes(raw_nodes[name]) for name in _ZIP_CONVEX_TAIL}
    frozen_group96 = {
        name: _proto_bytes(raw_nodes[name]) for name in _ZIP_GROUP96_NODES
    }
    public_io = [
        _proto_bytes(value) for value in (*raw_branch.graph.input, *raw_branch.graph.output)
    ]
    convex_initializers = {
        name: _proto_bytes(raw_initializers[name])
        for name in ("neighbor_kernel", "pixel_shuffle_kernel")
    }

    fp16, fp16_report = _selective_zipdepth_fp16(raw_branch)
    projected, project_report = _project_before_resize(fp16)
    optimized, dense_report = _densify_group4_pointwise(projected)
    _require_topological_order(optimized)
    onnx.checker.check_model(optimized, full_check=True)
    inferred = _strict_shape_inference(optimized)
    onnx.checker.check_model(inferred, full_check=True)
    inferred_types = _tensor_types(inferred)

    required_types = {
        "zip_pixel_values": TensorProto.FLOAT,
        "predicted_depth": TensorProto.FLOAT,
        "pixel_values_fp16": TensorProto.FLOAT16,
        "conv2d_39_fp16": TensorProto.FLOAT16,
        "conv2d_39": TensorProto.FLOAT,
        "refined_depth": TensorProto.FLOAT,
    }
    for name, expected in required_types.items():
        if inferred_types.get(name) != expected:
            raise ValueError(f"optimized ZipDepth precision drifted for {name}")
    optimized_nodes = _named_nodes(optimized)
    for name in _ZIP_CONVEX_TAIL:
        if _proto_bytes(optimized_nodes[name]) != frozen_tail[name]:
            raise ValueError(f"optimized ZipDepth changed frozen convex node {name}")
        for output in optimized_nodes[name].output:
            if output and inferred_types.get(output) != TensorProto.FLOAT:
                raise ValueError(f"optimized ZipDepth convex output {output} is not FP32")
    for name in _ZIP_GROUP96_NODES:
        if _proto_bytes(optimized_nodes[name]) != frozen_group96[name]:
            raise ValueError(f"optimized ZipDepth changed frozen group-96 node {name}")
    if public_io != [
        _proto_bytes(value)
        for value in (*optimized.graph.input, *optimized.graph.output)
    ]:
        raise ValueError("optimized ZipDepth changed the public branch boundary")
    optimized_initializers = _initializers(optimized)
    for name, payload in convex_initializers.items():
        if _proto_bytes(optimized_initializers[name]) != payload:
            raise ValueError(f"optimized ZipDepth changed convex initializer {name}")
    if len(optimized.graph.node) != 270 or len(optimized.graph.initializer) != 115:
        raise ValueError("optimized ZipDepth final graph counts drifted")
    repeat_fp16, _ = _selective_zipdepth_fp16(raw_branch)
    repeat_projected, _ = _project_before_resize(repeat_fp16)
    repeat_optimized, _ = _densify_group4_pointwise(repeat_projected)
    if deterministic_model_bytes(optimized) != deterministic_model_bytes(repeat_optimized):
        raise ValueError("optimized ZipDepth postpass is not deterministic")
    if deterministic_model_bytes(raw_branch) != raw_serialized:
        raise ValueError("ZipDepth optimization mutated the authenticated raw branch")

    return optimized, {
        "recipe": MODEL_OPTIMIZATION_RECIPE,
        "order": [
            "selective-zipdepth-feature-fp16",
            "decoder-low-project-before-resize",
            "group4-pointwise-to-block-diagonal-dense",
        ],
        "selective_fp16": fp16_report,
        "project_before_resize": project_report,
        "dense_group4": dense_report,
        "precision": {
            "public_io": "float32",
            "predicted_depth": "float32",
            "zipdepth_feature_mask": "float16",
            "mask_logits_and_convex_tail": "float32",
        },
        "frozen_convex_tail": list(_ZIP_CONVEX_TAIL),
        "frozen_group96_nodes": list(_ZIP_GROUP96_NODES),
        "final_node_count": len(optimized.graph.node),
        "final_initializer_count": len(optimized.graph.initializer),
        "crossscale_pool_before_project": "excluded-after-matched-trt-regression",
    }


def compose_fused_models(
    dav2_original: onnx.ModelProto,
    zip_branch_original: onnx.ModelProto,
) -> onnx.ModelProto:
    """Compose the frozen graphs behind one high-resolution public boundary.

    The host supplies only the exact 2x RGB tensor.  A typed FP32 AveragePool
    produces DAV2's original coarse input inside the graph; the untouched high
    tensor independently feeds the frozen ZipDepth mask branch.  DAV2's coarse
    prediction remains an internal edge into the convex reconstruction.
    """

    if [(item.domain, item.version) for item in dav2_original.opset_import] != [("", 14)]:
        raise ValueError("production DAV2 source must use the frozen opset-14 contract")
    _require_model_boundary(
        dav2_original,
        ("pixel_values",),
        ("predicted_depth",),
        "production DAV2",
    )
    if [(item.domain, item.version) for item in zip_branch_original.opset_import] != [
        ("", OPSET_VERSION)
    ]:
        raise ValueError(f"ZipDepth branch must use opset {OPSET_VERSION}")
    _require_model_boundary(
        zip_branch_original,
        ("zip_pixel_values", "predicted_depth"),
        ("refined_depth",),
        "ZipDepth convex branch",
    )

    dav2 = version_converter.convert_version(dav2_original, OPSET_VERSION)
    zip_branch = onnx.ModelProto()
    zip_branch.CopyFrom(zip_branch_original)

    # Retarget the existing DAV2 graph to an internal coarse tensor, then make
    # its former public input the single 2x tensor. AveragePool inherits FP32
    # from that input and has no padding, so every supported even-sized point
    # profile is an exact average over disjoint 2x2 cells.
    for node in dav2.graph.node:
        for index, value in enumerate(node.input):
            if value == "pixel_values":
                node.input[index] = "dav2_pixel_values"
    dav2.graph.input[0].name = "pixel_values"
    set_shape(dav2.graph.input[0], [1, 3, "2*height", "2*width"])
    dav2.graph.value_info.insert(
        0,
        helper.make_tensor_value_info(
            "dav2_pixel_values",
            onnx.TensorProto.FLOAT,
            [1, 3, "height", "width"],
        ),
    )
    dav2.graph.node.insert(
        0,
        helper.make_node(
            "AveragePool",
            ["pixel_values"],
            ["dav2_pixel_values"],
            name="single_high_io_average_pool_2x2",
            kernel_shape=[2, 2],
            strides=[2, 2],
            pads=[0, 0, 0, 0],
            ceil_mode=0,
            count_include_pad=0,
        ),
    )
    set_shape(dav2.graph.output[0], [1, "height", "width"])
    shared_ir = max(dav2.ir_version, zip_branch.ir_version)
    dav2.ir_version = shared_ir
    zip_branch.ir_version = shared_ir
    prefixed = compose.add_prefix(zip_branch, "zip_")
    fused = compose.merge_models(
        dav2,
        prefixed,
        io_map=[("predicted_depth", "zip_predicted_depth")],
        name="prod_dav2_plus_frozen_zipdepth_single_high_io_convex2x",
    )
    rename_value(fused, "zip_refined_depth", "refined_depth")

    # Both branches consume the same public high-resolution tensor. Do this as
    # an input alias rather than an Identity so TensorRT sees exactly one input
    # binding and can fuse/plan directly from it.
    zip_input_name = "zip_zip_pixel_values"
    for node in fused.graph.node:
        for index, value in enumerate(node.input):
            if value == zip_input_name:
                node.input[index] = "pixel_values"
    retained_inputs = [item for item in fused.graph.input if item.name != zip_input_name]
    fused.graph.ClearField("input")
    fused.graph.input.extend(retained_inputs)

    inputs = {item.name: item for item in fused.graph.input}
    outputs = {item.name: item for item in fused.graph.output}
    if set(inputs) != {"pixel_values"}:
        raise ValueError(f"unexpected fused inputs: {tuple(inputs)}")
    if set(outputs) != {"refined_depth"}:
        raise ValueError(f"unexpected fused outputs: {tuple(outputs)}")
    set_shape(inputs["pixel_values"], [1, 3, "2*height", "2*width"])
    set_shape(outputs["refined_depth"], [1, "2*height", "2*width"])

    # merge_models repeats the identical default-domain opset import. Canonicalize
    # it so repeated exports are byte-stable and downstream tools see one owner.
    fused.ClearField("opset_import")
    fused.opset_import.append(helper.make_opsetid("", OPSET_VERSION))
    canonicalize_export_metadata(
        fused, "prod_dav2_plus_frozen_zipdepth_single_high_io_convex2x"
    )
    _require_model_boundary(
        fused,
        ("pixel_values",),
        ("refined_depth",),
        "fused model",
    )
    onnx.checker.check_model(fused, full_check=True)
    return fused


def export_zipdepth_branch(
    zip_repository: Path,
    checkpoint: Path,
    output_path: Path,
    torch_site_packages: Path | None,
) -> dict[str, object]:
    """Export only ZipDepth's RGB feature/mask path plus exact convex2x."""

    if torch_site_packages is not None:
        if not torch_site_packages.is_dir():
            raise FileNotFoundError(f"missing torch site-packages: {torch_site_packages}")
        sys.path.insert(0, os.fspath(torch_site_packages.resolve()))
    import torch
    import torch.nn.functional as functional

    sys.path.insert(0, os.fspath(zip_repository.resolve()))
    from zipdepth.model.architecture import create_model
    from zipdepth.utils.model_utils import strip_state_dict_prefixes

    source = create_model(variant="base", upsample_unfold=True)
    payload = torch.load(checkpoint, map_location="cpu", weights_only=True)
    state = strip_state_dict_prefixes(payload.get("model_state_dict", payload))
    source.load_state_dict(state, strict=True)
    source.float().eval().fuse_for_inference()
    convex = source.decoder.convex_up
    if (
        int(convex.scale) != 2
        or float(convex.temperature) != 1.0
        or not bool(convex.use_unfold)
    ):
        raise ValueError("checkpoint architecture does not match frozen convex2x contract")

    class DynamicZipConvex(torch.nn.Module):
        def __init__(self, model):
            super().__init__()
            self.encoder = model.encoder
            self.decoder = model.decoder
            neighbor_kernel = torch.zeros(9, 1, 3, 3, dtype=torch.float32)
            for row in range(3):
                for column in range(3):
                    neighbor_kernel[row * 3 + column, 0, row, column] = 1.0
            self.register_buffer("neighbor_kernel", neighbor_kernel)
            pixel_shuffle_kernel = torch.zeros(4, 1, 2, 2, dtype=torch.float32)
            pixel_shuffle_kernel[0, 0, 0, 0] = 1.0
            pixel_shuffle_kernel[1, 0, 0, 1] = 1.0
            pixel_shuffle_kernel[2, 0, 1, 0] = 1.0
            pixel_shuffle_kernel[3, 0, 1, 1] = 1.0
            self.register_buffer("pixel_shuffle_kernel", pixel_shuffle_kernel)

        def forward(self, pixel_values, depth):
            # The host supplies ImageNet-normalized guidance. Bypassing the
            # ZipDepth top-level normalizer permits reuse of rgb_to_nchw_cs.
            s_half, features = self.encoder(pixel_values)
            c1, c2, c3, c4 = features
            f4 = self.decoder.proj4(c4)
            f3 = self.decoder.fuse3(c3, f4)
            f2 = self.decoder.fuse2(c2, f3)
            f1 = self.decoder.fuse1(c1, f2)
            f_half = self.decoder.fuse_half(s_half, f1)
            logits = self.decoder.convex_up.mask_pred(f_half)

            batch, height, width = depth.shape
            weights = torch.softmax(
                logits.reshape(batch, 9, 4, height, width), dim=1
            )
            padded = functional.pad(
                depth.unsqueeze(1), (1, 1, 1, 1), mode="replicate"
            )
            # These one-hot convolutions are exact export forms of 3x3 unfold
            # and row-major pixel_shuffle(2), not learned replacements.
            neighbors = functional.conv2d(padded, self.neighbor_kernel).unsqueeze(2)
            subpixels = (weights * neighbors).sum(dim=1)
            refined = functional.conv_transpose2d(
                subpixels, self.pixel_shuffle_kernel, stride=2
            )
            return functional.relu(refined[:, 0])

    wrapper = DynamicZipConvex(source).float().eval()
    example_height, example_width = 434, 770
    guidance = torch.zeros(
        1, 3, 2 * example_height, 2 * example_width, dtype=torch.float32
    )
    depth = torch.zeros(1, example_height, example_width, dtype=torch.float32)
    height = torch.export.Dim("height", min=434, max=1036)
    width = torch.export.Dim("width", min=434, max=1036)
    program = torch.onnx.export(
        wrapper,
        (guidance, depth),
        os.fspath(output_path),
        input_names=["zip_pixel_values", "predicted_depth"],
        output_names=["refined_depth"],
        opset_version=OPSET_VERSION,
        dynamo=True,
        external_data=False,
        optimize=True,
        dynamic_shapes=(
            {2: 2 * height, 3: 2 * width},
            {1: height, 2: width},
        ),
    )
    del program
    branch = onnx.load(os.fspath(output_path))
    _require_model_boundary(
        branch,
        ("zip_pixel_values", "predicted_depth"),
        ("refined_depth",),
        "exported ZipDepth branch",
    )
    expected_shapes = {
        "zip_pixel_values": [1, 3, "2*height", "2*width"],
        "predicted_depth": [1, "height", "width"],
        "refined_depth": [1, "2*height", "2*width"],
    }
    for value_info in (*branch.graph.input, *branch.graph.output):
        if shape_of(value_info) != expected_shapes[value_info.name]:
            raise ValueError(
                f"unexpected exported shape for {value_info.name}: {shape_of(value_info)}"
            )
    # Keep the authenticated raw-export identity stable across postpass-only
    # exporter revisions. Version 3 changes the optimized/fused graph, not the
    # PyTorch source graph serialized here.
    canonicalize_export_metadata(
        branch,
        "zipdepth_mask_convex2x_dynamic",
        producer_version=RAW_BRANCH_EXPORTER_VERSION,
    )
    branch = save_deterministic_model(branch, output_path)
    return {
        "torch": torch.__version__,
        "torch_cuda": torch.version.cuda,
        "contract": model_contract(branch),
        "artifact": file_record(output_path),
    }


def point_profile_build_arguments(
    trtexec: Path,
    onnx_path: Path,
    plan_path: Path,
    builder_optimization_level: int,
    high_shapes: Sequence[contract_api.Shape] | None = None,
) -> list[str]:
    if builder_optimization_level < 0 or builder_optimization_level > 5:
        raise ValueError("TensorRT builder optimization level must be in [0,5]")
    expected_shapes = contract_api.supported_high_shapes()
    shapes = expected_shapes if high_shapes is None else tuple(high_shapes)
    if shapes != expected_shapes:
        raise ValueError("TensorRT profiles must match the exact ordered production high shapes")
    arguments = [
        os.fspath(trtexec),
        f"--onnx={onnx_path}",
        f"--saveEngine={plan_path}",
        "--skipInference",
        f"--builderOptimizationLevel={builder_optimization_level}",
        "--memPoolSize=workspace:4096",
    ]
    for index, shape in enumerate(shapes):
        binding_shapes = f"pixel_values:1x3x{shape.height}x{shape.width}"
        arguments.extend(
            [
                f"--profile={index}",
                f"--minShapes={binding_shapes}",
                f"--optShapes={binding_shapes}",
                f"--maxShapes={binding_shapes}",
            ]
        )
    return arguments


def build_tensorrt_engine(
    trtexec: Path,
    onnx_path: Path,
    plan_path: Path,
    log_path: Path,
    builder_optimization_level: int,
) -> dict[str, object]:
    if not trtexec.is_file():
        raise FileNotFoundError(f"missing trtexec: {trtexec}")
    command = point_profile_build_arguments(
        trtexec, onnx_path, plan_path, builder_optimization_level
    )
    started = time.perf_counter()
    completed = subprocess.run(
        command,
        cwd=os.fspath(plan_path.parent),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    elapsed = time.perf_counter() - started
    log_path.write_text(completed.stdout, encoding="utf-8")
    if completed.returncode != 0 or not plan_path.is_file() or plan_path.stat().st_size == 0:
        raise RuntimeError(
            f"TensorRT build failed with exit {completed.returncode}; see {log_path}\n"
            + completed.stdout[-4000:]
        )
    return {
        "builder_optimization_level": builder_optimization_level,
        "seconds": elapsed,
        "command": command,
        "profiles": [
            {
                "index": index,
                "high_input_output_wh": [shape.width, shape.height],
                "internal_dav2_wh": [shape.width // 2, shape.height // 2],
            }
            for index, shape in enumerate(contract_api.supported_high_shapes())
        ],
        "log": file_record(log_path),
        "plan": file_record(plan_path),
    }


def parse_arguments(argv: Sequence[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dav2-onnx", type=Path, required=True)
    parser.add_argument("--zipdepth-repo", type=Path, required=True)
    parser.add_argument("--zipdepth-checkpoint", type=Path, required=True)
    parser.add_argument(
        "--tuned-checkpoint",
        type=Path,
        help="fine-tuned DAV2 + ZipDepth checkpoint named by the contract's tuning section",
    )
    parser.add_argument(
        "--head-overlay", type=Path, required=True,
        help="FP32 decoder continuation NPZ named by the contract's head_overlay section",
    )
    parser.add_argument(
        "--dav2-torch-checkpoint",
        type=Path,
        help="stock DAV2 PyTorch weights; locate the ViT weights the tuned checkpoint replaces",
    )
    parser.add_argument(
        "--torch-site-packages",
        type=Path,
        help="optional site-packages directory containing the required PyTorch build",
    )
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--trtexec", type=Path)
    parser.add_argument("--skip-engine", action="store_true")
    parser.add_argument("--builder-optimization-level", type=int, default=5)
    args = parser.parse_args(argv)
    if args.skip_engine and args.trtexec is not None:
        parser.error("--trtexec and --skip-engine are mutually exclusive")
    if not args.skip_engine and args.trtexec is None:
        parser.error("--trtexec is required unless --skip-engine is selected")
    if (args.tuned_checkpoint is None) != (args.dav2_torch_checkpoint is None):
        parser.error("--tuned-checkpoint and --dav2-torch-checkpoint go together")
    return args


def main(argv: Sequence[str] | None = None) -> int:
    reconfigure_utf8_streams()
    args = parse_arguments(argv)
    output = prepare_output_directory(args.output)
    contract = contract_api.load_contract()
    source_contract = contract["sources"]
    export_contract = contract["export"]
    dav2_contract = source_contract["dav2"]
    zip_contract = source_contract["zipdepth"]
    fused_contract = source_contract["fused_onnx"]
    if int(export_contract["opset"]) != OPSET_VERSION:
        raise ValueError("exporter and frozen contract disagree about ONNX opset")
    release_builder_level = int(export_contract["release_builder_optimization_level"])
    if not args.skip_engine and args.builder_optimization_level != release_builder_level:
        raise ValueError(
            f"release TensorRT build requires builder optimization level {release_builder_level}"
        )

    dav2_path = args.dav2_onnx.resolve()
    zip_repository = args.zipdepth_repo.resolve()
    checkpoint = args.zipdepth_checkpoint.resolve()
    require_file_hash(dav2_path, str(dav2_contract["onnx_sha256"]), "production DAV2 ONNX")
    if checkpoint.name != str(zip_contract["checkpoint"]):
        raise ValueError(
            f"ZipDepth checkpoint filename must be {zip_contract['checkpoint']}: {checkpoint}"
        )
    require_file_hash(
        checkpoint, str(zip_contract["checkpoint_sha256"]), "ZipDepth checkpoint"
    )
    repository_identity = git_identity(
        zip_repository, str(zip_contract["repository_commit"])
    )
    tuning_contract = source_contract.get("tuning")
    if (tuning_contract is None) != (args.tuned_checkpoint is None):
        raise ValueError(
            "the contract "
            + ("requires" if tuning_contract is not None else "does not allow")
            + " --tuned-checkpoint and --dav2-torch-checkpoint"
        )
    tuned_checkpoint = stock_torch_checkpoint = None
    if tuning_contract is not None:
        tuned_checkpoint = args.tuned_checkpoint.resolve()
        stock_torch_checkpoint = args.dav2_torch_checkpoint.resolve()
        for path, key, label in (
            (tuned_checkpoint, "checkpoint", "tuned checkpoint"),
            (stock_torch_checkpoint, "dav2_torch_checkpoint", "stock DAV2 PyTorch weights"),
        ):
            if path.name != str(tuning_contract[key]):
                raise ValueError(f"{label} filename must be {tuning_contract[key]}: {path}")
            require_file_hash(path, str(tuning_contract[key + "_sha256"]), label)

    report: dict[str, object] = {
        "schema": 1,
        "exporter": {
            "name": EXPORTER_NAME,
            "version": EXPORTER_VERSION,
            "script": file_record(Path(__file__)),
        },
        "runtime": {
            "python": sys.executable,
            "python_version": sys.version,
            "onnx": onnx.__version__,
        },
        "contract": file_record(contract_api.CONTRACT_PATH),
        "sources": {
            "dav2": file_record(dav2_path),
            "zipdepth_repository": repository_identity,
            "zipdepth_checkpoint": file_record(checkpoint),
        },
    }
    license_path = zip_repository / "LICENSE"
    if license_path.is_file():
        report["sources"]["zipdepth_license"] = file_record(license_path)

    torch_site_packages = args.torch_site_packages.resolve() if args.torch_site_packages else None
    branch_checkpoint = checkpoint
    tuned_dav2_state = None
    if tuning_contract is not None:
        report["sources"]["tuned_checkpoint"] = file_record(tuned_checkpoint)
        report["sources"]["dav2_torch_checkpoint"] = file_record(stock_torch_checkpoint)
        if torch_site_packages is not None:
            if not torch_site_packages.is_dir():
                raise FileNotFoundError(f"missing torch site-packages: {torch_site_packages}")
            sys.path.insert(0, os.fspath(torch_site_packages))
        # The branch exporter loads a ZipDepth state from a file of its own.
        branch_checkpoint = output / TUNED_ZIPDEPTH_STATE_FILENAME
        tuned_dav2_state = tuning.split_checkpoint(tuned_checkpoint, branch_checkpoint)

    raw_branch_path = output / RAW_BRANCH_FILENAME
    report["raw_zipdepth_branch"] = export_zipdepth_branch(
        zip_repository,
        branch_checkpoint,
        raw_branch_path,
        torch_site_packages,
    )
    report["raw_zipdepth_branch"]["frozen_identity"] = require_artifact_identity(
        raw_branch_path,
        int(export_contract["raw_zipdepth_branch_onnx_bytes"]),
        str(export_contract["raw_zipdepth_branch_onnx_sha256"]),
        "raw ZipDepth branch ONNX",
    )

    raw_branch_model = onnx.load(os.fspath(raw_branch_path))
    branch_model, optimization_report = optimize_zipdepth_branch_for_production(
        raw_branch_model
    )
    canonicalize_export_metadata(
        branch_model,
        "zipdepth_mask_convex2x_dynamic_optimized",
    )
    branch_path = output / BRANCH_FILENAME
    branch_model = save_deterministic_model(branch_model, branch_path)
    report["zipdepth_branch"] = {
        "optimization": optimization_report,
        "contract": model_contract(branch_model),
        "artifact": file_record(branch_path),
    }
    report["zipdepth_branch"]["frozen_identity"] = require_artifact_identity(
        branch_path,
        int(export_contract["zipdepth_branch_onnx_bytes"]),
        str(export_contract["zipdepth_branch_onnx_sha256"]),
        "optimized ZipDepth branch ONNX",
    )
    dav2_model = onnx.load(os.fspath(dav2_path))
    if tuning_contract is not None:
        head_tensors, absent_head_tensors = tuning.swap_head_initializers(dav2_model, tuned_dav2_state)
        vit_tensors = tuning.swap_vit_linear_initializers(
            dav2_model, tuning.load_state(stock_torch_checkpoint), tuned_dav2_state
        )
        if (head_tensors, vit_tensors) != (
            int(tuning_contract["head_tensors"]),
            int(tuning_contract["vit_linear_tensors"]),
        ):
            raise ValueError(
                f"tuned weights written ({head_tensors} head, {vit_tensors} ViT) do not match the "
                f"contract ({tuning_contract['head_tensors']}, {tuning_contract['vit_linear_tensors']})"
            )
        report["tuning"] = {
            "name": tuning_contract["name"],
            "base_name": tuning_contract["base_name"],
            "head_tensors": head_tensors,
            "head_tensors_not_in_graph": absent_head_tensors,
            "vit_linear_tensors": vit_tensors,
        }
    fused = compose_fused_models(dav2_model, branch_model)
    if tuning_contract is not None:
        vit_input = tuning.retarget_vit_input(
            fused, float(tuning_contract["base_vit_input_scale"])
        )
        tuning.apply_output_gain(fused, float(tuning_contract["base_output_gain"]))
        report["sources"]["head_overlay"] = apply_production_overlay(
            fused, args.head_overlay.resolve(), tuning_contract
        )
        report["tuning"]["base_onnx_sha256"] = tuning_contract["base_onnx_sha256"]
        report["tuning"]["head_overlay_tensors"] = list(tuning.HEAD_OVERLAY_NAMES)
        report["tuning"]["vit_input"] = {**vit_input, "scale": tuning_contract["vit_input_scale"]}
        report["tuning"]["output_gain"] = float(tuning_contract["output_gain"])
        onnx.checker.check_model(fused, full_check=True)
    fused_path = output / FUSED_FILENAME
    fused = save_deterministic_model(fused, fused_path)
    report["fused"] = {
        "artifact": file_record(fused_path),
        "contract": model_contract(fused),
    }
    report["fused"]["frozen_identity"] = require_artifact_identity(
        fused_path,
        int(fused_contract["bytes"]),
        str(fused_contract["sha256"]),
        "fused ONNX",
    )
    partial_path = output / "export_report.partial.json"
    partial_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    if args.skip_engine:
        report["tensorrt"] = {"skipped": True}
    else:
        plan_path = output / PLAN_FILENAME
        report["tensorrt"] = build_tensorrt_engine(
            args.trtexec.resolve(),
            fused_path,
            plan_path,
            output / "trtexec_build.log",
            args.builder_optimization_level,
        )
    report_path = output / "export_report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    manifest = {
        "schema": 1,
        "report": file_record(report_path),
        "raw_branch_onnx": file_record(raw_branch_path),
        "branch_onnx": file_record(branch_path),
        "fused_onnx": file_record(fused_path),
    }
    if not args.skip_engine:
        manifest["tensorrt_plan"] = file_record(output / PLAN_FILENAME)
    manifest_path = output / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps(manifest, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
