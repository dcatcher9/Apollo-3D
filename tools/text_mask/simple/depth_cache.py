"""Depth (Depth Anything V2 small, relative: larger = nearer) of the test pictures, at the network's grid, for the
depth-aware score (owner 12-09: the host protects only where the depth behind varies).
depth_cache/free/<j>.npy (the text-free pictures), depth_cache/held/<k>.npy (the held-out videos' frames)."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
sys.path.insert(0, str(paths.depth_anything()[0]))
import evaluate2 as V  # noqa: E402
from depth_anything_v2.dpt import DepthAnythingV2  # noqa: E402

out = (paths.simple_work() / 'depth_cache')
m = DepthAnythingV2(encoder='vits', features=64, out_channels=[48, 96, 192, 384])
m.load_state_dict(torch.load(paths.depth_anything()[1],
                             map_location='cpu', weights_only=True))
m = m.cuda().eval()


def depth(rgb, size):
    d = m.infer_image(np.ascontiguousarray(rgb[..., ::-1]), 518)
    return cv2.resize(d, size[::-1], interpolation=cv2.INTER_AREA).astype(np.float16)


FREE = (paths.p1() / 'eval2_tier')
rows = json.loads((FREE / 'free.json').read_text(encoding='utf-8'))
(out / 'free').mkdir(parents=True, exist_ok=True)
for j in range(len(rows)):
    nat = V._native(FREE, 'free', j)
    np.save(out / 'free' / f'{j}.npy', depth(nat, V.E.net_size(*nat.shape[:2])))
bank = (paths.p1() / 'real_bank_test_g/s27')
FRAMES = Path(json.loads((bank / 'manifest.json').read_text(encoding='utf-8'))['real']['frames'])
(out / 'held').mkdir(parents=True, exist_ok=True)
for k, source, stem in json.loads((bank / 'index.json').read_text(encoding='utf-8')):
    nat = cv2.imdecode(np.fromfile(str(FRAMES / source / f'{stem}.png'), np.uint8), cv2.IMREAD_COLOR)[..., ::-1]
    np.save(out / 'held' / f'{k}.npy', depth(nat, np.load(bank / f'{k:06d}.npz')['stroke'].shape))
print('done', len(rows))
