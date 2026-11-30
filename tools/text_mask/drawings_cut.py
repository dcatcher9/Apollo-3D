"""Cut the fresh caption-free test frames from the downloaded Commons videos.

Usage: drawings_cut.py <download-dir> <frames-dir>

One full 1920x1080 frame every few seconds of each video (skipping the first and last seconds,
which hold titles and credits), written as PNG; and contact sheets of their bottom 30% (the band
the host reads of a 16:9 picture) so that frames showing any text can be found and dropped by eye.
The videos are untrusted input: they are only decoded by the approved FFmpeg, from their folder.
"""
import json
import os
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

# The FFmpeg the host's build ships (cmake-build-relwithdebinfo/tools), or the folder TEXT_MASK_FFMPEG names.
TOOLS = Path(os.environ.get('TEXT_MASK_FFMPEG', Path(__file__).resolve().parents[2] / 'cmake-build-relwithdebinfo' / 'tools'))
FFMPEG, FFPROBE = str(TOOLS / 'ffmpeg.exe'), str(TOOLS / 'ffprobe.exe')
EVERY = 4.0
HEAD, TAIL = 8.0, 15.0

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
dst.mkdir(parents=True, exist_ok=True)
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 22)
index = []
for video in sorted(src.iterdir()):
    if video.suffix not in ('.webm', '.ogv'):
        continue
    info = json.loads(subprocess.run([FFPROBE, '-v', 'error', '-show_entries', 'format=duration', '-of', 'json', str(video)],
                                     capture_output=True, check=True, text=True).stdout)
    duration = float(info['format']['duration'])
    stem = video.stem.replace('Simpleshow-foundation_', 'ss_').replace('Simpleshow_foundation_', 'ss_')[:28]
    t = HEAD
    while t < duration - TAIL:
        out = dst / f'{stem}_{int(t):04d}.png'
        if not out.exists():
            subprocess.run([FFMPEG, '-v', 'error', '-ss', f'{t:.2f}', '-i', str(video), '-frames:v', '1',
                            '-vf', 'scale=1920:1080', str(out)], check=True)
        index.append(out.name)
        t += EVERY
(dst / 'index.json').write_text(json.dumps(index, indent=1))
print(len(index), 'frames')

# Contact sheets: 12 bands a sheet, each labelled with its file name.
for s in range(0, len(index), 12):
    rows = []
    for name in index[s:s + 12]:
        band = np.asarray(Image.open(dst / name).convert('RGB'))[-320:]
        tile = Image.fromarray(band).resize((960, 160))
        canvas = Image.new('RGB', (960, 190), (20, 20, 20))
        canvas.paste(tile, (0, 30))
        ImageDraw.Draw(canvas).text((6, 2), name, font=font, fill=(240, 240, 240))
        rows.append(np.asarray(canvas))
    Image.fromarray(np.concatenate(rows, 0)).save(dst / f'sheet_{s // 12:02d}.jpg', quality=80)
