"""Make the packaged network of an exported one, and say whether it is the packaged file.

Usage: convert.py <dir with text_mask.onnx and text_mask_weights.bin>

Runs NVIDIA ModelOpt AutoCast (FP16 inside, FP32 input and output) with a calibration file made
from numbers alone, so the result does not depend on any picture.  Writes
text_mask_small_mixed_fp16_fp32io.onnx beside the input, then compares it and the weights with the
SHA-256 values in the packaged provenance file (src_assets/windows/assets/models).  Run it with the
interpreter that has ModelOpt; nothing here uses the GPU.
"""
import hashlib
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402

import paths  # noqa: E402

NAME = 'text_mask_small_mixed_fp16_fp32io'


def calibration():
    """Eight bands of blocky colour with hard-edged bars: enough for AutoCast to see every node's range.
    The network's height is model.GH (544, the whole picture; model.py is not imported, as this interpreter need not
    have its packages)."""
    gh = 544
    rng = np.random.default_rng(960160)
    bands = []
    for _ in range(8):
        low = rng.uniform(0., 1., (3, gh // 32, 30)).astype(np.float32)
        band = np.repeat(np.repeat(low, 32, axis=1), 32, axis=2)
        for _ in range(12 * gh // 160):
            y, x = int(rng.integers(0, gh - 10)), int(rng.integers(0, 900))
            band[:, y:y + int(rng.integers(2, 10)), x:x + int(rng.integers(4, 60))] = rng.uniform(0., 1., (3, 1, 1))
        bands.append(band)
    return np.stack(bands).astype(np.float32)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    folder = Path(sys.argv[1])
    np.savez(folder / 'calibration.npz', band=calibration())
    command = [sys.executable, '-I', '-m', 'modelopt.onnx.autocast', '--onnx_path', 'text_mask.onnx', '--output_path', NAME + '.onnx',
               '--low_precision_type', 'fp16', '--keep_io_types', '--calibration_data', 'calibration.npz']
    with open(folder / 'autocast.log', 'w') as log:
        subprocess.run(command, cwd=folder, stdout=log, stderr=subprocess.STDOUT, check=True)
    record = json.loads((paths.PACKAGED / (NAME + '.provenance.json')).read_text(encoding='utf-8'))
    same = True
    for label, made, expected in (('exported network', folder / 'text_mask.onnx', record['source']['sha256']),
                                  ('packaged network', folder / (NAME + '.onnx'), record['artifact']['sha256']),
                                  ('per-pixel weights', folder / 'text_mask_weights.bin', record['weights']['sha256'])):
        got = sha256(made)
        same &= got == expected
        print(f'{label}: {got} ' + ('is the packaged one' if got == expected else f'differs from the packaged {expected}'))
    sys.exit(0 if same else 1)


if __name__ == '__main__':
    main()
