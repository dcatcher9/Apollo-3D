"""Cut one frame every MORE_EVERY seconds (default 3; skipping the first 8 s and the last 15 s) from every
video in a folder, at its own size, as PNG, with frames/index.json, and contact sheets of MORE_PER whole
frames (default 12; 3 a row, or 4 a row above 12) to drop any frame that shows text by eye.

The Blender films were cut with MORE_EVERY=5 MORE_PER=20 (blender_keep.py keeps the text-free ones); the
four short films of round h4's drawn backgrounds with the defaults.

Usage: [MORE_EVERY=s] [MORE_PER=n] python -I more_cut.py <video-dir> <out-dir>
The videos are untrusted input: they are only decoded by the approved FFmpeg (paths.ffmpeg()).
"""
import json
import os
import re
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
EVERY, HEAD, TAIL = int(os.environ.get('MORE_EVERY', '3')), 8, 15
PER = int(os.environ.get('MORE_PER', '12'))  # frames per contact sheet (3 or 4 a row)
COLS = 4 if PER > 12 else 3

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
frames = dst / 'frames'
frames.mkdir(parents=True, exist_ok=True)
names = []
for video in sorted(src.iterdir()):
    if video.suffix not in ('.webm', '.ogv'):
        continue
    key = re.sub(r'[^A-Za-z0-9]+', '', unquote(video.stem))[:14].lower()
    info = json.loads(subprocess.run([FFPROBE, '-v', 'error', '-show_entries', 'format=duration', '-of', 'json', str(video)],
                                     capture_output=True, check=True, text=True).stdout)
    duration = float(info['format']['duration'])
    t = HEAD
    while t < duration - TAIL:
        out = frames / f'{key}_{t:04d}.png'
        if not out.exists():
            subprocess.run([FFMPEG, '-v', 'error', '-ss', str(t), '-i', str(video), '-frames:v', '1', str(out)], check=True)
        if out.exists():
            names.append(out.name)
        t += EVERY
(frames / 'index.json').write_text(json.dumps(names))
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 20)
tw = 1920 // COLS
for s in range(0, len(names), PER):
    tiles = []
    for n in names[s:s + PER]:
        t = Image.open(frames / n).convert('RGB')
        t.thumbnail((tw, tw * 9 // 16))
        c = Image.new('RGB', (tw, tw * 9 // 16 + 32), (20, 20, 20))
        c.paste(t, (0, 32))
        ImageDraw.Draw(c).text((6, 4), n, font=font, fill=(240, 240, 240))
        tiles.append(np.asarray(c))
    while len(tiles) % COLS:
        tiles.append(np.zeros_like(tiles[0]))
    Image.fromarray(np.concatenate([np.concatenate(tiles[k:k + COLS], 1) for k in range(0, len(tiles), COLS)], 0)).save(dst / f'sheet_{s // PER:02d}.jpg', quality=80)
print(len(names), 'frames')
