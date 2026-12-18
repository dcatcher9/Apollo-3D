"""Score a checkpoint on the overlay test (make_overlay_test.py) at the cutoff where its curve (curve.py's
JSON) reaches 98% dev caption coverage: per kind, the share of label pixels protected, and the share of pictures
whose overlay is half protected. 'tilted' is reported only: flat tilted overlay text is free to protect or not
(apply_labels.py's three-label rule; full_synth.py's free map), so its share is neither good nor bad.
Writes the result beside the curve as <curve>-overlay.json.

Usage: python -I overlay_recall.py <checkpoint> <curve.json> <overlay-test-dir>
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    import numpy as np  # noqa: E402
    import torch  # noqa: E402
    from PIL import Image  # noqa: E402

    from model import GH, LOGO_OPEN, Mask  # noqa: E402

    # With a least logo size (model.LOGO_OPEN = k cells, owner 12-02) a brand mark under it is not a logo, in the test as
    # in the host: 'mark' pictures whose mark (the label's largest part) is under k - 4 cells of the area map in either
    # direction are left out (owner: "the small synthetic logos out of training and test"). The logo area reaches
    # about two cells past a mark's ink on each side: on lw27, k = 7 lost marks of 2.4 to 2.9 cells and kept nearly
    # all from 3 cells up (two of about ten near 6.8 cells went as well).
    MARK_MIN = (LOGO_OPEN - 4) / (GH // 4)
    ckpt, curve, root = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    c = json.loads(curve.read_text())['curve']
    dv = np.array([r['dev'] for r in c])
    k = np.argsort(dv)
    cut = int(round(float(np.interp(98, dv[k], np.array([r['cut'] for r in c])[k]))))
    dev = torch.device('cuda')
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
    res = {}
    for r in json.loads((root / 'index.json').read_text()):
        im = np.asarray(Image.open(root / r['kind'] / f"{r['n']:04d}.png").convert('RGB'))
        lab = np.asarray(Image.open(root / r['kind'] / f"{r['n']:04d}_label.png")) > 127
        if r['kind'] == 'mark':
            from scipy.ndimage import find_objects, label
            parts, n = label(lab, np.ones((3, 3)))
            if n:
                big = 1 + int(np.argmax(np.bincount(parts.ravel())[1:]))
                sl = find_objects(parts)[big - 1]
                # the area map has GH/4 rows and 240 columns: k cells are k/(GH/4) of the height, k/240 of the width
                if (sl[0].stop - sl[0].start < MARK_MIN * im.shape[0]
                        or sl[1].stop - sl[1].start < MARK_MIN * (GH // 4) / 240 * im.shape[1]):
                    continue
        with torch.no_grad():
            z = np.asarray(m.predict(torch.from_numpy(np.ascontiguousarray(im)).to(dev))[0])
        got = (z[lab] >= cut).mean()
        s = res.setdefault(r['kind'], dict(px=0., n=0, half=0))
        s['px'] += got
        s['n'] += 1
        s['half'] += got >= .5
        if 'film' in r:  # the larger real-title test: also by film
            f = res.setdefault(f"{r['kind']}:{r['film']}", dict(px=0., n=0, half=0))
            f['px'] += got
            f['n'] += 1
            f['half'] += got >= .5
    out = {kd: dict(coverage=100 * s['px'] / s['n'], half=100 * s['half'] / s['n'], n=s['n']) for kd, s in res.items()}
    curve.with_name(curve.stem + '-overlay.json').write_text(json.dumps(dict(cut=cut, kinds=out), indent=1))
    print(ckpt, 'cut', cut)
    for kd, s in out.items():
        print(f'  {kd:7s} coverage {s["coverage"]:5.1f}%  half-protected {s["half"]:5.1f}%  ({s["n"]})')


if __name__ == '__main__':
    main()
