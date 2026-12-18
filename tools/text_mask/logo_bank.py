"""Logo artwork for the balanced set (owner, 1 December 2026): the Simple Icons package's brand marks (CC0,
single-colour SVGs) rasterized by PyMuPDF to alpha masks (long side 256), split by brand: every eighth
brand (sorted, seeded shuffle) is a test logo. The tarball is unpacked with tarfile's data filter into its
own folder; the SVGs are only parsed by PyMuPDF. Run with the PyMuPDF venv of fetch_assets.sh.

Writes <out>/<train|test>/<slug>.png (L: the mark's coverage): MASK_LOGO_BANK=<out>/train for training,
<out>/test for make_overlay_test.py.
Usage: python -I logo_bank.py <simple-icons .tgz> <unpack-dir> <out-dir>
"""
import random
import sys
import tarfile
from pathlib import Path


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    import pymupdf  # noqa: E402

    tgz, unpack, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    if not (unpack / 'package').exists():
        unpack.mkdir(parents=True, exist_ok=True)
        with tarfile.open(tgz) as t:
            t.extractall(unpack, filter='data')
    svgs = sorted((unpack / 'package' / 'icons').glob('*.svg'))
    order = list(range(len(svgs)))
    random.Random(5).shuffle(order)
    test = {svgs[k].stem for k in order[::8]}
    for s in ('train', 'test'):
        (out / s).mkdir(parents=True, exist_ok=True)
    done = 0
    for f in svgs:
        try:
            doc = pymupdf.open(stream=f.read_bytes(), filetype='svg')
            page = doc[0]
            z = 256 / max(page.rect.width, page.rect.height)
            pix = page.get_pixmap(matrix=pymupdf.Matrix(z, z), alpha=True)
            # The mark is drawn black on transparency: its alpha plane is the coverage.
            alpha = bytes(pix.samples[pix.n - 1::pix.n])
            mask = pymupdf.Pixmap(pymupdf.csGRAY, pix.width, pix.height, alpha, False)
            mask.save(str(out / ('test' if f.stem in test else 'train') / f'{f.stem}.png'))
            done += 1
        except Exception as e:  # noqa: BLE001 (a broken SVG is skipped)
            print('skip', f.name, e)
    print(done, 'logos;', len(test), 'test brands')


if __name__ == '__main__':
    main()
