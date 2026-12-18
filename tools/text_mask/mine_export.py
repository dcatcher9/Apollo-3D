"""Export the pictures of a mining run that the eye check found free of text (every picture on a checked
sheet that the check files do not list as text; mine_pictures.py says their form) as JPEGs, long side at
most 1920, into one folder ($TEXT_MASK_MINED/<source>: hard backgrounds, read by build_pools.py). Writes
kept.json there (number, picture, protected px).

Usage: python -I mine_export.py <mine-out-dir> animebg:<download-dir> | dir:<folder> <out-dir> <check.jsonl>...
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from review_files import save_json  # noqa: E402
from mining import PER_SHEET, Pictures, checked_sheets, read_index  # noqa: E402


def main():
    if len(sys.argv) < 5:
        raise SystemExit(__doc__)
    out, src, dst = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
    pics = read_index(out)
    sheets, text = checked_sheets(sys.argv[4:], len(pics))
    checked = [p for p in pics if f"p{p['n'] // PER_SHEET:03d}" in sheets]
    keep = [p for p in checked if p['n'] not in text]
    print(f'{len(pics)} pictures, {len(checked)} on checked sheets, {len(text)} with text, {len(keep)} kept')
    Pictures(src).export(out, {dst: keep})
    save_json(dst / 'kept.json', keep)
    print('wrote', len(keep), 'to', dst)


if __name__ == '__main__':
    main()
