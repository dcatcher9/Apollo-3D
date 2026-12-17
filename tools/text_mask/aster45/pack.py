"""Package the selected Aster45 training state, or verify the shipped checkpoint."""
import argparse
import io
import json
from pathlib import Path

import torch

from restore import HERE, LOCK, checked, read_lock

SHIPPED = HERE.parent / 'weights/text_mask_simple_Aster45_161334d291f8.pt'
PROVENANCE = HERE.parents[2] / 'src_assets/windows/assets/models/text_mask_small_mixed_fp16_fp32io.provenance.json'
DIGEST = '161334d291f8ddb92d9658ea3e350c02e40b87824969b872f7621337780c488f'
STATE = '03bec221de5a95c6cec6df104234bc75773241f17b748dc199de287a4cb4095c'
UNSCALED = '6b44b988064873e4a713319233c390eab692741e2ac36c02f7374afd25c49e1a'
SCALE = {'fine.1.0.weight': .5, 'fine.1.0.bias': .5, 'kind.weight': 2.0}


def load(raw):
    return torch.load(io.BytesIO(raw), map_location='cpu', weights_only=True)


def save(obj):
    stream = io.BytesIO()
    torch.save(obj, stream)
    return stream.getvalue()


def package(model):
    """Reproduce the two original file-handle saves, including dict insertion order."""
    lock = read_lock()
    stage = dict(arm='background', state_sha256=STATE, lock=LOCK,
                 baseline=lock['base']['relative'], losses=lock['parts'])
    args = dict(seed=lock['seed'], steps=4096, batch=12, real_n=2, stage=stage)
    plain = checked(save(dict(kind='net', model=model, args=args)), UNSCALED, 'Aster45.pt')
    net = load(plain)
    # Positive scaling commutes with the ReLU between these two convolutions.
    for key, scale in SCALE.items():
        weight = net['model'][key]
        if not torch.equal(weight * scale / scale, weight):
            raise ValueError(f'Lossy scaling of {key}')
        net['model'][key] = weight * scale
    net['args']['stage'].update(positive_relu_rescale=SCALE, unscaled_sha256=UNSCALED)
    return checked(save(net), DIGEST, 'Aster45R.pt')


def from_run(run):
    folder = run / 'background/04096'
    done = json.loads((folder / 'done.json').read_bytes())
    checked((run / 'lock.json').read_bytes(), LOCK, 'run lock')
    if done['files']['state.pt'] != STATE or done['lock'] != LOCK or (
            done['arm'], done['position']) != ('background', 4096):
        raise ValueError('Wrong training checkpoint')
    state = load(checked((folder / 'state.pt').read_bytes(), STATE, 'state.pt'))
    return package(state['model'])


def verify():
    raw = checked(SHIPPED.read_bytes(), DIGEST, SHIPPED)
    net = load(raw)
    source = json.loads(PROVENANCE.read_bytes())['source']
    if source['checkpoint_sha256'] != DIGEST or json.loads(source['training_switches']) != net['args']:
        raise ValueError('Runtime provenance disagrees with the training checkpoint')
    for key, scale in SCALE.items():
        net['model'][key] = net['model'][key] / scale
    if package(net['model']) != raw:
        raise ValueError('Repacked checkpoint differs from the shipped bytes')
    print('Verified training lock, source hashes, provenance and both checkpoint saves.', DIGEST)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', type=Path, help='Original fit45 directory')
    parser.add_argument('--output', type=Path, help='New checkpoint path')
    options = parser.parse_args()
    if options.run is None and options.output is None:
        verify()
    elif options.run and options.output:
        result = from_run(options.run)
        with options.output.open('xb') as stream:
            stream.write(result)
    else:
        parser.error('--run and --output must be specified together')
