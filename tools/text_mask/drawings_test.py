"""Score text-mask models on the fresh caption-free test frames (drawings_cut.py).

Usage: drawings_test.py <frames-dir> <out-dir> <exclude.txt> label=checkpoint.pt [...]

exclude.txt lists frame file names that show text of any kind (one a line; text after "|" is
ignored); those frames are left out, so every pixel a model protects in the rest is a false mark.
Each frame is read as the host reads four pictures cut from it:
  16:9   the frame itself, band = bottom 320 rows
  4:3    the middle 1440x1080, band = bottom 320 rows, stretched to 6:1 by the network's resize
  1:1    the middle 1080x1080, band = bottom 320 rows
  9:16   the middle 608x1080 enlarged to 1080x1920, band = bottom 569 rows
Printed: per model and picture, protected pixels in all, per 1000 band pixels, and frames with any
protected pixel. Written: a sheet of the frames with the most marks over all models.
"""
import json
import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image, ImageDraw, ImageFont  # noqa: E402

from model import Mask  # noqa: E402

frames_dir, out = Path(sys.argv[1]), Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)
exclude = {line.split('|')[0].strip() for line in Path(sys.argv[3]).read_text(encoding='utf-8').splitlines() if line.strip()}
dev = torch.device('cuda')
models = {}
for spec in sys.argv[4:]:
    label_, path = spec.split('=', 1)
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(path, map_location=dev, weights_only=True)['model'])
    models[label_] = m
names = list(models)
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 24)


def rows(W, H):
    return min(H, max(math.ceil(W / 6), math.ceil(8 * H / 27)))


def pictures(frame):
    H, W, _ = frame.shape
    out_ = {'16:9': frame}
    for name, w in (('4:3', 1440), ('1:1', 1080)):
        x = (W - w) // 2
        out_[name] = frame[:, x:x + w]
    x = (W - 608) // 2
    out_['9:16'] = cv2.resize(frame[:, x:x + 608], (1080, 1920), interpolation=cv2.INTER_CUBIC)
    return out_


index = [n for n in json.loads((frames_dir / 'index.json').read_text()) if n not in exclude]
print(len(index), 'frames without text;', len(exclude), 'left out')
SHAPES = ['16:9', '4:3', '1:1', '9:16']
total = {(n, s): [0, 0, 0] for n in names for s in SHAPES}  # pixels, band pixels, frames with marks
per_frame = []
with torch.no_grad():
    for fname in index:
        frame = np.ascontiguousarray(np.asarray(Image.open(frames_dir / fname).convert('RGB')))
        marks = {}
        for shape, pic in pictures(frame).items():
            H, W, _ = pic.shape
            band = np.ascontiguousarray(pic[H - rows(W, H):])
            t = torch.from_numpy(band).to(dev)
            for n in names:
                z = models[n].predict(t)[0] >= 38
                total[(n, shape)][0] += int(z.sum())
                total[(n, shape)][1] += z.size
                total[(n, shape)][2] += int(z.any())
                if shape == '16:9':
                    marks[n] = z
        per_frame.append((sum(int(z.sum()) for z in marks.values()), fname, frame[-320:], marks))

print('model | picture | protected pixels | per 1000 band pixels | frames with any')
for n in names:
    for s in SHAPES:
        px, area, fr = total[(n, s)]
        print(f'{n:8s} | {s:5s} | {px:8d} | {1000 * px / area:6.3f} | {fr} of {len(index)}')

per_frame.sort(key=lambda r: -r[0])
rows_ = []
for _, fname, band, marks in per_frame[:12]:
    tiles = [band] + [np.where(marks[n][..., None], np.array([60, 235, 60], 'u1'), (band * .45).astype('u1')) for n in names]
    labels = [fname] + [f'{n}: {int(marks[n].sum())} px' for n in names]
    row = []
    for tile, text in zip(tiles, labels):
        im = Image.fromarray(np.ascontiguousarray(tile)).resize((720, 120))
        canvas = Image.new('RGB', (720, 152), (24, 24, 24))
        canvas.paste(im, (0, 32))
        ImageDraw.Draw(canvas).text((6, 2), text, font=font, fill=(235, 235, 235))
        row.append(np.asarray(canvas))
    rows_.append(np.concatenate(row, 1))
Image.fromarray(np.concatenate(rows_, 0)).save(out / 'most_marked.jpg', quality=82)
