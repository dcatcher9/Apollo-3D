"""The 'films' test group of the whole-picture model ($TEXT_MASK_FP_TEST/films): one frame every 3 s (skipping
the first 8 s and the last 15 s) of the three drawn films kept out of training from 30 November 2026 on
(Pepper&Carrot episode 3, the Creative Commons whiteboard film, the WMO El Nino explainer; downloaded with
the six films of film_frames.py), at their own size, as PNG, with frames/index.json and contact sheets of
12 for the eye check; then keep.json, the frames that show no text by the eye check of 30 November 2026.

Dropped: titles, map legends, credits, book pages, a phone screen, decoder-broken green frames, all
whiteboard frames after 59 s (written words throughout), and the times that match a training frame of
film_frames.py (8 + 20k s) exactly.

Usage: python -I film_test_cut.py <video-dir> <out-dir>
The videos are untrusted input: they are only decoded by the approved FFmpeg (paths.ffmpeg()).
"""
import json
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
from PIL import Image, ImageDraw, ImageFont  # noqa: E402

import paths  # noqa: E402

if len(sys.argv) != 3:
    raise SystemExit(__doc__)
FFMPEG, FFPROBE = paths.ffmpeg()
EVERY, HEAD, TAIL = 3, 8, 15
KEYS = {'Pepper&Carrot_Episode_3': 'pc3', 'Vad_': 'whiteboard', 'El_Ni': 'elnino'}

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
frames = dst / 'frames'
frames.mkdir(parents=True, exist_ok=True)
names = []
for video in sorted(src.iterdir()):
    key = next((v for k, v in KEYS.items() if unquote(video.name).startswith(k)), None)
    if key is None:
        continue
    info = json.loads(subprocess.run([FFPROBE, '-v', 'error', '-show_entries', 'format=duration', '-of', 'json', str(video)],
                                     capture_output=True, check=True, text=True).stdout)
    duration = float(info['format']['duration'])
    t = HEAD
    while t < duration - TAIL:
        out = frames / f'{key}_{t:04d}.png'
        if not out.exists():
            subprocess.run([FFMPEG, '-v', 'error', '-ss', str(t), '-i', str(video), '-frames:v', '1', str(out)], check=True)
        names.append(out.name)
        t += EVERY
(frames / 'index.json').write_text(json.dumps(names))
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 20)
for s in range(0, len(names), 12):
    tiles = []
    for n in names[s:s + 12]:
        t = Image.open(frames / n).convert('RGB')
        t.thumbnail((640, 360))
        c = Image.new('RGB', (640, 392), (20, 20, 20))
        c.paste(t, (0, 32))
        ImageDraw.Draw(c).text((6, 4), n, font=font, fill=(240, 240, 240))
        tiles.append(np.asarray(c))
    while len(tiles) % 3:
        tiles.append(np.zeros_like(tiles[0]))
    Image.fromarray(np.concatenate([np.concatenate(tiles[k:k + 3], 1) for k in range(0, len(tiles), 3)], 0)).save(dst / f'sheet_{s // 12:02d}.jpg', quality=85)
print(len(names), 'frames')

# The eye check's result.
drop = {f'elnino_{t:04d}.png' for t in (8, 11, 44, 47, 50, 68, 74, 77, 80, 83, 86, 89, 119)}
drop |= {f'pc3_{t:04d}.png' for t in (8, 11, 17, 59, 68, 71, 74, 77, 128)}
drop |= {f'pc3_{t:04d}.png' for t in range(152, 200)}
white = {f'whiteboard_{t:04d}.png' for t in (44, 47, 50, 53, 56, 59)}
keep = [n for n in names if n not in drop and (not n.startswith('whiteboard') or n in white)]
(dst / 'keep.json').write_text(json.dumps(keep))
print(len(keep), 'kept of', len(names), {k: sum(n.startswith(k) for n in keep) for k in ('elnino', 'pc3', 'whiteboard')})
