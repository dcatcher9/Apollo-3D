"""Cut one frame every 20 s (skipping the first 8 s and the last 15 s) from the downloaded drawn /
flat-illustration videos (the films listed in README.md), at their own size, as PNG.

Usage: python -I film_frames.py <video-dir> <frames-dir>

The videos are untrusted input: they are only decoded by the approved FFmpeg.
"""
import json
import os
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote

# The FFmpeg the host's build ships (cmake-build-relwithdebinfo/tools), or the folder TEXT_MASK_FFMPEG names.
TOOLS = Path(os.environ.get('TEXT_MASK_FFMPEG', Path(__file__).resolve().parents[2] / 'cmake-build-relwithdebinfo' / 'tools'))
FFMPEG, FFPROBE = str(TOOLS / 'ffmpeg.exe'), str(TOOLS / 'ffprobe.exe')
EVERY, HEAD, TAIL = 20, 8, 15
# The six films by the start of their Commons file name (as saved, or URL-encoded as the address has it).
KEYS = {'Morevna_Project_-_Pepper': 'pc6', 'Pepper&Carrot_Episode_3': 'pc3', 'Morevna_Episode_3': 'morevna3',
        'Vad_': 'whiteboard', 'El_Ni': 'elnino', 'Explaining_the_Circular': 'circular'}

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
dst.mkdir(parents=True, exist_ok=True)
total = 0
for video in sorted(src.iterdir()):
    if video.suffix not in ('.webm', '.ogv'):
        continue
    key = next((v for k, v in KEYS.items() if unquote(video.name).startswith(k)), None)
    if key is None:
        print('not one of the six films, left out:', video.name)
        continue
    info = json.loads(subprocess.run([FFPROBE, '-v', 'error', '-show_entries', 'format=duration', '-of', 'json', str(video)],
                                     capture_output=True, check=True, text=True).stdout)
    duration = float(info['format']['duration'])
    n = 0
    t = HEAD
    while t < duration - TAIL:
        out = dst / f'{key}_{t:04d}.png'
        if not out.exists():
            subprocess.run([FFMPEG, '-v', 'error', '-ss', str(t), '-i', str(video), '-frames:v', '1', str(out)], check=True)
        n += 1
        t += EVERY
    total += n
    print(key, n, 'frames')
print(total, 'frames')
