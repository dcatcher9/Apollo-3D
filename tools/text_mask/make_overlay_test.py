"""The overlay test of the balanced design (owner, 1 December 2026), rendered once to disk so that every
model is scored on the same pictures: held-out libass overlays (test fonts: overlay_bank.py's test split),
held-out brand marks (logo_bank.py's test brands) and tilted text, each pasted onto a text-free test frame
(the films, explainer and Caminandes groups of test_fp_sets). Portrait captions go on the frames cut to 9:16.
  sub short lower title vert credit mark  -> protect (label = the overlay's glyphs, a mark's whole shape)
  tilted                                  -> must stay unprotected (label = the tilted ink)
Writes <out>/<kind>/<n>.png, <n>_label.png (L) and <out>/index.json.
Usage: (the training environment with MASK_OVERLAY_BANK=<bank>/test, MASK_LOGO_BANK=<logos>/test)
       python -I make_overlay_test.py <out-dir> [per kind]        (100 a kind)
The pasting follows full_synth.py's constants (round 5: restyled overlays, least mark size, faintest logo).
The 792-picture test was rendered with rcF27's recipe (git history, commit ad279868e and before), whose
overlays were not restyled and whose marks had no least size, so rendering it again gives other pictures.
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    import numpy as np  # noqa: E402
    from PIL import Image  # noqa: E402

    import full_synth as fs  # noqa: E402
    import test_fp_sets  # noqa: E402
    from synth import distract, visible  # noqa: E402

    out = Path(sys.argv[1])
    per = int(sys.argv[2]) if len(sys.argv) > 2 else 100
    frames = [f for k in ('films', 'simpleshow', 'caminandes') for f in test_fp_sets.SETS[k]]
    ds = fs.Pictures(6, seed=99)
    rng = np.random.default_rng(2026)
    index = []
    for kind in ('sub', 'short', 'lower', 'title', 'vert', 'credit', 'mark', 'tilted'):
        (out / kind).mkdir(parents=True, exist_ok=True)
        for n in range(per):
            im = np.asarray(Image.open(frames[int(rng.integers(len(frames)))]).convert('RGB'), np.float32)
            H, W = im.shape[:2]
            if kind == 'short':  # the frame cut to 9:16 around a random centre
                w = int(H * 9 / 16)
                x = int(rng.integers(0, max(1, W - w)))
                im = np.ascontiguousarray(im[:, x:x + w])
                H, W = im.shape[:2]
            plate = im.copy()
            before = plate.copy()
            alpha = np.zeros((H, W), np.float32)
            logo_alpha = np.zeros((H, W), np.float32)
            tilt = np.zeros((H, W), np.float32)
            vert = np.zeros((H, W), np.float32)
            if kind == 'mark':
                ds._paste_mark(rng, plate, alpha, logo_alpha, W, H)
                label = np.maximum(logo_alpha, alpha)
            elif kind == 'tilted':
                rows = fs.Pictures.band_rows(W, H)
                y0 = int(rng.uniform(0, H - rows))
                s = np.s_[y0:y0 + rows]
                a, t, v = (np.ascontiguousarray(x[s]) for x in (alpha, tilt, vert))
                distract(rng, W, rows, plate[s], a, tilted=True, tilt_alpha=t, vert_alpha=v)
                alpha[s], tilt[s] = a, t
                label = visible(tilt, plate, before, max(1, round(W / 960)))
            else:
                ds._paste_bank(rng, kind, plate, alpha, W, H, extra=vert if kind == 'vert' else None)
                label = visible(alpha, plate, before, max(1, round(W / 960)))
            if (label > .5).sum() < 30:
                continue
            Image.fromarray(np.clip(plate, 0, 255).astype(np.uint8)).save(out / kind / f'{n:04d}.png')
            Image.fromarray((label * 255).astype(np.uint8)).save(out / kind / f'{n:04d}_label.png')
            index.append(dict(kind=kind, n=n))
        print(kind, sum(1 for r in index if r['kind'] == kind), flush=True)
    (out / 'index.json').write_text(json.dumps(index))


if __name__ == '__main__':
    main()
