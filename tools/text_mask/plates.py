"""Cut caption-free frames from the study's source videos, as backgrounds for generated captions.

Only videos of the fitting sources and of earlier development clips are read; none of the
selection or diagnostic sources (see stroke_field_protocol.json) is touched.
"""
import sys

import cv2
import numpy as np

import paths

LAB = paths.study()
OUT = paths.work() / 'plates'
VIDEOS = [
    'material-reserve/starwars/input.vob', 'bitmap-reserve/vob/input.mkv', 'material-reserve/c4/input.ts',
    'edge-reserve/bbc/input.ts', 'publisher-pairs/aguilar/clean.webm', 'stable-confirm/italy/clean.webm',
    'rim-english/egypt/clean.webm', 'inkgate-fresh/ramallah/clean.webm', 'publisher-pairs/mandiberg/clean.webm',
    'editorial-holdout/jerusalem/clean.webm', 'backing-confirm/editathon/clean.webm', 'presence-fresh/ektara/clean.webm',
    'gap-confirm/letter/clean.webm', 'presence-fresh/birthday/clean.webm', 'native-replay-fresh/anthem/clean.webm',
    'spectrum-english/botany/clean.webm', 'span-fresh/moma/clean.webm', 'presence-fresh/knowledge/clean.webm',
    'inkgate-fresh/hongkong/clean.webm',
]
PER = int(sys.argv[1]) if len(sys.argv) > 1 else 70
TAG = sys.argv[2] if len(sys.argv) > 2 else ''  # a tag keeps a second, denser pass from overwriting the first
OUT.mkdir(parents=True, exist_ok=True)
total = 0
for v in VIDEOS:
    cap = cv2.VideoCapture(str(LAB / v))
    n = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    name = v.replace('/', '_').rsplit('.', 1)[0]
    got = 0
    if n <= 0:
        print('no frame count', v)
        n = 3000
    prev = None
    for k, pos in enumerate(np.linspace(n * 0.03, n * 0.97, PER).astype(int)):
        cap.set(cv2.CAP_PROP_POS_FRAMES, int(pos))
        ok, frame = cap.read()
        if not ok or frame is None:
            continue
        frame = cv2.resize(frame, (1920, 1080), interpolation=cv2.INTER_AREA if frame.shape[1] > 1920 else cv2.INTER_CUBIC)
        small = cv2.resize(frame, (64, 36)).astype(np.float32)
        if small.std() < 6 or (prev is not None and np.abs(small - prev).mean() < 2.5):
            continue  # blank frame, or the same shot as the frame before
        prev = small
        cv2.imwrite(str(OUT / f'{name}_{TAG}{k:03d}.jpg'), frame, [cv2.IMWRITE_JPEG_QUALITY, 95])
        got += 1
    total += got
    print(f'{v}: {got} of {PER} (frames {n})', flush=True)
print('plates', total)
