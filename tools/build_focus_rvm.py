"""Prepare the local Focus TensorRT engine from PeterL1n/RVM v1.0.0 ResNet50."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

import onnx
from onnx import helper as h, TensorProto as T
from onnxruntime.transformers.float16 import convert_float_to_float16
from onnxruntime.transformers.onnx_model import OnnxModel


def export(source, output):
    if hashlib.sha256(source.read_bytes()).hexdigest() != (
        '25db300fcb6ee27f941a1b52c97856e8d1f13c7f35817f81a612f89af0e8a85c'
    ):
        raise ValueError("Expected the original rvm_resnet50_fp32.onnx v1.0.0")
    model = onnx.load(source)
    graph = model.graph
    # Split the trained guided filter immediately before its two high-resolution
    # bilinear resizes. Channel 3 is the alpha transform applied to mean RGB.
    # D3D samples the input and evaluates this transform at native resolution.
    del graph.node[279:]
    del graph.node[256:258]
    del graph.node[:4]
    for node in graph.node:
        for i, name in enumerate(node.input):
            if name == '399':
                node.input[i] = 'src'
    graph.initializer.append(h.make_tensor('channel', T.INT64, [1], [3]))
    for src, dst in [('754', 'slope'), ('756', 'offset')]:
        graph.node.append(h.make_node('Gather', [src, 'channel'], [dst], axis=1, name=dst))
    # Keep the RGB residual of the trained foreground head for mixed pixels.
    graph.initializer.append(h.make_tensor('rgb', T.INT64, [3], [0, 1, 2]))
    for src, dst in [('754', 'rgb_slope'), ('756', 'rgb_offset')]:
        graph.node.append(h.make_node('Gather', [src, 'rgb'], [dst], axis=1, name=dst))
    graph.node.append(h.make_node('Concat', ['slope', 'offset', 'rgb_slope', 'rgb_offset'],
                                  ['ab'], axis=1, name='coeffs'))
    del graph.input[:]
    del graph.output[:]
    del graph.value_info[:]
    graph.input.append(h.make_tensor_value_info('src', T.FLOAT, [1, 3, 'h', 'w']))
    graph.output.append(h.make_tensor_value_info('ab', T.FLOAT, [1, 8, 'h', 'w']))
    for i, c in enumerate((16, 32, 64, 128), 1):
        dims = [1, c, f'h{i}', f'w{i}']
        graph.input.append(h.make_tensor_value_info(f'r{i}i', T.FLOAT, dims))
        graph.output.append(h.make_tensor_value_info(f'r{i}o', T.FLOAT, dims))
    # Keep a tiny scene signature alongside the recurrent bank. A large change in
    # spatial contrast invalidates the old state before this frame's first GRU.
    # Subtract the per-channel mean change to tolerate uniform lighting shifts.
    thumb = [1, 3, 16, 16]
    graph.input.append(h.make_tensor_value_info('previous', T.FLOAT, thumb))
    graph.output.append(h.make_tensor_value_info('current', T.FLOAT, thumb))
    graph.initializer.extend([
        h.make_tensor('thumb_size', T.INT64, [4], thumb),
        h.make_tensor('thumb_roi', T.FLOAT, [0], []),
        h.make_tensor('thumb_scales', T.FLOAT, [0], []),
        h.make_tensor('cut_threshold', T.FLOAT, [1], [0.15]),
    ])
    for node in graph.node:
        for i, name in enumerate(node.input):
            if name in ('r1i', 'r2i', 'r3i', 'r4i'):
                node.input[i] = name + '_gated'
    def op(kind, args, result, **attrs):
        graph.node.append(h.make_node(kind, args, [result], name=result, **attrs))
    op('Resize', ['src', 'thumb_roi', 'thumb_scales', 'thumb_size'], 'current', mode='linear',
       coordinate_transformation_mode='half_pixel')
    op('Sub', ['current', 'previous'], 'delta')
    op('ReduceMean', ['delta'], 'lighting', axes=[2, 3], keepdims=1)
    op('Sub', ['delta', 'lighting'], 'contrast')
    op('Abs', ['contrast'], 'magnitude')
    op('ReduceMean', ['magnitude'], 'change', axes=[1, 2, 3], keepdims=1)
    op('Less', ['change', 'cut_threshold'], 'continuous')
    op('Cast', ['continuous'], 'keep_state', to=T.FLOAT)
    for name in ('r1i', 'r2i', 'r3i', 'r4i'):
        op('Mul', [name, 'keep_state'], name + '_gated')
    OnnxModel(model).topological_sort()
    model = convert_float_to_float16(model, keep_io_types=True, op_block_list=['Resize'])
    OnnxModel(model).topological_sort()
    onnx.checker.check_model(model)
    onnx.save(model, output)


def shapes(height, width):
    items = [f'src:1x3x{height}x{width}']
    for i, c in enumerate((16, 32, 64, 128), 1):
        height, width = (height + 1) // 2, (width + 1) // 2
        items.append(f'r{i}i:1x{c}x{height}x{width}')
    return ','.join(items)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('assets', type=Path)
    parser.add_argument('--trtexec', default='trtexec')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.assets) as tmp:
        model = Path(tmp) / 'focus_rvm_v2.onnx'
        plan = model.with_suffix('.engine')
        export(args.source, model)
        subprocess.run([args.trtexec, f'--onnx={model}', f'--saveEngine={plan}',
                        '--minShapes=' + shapes(160, 160), '--optShapes=' + shapes(360, 640),
                        '--maxShapes=' + shapes(640, 640), '--builderOptimizationLevel=3',
                        '--warmUp=0', '--duration=0', '--iterations=1'], check=True)
        if not 0 < plan.stat().st_size <= 256 * 1024 * 1024:
            raise ValueError("Invalid Focus plan size")
        digest = plan.with_suffix('.sha256')
        digest.write_bytes(hashlib.sha256(plan.read_bytes()).digest())
        model.replace(args.assets / model.name)
        digest.replace(args.assets / digest.name)
        plan.replace(args.assets / plan.name)
