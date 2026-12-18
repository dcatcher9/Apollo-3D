"""Write keep.json beside the Openclipart drawings (the file MASK_CLIPART_DIR reads): all.json
(openclipart_keep.py) without the drawings the eye check of 1 December 2026 found letters or digits in
(their numbers on the sheets, listed below).

Usage: python -I openclipart_drop.py <root .../usr/share/openclipart/png> <check-dir>
"""
import json
import sys
from pathlib import Path


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    root, check = Path(sys.argv[1]), Path(sys.argv[2])
    DROP = {0, 1, 14, 37, 39, 65, 153, 273, 276, 277, 278, 310, 315, 343, 360, 376, 377, 379, 383, 385, 388, 400, 408, 421, 426, 427,
            433, 436, 437, 438, 439, 465, 466, 469, 489, 505, 509, 523, 525, 526, 548, 568, 588, 593, 672, 676, 678, 697, 732, 765,
            780, 797, 844, 847, 913, 945, 946, 962, 1101, 1206, 1276, 1295, 1296, 1299, 1302, 1303, 1304, 1305, 1306, 1321, 1323,
            1324, 1325, 1326, 1328, 1363, 1369, 1374, 1389, 1412, 1413, 1592, 1600, 1604, 1610, 1622, 1645, 1658, 1713, 1717, 1749,
            1756, 1757, 1758, 1760, 1761, 1762, 1764, 1765, 1767, 1810, 1811, 1817, 1818}
    DROP |= set(range(1278, 1292)) | set(range(1724, 1733))
    # The sheets print each tile's number below its picture; some numbers above were read off the row above
    # (ten less). Every listed number plus ten is dropped as well (a text-free drawing more or less costs
    # nothing), and the text drawings found on the re-check with numbers above the pictures.
    DROP |= {k + 10 for k in DROP}
    DROP |= {283, 286, 287, 325, 386, 387, 393, 395, 435, 436, 443, 445, 446, 447, 448, 468, 474, 475, 479, 686, 741, 954, 955,
             1323, 1324, 1325, 1326, 1337, 1369, 1372, 1374, 1422, 1423, 1749, 1765, 1776} | set(range(1734, 1742))
    files = json.loads((check / 'all.json').read_text())
    keep = [n for k, n in enumerate(files) if k not in DROP]
    (root / 'keep.json').write_text(json.dumps(keep))
    print(len(files), 'checked', len(files) - len(keep), 'dropped', len(keep), 'kept')


if __name__ == '__main__':
    main()
