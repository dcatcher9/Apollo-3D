"""The held-out text-free test set of the whole-picture model (30 November 2026): its groups and their frames.

  films        frames of three drawn films kept out of training (Pepper&Carrot episode 3, the Creative Commons
               whiteboard film, the WMO El Nino explainer), one every 3 s, text-free by eye
               ($TEXT_MASK_FP_TEST/films: frames/ and keep.json)
  doodle rows, doodle cols
               Quick, Draw! compositions of held-out seeds (doodles_dense.py's test2/ and test3/)
  simpleshow, caminandes
               the line-drawing test of drawings_cut.py ($TEXT_MASK_DRAWINGS_TEST), its text frames dropped
With FP_NEW=1 also the held-out groups of the balanced set (build_pools.py's test_groups.json in
$TEXT_MASK_POOLS), named 'new ...'.
"""
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import paths  # noqa: E402

_fp, _old = paths.fp_test(), paths.drawings_test()
_films = _fp / 'films'
_gone = {ln.split('|')[0].strip() for ln in (_old / 'exclude.txt').read_text(encoding='utf-8').splitlines() if ln.strip()}
_index = json.loads((_old / 'frames' / 'index.json').read_text())
SETS = {
    'films': [_films / 'frames' / n for n in json.loads((_films / 'keep.json').read_text())],
    'doodle rows': sorted((_fp / 'doodles-rows/test2').glob('*.jpg')),
    'doodle cols': sorted((_fp / 'doodles-cols/test3').glob('*.jpg')),
    'simpleshow': [_old / 'frames' / n for n in _index if n not in _gone and n.startswith('ss_')],
    'caminandes': [_old / 'frames' / n for n in _index if n not in _gone and n.startswith('Caminandes')],
}
# curve.py keeps the 'new ...' groups out of the headline mean so that older rounds stay comparable.
if os.environ.get('FP_NEW') == '1':
    for _k, _v in json.loads((paths.pools() / 'test_groups.json').read_text()).items():
        SETS['new ' + _k] = [Path(f) for f in _v]
