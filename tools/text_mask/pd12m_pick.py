"""Pick PD12M pictures by caption for the false-protection hunt: picture styles that the mask marks as text
(drawings, plants, coral, crowds, cities, interiors, patterns, painted landscapes), landscape-shaped like
a frame, without any caption that mentions text, signs, pages, maps, posters or the like. Per style at most
PER pictures, drawn at random (seed 1). Writes pick.json (style, id, url, width, height) and prints the
counts. Needs pyarrow (an interpreter of its own, see README.md).

Usage: python -I pd12m_pick.py <metadata-dir> <out.json> [PER]     (1500 a style; out.json: $TEXT_MASK_PD12M/pick.json)
"""
import json
import random
import re
import sys
from pathlib import Path


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    import pyarrow.parquet as pq  # noqa: E402

    meta, out = Path(sys.argv[1]), Path(sys.argv[2])
    PER = int(sys.argv[3]) if len(sys.argv) > 3 else 1500

    STYLES = {
        'drawing': r'\b(drawing|sketch|illustration|cartoon|engraving|etching|lithograph|woodcut|line art|ink drawing)\b',
        'watercolor': r'\b(watercolou?r|gouache|pastel)\b',
        'plants': r'\b(foliage|ferns?|leaves|bushes|shrubs|garden|jungle|forest|flowers? field|meadow|vines?|grass)\b',
        'coral': r'\b(coral|reef|underwater|seaweed|kelp|aquarium|fish swimming)\b',
        'crowd': r'\b(crowd|group of people|many people|procession|audience|parade|market)\b',
        'city': r'\b(city|street|skyline|buildings|town|village|rooftops|harbou?r)\b',
        'interior': r'\b(interior|room|hall|kitchen|library|church interior|shelves)\b',
        'pattern': r'\b(pattern|ornament|textile|wallpaper|fabric|tapestry|mosaic|lace|embroidery)\b',
        'landscape': r'\b(landscape painting|painting of a landscape|mountains|valley|river|seascape|sky with clouds)\b',
    }
    BAN = re.compile(r'\b(text|texts|word|words|letter|letters|lettering|inscriptions?|inscribed|written|writing|'
                     r'handwriting|signs?|signboard|poster|posters|map|maps|book|books|page|pages|title|titled|'
                     r'label|labels|logo|logos|typography|font|newspaper|magazine|manuscript|calligraphy|caption|'
                     r'signature|signed|document|certificate|chart|diagram|banner|menu|stamp|coin|coins|medal|'
                     r'banknote|ticket|advertisement|cover|numbers?|digits?|alphabet|script|chinese characters|'
                     r'japanese characters|kanji|arabic|hebrew|scroll|screen|monitor|television|clock)\b')
    pats = {k: re.compile(v) for k, v in STYLES.items()}

    found = {k: [] for k in STYLES}
    rows = 0
    for f in sorted(meta.glob('*.parquet')):
        t = pq.read_table(f, columns=['id', 'url', 'caption', 'width', 'height'])
        rows += t.num_rows
        ids, urls, caps = t['id'].to_pylist(), t['url'].to_pylist(), t['caption'].to_pylist()
        ws, hs = t['width'].to_pylist(), t['height'].to_pylist()
        for i, c in enumerate(caps):
            w, h = int(ws[i]), int(hs[i])
            if w < 1000 or not 1.2 <= w / max(h, 1) <= 2.5:
                continue
            c = (c or '').lower()
            if BAN.search(c):
                continue
            for k, p in pats.items():
                if p.search(c):
                    found[k].append((ids[i], urls[i], w, h))
                    break  # first style only, so a picture is picked once
    rng = random.Random(1)
    pick = []
    for k, v in found.items():
        sel = rng.sample(range(len(v)), min(PER, len(v)))
        pick += [dict(style=k, id=v[j][0], url=v[j][1], width=v[j][2], height=v[j][3]) for j in sel]
        print(f'{k:11s} candidates {len(v):7d}  picked {min(PER, len(v)):5d}')
    out.write_text(json.dumps(pick))
    mp = sum(p['width'] * p['height'] for p in pick) / 1e6
    print(f'{rows} rows, {len(pick)} picked, {mp:.0f} megapixels in all (originals)')


if __name__ == '__main__':
    main()
