"""Owner 12-10: upright separators appear on character introductions, some in the downloaded clips. Every clip, one
frame each 2 s at 640 px wide, on sheets of 12 for readers to find those frames."""
import json
import subprocess
import sys
from pathlib import Path

import cv2
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402


def main():
    FF = paths.ffmpeg()[0]
    R = paths.research()
    out = (paths.simple_work() / 'intro_scan')
    clips, seen = [], set()
    for d in ('real-clips-20261202', 'real-clips-new-20261202', 'real-clips-test-20261208'):
        for f in sorted((R / d).rglob('*')):
            if f.suffix.lower() in ('.mp4', '.mkv', '.webm') and f.name not in seen:
                seen.add(f.name)
                clips.append(f)
    index = []
    for c, f in enumerate(clips):
        subprocess.run([FF, '-v', 'error', '-y', '-i', str(f), '-vf', 'fps=1/2,scale=640:-2', '-q:v', '4',
                        str(out / 'frames' / f'c{c:02d}_%04d.jpg')], check=False)
        index.append([c, str(f)])
        print(c, f.name[:30], len(list((out / 'frames').glob(f'c{c:02d}_*.jpg'))), flush=True)
    (out / 'clips.json').write_text(json.dumps(index, ensure_ascii=False), encoding='utf-8')
    files = sorted((out / 'frames').glob('*.jpg'))
    for s in range(0, len(files), 12):
        tiles = []
        for f in files[s:s + 12]:
            im = cv2.imread(str(f))
            k = min(640 / im.shape[1], 360 / im.shape[0])
            im = cv2.resize(im, (int(im.shape[1] * k), int(im.shape[0] * k)))
            t = np.zeros((384, 640, 3), np.uint8)
            t[24:24 + im.shape[0], :im.shape[1]] = im
            cv2.putText(t, f.stem, (4, 18), cv2.FONT_HERSHEY_SIMPLEX, .6, (255, 255, 255), 2)
            tiles.append(t)
        tiles += [np.zeros_like(tiles[0])] * (-len(tiles) % 3)
        cv2.imwrite(str(out / 'sheets' / f'sheet_{s // 12:03d}.jpg'),
                    np.vstack([np.hstack(tiles[i:i + 3]) for i in range(0, len(tiles), 3)]), [cv2.IMWRITE_JPEG_QUALITY, 85])
    print('frames', len(files), 'sheets', (len(files) + 11) // 12)


if __name__ == '__main__':
    main()
