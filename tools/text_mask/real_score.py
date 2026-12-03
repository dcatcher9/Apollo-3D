"""Score a checkpoint on the held-out labelled real frames (real_data.py, split 'test'; round "real").

The protection is the host's: the greater of the text mask and the corner logo mask (Mask.predict) on the frame at
its own size, at the host's cut (38/255); a region-grid cell is protected when any of its pixels is.
- per unit (each labelled row/column box, decorations not on their own): the share of its positive cells protected; a unit is MISSED under 20%
  and HIT from 80%; units are counted by kind (row: its cells are mostly row labels, else column);
- positive-cell recall over all units;
- false protection: protected cells labelled negative (0), per frame, and frames with 8 or more such cells;
- corner logos (3, apply_labels.py): the share of their cells protected (owner 12-03: logos are protected; the
  corner logo branch protects them, so they are neither false protection nor the text's recall).
Usage: python -I real_score.py <checkpoint> <frames dir> [out.json]
"""
import json
import os
import sys
from pathlib import Path

import numpy as np
import torch
from PIL import Image

sys.path.insert(0, str(Path(__file__).parent))
from model import Mask  # noqa: E402
from real_data import load  # noqa: E402
from train import unit_masks  # noqa: E402

CUT = 38 / 255
# REAL_BAND=1: score the cached 960x544 band instead of the frame (the scores before 12-03; the per-pixel head was
# never trained at that width, and it gave the held-out notices too little)
BAND = os.environ.get('REAL_BAND') == '1'


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    dev = torch.device('cuda')
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(sys.argv[1], map_location=dev, weights_only=True)['model'])
    d = load(sys.argv[2], 'test', dev)
    n = len(d['files'])
    stats = dict(row=[0, 0, 0], col=[0, 0, 0])  # units, missed, hit
    pos_all = pos_hit = logo_all = logo_hit = 0
    false_cells, false_frames = [], 0
    per_source = {}
    with torch.no_grad():
        for s in range(0, n, 8):
            lab = d['lab'][s:s + 8].to(dev)
            gh, gw = lab.shape[-2:]
            prot = []
            for k in range(lab.shape[0]):
                if BAND:
                    hwc = d['band'][s + k].to(dev).permute(1, 2, 0).contiguous()
                else:  # the frame as the host gets it: the head runs on its own pixels (12-03 review)
                    hwc = torch.from_numpy(np.asarray(Image.open(Path(sys.argv[2]) / f"{d['files'][s + k]}.png")
                                                      .convert('RGB')).copy()).to(dev)
                a = np.maximum(m.predict(hwc, logo='text')[0], m.predict(hwc, logo='corners')[0]) >= CUT * 255
                a = torch.from_numpy(a).to(dev).float()[None, None]
                prot.append(torch.nn.functional.adaptive_max_pool2d(a, (gh, gw))[0, 0] > 0)
            prot = torch.stack(prot)
            box, _ = unit_masks(d['units'][s:s + 8].to(dev), gh, gw)
            pos = (lab == 1) | (lab == 2)
            for i in range(lab.shape[0]):
                src = d['files'][s + i].split('/')[0]
                ps = per_source.setdefault(src, [0, 0, 0])
                for b in box[i]:
                    cells = b & pos[i]
                    k = int(cells.sum())
                    if not k:
                        continue
                    kind = 'row' if int((b & (lab[i] == 1)).sum()) * 2 >= k else 'col'
                    share = float((cells & prot[i]).sum()) / k
                    st = stats[kind]
                    st[0] += 1
                    st[1] += share < .2
                    st[2] += share >= .8
                    ps[0] += 1
                    ps[1] += share < .2
                pos_all += int(pos[i].sum())
                pos_hit += int((pos[i] & prot[i]).sum())
                logo_all += int((lab[i] == 3).sum())
                logo_hit += int(((lab[i] == 3) & prot[i]).sum())
                f = int((prot[i] & (lab[i] == 0)).sum())
                false_cells.append(f)
                false_frames += f >= 8
                ps[2] += f

    def pct(a, b):
        return round(100 * a / max(b, 1), 1)

    res = dict(checkpoint=sys.argv[1], frames=n, recall=pct(pos_hit, pos_all),
               units={k: dict(n=v[0], missed=pct(v[1], v[0]), hit=pct(v[2], v[0])) for k, v in stats.items()},
               logo_cells=logo_all, logo_protected=pct(logo_hit, logo_all),
               false_cells_per_frame=round(sum(false_cells) / max(n, 1), 1),
               false_frames=round(100 * false_frames / max(n, 1), 1),
               per_source={k: dict(units=v[0], missed=v[1], false_cells=v[2]) for k, v in per_source.items()})
    print(json.dumps(res, ensure_ascii=False, indent=1))
    if len(sys.argv) > 3:
        Path(sys.argv[3]).write_text(json.dumps(res, ensure_ascii=False, indent=1), encoding='utf-8')


if __name__ == '__main__':
    sys.exit(main())
