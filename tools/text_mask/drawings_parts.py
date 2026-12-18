"""Which part of the text mask marks the fresh caption-free test frames: the ink maps or the
level-line ("text row") region.

Usage: drawings_parts.py <frames-dir> <exclude.txt> label=checkpoint.pt [...]

For each text-free frame, the 16:9 band (bottom 320 rows) is read as the host reads it (area mean
to 960x160), and at that 160x960 grid are counted the cells where
  ink    the ungated ink map's hi probability is 0.5 or more (ink at any angle),
  row    the text-row region (level line and not logo) is 0.5 or more,
  both   both, which is where the text mask can be.
Printed per model: the three counts over all frames, and the frames with any row cell.
"""
import json
import sys
from pathlib import Path


def main():
    ROOT = Path(__file__).resolve().parent
    sys.path.insert(0, str(ROOT))

    import numpy as np  # noqa: E402
    import torch  # noqa: E402
    from PIL import Image  # noqa: E402

    from model import Mask, to_band  # noqa: E402

    frames_dir = Path(sys.argv[1])
    exclude = {ln.split('|')[0].strip() for ln in Path(sys.argv[2]).read_text(encoding='utf-8').splitlines() if ln.strip()}
    dev = torch.device('cuda')
    names = [n for n in json.loads((frames_dir / 'index.json').read_text()) if n not in exclude]
    bands = [np.ascontiguousarray(np.asarray(Image.open(frames_dir / n).convert('RGB'))[-320:]) for n in names]
    print(len(names), 'text-free frames, 16:9 band, cells of 160x960')
    print('model    | ink cells | row cells | both | frames with row cells')
    for spec in sys.argv[3:]:
        label, path = spec.split('=', 1)
        m = Mask().to(dev).eval()
        m.load_state_dict(torch.load(path, map_location=dev, weights_only=True)['model'])
        ink = row = both = frames = 0
        with torch.no_grad():
            for b in bands:
                rgb = (torch.from_numpy(b).to(dev).float() / 255)[None]
                raw, level, _, _ = m.coarse.parts(to_band(rgb, 'area'))
                i = raw[0, 1].sigmoid() >= .5
                r = m.coarse.line_region(level)[0, 0] >= .5
                ink += int(i.sum())
                row += int(r.sum())
                both += int((i & r).sum())
                frames += int(r.any())
        print(f'{label:8s} | {ink:9d} | {row:9d} | {both:5d} | {frames} of {len(names)}')


if __name__ == '__main__':
    main()
