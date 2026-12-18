"""Cut one frame every 20 s (skipping the first 8 s and the last 15 s) from the downloaded drawn /
flat-illustration videos (the films listed in README.md), at their own size, as PNG.

Usage: python -I film_frames.py <video-dir> <frames-dir>

The videos are untrusted input: they are only decoded by the approved FFmpeg.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from film_cuts import cut, film_key, TRAIN_EVERY  # noqa: E402


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])

    names = cut(src, dst, film_key, TRAIN_EVERY)
    print(len(names), 'frames')


if __name__ == '__main__':
    main()
