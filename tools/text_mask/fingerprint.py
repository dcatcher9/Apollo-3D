"""Fingerprints of the training data and the network, to show that a change of the code changes nothing a recipe
uses (owner 1 December 2026: keep only the switches used): the SHA-256 of the first N items of
full_synth.Pictures (seed 27; the picture and every label plane) under the current environment, and of a
checkpoint's coarse parts() on a fixed random input. The values of the candidate's lineage, taken with N = 40
before and after the unused switches were removed (identical), are in RESULTS.md.

Usage: (the environment of a recipe) python -I fingerprint.py <N> [checkpoint]
"""
import hashlib
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    import numpy as np  # noqa: E402

    import full_synth as fs  # noqa: E402

    n = int(sys.argv[1])
    ds = fs.Pictures(6, seed=27)
    h = hashlib.sha256()
    for i in range(n):
        for part in ds[i]:
            h.update(np.ascontiguousarray(part).tobytes() if isinstance(part, np.ndarray) else repr(part).encode())
    print('data', h.hexdigest())
    if len(sys.argv) > 2:
        import torch
        from model import Mask
        m = Mask().eval()
        m.load_state_dict(torch.load(sys.argv[2], map_location='cpu', weights_only=True)['model'])
        torch.manual_seed(5)
        x = torch.rand(1, 3, fs.GH, fs.GW)
        with torch.no_grad():
            outs = m.coarse.parts(x)
        h2 = hashlib.sha256()
        for o in outs:
            h2.update(o.numpy().round(5).tobytes())
        print('model', h2.hexdigest())


if __name__ == '__main__':
    main()
