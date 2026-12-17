"""Materialize the original training sources in a mask-1211 workspace."""
import argparse
import hashlib
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = HERE / 'original'
CODE = Path('fusion/sequence/code')
REVISION = 'e7a4a3acea3299ddd019182c3b1e06bd22d4d08d'
LOCK = 'ee6aeb6a22dfa352e3ee32d3ee21e9fe575a4714ed09ec4af6c1d9e65386587e'
MODEL = {
    'simple.py': '2b3d21a97fb868cee07b7d4954f1b3981bb45bba36f65a5ff9f32d922f15bd6d',
    'model.py': 'cf92ec160a124aa01a6b25a9924567e84953bc33b399080ac20f231676430341',
    'model2.py': '3ff246fb34b4fc3f2247f82e14373acbbcbad7716acc094ba2e4b8ceec971ad5',
    'elements.py': '9212bad1b7217466b0d98a983cb754eaa200c7b11f08ba8c6e6a67256003e7aa',
}


def checked(data, digest, name):
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f'SHA-256 mismatch for {name}')
    return data


def read_lock():
    lock = json.loads(checked((HERE / 'lock.json').read_bytes(), LOCK, 'lock.json'))
    for name, digest in lock['files'].items():
        if name.endswith('.py'):
            checked((SOURCE / name).read_bytes(), digest, name)
    return lock


def sources():
    read_lock()
    for path in sorted(SOURCE.glob('data*/*.py')):
        yield path.relative_to(SOURCE), path.read_bytes()
    for name in (*MODEL, 'paths.py'):
        if name == 'simple.py':
            raw = (SOURCE / 'code' / name).read_bytes()
        else:
            raw = subprocess.check_output(
                ['git', 'show', f'{REVISION}:tools/text_mask/{name}'], cwd=HERE)
        # These three files were Windows checkouts in the recorded run.
        if name in ('simple.py', 'model2.py', 'elements.py'):
            raw = raw.replace(b'\r\n', b'\n').replace(b'\n', b'\r\n')
        if name in MODEL:
            checked(raw, MODEL[name], name)
        yield CODE / name, raw
    backbone = Path('weights/pp_ocrv6_small_stem_neck.onnx')
    yield CODE / backbone, checked(
        (HERE.parent / backbone).read_bytes(),
        '422abe6e40a039b7776234b5c20439235c4ba1f432b62a27ed6abf6a1c9467dc', backbone)


def restore(root):
    files = dict(sources())
    for name, raw in files.items():
        target = root / name
        if target.exists() and target.read_bytes() != raw:
            raise FileExistsError(f'Refusing to replace {target}')
    for name, raw in files.items():
        target = root / name
        if not target.exists():
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open('xb') as stream:
                stream.write(raw)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('workspace', type=Path)
    restore(parser.parse_args().workspace)
    print('Restored sources and backbone. Data and C4096 state are separate inputs.')
