"""The detector's backbone with its batch normalization kept apart, from the publisher's safetensors.

The inference graph has every batch-norm folded into the convolution before it.  The publisher's
safetensors of the same model keep the 36 of them.  put_back(backbone, path) finds, for each
convolution of the fused backbone, the safetensors convolution it was folded from (same shape, and
equal after scaling each output channel by weight / sqrt(variance + eps)) and replaces the fused
convolution by that convolution followed by its batch-norm.  Evaluated, the result is the same
function; trained, the normalization takes part.

Training no longer reads it (its MASK_BN trial was removed); it stays as a check of the folding.

Usage as a check: backbone_bn.py  (prints how many were put back and the largest output difference)"""
import json
import os
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch import nn  # noqa: E402

WEIGHTS = Path(os.environ.get('TEXT_MASK_BN_WEIGHTS', Path(__file__).resolve().parent / 'weights' / 'PP-OCRv6_small_det.safetensors'))


def read(path=WEIGHTS):
    """The tensors of a safetensors file, read by hand: a length, a JSON header, raw numbers."""
    with open(path, 'rb') as f:
        n = struct.unpack('<Q', f.read(8))[0]
        head = json.loads(f.read(n))
        data = f.read()
    head.pop('__metadata__', None)
    return {k: np.frombuffer(data[v['data_offsets'][0]:v['data_offsets'][1]], '<f4').reshape(v['shape']).copy() for k, v in head.items() if v['dtype'] == 'F32'}


def put_back(backbone, path=WEIGHTS, eps_choices=(1e-5, 1e-3), reference=None):
    """Replaces fused convolutions of the backbone by convolution + BatchNorm2d.  Returns how many.

    A backbone that has been trained on no longer matches the file.  Then `reference` is a backbone
    with the first, fused weights: it says which convolution is which, and the trained convolution is
    rewritten as the same function with the file's normalization after it (weight divided by the
    normalization's scale, the normalization's shift taking up the convolution's bias)."""
    t = read(path)
    trained = backbone if reference is not None else None
    if reference is not None:
        backbone, target = reference, backbone
    else:
        target = backbone
    # A normalized convolution is <prefix>.convolution.weight with <prefix>.<norm or normalization>.running_var beside it.
    normed = {k.rsplit('.', 2)[0]: k.split('.')[-2] for k in t if k.endswith('.running_var') and k.rsplit('.', 2)[0] + '.convolution.weight' in t}
    used, count = set(), 0
    for name, conv in list(backbone.named_children()):
        if not isinstance(conv, nn.Conv2d):
            continue
        c = conv.weight.detach().numpy()
        best = None
        for p, nm in normed.items():
            w = t[p + '.convolution.weight']
            if p in used or w.shape != c.shape:
                continue
            for eps in eps_choices:
                scale = t[f'{p}.{nm}.weight'] / np.sqrt(t[f'{p}.{nm}.running_var'] + eps)
                err = float(np.abs(w * scale[:, None, None, None] - c).max() / max(1e-9, np.abs(c).max()))
                if best is None or err < best[0]:
                    best = (err, p, eps, scale)
        if best is None or best[0] > 5e-3:  # the fused weights were stored in half precision
            continue
        err, p, eps, scale = best
        nm = normed[p]
        used.add(p)
        plain = nn.Conv2d(conv.in_channels, conv.out_channels, conv.kernel_size, conv.stride, conv.padding, conv.dilation, conv.groups, bias=False)
        bn = nn.BatchNorm2d(conv.out_channels, eps=eps)
        with torch.no_grad():
            plain.weight.copy_(torch.from_numpy(t[p + '.convolution.weight']))
            bn.weight.copy_(torch.from_numpy(t[f'{p}.{nm}.weight']))
            bn.bias.copy_(torch.from_numpy(t[f'{p}.{nm}.bias']))
            bn.running_mean.copy_(torch.from_numpy(t[f'{p}.{nm}.running_mean']))
            bn.running_var.copy_(torch.from_numpy(t[f'{p}.{nm}.running_var']))
            if trained is not None:
                now = getattr(trained, name)
                sc = torch.from_numpy(scale.astype('f4'))
                live = sc.abs() > 1e-6  # a channel whose normalization scale is zero gives a constant: its weights stay the file's
                plain.weight[live] = now.weight.detach().cpu()[live] / sc[live, None, None, None]
                bn.bias.copy_((now.bias.detach().cpu() if now.bias is not None else bn.bias) + bn.running_mean * sc)
        setattr(target, name, nn.Sequential(plain, bn).train(target.training))  # a new layer follows the model's mode
        count += 1
    return count


if __name__ == '__main__':
    from model import GH, GW, build_backbone
    fused, kept = build_backbone().eval(), build_backbone()
    n = put_back(kept)
    kept.eval()
    x = torch.randn(2, 3, GH, GW)
    with torch.no_grad():
        a, b = fused(x), kept(x)
    for name, u, v in zip(('stem', 'neck'), a, b):
        print(f'{name}: largest difference {float((u - v).abs().max()):.4f} against a largest value of {float(u.abs().max()):.2f}')
    print('batch-norm layers put back:', n, 'of 36 in the file; parameters now', sum(p.numel() for p in kept.parameters()))
