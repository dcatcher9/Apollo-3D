"""Per-picture sheets of a mining run (mine.py's regions.json) for the eye check of whole pictures: each
tile is the whole picture (long side 512) with the protected regions boxed in green, its four largest
regions magnified below and the picture's number on top; 12 tiles a sheet (pictures/pNNN.jpg). Writes
pictures.json (number -> picture name, protected px) beside them.

The eye check writes one jsonl line per sheet, {"sheet": "p000", "text": [numbers of pictures with text]},
read by mine_export.py. With MINE_ONLY=<check.jsonl>;... only the pictures those lines list as text are
drawn, into pictures-text/ (the numbers stay those of the full run), for the second check that sorts them
(mine_sort_export.py).

Usage: [MINE_ONLY=...] python -I mine_pictures.py <mine-out-dir> animebg:<download-dir> | dir:<folder>
"""
import json
import os
import sys
from pathlib import Path

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).parent))
from review_files import Sheets, save_json  # noqa: E402
from mining import PER_SHEET, Pictures, checked_sheets, read_index  # noqa: E402


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    out, src = Path(sys.argv[1]), sys.argv[2]
    source = Pictures(src)
    reg = json.loads((out / 'regions.json').read_text(encoding='utf8'))['regions']
    pics = {}
    for r in reg:
        p = pics.setdefault(r['picture'], dict(picture=r['picture'], px=0, boxes=[], size=r['size']))
        p['px'] += r['px']
        p['boxes'].append(r['box'])
    order = sorted(pics.values(), key=lambda p: p['picture'])
    index = [dict(n=n, picture=p['picture'], px=p['px']) for n, p in enumerate(order)]
    only = None
    if os.environ.get('MINE_ONLY'):
        if read_index(out) != index:
            raise ValueError('regions changed since pictures.json was reviewed')
        _, only = checked_sheets(os.environ['MINE_ONLY'].split(';'), len(order))
    pd = out / ('pictures' if only is None else 'pictures-text')
    sheets = Sheets(pd, 'p', PER_SHEET, 85)
    for n, p in enumerate(order):
        if only is not None and n not in only:
            continue
        full = source.load(p['picture'], draft=1024)
        w, h = p['size']
        kf = full.width / w
        s = 512 / max(full.size)
        im = full.resize((max(1, round(full.width * s)), max(1, round(full.height * s))), Image.BILINEAR)
        d = ImageDraw.Draw(im)
        k = im.width / w
        for x0, y0, x1, y1 in p['boxes']:
            d.rectangle([x0 * k, y0 * k, x1 * k, y1 * k], outline=(40, 255, 40), width=2)
        c = Image.new('RGB', (520, 680), (25, 25, 25))
        c.paste(im, (4, 24))
        # The four biggest boxes, magnified, under the picture: signatures and small titles are readable there.
        big = sorted(p['boxes'], key=lambda b: -(b[2] - b[0]) * (b[3] - b[1]))[:4]
        for j, (x0, y0, x1, y1) in enumerate(big):
            cr = full.crop((round(x0 * kf), round(y0 * kf), round(x1 * kf), round(y1 * kf)))
            cr.thumbnail((126, 126))
            if cr.width < 60 and cr.height < 60:
                cr = cr.resize((cr.width * 2, cr.height * 2), Image.NEAREST)
            c.paste(cr, (4 + j * 129, 548))
        ImageDraw.Draw(c).text((6, 5), f'#{n}', fill=(255, 255, 0))
        sheets.add(c)
    sheets.flush()
    if only is None:
        save_json(out / 'pictures.json', index)
    print(sheets.count, 'pictures,', -(-sheets.count // PER_SHEET), 'sheets in', pd)


if __name__ == '__main__':
    main()
