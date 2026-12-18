"""Second pass over the background frames that were kept: drop those the newer model still finds text in.
Usage: plate_text2.py <checkpoint.pt>"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402

import paths  # noqa: E402
from plate_text import scan  # noqa: E402
from review_files import pending, save_json  # noqa: E402


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    old = json.loads(paths.PLATES_WITH_TEXT.read_bytes())
    gone = set(old['drop'])
    new = scan(sys.argv[1:], gone)
    v = np.array(list(new.values()))
    print('kept plates', len(v), 'median', int(np.median(v)), 'over 150:', int((v > 150).sum()), 'over 600:', int((v > 600).sum()))
    more = {k for k, n in new.items() if n > 150}
    old['drop'] = sorted(gone | more)
    old['second_pass'] = new

    pick = sorted(new, key=new.get)[-6:]
    preview = np.zeros((360 if len(pick) <= 3 else 720, 1920, 3), np.uint8)
    for i, name in enumerate(pick):
        y, x = i // 3 * 360, i % 3 * 640
        source = np.fromfile(paths.work() / 'plates' / name, np.uint8)
        preview[y:y + 360, x:x + 640] = cv2.resize(cv2.imdecode(source, cv2.IMREAD_COLOR), (640, 360))
    folder = paths.work() / 'preview'
    folder.mkdir(exist_ok=True)
    ok, encoded = cv2.imencode('.jpg', preview)
    if not ok:
        raise OSError('could not encode second-pass preview')
    with pending(folder / 'plates_second.jpg') as tmp:
        encoded.tofile(tmp)
    save_json(paths.PLATES_WITH_TEXT, old, indent=0)
    print('dropped now', len(old['drop']), 'left', len(new) - len(more))


if __name__ == '__main__':
    main()
