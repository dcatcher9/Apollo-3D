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
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from review_files import save_json  # noqa: E402
from film_cuts import HEAD, TEST_FILMS, TRAIN_EVERY, cut, film_key, review_sheets  # noqa: E402


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])

    frames = dst / 'frames'
    names = cut(src, frames, lambda video: film_key(video, TEST_FILMS), 3)
    review_sheets(frames, dst, names)
    save_json(frames / 'index.json', names)
    print(len(names), 'frames')

    # The eye check's result.
    drop = {f'elnino_{t:04d}.png' for t in (8, 11, 44, 47, 50, 68, 74, 77, 80, 83, 86, 89, 119)}
    drop |= {f'pc3_{t:04d}.png' for t in (8, 11, 17, 59, 68, 71, 74, 77, 128)}
    drop |= {f'pc3_{t:04d}.png' for t in range(152, 200)}
    white = {f'whiteboard_{t:04d}.png' for t in (44, 47, 50, 53, 56, 59)}
    keep = [n for n in names if (int(Path(n).stem.rsplit('_', 1)[1]) - HEAD) % TRAIN_EVERY
            and n not in drop and (not n.startswith('whiteboard') or n in white)]
    save_json(dst / 'keep.json', keep)
    print(len(keep), 'kept of', len(names), {k: sum(n.startswith(k) for n in keep) for k in ('elnino', 'pc3', 'whiteboard')})


if __name__ == '__main__':
    main()
