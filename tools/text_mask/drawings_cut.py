"""Cut the fresh caption-free test frames from the downloaded Commons videos.

Usage: drawings_cut.py <download-dir> <frames-dir>

One full 1920x1080 frame every few seconds of each video (skipping the first and last seconds,
which hold titles and credits), written as PNG; and contact sheets of their bottom 30% (the band
the host reads of a 16:9 picture) so that frames showing any text can be found and dropped by eye.
The videos are untrusted input: they are only decoded by the approved FFmpeg, from their folder.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from review_files import save_json  # noqa: E402
from film_cuts import cut, review_sheets  # noqa: E402


def key(video):
    return video.stem.replace('Simpleshow-foundation_', 'ss_').replace('Simpleshow_foundation_', 'ss_')[:28]


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])

    names = cut(src, dst, key, 4, scale=True)
    review_sheets(dst, dst, names, quality=80, band=True)
    save_json(dst / 'index.json', names, indent=1)
    print(len(names), 'frames')


if __name__ == '__main__':
    main()
