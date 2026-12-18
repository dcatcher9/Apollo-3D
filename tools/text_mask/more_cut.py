"""Cut one frame every MORE_EVERY seconds (default 3; skipping the first 8 s and the last 15 s) from every
video in a folder, at its own size, as PNG, with frames/index.json, and contact sheets of MORE_PER whole
frames (default 12; 3 a row, or 4 a row above 12) to drop any frame that shows text by eye.

The Blender films were cut with MORE_EVERY=5 MORE_PER=20 (blender_keep.py keeps the text-free ones); the
four short films of round h4's drawn backgrounds with the defaults.

Usage: [MORE_EVERY=s] [MORE_PER=n] python -I more_cut.py <video-dir> <out-dir>
The videos are untrusted input: they are only decoded by the approved FFmpeg (paths.ffmpeg()).
"""
import os
import re
from urllib.parse import unquote
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from review_files import save_json  # noqa: E402
from film_cuts import cut, review_sheets  # noqa: E402


def key(video):
    return re.sub(r'[^A-Za-z0-9]+', '', unquote(video.stem))[:14].lower()


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])

    every = int(os.environ.get('MORE_EVERY', '3'))
    per = int(os.environ.get('MORE_PER', '12'))
    if per <= 0:
        raise SystemExit('MORE_PER must be positive')
    frames = dst / 'frames'
    names = cut(src, frames, key, every)
    review_sheets(frames, dst, names, per, quality=80)
    save_json(frames / 'index.json', names)
    print(len(names), 'frames')


if __name__ == '__main__':
    main()
