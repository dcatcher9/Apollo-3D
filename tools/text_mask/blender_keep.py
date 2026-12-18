"""The Blender open movie frames (more_cut.py's cut, one every 5 s) kept after the eye check of 1 December
2026 of its sheets (credits, titles, black frames and anything with letters dropped: the ranges below),
written as JPEG text-free backgrounds: the 3d pool of build_pools.py ($TEXT_MASK_BLENDER/hard). Writes
keep.json and drop.txt beside the cut.

Usage: python -I blender_keep.py <cut-dir> <out-dir>
"""
import json
import sys
from pathlib import Path

from PIL import Image


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    cut, out = Path(sys.argv[1]), Path(sys.argv[2])
    DROP_RANGES = {  # name prefix: (first second, last second) dropped, both included
        'bigbuckbunny4k': [(498, 9999)],
        'chargeblendero': [(188, 9999)],
        'coffeerunblend': [(163, 9999)],
        'sintelmovie4kw': [(8, 18), (93, 103), (148, 148), (438, 438), (678, 678), (748, 9999)],
        'springblendero': [(18, 18), (83, 83), (418, 9999)],
        'spritefrightbl': [(8, 8), (53, 53), (63, 63), (118, 118), (178, 193), (243, 243), (433, 438), (558, 9999)],
        'wingitblendero': [(33, 33), (83, 83), (163, 163), (173, 173), (183, 9999)],
    }
    names = json.loads((cut / 'frames' / 'index.json').read_text())
    keep, drop = [], []
    for n in names:
        key, t = n[:-4].rsplit('_', 1)
        t = int(t)
        (drop if any(a <= t <= b for a, b in DROP_RANGES[key]) else keep).append(n)
    out.mkdir(parents=True, exist_ok=True)
    for n in keep:
        Image.open(cut / 'frames' / n).convert('RGB').save(out / (n[:-4] + '.jpg'), quality=92)
    (cut / 'keep.json').write_text(json.dumps(keep))
    (cut / 'drop.txt').write_text('\n'.join(drop) + '\n')
    print(len(keep), 'kept', len(drop), 'dropped')


if __name__ == '__main__':
    main()
