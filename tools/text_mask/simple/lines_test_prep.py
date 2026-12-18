"""Frames for a real test of lines (owner 12-10): the frames the readers of intro_scan found an overlaid line on,
a few per clip and kind, at their own size (lines_test/full) and with a labelled 100 px grid for the readers who
box the lines (lines_test/grid)."""
import json
import subprocess
import sys
from pathlib import Path

import cv2

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402


def main():
    FF = paths.ffmpeg()[0]
    D = paths.simple_work()
    clips = dict(json.loads((D / 'intro_scan/clips.json').read_text(encoding='utf-8')))
    PICK = {15: [6, 7, 21, 74, 79, 96, 97, 102, 119, 132, 160, 251, 265, 294, 301, 305],
            8: [5, 25, 45, 65, 85, 105], 10: [20, 50, 80, 110, 150, 190, 386, 390, 394, 398, 401, 3, 134, 224, 307, 364],
            17: [40, 90, 140, 190, 240, 290], 24: [5, 20, 35, 50, 65, 90, 72], 23: [84, 85, 86, 90, 91, 92, 102],
            0: [6], 11: [31]}
    out = D / 'lines_test'
    (out / 'full').mkdir(parents=True, exist_ok=True)
    (out / 'grid').mkdir(exist_ok=True)
    ids = []
    for c, frames in PICK.items():
        for n in frames:
            name = f'c{c:02d}_{n:04d}'
            f = out / 'full' / f'{name}.png'
            subprocess.run([FF, '-v', 'error', '-y', '-ss', str((n - 1) * 2 + 1), '-i', clips[c], '-frames:v', '1', str(f)])
            im = cv2.imread(str(f))
            if im is None:
                continue
            h, w = im.shape[:2]
            for x in range(0, w, 100):
                cv2.line(im, (x, 0), (x, h), (255, 255, 0), 1)
                for y in (14, h // 2, h - 6):
                    cv2.putText(im, str(x), (x + 2, y), cv2.FONT_HERSHEY_SIMPLEX, .45, (0, 0, 0), 3)
                    cv2.putText(im, str(x), (x + 2, y), cv2.FONT_HERSHEY_SIMPLEX, .45, (0, 255, 255), 1)
            for y in range(0, h, 100):
                cv2.line(im, (0, y), (w, y), (255, 255, 0), 1)
                for x in (2, w // 2, w - 40):
                    cv2.putText(im, str(y), (x, y + 14), cv2.FONT_HERSHEY_SIMPLEX, .45, (0, 0, 0), 3)
                    cv2.putText(im, str(y), (x, y + 14), cv2.FONT_HERSHEY_SIMPLEX, .45, (0, 255, 255), 1)
            cv2.imwrite(str(out / 'grid' / f'{name}.jpg'), im, [cv2.IMWRITE_JPEG_QUALITY, 92])
            ids.append([name, w, h])
    (out / 'frames.json').write_text(json.dumps(ids))
    print(len(ids), 'frames', sorted({(w, h) for _, w, h in ids}))


if __name__ == '__main__':
    main()
