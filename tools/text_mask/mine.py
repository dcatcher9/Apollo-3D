"""Mine a checkpoint's false protection on new text-free-looking pictures (owner, 1 December 2026: the
model finds errors, they are checked by eye). Every picture with 500 or more protected pixels at the
cutoff is a hit: its protected regions go to regions.json and to contact sheets of crops (picture crop,
protected pixels tinted green, the region's number over each tile). mine_pictures.py then makes the
per-picture sheets the eye check reads.

Sources: anime-bg tars (read by the offsets of their bg-NN.json, no extraction), or a folder of pictures.
Pictures are downloaded, untrusted: decoded only by PIL, run with python -I.

The candidate's data was mined with round h4's step 6000 at cutoff 45 ($TEXT_MASK_MINE/<source>).
Usage: python -I mine.py <checkpoint> <cut> <out-dir> animebg:<download-dir> | dir:<folder>
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))


def main():
    if len(sys.argv) != 5:
        raise SystemExit(__doc__)

    import numpy as np  # noqa: E402
    import torch  # noqa: E402
    from PIL import Image, ImageDraw  # noqa: E402
    from scipy import ndimage  # noqa: E402

    from review_files import Sheets, save_json  # noqa: E402
    from mining import Pictures  # noqa: E402
    from model import Mask  # noqa: E402
    from scoring_nets import scoring_state  # noqa: E402

    ckpt, cut, out = sys.argv[1], int(sys.argv[2]), Path(sys.argv[3])
    src = sys.argv[4]
    MIN = 500  # protected pixels that make a picture a hit
    out.mkdir(parents=True, exist_ok=True)
    dev = torch.device('cuda')
    m = Mask().to(dev).eval()
    m.load_state_dict(scoring_state(ckpt)['model'])

    source = Pictures(src)
    sheets = Sheets(out, 'sheet_', 48, 82)
    regions, unboxed = [], []
    seen = hit = 0
    for name in source.names():
        try:
            im = np.array(source.load(name, resize=Image.BILINEAR))
        except Exception as e:  # noqa: BLE001 (a broken download is skipped, not fatal)
            print('skip', name, e)
            continue
        seen += 1
        with torch.no_grad():
            z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0])
        p = z >= cut
        total = int(p.sum())
        if total < MIN:
            continue
        hit += 1
        h, w = p.shape
        first = len(regions)
        lab, _ = ndimage.label(ndimage.binary_dilation(p, iterations=6))
        for sl in ndimage.find_objects(lab):
            px = int(p[sl].sum())
            if px < 100:
                continue
            y0, y1, x0, x1 = sl[0].start, sl[0].stop, sl[1].start, sl[1].stop
            my, mx = max(20, (y1 - y0) // 3), max(20, (x1 - x0) // 3)
            y0, y1, x0, x1 = max(0, y0 - my), min(h, y1 + my), max(0, x0 - mx), min(w, x1 + mx)
            crop = im[y0:y1, x0:x1].copy()
            pp = p[y0:y1, x0:x1]
            tint = crop.copy()
            tint[pp] = (tint[pp] * .45 + np.array([40, 235, 40]) * .55).astype(np.uint8)
            t = Image.fromarray(np.concatenate([crop, tint], 1))
            t.thumbnail((460, 200))
            c = Image.new('RGB', (460, 222), (25, 25, 25))
            c.paste(t, (0, 22))
            n = len(regions)
            ImageDraw.Draw(c).text((4, 4), f'{n}  {px}px  {name[-28:]}', fill=(255, 255, 0))
            sheets.add(c)
            regions.append(dict(n=n, picture=name, box=[x0, y0, x1, y1], px=px, size=[w, h]))
        if len(regions) == first:
            # Keep these hits out of existing numbered sheets. They have no reviewed crop.
            unboxed.append(dict(picture=name, px=total))
        if seen % 200 == 0:
            print(f'{seen} pictures, {hit} with protection, {len(regions)} regions', flush=True)

    sheets.flush()
    save_json(out / 'regions.json', dict(checkpoint=ckpt, cut=cut, source=src, pictures=seen,
                                         hit=hit, unboxed=unboxed, regions=regions), indent=0)
    print(f'done: {seen} pictures, {hit} with >= {MIN} protected px at cut {cut}, {len(regions)} regions, '
          f'{len(unboxed)} hits without a review crop, {-(-len(regions) // 48)} sheets in {out}')


if __name__ == '__main__':
    main()
