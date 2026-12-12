"""Find background frames that already carry text (titles, burned-in captions).
Usage: plate_text.py <checkpoint.pt> [more checkpoints]
Writes plates_with_text.json with the file names whose strips the model protects."""
from collections import Counter
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402

import paths  # noqa: E402
from elements import CUT  # noqa: E402
from model import Mask  # noqa: E402
from picture_similarity import read_rgb  # noqa: E402
from review_files import save_json  # noqa: E402
from scoring_nets import scoring_state  # noqa: E402


def scan(checkpoints, exclude=()):
    if not checkpoints:
        raise SystemExit(__doc__)
    files = [f for f in sorted((paths.work() / 'plates').glob('*.jpg')) if f.name not in exclude]
    if not files:
        raise ValueError('no candidate background frames')
    dev = torch.device('cuda')
    models = []
    for checkpoint in checkpoints:
        model = Mask()
        model.load_state_dict(scoring_state(checkpoint)['model'])
        models.append(model.to(dev).eval())
    counts = {}
    for f in files:
        rgb = read_rgb(f)
        if rgb.shape[:2] != (1080, 1920):
            raise ValueError(f'{f}: expected a 1920x1080 plate from plates.py')
        # Each strip takes the maximum across models before the three counts are summed.
        counts[f.name] = 0
        for y in (0, 380, 760):
            strip = torch.from_numpy(rgb[y:y + 320]).to(dev)
            counts[f.name] += max(int((m.predict(strip)[0] >= CUT).sum()) for m in models)
    return counts


if __name__ == '__main__':
    counts = scan(sys.argv[1:])
    v = np.array(list(counts.values()))
    print('plates', len(v), 'protected pixels per plate: median', int(np.median(v)),
          'over 300:', int((v > 300).sum()), 'over 1500:', int((v > 1500).sum()), 'over 6000:', int((v > 6000).sum()))
    bad = sorted(k for k, n in counts.items() if n > 300)
    save_json(paths.PLATES_WITH_TEXT, dict(counts=counts, drop=bad), indent=0)
    print('dropped by video:', dict(Counter(k.rsplit('_', 1)[0] for k in bad)))
