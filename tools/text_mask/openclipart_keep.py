"""The Openclipart 0.18 drawings (Debian's openclipart-png, public domain) kept as text-free line-art
backgrounds: whole subject folders chosen for the explainer look, folders likely to hold letters or digits
left out. Writes all.json (paths relative to the clip-art root) and contact sheets of 100, each drawing
numbered, into the check folder for the eye check; openclipart_drop.py then writes keep.json.

Usage: python -I openclipart_keep.py <root .../usr/share/openclipart/png> <check-dir>
"""
import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    root, out = Path(sys.argv[1]), Path(sys.argv[2])
    KEEP = ['animals', 'food', 'people/clothing', 'people/stickmen', 'people/bodypart', 'people/smilies', 'plants', 'buildings',
            'transportation/vehicles', 'transportation/boating', 'tools', 'recreation/sports', 'recreation/party',
            'recreation/holiday', 'recreation/toys', 'recreation/religion', 'computer/hardware', 'electronics',
            'geography/astronomy', 'science', 'shapes/arrows', 'shapes/jigsaw']
    files = sorted(str(p.relative_to(root)).replace('\\', '/') for p in root.rglob('*.png')
                   if any(str(p.relative_to(root)).replace('\\', '/').startswith(k + '/') for k in KEEP))
    out.mkdir(parents=True, exist_ok=True)
    font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 13)
    for s in range(0, len(files), 100):
        sheet = Image.new('RGB', (10 * 192, 10 * 192), (255, 255, 255))
        d = ImageDraw.Draw(sheet)
        for k, n in enumerate(files[s:s + 100]):
            im = Image.open(root / n).convert('RGBA')
            bg = Image.new('RGBA', im.size, (255, 255, 255, 255))
            im = Image.alpha_composite(bg, im).convert('RGB')
            im.thumbnail((180, 170))
            x, y = (k % 10) * 192, (k // 10) * 192
            sheet.paste(im, (x + 6, y + 4))
            d.text((x + 4, y + 176), str(s + k), font=font, fill=(200, 0, 0))
        sheet.save(out / f'sheet_{s // 100:02d}.jpg', quality=80)
    (out / 'all.json').write_text(json.dumps(files))
    print(len(files), 'drawings,', (len(files) + 99) // 100, 'sheets')


if __name__ == '__main__':
    main()
