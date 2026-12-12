"""Decode complete, recognized Quick Draw records from a possibly truncated download."""
import struct

import numpy as np


def read(path):
    data = path.read_bytes()
    pos, drawings = 0, []
    while True:
        head = 8 + 2 + 1 + 4 + 2
        if pos + head > len(data):
            break
        recognized = data[pos + 10]
        (n_strokes,) = struct.unpack_from('<H', data, pos + 15)
        pos += head
        strokes, ok = [], True
        for _ in range(n_strokes):
            if pos + 2 > len(data):
                ok = False
                break
            (n,) = struct.unpack_from('<H', data, pos)
            pos += 2
            if pos + 2 * n > len(data):
                ok = False
                break
            x = np.frombuffer(data, np.uint8, n, pos).astype(np.float32)
            y = np.frombuffer(data, np.uint8, n, pos + n).astype(np.float32)
            pos += 2 * n
            strokes.append(np.stack([x, y], 1))
        if not ok:
            break
        if recognized and strokes and len(strokes) <= 60:
            drawings.append(strokes)
    return drawings


def write_contact_sheets(out, dst, prefix, font):
    """Render twelve thumbnails per page in filename order, padding the last row in black."""
    from PIL import Image, ImageDraw

    names = sorted(p.name for p in out.glob('*.jpg'))
    for start in range(0, len(names), 12):
        page = names[start:start + 12]
        sheet = Image.new('RGB', (1920, 392 * ((len(page) + 2) // 3)))
        draw = ImageDraw.Draw(sheet)
        for index, name in enumerate(page):
            x, y = index % 3 * 640, index // 3 * 392
            sheet.paste((20, 20, 20), (x, y, x + 640, y + 392))
            with Image.open(out / name) as tile:
                tile.thumbnail((640, 360))
                sheet.paste(tile, (x, y + 32))
            draw.text((x + 6, y + 4), name, font=font, fill=(240, 240, 240))
        sheet.save(dst / f'{prefix}_{start // 12:02d}.jpg', quality=85)
