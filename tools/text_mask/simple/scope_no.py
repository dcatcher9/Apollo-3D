"""Owner 12-10: signatures, copyright lines and watermarks are taught 'no', not ignore. The scoped mix (teach_mix_sc)
without the test pictures (scope_test.json), and every still whose whole text the readers put out of scope labelled
'no' text (as teach_mix.py's 'wrong' pictures are). Out-of-scope text inside video frames and on partly scoped
stills stays ignore.
No test picture trains, by content: a picture of the mix that looks like one of the text-free test's (eval2_tier/
free.json) or one of the out-of-scope test's leaves the mix. The final audit of 12-10 found 74 of the 270 drawn
test pictures in the mix under other file names (the mine numbers the same pictures anew, so teach_mix.py's check
by name missed them) and 4 copies of out-of-scope test pictures.
scope_no.py <scoped mix in> <out>"""
import json
import os
import sys
from pathlib import Path

import cv2
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402
from simple_bank import clear_text, finish_bank, label_digest, read_bank, scope_exclusions  # noqa: E402

M = paths.SIMPLE_LABELS


def thumb(path):
    """A 32x32 zero-mean unit vector. Only flat pictures have no correlation."""
    im = cv2.imdecode(np.fromfile(path, np.uint8), cv2.IMREAD_COLOR)
    if im is None:
        raise OSError(f'cannot check test overlap for {path}')
    t = cv2.resize(cv2.cvtColor(im, cv2.COLOR_BGR2GRAY), (32, 32), interpolation=cv2.INTER_AREA).astype(np.float32)
    t = (t - t.mean()).ravel()
    n = np.linalg.norm(t)
    return t / n if n > 1e-3 else None


def main():
    B, out = Path(sys.argv[1]) / 's27', Path(sys.argv[2]) / 's27'
    ALIKE = .97  # two pictures are one when their thumbnails correlate this much
    man, index = read_bank(B)
    drop = scope_exclusions(M, 'train', man['n'])
    if 'scope' in man and man['scope'] != dict(mode='train', exclusions_sha256=label_digest(drop)):
        raise ValueError('scope labels changed, rebuild the input with scope_apply.py train')
    whole = {n for n, ids in drop.items() if ids == 'all' and index[n][1].rsplit('/', 1)[-1] == 'text'}
    test = set(json.loads((M / 'scope_test.json').read_text()))
    if not test or not test <= whole:
        raise ValueError('scope test pictures do not match the annotated mix')

    free = json.loads((paths.p1() / 'eval2_tier' / 'free.json').read_text(encoding='utf-8'))
    if not free:
        raise ValueError('empty text-free test catalog')
    tests = [thumb(r['file']) for r in free]
    tests += [thumb(B / f'{n:06d}.png') for n in sorted(test)]
    tests = np.stack([t for t in tests if t is not None])
    keep, seen = [], 0
    for n in range(man['n']):
        if n in test:
            continue
        t = thumb(B / f'{n:06d}.png')
        if t is not None and float((tests @ t).max()) >= ALIKE:
            seen += 1
            continue
        keep.append(n)
    print('pictures of the mix that are test pictures, left out:', seen)
    out.mkdir(parents=True)
    no = 0
    for new, n in enumerate(keep):
        os.link(B / f'{n:06d}.png', out / f'{new:06d}.png')
        if n not in whole:
            os.link(B / f'{n:06d}.npz', out / f'{new:06d}.npz')
            continue
        z = dict(np.load(B / f'{n:06d}.npz'))
        clear_text(z)
        np.savez_compressed(out / f'{new:06d}.npz', **z)
        no += 1
    man.update(n=len(keep), shapes=[man['shapes'][n] for n in keep])
    new_index = [[new] + index[n][1:] for new, n in enumerate(keep)]
    finish_bank(out, man, new_index, scope_no=dict(test_sha256=label_digest(sorted(test)),
                                                   exclusions_sha256=label_digest(drop), alike=ALIKE, relabelled=no))
    print('mix', len(keep), "stills relabelled 'no'", no)


if __name__ == '__main__':
    main()
